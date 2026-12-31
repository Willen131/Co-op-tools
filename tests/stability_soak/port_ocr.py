# Purpose: bounded local OCR of already verified ST-01 client pixels
# Entry: PortOcr.recognize (verified ST-01 port dialog client bitmap).
# Thread: serial controller and bounded OCR child.
# Failure: recheck exact job/process identity and reject malformed OCR.
# Scope: no desktop, clipboard, network, image files, or arbitrary input paths
# Ownership: one job-owned PowerShell 5 process, reaped before leaving port
import sys
sys.dont_write_bytecode = True

import base64
import io
import json
import os
from pathlib import Path
import queue
import subprocess
import threading
import time

import numpy as np
from PIL import Image
import input_guard as guard
import win

_MAX_REPLY = 65536


class PortOcr:
    def __init__(self):
        self.process = None
        self.thread = None

    def __enter__(self):
        guard.checkpoint()
        exe = Path(os.environ['SystemRoot'])/'System32/WindowsPowerShell/v1.0/powershell.exe'
        script = Path(__file__).with_suffix('.ps1')
        self.process = subprocess.Popen([str(exe),'-NoLogo','-NoProfile','-NonInteractive','-File',str(script)],
                                        stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,
                                        creationflags=subprocess.CREATE_NO_WINDOW,cwd=script.parent)
        try:
            born = win.verify_child(int(self.process._handle),self.process.pid)
            h = win.owned_process(self.process.pid,exe)
            try:
                guard.safe(win.creation(h)==born,'OCR helper identity changed')
            finally:
                win.close(h)
            ready = self._exchange(None,time.perf_counter()+5)
            win.require(ready=={'ready':True},'local OCR not available')
            self.recognize(np.zeros((20,32),dtype=np.uint32),time.perf_counter()+2)
            return self
        except BaseException:
            self.__exit__(*sys.exc_info())
            raise

    def _exchange(self,payload,deadline):
        process = self.process
        guard.checkpoint()
        win.require(process and process.poll() is None and
                    (self.thread is None or not self.thread.is_alive()),'OCR helper unavailable')
        result = queue.Queue(1)
        def exchange():
            try:
                if payload is not None:
                    process.stdin.write(payload)
                    process.stdin.flush()
                line = process.stdout.readline(_MAX_REPLY+1)
                if not line.endswith(b'\n') or len(line)>_MAX_REPLY:
                    raise RuntimeError('invalid local OCR response')
                result.put(json.loads(line.decode('utf-8')))
            except BaseException as error:
                result.put(error)
        self.thread = threading.Thread(target=exchange,daemon=True)
        self.thread.start()
        while True:
            guard.checkpoint()
            remaining = deadline-time.perf_counter()
            if remaining<=0:
                raise TimeoutError('local OCR deadline')
            try:
                value = result.get(timeout=min(remaining,.05))
            except queue.Empty:
                continue
            self.thread.join(max(0,deadline-time.perf_counter()))
            guard.checkpoint()
            if time.perf_counter()>=deadline or self.thread.is_alive():
                raise TimeoutError('local OCR deadline')
            if isinstance(value,BaseException):
                raise value
            return value

    def recognize(self,pixels,deadline):
        guard.checkpoint()
        win.require(isinstance(pixels,np.ndarray) and pixels.ndim==2 and
                    pixels.dtype==np.uint32 and 0<pixels.size<=2_000_000,'invalid local OCR pixels')
        rgb = np.stack(((pixels>>16)&255,(pixels>>8)&255,pixels&255),axis=2).astype(np.uint8)
        image = Image.fromarray(rgb)
        width,height = image.size
        factor = min(2.0,2400/max(width,height))
        if factor!=1:
            image = image.resize((max(1,round(width*factor)),max(1,round(height*factor))),
                                 Image.Resampling.BICUBIC)
        stream = io.BytesIO()
        image.save(stream,format='PNG')
        payload = base64.b64encode(stream.getvalue())+b'\n'
        win.require(len(payload)<=12_000_000,'local OCR payload too large')
        result = self._exchange(payload,deadline)
        win.require(isinstance(result,dict) and set(result)=={'lines'} and
                    isinstance(result['lines'],list) and len(result['lines'])<=200 and
                    all(isinstance(line,str) and len(line)<=2048 for line in result['lines']),
                    'invalid local OCR receipt')
        return result['lines']

    def __exit__(self,*exc):
        process = self.process
        if process is None:
            return
        try:
            if process.poll() is None:
                if self.thread is None or not self.thread.is_alive():
                    process.stdin.close()
                    try:
                        process.wait(.3)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(2)
                else:
                    process.kill()
                    process.wait(2)
            if self.thread is not None:
                self.thread.join(1)
                win.require(not self.thread.is_alive(),'OCR pipe worker retained')
            if exc[0] is None:
                win.require(process.returncode==0,'OCR helper did not exit normally')
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(2)
            for pipe in (process.stdin,process.stdout):
                pipe.close()
            self.process = None

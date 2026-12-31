# Purpose: owned target, clipboard ingestion and desktop colour proof
# Entry: called before GPUI opens its persistent kernel connection
# Scope: explicitly disposable desktop only
# Thread: runner UI thread and a single loopback child
# Ownership: refuse nonempty or externally changed clipboard
# Failure: require exact UI, process, database and pixel results
import sys

sys.dont_write_bytecode = True

import ctypes as c
from contextlib import contextmanager, closing
from pathlib import Path
import sqlite3
import struct
import subprocess
import hashlib
import time
import traceback
import os
import json
import re
from port_ocr import PortOcr
import win
import frames
import input_guard as guard
from input_guard import safe
from visual import move,keys
from win import (api,U,K,G,D,P,W,L,ref,check,require,until,windows,send,post,get_child,pidof,
                 summon,endpoints,job_pids,foreground,POINT,RECT,get_rect,private_input)

DEV = 'CoopTools.DevInspector.v1'
TOAST = 'CoopTools_AcrylicToastHud_v1'
CONFIRM = 'CoopTools_AcrylicConfirmDialog_v1'
TARGET = """
import socket,os,time
from pathlib import Path
assert Path('portable.flag').is_file()
with socket.socket() as s:
    s.setsockopt(socket.SOL_SOCKET,socket.SO_EXCLUSIVEADDRUSE,1)
    s.bind(('127.0.0.1',0))
    s.listen(1)
    Path('ready.tmp').write_text(str(s.getsockname()[1]))
    os.replace('ready.tmp','ready.port')
    time.sleep(30)
"""


def port_test(run, host):
    # Warm local OCR before the selector's original clocks; reap before idle.
    with PortOcr() as ocr:
        return _port_test(run,host,ocr)


def _port_test(run, host, ocr):
    run.mark('port',command='start target')
    root = run.root
    ready = root/'ready.port'
    with run.target_lock:
        child = subprocess.Popen([sys.executable,'-I','-B','-c',TARGET],cwd=root,
                                 creationflags=subprocess.CREATE_NO_WINDOW)
        run.target = child
    try:
        born = win.verify_child(int(child._handle),child.pid)
        until(ready.exists,'target not ready',5)
        port = int(ready.read_text())
        expected = [['Tcp',2,port,child.pid]]
        def verify():
            guard.checkpoint()
            safe(child.poll() is None and child.pid in job_pids() and
                 win.verify_child(int(child._handle),child.pid)==born and
                 endpoints(port=port)==expected,'non-exclusive target')
            handle = win.owned_process(child.pid,Path(sys.executable))
            try:
                safe(win.creation(handle)==born,'target creation time changed')
            finally:
                win.close(handle)
        verify()
        run.mark('port',command=':port',port=port,pid=child.pid)
        summon(host,30,f':port {port}')
        hud = json.loads((root/'resources/i18n/hud/zh.json').read_text(encoding='utf8'))
        def dialog(kind,key):
            matches = [w for w,p,k,t in windows({host}) if k==kind and t==hud[key]]
            safe(len(matches)<=1,'ambiguous process dialog')
            return matches[0] if matches else None
        def owned(w,kind,key):
            guard.checkpoint()
            safe(w and pidof(w)==host and host in job_pids() and win.is_visible(w) and
                 not win.is_icon(w) and dialog(kind,key)==w,'lost process dialog ownership')
        def enabled(w):
            return bool(api(U,'IsWindowEnabled',D,P)(w))
        def active_panel():
            owned(panel,DEV,'process.title')
            safe(enabled(panel) and foreground()==panel and win.gui_state(panel).get('focus')==panel,
                 'selector activation')
        def remaining(end,what):
            value = end-time.perf_counter()
            if value <= 0:
                raise TimeoutError(what)
            return value
        def timeout_ms(end,what):
            return max(1,min(1000,int(remaining(end,what)*1000)))
        def row_text(end):
            # Selector::message exposes WM_GETTEXT only for one completed
            # match, not the title shown by cross-process GetWindowTextW.
            owned(panel,DEV,'process.title')
            length = send(panel,14,ms=timeout_ms(end,'process row deadline'))
            require(0 < length < 2048,'unexpected text length')
            data = c.create_unicode_buffer(length+1)
            require(send(panel,13,length+1,c.addressof(data),
                         ms=timeout_ms(end,'process row deadline'))==length,'partial text')
            owned(panel,DEV,'process.title')
            return data.value
        expected_row = (r'[ \t]*'+re.escape(Path(sys.executable).name)+
                        rf'[ \t]+PID[ \t]+{child.pid}[ \t]+PPID[ \t]+{os.getpid()}[ \t]+:{port}[ \t]*')
        def panel_crop(dip):
            left,top,_,_ = frames.bounds(panel)
            scale = frames.dpi(panel)/96
            x,y,r,b = (round(v*scale) for v in dip)
            return left+x,top+y,left+r,top+b
        def pixels_for(w,box):
            pixels,stamp = frames.capture(w,host,box)
            return pixels,dict(frame_ns=stamp,box=box,sha256=hashlib.sha256(pixels.tobytes()).hexdigest())
        def changed(w,box,before,end,what,content=False):
            def read():
                image,proof = pixels_for(w,box)
                if image.shape==before.shape and (image!=before).sum()>40 and (
                        not content or frames.content('port-row',image)):
                    return proof
            return until(read,what,remaining(end,what))

        panel = until(lambda:dialog(DEV,'process.title'),'port selector')
        try:
            active_panel()
            # The original completed-row budget also covers actual painting,
            # selection and focus of the force-End-selected action.
            row_end = time.perf_counter()+1.5
            row_box = panel_crop((18,48,762,84))
            button_box = panel_crop((482,172,618,208))
            def ready_row():
                active_panel()
                row = row_text(row_end)
                if 'PID ' not in row:
                    return
                safe(re.fullmatch(expected_row,row,re.IGNORECASE),'wrong target row')
                image,proof = pixels_for(panel,row_box)
                if frames.content('port-row',image):
                    return row,image,proof
            row,before,row_frame = until(ready_row,'single completed process row',
                                         remaining(row_end,'process row deadline'))
            trace = []
            def recheck_row(end):
                verify()
                active_panel()
                safe(row_text(end)==row,'selector target changed')
                remaining(end,'selector action deadline')
            recheck_row(row_end)
            keys(panel,[40],trace,pid=host)
            selected = changed(panel,row_box,before,row_end,'painted row selection',True)
            recheck_row(row_end)
            before,_ = pixels_for(panel,button_box)
            keys(panel,[[9],[9],[9],[9]],trace,pid=host)
            focused = changed(panel,button_box,before,row_end,'End selected focus indicator')
            recheck_row(row_end)
            keys(panel,[13],trace,pid=host)
            confirm = until(lambda:dialog(CONFIRM,'confirm.process.title'),'self-drawn confirmation')
            until(lambda:foreground()==confirm and win.gui_state(confirm).get('focus')==confirm,'modal focus')
            def modal(end):
                verify()
                owned(panel,DEV,'process.title')
                owned(confirm,CONFIRM,'confirm.process.title')
                safe(api(U,'GetWindow',P,P,D)(confirm,4)==panel and foreground()==confirm
                     and win.gui_state(confirm).get('focus')==confirm and not enabled(panel)
                     and row_text(end)==row,
                     'unverified modal or target changed')
            modal(time.perf_counter()+1.5)
            rendered = frames.first('confirm',confirm,host)
            safe(rendered['frame_ns'],'blank confirmation')
            # Verify the drawn identity, not the title or independent kernel state.
            # OCR and focus proof share the old 1.5s focus deadline.
            focus_end = time.perf_counter()+1.5
            x,y,r,b = frames.bounds(confirm)
            scale = frames.dpi(confirm)/96
            body_box = x+round(22*scale),y+round(56*scale),r-round(22*scale),b-round(70*scale)
            body,body_proof = pixels_for(confirm,body_box)
            safe(frames.content('confirm',body),'blank confirmation body')
            lines = ocr.recognize(body,focus_end)
            safe(isinstance(lines,list) and all(isinstance(line,str) for line in lines),'invalid OCR receipt')
            text = '\n'.join(lines)
            pids = re.findall(r'\bPID[ \t]+([0-9]+)\b',text,re.IGNORECASE)
            ports = [m.group(1) for line in lines if (m:=re.fullmatch(r'[ \t]*[:：][ \t]*([0-9]+)[ \t]*',line))]
            safe(pids==[str(child.pid)] and len(re.findall(r'\bPID\b',text,re.IGNORECASE))==1
                 and ports==[str(port)] and sum(line.lstrip().startswith((':','：')) for line in lines)==1,
                 'unverified confirmation PID or port')
            modal(focus_end)
            # Default Cancel; prove focus change in the painted button strip.
            strip = x+8,b-round(60*scale),r-8,b-5
            before,_ = pixels_for(confirm,strip)
            remaining(focus_end,'confirmation focus deadline')
            keys(confirm,[9],trace,pid=host)
            confirmed_focus = changed(confirm,strip,before,focus_end,'confirmation focus indicator')
            modal(focus_end)
            remaining(focus_end,'confirmation focus deadline')
            keys(confirm,[13],trace,pid=host)
            require(child.wait(1.5)==1,'target termination code')
            until(lambda:not endpoints(port=port),'listener retained')
            owned(panel,DEV,'process.title')
            check(post(panel,16,0,0))
            until(lambda:not dialog(DEV,'process.title'),'selector stayed open')
            until(lambda:all(k!=TOAST for _,_,k,_ in windows({host})),'process toast did not fade',3)
            return dict(query=f':port {port}',target=child.pid,created_100ns=born,observed=expected,exit=1,after=[],
                        confirmation=rendered,inputs=trace,selection=row,
                        oracle=dict(row=row_frame,selected=selected,end_selected=focused,
                                    body=body_proof,ocr_lines=lines,confirmed_focus=confirmed_focus))
        except Exception:
            # Ordinary timeout/product failure may leave our panel open.
            # Interference (BaseException) skips messaging and uses job teardown.
            guard.checkpoint()
            owned(panel,DEV,'process.title')
            pending = dialog(CONFIRM,'confirm.process.title')
            if pending:
                owned(pending,CONFIRM,'confirm.process.title')
                safe(api(U,'GetWindow',P,P,D)(pending,4)==panel and not enabled(panel),
                     'unverified confirmation cleanup target')
                check(post(pending,16,0,0))
                until(lambda:not dialog(CONFIRM,'confirm.process.title'),'confirmation stayed open')
            safe(enabled(panel),'selector disabled during cleanup')
            owned(panel,DEV,'process.title')
            check(post(panel,16,0,0))
            until(lambda:not dialog(DEV,'process.title'),'selector stayed open during cleanup')
            raise
    finally:
        if child.poll() is None:
            child.kill()
        child.wait(2)
        with run.target_lock:
            run.target = None


sequence = api(U,'GetClipboardSequenceNumber',D)
open_clip = api(U,'OpenClipboard',D,P)
clip_owner = api(U,'GetClipboardOwner',P)
clip_opener = api(U,'GetOpenClipboardWindow',P)
clip_format = api(U,'IsClipboardFormatAvailable',D,D)
first_format = api(U,'EnumClipboardFormats',D,D)
lock = api(K,'GlobalLock',P,P)
unlock = api(K,'GlobalUnlock',D,P)


def empty_clipboard():
    c.set_last_error(0)
    safe(not first_format(0) and not c.get_last_error(),'nonempty or unverifiable clipboard')
    c.set_last_error(0)
    safe(not U.CountClipboardFormats() and not c.get_last_error(),'unknown clipboard formats')


def fixture_parts(fmt, data):
    # The tests own these synthetic bytes. Win32 otherwise adds companion
    # text/image formats during CloseClipboard, after the locked receipt.
    # Publish all of them explicitly while keeping the original format/data.
    if fmt == 13:
        require(len(data)>=2 and len(data)%2==0 and data[-2:]==b'\0\0','invalid synthetic Unicode')
        text = data[:-2].decode('utf-16le')
        require(text and '\0' not in text,'invalid synthetic text')
        return ((13,data),(16,struct.pack('<I',0x409)),
                (1,text.encode('cp1252',errors='replace')+b'\0'),
                (7,text.encode('cp437',errors='replace')+b'\0'))
    if fmt != 8:
        return ()
    require(len(data)>=40,'short synthetic DIB')
    size,width,height,planes,bits,compression,image_size,_,_,used,_ = struct.unpack_from('<IiiHHIIiiII',data)
    require(size==40 and width>0 and height and planes==1 and bits in (24,32)
            and not compression and not used,'unsupported synthetic DIB')
    pixels = data[40:]
    expected = ((width*bits+31)//32)*4*abs(height)
    require(len(pixels)==expected and image_size in (0,expected),'invalid synthetic DIB pixels')
    # Both fixtures use RGB (Pillow's padded 24bpp or ST01's 32bpp).
    # Preserve row order and padding; V5 declares the same RGB channels.
    v5 = bytearray(124)
    v5[:40] = data[:40]
    struct.pack_into('<I',v5,0,124)
    struct.pack_into('<I',v5,20,expected)
    if bits==32:
        struct.pack_into('<I',v5,16,3)  # BI_BITFIELDS
        struct.pack_into('<IIII',v5,40,0x00ff0000,0x0000ff00,0x000000ff,0xff000000)
    struct.pack_into('<I',v5,56,0x73524742)  # LCS_sRGB
    struct.pack_into('<I',v5,108,4)  # LCS_GM_IMAGES
    return ((8,data),(17,bytes(v5)+pixels),(2,(data[:40],pixels)))


def fixture_ddb(header, pixels):
    # Convert the synthetic payload using the display format. No screen pixels
    # are read and the resulting bitmap contains no process-local DIB pointer.
    info = c.create_string_buffer(header + bytes(4))
    dc = check(api(U,'GetDC',P,P)(None))
    bitmap = None
    try:
        bitmap = check(api(G,'CreateDIBitmap',P,P,P,D,P,P,D)(dc,info,4,pixels,info,0))
    finally:
        try:
            check(api(U,'ReleaseDC',D,P,P)(None,dc))
        except BaseException:
            if bitmap:
                check(api(G,'DeleteObject',D,P)(bitmap))
            raise
    return bitmap


class Clipboard:
    receipt_channel = False

    def __init__(self):
        safe(self.receipt_channel,'missing controller receipt channel')
        # WS_POPUP | SS_NOTIFY | SS_BITMAP, like WU02: an owned bitmap must
        # receive pointer input. The actual WindowFromPoint guard remains mandatory.
        self.window = check(api(U,'CreateWindowExW',P,D,W,W,D,c.c_int,c.c_int,c.c_int,c.c_int,P,P,P,P)(
            0,'STATIC',None,0x8000010e,0,0,96,96,None,None,None,None))
        try:
            with self.open():
                empty_clipboard()
                self.seq = check(sequence())
        except BaseException:
            check(api(U,'DestroyWindow',D,P)(self.window))
            raise

    def _sentinel_host_live(self, identity):
        host,handle,born = identity
        return (host in job_pids() and win.verify_child(handle,host)==born and
                win.process_status(handle).get('running') is True)

    def _clipboard_holder(self, opener):
        # Failure-only metadata; do not log an external HWND/PID or query its
        # class, executable path or clipboard formats. A disappearing holder is
        # unknown, never permission to retry or adopt a new lease.
        try:
            if not opener:
                return 'unknown-or-released'
            pid = pidof(opener)
            if not pid:
                return 'external-or-unknown'
            if opener==self.window and pid==os.getpid():
                return 'own-fixture-window'
            identity = getattr(self,'_sentinel_busy_host',None)
            if identity and pid==identity[0] and self._sentinel_host_live(identity):
                name = c.create_unicode_buffer(128)
                found = win.get_class(opener,name,len(name))
                if pidof(opener)!=pid or clip_opener()!=opener or not self._sentinel_host_live(identity):
                    return 'external-or-unknown'
                return 'owned-host-clipboard-sink' if found and name.value=='CoopTools.ClipboardInput.v1' else 'owned-host-other-window'
            return 'owned-job-reader' if pid in job_pids() else 'external-or-unknown'
        except BaseException:
            return 'external-or-unknown'

    @contextmanager
    def open(self):
        from time import perf_counter_ns
        c.set_last_error(0)
        started = perf_counter_ns()
        if not open_clip(self.window):
            error = c.get_last_error()  # preserve the actual failed API error before diagnostics
            elapsed = perf_counter_ns()-started
            try:
                holder = self._clipboard_holder(clip_opener())
            except BaseException:
                holder = 'external-or-unknown'
            stage = 'sentinel-open' if getattr(self,'_sentinel_busy_host',None) else 'clipboard-open'
            exc=guard.Interference(f'clipboard busy (WinError={error}; holder={holder}; stage={stage}; elapsed_ns={elapsed})')
            exc.clipboard_open_failure=(stage,holder,error&0xffffffff)
            raise exc
        try:
            yield
        finally:
            check(U.CloseClipboard())

    def arm_sentinel_fence(self,host,run):
        safe(getattr(self,'_next_sentinel_fence',None) is None and
             getattr(self,'_sentinel_busy_host',None) is None,'duplicate sentinel fence')
        self.sentinel_increment = None
        self._next_sentinel_fence = host,run

    @contextmanager
    def _sentinel_scope(self,fence):
        if fence is None:
            yield
            return
        host,run = fence
        startup = run.data.get('startup',{})
        path = run.exe['host']
        safe(type(host) is int and host>0 and startup.get('ready') is True and
             startup.get('pid')==host==startup.get('pipe_server_pid') and
             path==run.root/'CoopTools.exe','sentinel host identity lost')
        handle = win.owned_process(host,path)
        try:
            born = win.verify_child(handle,host)
            identity = host,handle,born
            self._sentinel_busy_host = identity
            started = time.perf_counter_ns()
            active = guard.active
            safe(active is not None,'missing sentinel input guard')
            # Ingestion (or the preceding synthetic restore) already established
            # this fixture lease. Both calibration writes must retain it.
            before,expected = active.last,self.seq
            owner_pid = os.getpid()
            def checkpoint():
                private_input()
                guard.checkpoint()
                self.verify()
                safe(guard.active is active and active.last==before and guard.last_input()==before and
                     self.seq==expected and self.owner==self.window and self.owner_pid==owner_pid and
                     clip_owner()==self.window and pidof(self.window)==owner_pid,
                     'sentinel clipboard owner, sequence or input changed')
                safe(self._sentinel_host_live(identity),'sentinel host identity changed')
            checkpoint()
            opener = clip_opener()
            if opener:
                # Ingestion explicitly stopped the resident clipboard monitor.
                # Even a genuine owned sink is not authority to wait or retry.
                holder = self._clipboard_holder(opener)
                safe(False,f'clipboard busy before sentinel (holder={holder}; stage=sentinel-preopen; elapsed_ns={time.perf_counter_ns()-started})')
            checkpoint()
            yield
        finally:
            self._sentinel_busy_host = None
            failed = sys.exc_info()[0] is not None
            try:
                check(win.close(handle))
            except BaseException:
                if not failed:
                    raise

    def verify(self):
        safe(sequence()==self.seq,'external clipboard change')

    def put_private(self,fmt,data,*,settle=None):
        # Opt in at non-ingestion call sites. The product intentionally rejects
        # both privacy formats when testing genuine clipboard history ingestion.
        private_input()
        guard.checkpoint()
        safe(fmt in (8,13) and not getattr(self,'_private_markers',()),'invalid private fixture scope')
        register=api(U,'RegisterClipboardFormatW',D,W)
        exclude=check(register('ExcludeClipboardContentFromMonitorProcessing'))
        history=check(register('CanIncludeInClipboardHistory'))
        safe(0xc000<=exclude<=0xffff and 0xc000<=history<=0xffff and exclude!=history,
             'invalid fixture privacy formats')
        self._private_markers=((exclude,struct.pack('<I',1)),(history,struct.pack('<I',0)))
        self._private_delta=None
        try:
            if settle is None:
                self.put(fmt,data)
                with self.settled_readback(self._settle_private_st01):
                    self.verify()
                    safe(clip_owner()==self.owner==self.window and self.owner_pid==pidof(self.window),
                         'clipboard writer changed inside ST01 readback')
            else:
                self.put(fmt,data,settle=settle)
            safe(self._private_delta is not None,'missing locked fixture calibration')
            return self._private_delta
        finally:
            self._private_markers=()
            self._private_delta=None

    def _settle_private_st01(self,checkpoint):
        # Only post-write, never before a lock attempt or the sentinel fence.
        # Do not classify an unidentified reader as a product/system reader.
        end=time.monotonic()+.2
        pending=None
        while True:
            checkpoint()
            opener=win.quiet_opener(clip_opener)
            if not opener:
                checkpoint()
                return
            safe(time.monotonic()<end and (pending is None or opener==pending),'clipboard busy or opener changed')
            pid,probe=win.clipboard_reader_identity(opener)
            safe(pid==0,'unexpected ST01 clipboard reader')
            _,obs=win.clipboard_reader_failure(opener,probe,clip_opener)
            safe(win.unresolved_fixture_opener(probe,obs,checkpoint),'unverified ST01 clipboard reader')
            pending=None if obs['classification']=='opener-gone' else opener
            checkpoint()
            time.sleep(min(.004,max(0,end-time.monotonic())))

    def put(self, fmt, data):
        private_input()
        guard.checkpoint()
        safe(fmt in (0,8,13) and bool(fmt)==bool(data),'invalid fixture format')
        fence = getattr(self,'_next_sentinel_fence',None)
        self._next_sentinel_fence = None
        safe(fence is None or (fmt==13 and data=='ST01\0'.encode('utf-16le')),
             'sentinel fence used for another fixture')
        # Preallocate distinct transferable handles for every publication.
        # The two identical ST01 writes calibrate the picker sequence delta;
        # no consumer observation or input occurs between them. Keep the lock
        # across both, not across any product observation, waits or OS input.
        batches = [[],[]] if fence else [[]]
        increment = None
        try:
            for staged in batches:
                markers=getattr(self,'_private_markers',())
                for kind,payload in (*markers,*fixture_parts(fmt,data)):
                    if kind==2:
                        staged.append([kind,fixture_ddb(*payload)])
                    else:
                        h = check(api(K,'GlobalAlloc',P,D,L)(0x42,len(payload)))
                        staged.append([kind,h])
                        ptr = check(lock(h))
                        try:
                            c.memmove(ptr,payload,len(payload))
                        finally:
                            c.set_last_error(0)
                            unlocked = unlock(h)
                            check(unlocked or not c.get_last_error())
            with self._sentinel_scope(fence):
                with self.open():
                    for index,staged in enumerate(batches):
                        if fence:
                            safe(self._sentinel_host_live(self._sentinel_busy_host),
                                 'sentinel host identity changed during calibration')
                        before = self.seq
                        tick = self.before_write()
                        check(U.EmptyClipboard())
                        after_empty=check(sequence()) if markers else None
                        marker_end=None
                        for pos,part in enumerate(staged):
                            kind,h = part
                            self.check_lock(tick)
                            safe(clip_owner()==self.window,'owner lost during write')
                            check(api(U,'SetClipboardData',P,D,P)(kind,h))
                            part[1] = None  # system owns this handle after success
                            if markers and pos+1==len(markers):
                                marker_end=check(sequence())
                        self.written(fmt,tick)
                        if markers:
                            # Picker publishes plain Unicode (including Windows'
                            # companions). Measure its equivalent Empty+payload
                            # under this one lock; never guess marker increments.
                            self._private_delta=(after_empty-before+self.seq-marker_end)&0xffffffff
                            safe(self._private_delta,'no calibrated fixture payload transition')
                        if index:
                            increment = self._private_delta if markers else (self.seq-before)&0xffffffff
                            safe(increment,'sentinel sequence did not advance')
            # Never adopt a newly observed sequence after unlock.
            self.verify()
            safe(clip_owner()==self.window,'write ownership changed')
            guard.checkpoint()
            if fence:
                self.sentinel_increment = increment
        finally:
            errors = []
            for kind,h in (part for batch in batches for part in batch):
                if not h:
                    continue
                try:
                    if kind==2:
                        check(api(G,'DeleteObject',D,P)(h))
                    else:
                        require(not api(K,'GlobalFree',P,P)(h),'unreleased synthetic clipboard block')
                except BaseException as error:
                    errors.append(error)
            if errors:
                raise errors[0]

    def pin_image(self):
        dib = struct.pack('<IiiHHIIiiII',40,64,64,1,32,0,16384,0,0,0,0)
        self.put_private(8,dib+b'\xC1\x85\x23\xff'*4096)

    def ingestion(self, root, host):
        summon(host,20,'start')
        try:
            text = '\uFFFD\u0378\u20AC\uFDEF'*(10*1024*1024//8)
            payload = text.encode('utf-16le')
            self.put(13,payload+b'\0\0')
            db = root/'data/clipboard.sqlite3'
            def read():
                with closing(sqlite3.connect(db.as_uri()+'?mode=ro',uri=True)) as conn:
                    row = conn.execute("select body from clips where kind='text' order by seq desc limit 1").fetchone()
                    return row and row[0]
            actual = until(read,'10 MiB clipboard not ingested',8)
            require(actual==text.encode(),'clipboard corruption')
            self.verify()
            return dict(bytes=len(payload),stored_bytes=len(actual),sha256=hashlib.sha256(actual).hexdigest())
        finally:
            summon(host,20,'stop')

    def picked(self, host, picker, increment):
        self.verify()
        require(pidof(picker)==host and foreground()==picker,'wrong picker')
        # Observe replacement while the real writer holds the lock. A hidden
        # picker must still own the sequence at readback. A lost HWND fails closed.
        comctl = c.WinDLL('comctl32',use_last_error=True)
        next_proc = api(comctl,'DefSubclassProc',L,P,D,L,L)
        writer = api(U,'GetOpenClipboardWindow',P)
        changes = []
        @c.WINFUNCTYPE(L,P,D,L,L,L,L)
        def observe(hwnd,msg,wp,lp,sub,ctx):
            if msg==0x307:  # WM_DESTROYCLIPBOARD
                source = writer()
                changes.append((source==picker and pidof(source)==host,sequence()))
            return next_proc(hwnd,msg,wp,lp)
        check(api(comctl,'SetWindowSubclass',D,P,P,L,L)(self.window,observe,1,0))
        try:
            self.verify()
            guard.checkpoint()
            safe(pidof(picker)==host and foreground()==picker,'picker changed')
            send(picker,0x100,13)
        finally:
            check(api(comctl,'RemoveWindowSubclass',D,P,P,L)(self.window,observe,1))
        safe(len(changes)==1 and changes[0][0],f'unverified clipboard writer {changes}')
        copied = check(sequence())
        safe(changes[0][1]==self.seq and copied!=self.seq and ((copied-self.seq)&0xffffffff)==increment,
                f'unexpected picker sequence {self.seq}, {changes}, {copied}')
        with self.open(picker_sequence=copied):
            owner = clip_owner()
            safe(sequence()==copied and owner==picker and pidof(owner)==host,
                    'clipboard takeover')
            h = check(api(U,'GetClipboardData',P,D)(13))
            require(api(K,'GlobalSize',L,P)(h)==16,'unexpected colour length')
            ptr = check(lock(h))
            try:
                value = c.wstring_at(ptr,8)
            finally:
                unlock(h)
            safe(sequence()==copied,'clipboard changed while reading')
            require(value[0]=='#' and value[7]=='\0' and all(ch in '0123456789ABCDEF' for ch in value[1:7]),
                    'invalid picker format')
            require(value=='#2385C1\0','DXGI colour mismatch')
            self.observed_pick(copied,picker,host)
        self.verify()
        guard.checkpoint()
        return '#2385C1'

    def cleanup(self):
        try:
            self.put(0,None)
        finally:
            check(api(U,'DestroyWindow',D,P)(self.window))
        return dict(destroyed=True)


def inspector_target(host,desktop,rows,phase,known_pair=(None,None),known_picker=None):
    # Inspect *all* visible host DEV windows, not just the first matching class.
    # Geometry in Hud::place uses MulDiv(DIP, HWND DPI, 96); the renderer may
    # add layered/non-redirection bits to a HUD without changing its role.
    tool,top,layer,transparent,noactivate = 0x80,0x8,0x80000,0x20,0x08000000
    hud = tool|top
    full = hud|layer|transparent|noactivate
    shade = slider = picker = None
    seen = set()
    for hwnd,pid,owner,ex,rect,dpi in rows:
        require(hwnd and pid==host and hwnd not in seen and dpi>0,
                f'invalid inspector identity {rows!r}')
        seen.add(hwnd)
        # A correctly sized but entirely offscreen (or edge-touching) HUD
        # is not a visible role. Virtual screen coordinates can be negative.
        require(max(rect[0],desktop[0])<min(rect[2],desktop[2]) and
                max(rect[1],desktop[1])<min(rect[3],desktop[3]),
                f'inspector window outside virtual desktop {rows!r}')
        width,height = rect[2]-rect[0],rect[3]-rect[1]
        def size(w,h):
            return (width,height)==((w*dpi+48)//96,(h*dpi+48)//96)
        if not owner and ex&full==full and rect==desktop:
            require(shade is None,f'duplicate inspector shade {rows!r}')
            shade = hwnd
        elif owner and ex&(hud|noactivate|transparent)==hud|noactivate and size(264,76):
            require(slider is None,f'duplicate inspector slider {rows!r}')
            slider = (hwnd,owner)
        elif not owner and ex&(hud|noactivate|transparent)==hud and size(284,348):
            require(picker is None,f'duplicate inspector picker {rows!r}')
            picker = hwnd
        else:
            raise RuntimeError(f'unexpected inspector role {rows!r}')
    if slider:
        require(slider[1]==shade,f'inspector slider has wrong owner {rows!r}')
        slider = slider[0]
    pair = shade,slider
    if phase=='dim':
        require(not picker,f'unexpected picker before dimmer verified {rows!r}')
        return pair if shade and slider else None
    if phase=='picker':
        require(pair==known_pair,f'inspector dimmer changed before pick {rows!r}')
        return picker
    require(phase=='retired','unknown inspector phase')
    # An outside pick can dismiss the real Slider. Only its disappearance is
    # allowed here, never a replacement, a lost Shade or a different Picker.
    require(shade==known_pair[0] and slider in (None,known_pair[1]) and
            picker in (None,known_picker),f'inspector changed during pick {rows!r}')
    return not picker


def close_picker(host,picker,shade):
    if not picker or not pidof(picker):
        return
    require(picker!=shade and host in job_pids() and
            any(h==picker and p==host and k==DEV for h,p,k,_ in windows({host},False)) and
            pidof(picker)==host,'picker cleanup target changed')
    check(post(picker,16,0,0))
    until(lambda:pidof(picker)!=host,'picker cleanup')


def cleanup_pixels(run,host,picker,shade,fixture,dev,original):
    def dimmer():
        require(host in job_pids(),'dimmer cleanup target changed')
        summon(host,31,'dim 0')
        until(lambda:not dev(),'dimmer cleanup')
    first = None
    for step,fn in [('picker',lambda:close_picker(host,picker,shade)),
                    ('fixture',fixture),('dimmer',dimmer)]:
        try:
            fn()
        except Exception as error:
            if first is None:
                first = error
            run.data.setdefault('pixel_cleanup_errors',[]).append(
                dict(step=step,picker=picker,shade=shade,error=repr(error),traceback=traceback.format_exc()))
    if first is not None and original is None:
        raise first


def pixels(host, clip,run):
    run.mark('pixels',command='fixture')
    w = clip.window
    x,y = U.GetSystemMetrics(0)//2,U.GetSystemMetrics(1)//2
    # SS_BITMAP repaints after activation and DWM invalidation. A one-shot FillRect
    # on a text STATIC can be overwritten by its next WM_PAINT.
    block = check(api(G,'CreateBitmap',P,D,D,D,D,P)(96,96,1,32,b'\xc1\x85\x23\0'*96*96))
    get_dc, release = api(U,'GetDC',P,P),api(U,'ReleaseDC',D,P,P)
    flush = c.WinDLL('dwmapi').DwmFlush
    def read():
        guard.checkpoint()
        safe(pidof(w)==os.getpid() and frames.hit(POINT(x,y))==w,'fixture point changed')
        require(flush()==0,'DWM composition')
        dc = check(get_dc(None))
        dest = bitmap = prev = None
        select = api(G,'SelectObject',P,P,P)
        try:
            dest = check(api(G,'CreateCompatibleDC',P,P)(dc))
            bitmap = check(api(G,'CreateCompatibleBitmap',P,P,D,D)(dc,1,1))
            prev = check(select(dest,bitmap))
            blit = api(G,'BitBlt',D,P,D,D,D,D,P,c.c_int,c.c_int,D)
            check(blit(dest,0,0,1,1,dc,x,y,0x40cc0020))  # CAPTUREBLT | SRCCOPY
            rgb = api(G,'GetPixel',D,P,c.c_int,c.c_int)(dest,0,0)
            require(rgb==0xC18523,f'screen RGB mismatch {rgb:#x}')
        finally:
            if prev:
                select(dest,prev)
            if bitmap:
                api(G,'DeleteObject',D,P)(bitmap)
            if dest:
                api(G,'DeleteDC',D,P)(dest)
            release(None,dc)
        clip.verify()
        guard.checkpoint()
        return '#2385C1'
    def dev():
        return [h for h,p,k,_ in windows({host}) if p==host and k==DEV]
    def target(phase,pair=(None,None),known_picker=None):
        left,top,width,height = (U.GetSystemMetrics(i) for i in (76,77,78,79))
        require(width>0 and height>0,'unavailable virtual desktop bounds')
        rows = []
        for h in dev():
            rect = RECT()
            check(get_rect(h,ref(rect)))
            ex = api(U,'GetWindowLongPtrW',L,P,c.c_int)(h,-20)
            owner = api(U,'GetWindow',P,P,D)(h,4) or 0  # GW_OWNER
            rows.append((h,pidof(h),owner,ex,(rect.left,rect.top,rect.right,rect.bottom),frames.dpi(h)))
        return inspector_target(host,(left,top,left+width,top+height),rows,phase,pair,known_picker)
    def fixture():
        U.ShowWindow(P(w),0)
        previous = send(w,0x172,0,0)
        if previous and (previous & 0xffffffff)!=(block & 0xffffffff):
            api(G,'DeleteObject',D,P)(previous)
        api(G,'DeleteObject',D,P)(block)
    picker = shade = None
    result = []
    try:
        send(w,0x172,0,block)
        require(send(w,0x173,0),'bitmap fixture not installed')
        check(api(U,'SetWindowPos',D,P,P,c.c_int,c.c_int,c.c_int,c.c_int,D)(w,-1,x-48,y-48,96,96,0x40))
        check(U.UpdateWindow(P(w)))
        private_input()
        check(win.set_front(w))
        api(U,'SetFocus',P,P)(w)
        until(lambda:foreground()==w and win.gui_state(w).get('focus')==w,'fixture activation')
        safe(frames.hit(POINT(x,y))==w,'fixture occluded')
        move(POINT(x,y),w,os.getpid())
        for percent in (0,40):
            run.mark('pixels',command='sentinel',dim=percent,point=[x,y])
            clip.arm_sentinel_fence(host,run)
            clip.put_private(13,'ST01\0'.encode('utf-16le'))
            increment = clip.sentinel_increment
            require(increment and clip_owner()==w,'sentinel owner changed')
            require(not dev(),'unexpected inspector window')
            pair = (None,None)
            shade = None
            affinity = D()
            if percent:
                run.mark('pixels',command='dim 40',dim=percent)
                summon(host,31,'dim 40')
                pair = until(lambda:target('dim'),'verified shade and owned slider')
                shade,slider = pair
                run.mark('pixels',command='verified dimmer roles',shade=shade,slider=slider,dim=percent)
                check(api(U,'GetWindowDisplayAffinity',D,P,P)(shade,ref(affinity)))
                alpha,flags,area = c.c_ubyte(),D(),RECT()
                check(api(U,'GetLayeredWindowAttributes',D,P,P,P,P)(shade,None,ref(alpha),ref(flags)))
                check(get_rect(shade,ref(area)))
                require(affinity.value==17 and flags.value&2 and alpha.value==102 and
                        area.left<=x<area.right and area.top<=y<area.bottom,'unverified dimmer')
            capture = read()
            run.record('pixel_samples',dim=percent,point=[x,y],before=capture,affinity=affinity.value)
            run.mark('pixels',command='hex',dim=percent,point=[x,y],shade=shade)
            summon(host,29,'hex')
            picker = until(lambda:target('picker',pair),'picker')
            run.mark('pixels',command='check picker',dim=percent,point=[x,y],picker=picker,shade=shade)
            # Let the first desktop duplication frame and overlay composition complete.
            time.sleep(.10)
            require(read()==capture,'unstable RGB fixture')
            pt = POINT()
            check(U.GetCursorPos(ref(pt)))
            safe((pt.x,pt.y)==(x,y),'fixture sample point changed')
            run.mark('pixels',command='pick',dim=percent,point=[x,y],picker=picker,shade=shade)
            def toast():
                matches = [h for h,p,k,t in windows({host}) if k==TOAST]
                safe(len(matches)<=1,'ambiguous picker toast')
                return matches[0] if matches else None
            safe(not toast(),'stale toast before pick')
            picked = clip.picked(host,picker,increment)
            pill = until(toast,'missing colour toast')
            safe(foreground()!=pill and pidof(pill)==host,'toast took focus')
            painted = frames.first('toast',pill,host,transparent=True)
            require(painted['frame_ns'],'empty picker toast')
            run.record('toast',dim=percent,picker=picker,toast=painted)
            # The hidden picker HWND can expire while the toast fades or home
            # starts. Restore the same synthetic sentinel under the ordinary
            # owner, sequence and input checks. CLEAR closes the entire lease
            # and is reserved for the final cleanup.
            clip.put_private(13,'ST01\0'.encode('utf-16le'))
            until(lambda:not toast(),'toast did not fade',3)
            run.record('pixel_samples',dim=percent,point=[x,y],picker=picked,after=read())
            until(lambda:target('retired',pair,picker),'picker stayed open')
            picker = None
            result.append(dict(point=[x,y],dim=percent,affinity=affinity.value,capture=capture,picker=picked))
        return result
    finally:
        cleanup_pixels(run,host,picker,shade,fixture,dev,sys.exc_info()[1])

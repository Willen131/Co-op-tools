# Purpose: strict independent point diagnostic scopes and exact observer receipts.
# Entry: selected warm Session only; offline replay helpers.
# Scope: fixed staged paths, bounded QPC logs and one exact synthetic host.
# Thread: controller synchronously gates an opt-in native observer.
# Ownership: verified disposable Job and pinned diagnostic DLL only.
# Failure: refuse invalid provenance or failed restore and detach.
import sys

sys.dont_write_bytecode = True

import ctypes as c
import hashlib
import os
import re

import win
from win import api,K,P,W,D,check,close,require
from fixtures import ROOT,HOST,THEMES,CAPTURE_PROTOCOL,digest,safe
from screen import qpc


def ime_probe_mode(report,phase,theme):
    # A persisted, exact diagnostic choice only. Inherited COOP_/WU02_
    # environment is removed before the warm product tree is created.
    if 'diagnostic_ime_probe' not in report:
        return None
    mode=report['diagnostic_ime_probe']
    selected=report.get('diagnostic_theme')
    require(mode in ('observe','associate') and report.get('diagnostic_point') in ('search-empty','ocr-first')
            and selected in THEMES and report.get('review') is False and report.get('release_pass') is False
            and report.get('capture_protocol')==CAPTURE_PROTOCOL and set(report['themes'])<={selected},
            'invalid IME diagnostic point scope')
    return mode if phase=='warm' and theme==selected else None


def search_probe_enabled(report,phase,theme):
    if 'diagnostic_search_probe' not in report:
        return False
    selected=report.get('diagnostic_theme')
    require(report['diagnostic_search_probe'] is True and report.get('diagnostic_point')=='search-results'
            and selected in THEMES and report.get('review') is False and report.get('release_pass') is False
            and report.get('capture_protocol')==CAPTURE_PROTOCOL and set(report['themes'])<={selected}
            and 'diagnostic_ime_probe' not in report,'invalid search trace diagnostic scope')
    return phase=='warm' and theme==selected


def parse_ime_prewarm(raw,mode,hz,lower,upper):
    # Success is deliberately narrow: start detached, keep the same owned,
    # hidden window, restore detached, and close the exact API sequence.
    require(type(raw) is bytes and 0<len(raw)<=4096 and raw.endswith(b'\n')
            and mode in ('observe','associate') and type(hz) is int and hz>0
            and type(lower) is int and type(upper) is int and 0<lower<upper,'invalid IME point receipt scope')
    try:
        lines=raw.decode('ascii').splitlines()
    except UnicodeError:
        raise RuntimeError('invalid IME point encoding') from None
    require(len(lines)>=2,'missing IME prewarm receipt')
    start=re.fullmatch(r'begin hz=([1-9]\d{0,19}) mode=(observe|associate) qpc=([1-9]\d{0,19})',lines[0])
    finish=re.fullmatch(r'end qpc=([1-9]\d{0,19}) success=1 restored=1',lines[-1])
    require(start is not None and finish is not None and int(start[1])==hz and start[2]==mode,
            'IME prewarm missing success, restore or mode proof')
    begin,end=int(start[3]),int(finish[1])
    require(lower<=begin<=end<=upper,'IME prewarm outside retained warm clock')
    sequence=[('OwnedHidden.before',1),('ImmGetContext.original',0),
              ('ImmGetDefaultIMEWnd',1),('ImmGetContext.observed',0)]
    if mode=='associate':
        sequence.extend((('ImmAssociateContextEx.default',1),('ImmGetContext.attached',1),
                         ('ImmReleaseContext.attached',1),('ImmAssociateContextEx.restore',1)))
    sequence.extend((('ImmGetContext.restored',0),('OwnedHidden.after',1)))
    require(len(lines)==len(sequence)+2,'unexpected IME prewarm API sequence')
    apis=[]; previous=begin
    for line,(name,status) in zip(lines[1:-1],sequence):
        m=re.fullmatch(r'api ([A-Za-z.]+) ([1-9]\d{0,19}) ([1-9]\d{0,19}) status=([01])',line)
        require(m is not None and m[1]==name and int(m[4])==status,'unverified IME prewarm API status')
        a,b=int(m[2]),int(m[3])
        require(previous<=a<=b<=end,'IME prewarm API clock order')
        apis.append(dict(api=name,begin_qpc=a,end_qpc=b,status=status))
        previous=b
    return dict(mode=mode,hz=hz,begin_qpc=begin,end_qpc=end,apis=apis,success=True,restored=True,
                sha256=hashlib.sha256(raw).hexdigest())


def read_ime_prewarm(path,mode,hz,lower,upper):
    # Only the fixed per-run product artifact, published atomically. Reject
    # redirected or oversized leaves and never poll until a later readiness.
    path=safe(path)
    require(path.is_file() and 0<path.stat().st_size<=4096,'invalid IME point receipt file')
    return parse_ime_prewarm(path.read_bytes(),mode,hz,lower,upper)


def read_search_trace(path,hz,lower,upper):
    path=safe(path)
    require(path.is_file() and 0<path.stat().st_size<=65536,'invalid search trace file')
    raw=path.read_bytes()
    require(len(raw)<=65536 and raw.endswith(b'\n'),'incomplete search trace')
    lines=raw.decode('ascii').splitlines()
    require(3<=len(lines)<=514 and lines[0]==f'begin hz={hz} overflow=0' and lines[-1]=='end',
            'incomplete or overflowing search trace')
    previous=lower
    first=None
    for line in lines[1:-1]:
        m=re.fullmatch(r'([1-9]\d{0,19}) ([a-z][a-z-]*) (\d{1,20}) (-?\d{1,20})',line)
        require(m is not None,'invalid search trace row')
        stamp,generation,height=int(m[1]),int(m[3]),int(m[4])
        require(previous<=stamp<=upper and 0<=generation<2**64 and -2**63<=height<2**63,
                'invalid search trace clock or range')
        if first is None: first=stamp
        previous=stamp
    return dict(sha256=hashlib.sha256(raw).hexdigest(),hz=hz,first_qpc=first,last_qpc=previous,count=len(lines)-2)


def read_ocr_debug_log(path,pid,birth,lower,upper):
    path=safe(path)
    require(path.is_file() and 0<path.stat().st_size<=65536,'invalid observer log file')
    raw=path.read_bytes()
    require(len(raw)<=65536 and raw.endswith(b'\n'),'incomplete observer log')
    lines=raw.decode('ascii').splitlines()
    first=[re.fullmatch(r'attach_ready pid=(\d+) birth=(\d+) qpc=(\d+)',line) for line in lines]
    first=[m for m in first if m]
    terminal=re.fullmatch(r'(detach status=0|process_exit code=0x[0-9A-Fa-f]{8}) qpc=(\d+)',lines[-1])
    require(len(first)==1 and terminal is not None and int(first[0][1])==pid and int(first[0][2])==birth
            and not any(line.startswith('observer_error') for line in lines),'unverified exact observer attach or detach')
    ready=int(first[0][3]); end=int(terminal[2])
    require(lower<=ready<=end<=upper,'observer receipt outside exact run')
    exceptions=[]
    for line in lines:
        if line.startswith('exception='):
            m=re.fullmatch(r'exception=0xC0000005 chance=([12]) tid=(\d+) qpc=(\d+)',line)
            require(m is not None and int(m[2])>0 and ready<=int(m[3])<=end,'invalid scoped exception event')
            exceptions.append(dict(chance=int(m[1]),qpc=int(m[3])))
    return dict(sha256=hashlib.sha256(raw).hexdigest(),attach_qpc=ready,terminal_qpc=end,
                terminal=terminal[1],exception_events=exceptions)


# Keep the exact pinned library alive if its bounded native worker cannot
# detach. The supervisor owns termination of this disposable controller Job.
_OCR_OBSERVER_KEEPALIVE=[]


class OcrDebugger:
    def __init__(self,session,handle,pid,birth):
        self.session,self.handle,self.pid,self.birth=session,handle,pid,birth
        dll=safe(ROOT/'.build/wu02/native/wu02_ocr_host_observer.dll')
        expected=os.environ.get('WU02_OCR_OBSERVER_SHA256','')
        require(re.fullmatch(r'[0-9a-f]{64}',expected) is not None and dll.is_file()
                and dll.stat().st_nlink==1,'unverified observer DLL path or published hash')
        self.stage=safe(session.root/HOST)
        rows=[r for r in session.runlog.report['baseline'] if r['name']==HOST]
        require(len(rows)==1 and self.stage.stat().st_size==rows[0]['size']
                and digest(self.stage)==rows[0]['sha256'].lower(),'observer host stage fingerprint mismatch')
        self.log=safe(session.out)/'ocr-host-exception.log'
        require(not self.log.exists(),'observer output already exists')
        self.pin=check(api(K,'CreateFileW',P,W,D,D,P,D,D,P)(str(dll),0x80000000,1,None,3,0x00200000,None))
        require(self.pin!=P(-1).value,'observer image lock unavailable')
        try:
            require(digest(dll)==expected,'observer DLL fingerprint changed')
            self.lib=c.WinDLL(str(dll),winmode=0x100|0x800,use_last_error=True)
            require(digest(dll)==expected,'observer DLL changed during load')
            self.start_fn=self.lib.Wu02OcrObserverStart
            self.start_fn.argtypes=[P,P,D,c.c_ulonglong,W,W,D]; self.start_fn.restype=D
            self.stop_fn=self.lib.Wu02OcrObserverStop
            self.stop_fn.argtypes=[D]; self.stop_fn.restype=D
        except BaseException:
            close(self.pin); self.pin=None
            raise
        self.proof=session.warm['ocr_host_observer']=dict(dll_path=dll.relative_to(ROOT).as_posix(),
            dll_sha256=expected,dll_size=dll.stat().st_size,host_pid=pid,host_birth=birth,
            log_path='ocr-host-exception.log',perturbed=True)
        self.attempted=False

    def start(self):
        p=self.proof
        self.attempted=True
        p['start_call_qpc']=qpc()
        p['start_status']=int(self.start_fn(self.handle,win.job,self.pid,self.birth,
            str(self.stage.resolve(strict=True)),str(self.log.absolute()),10000))
        p['start_return_qpc']=qpc()
        self.session.log('ocr-host-observer-start',phase='warm',**p)
        require(p['start_status']==0,'exact host debugger attach failed')

    def stop(self):
        p=self.proof
        if not self.attempted:
            close(self.pin); self.pin=None
            return
        p['stop_call_qpc']=qpc()
        try:
            p['stop_status']=int(self.stop_fn(15000))
            p['stop_return_qpc']=qpc()
        except BaseException:
            _OCR_OBSERVER_KEEPALIVE.append(self)
            raise
        if p['stop_status']!=0:
            _OCR_OBSERVER_KEEPALIVE.append(self)
        else:
            close(self.pin); self.pin=None
        try:
            if p.get('start_status')==0 and p['stop_status']==0:
                p['receipt']=read_ocr_debug_log(self.log,self.pid,self.birth,p['start_call_qpc'],p['stop_return_qpc'])
        finally:
            self.session.log('ocr-host-observer-stop',phase='warm',**p)
        require(p['stop_status']==0,'exact host debugger detach failed')

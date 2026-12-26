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


def control_text(w, msg=13):
    length = send(w,14 if msg==13 else 0x18a)
    require(0 < length < 2048,'unexpected text length')
    data = c.create_unicode_buffer(length+1)
    require(send(w,msg,length+1 if msg==13 else 0,c.addressof(data))==length,'partial text')
    return data.value


def port_test(run, host):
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
        panel = until(lambda:dialog(DEV,'process.title'),'port selector')
        def ready_row():
            box = get_child(panel,4)
            if box and api(U,'IsWindowEnabled',D,P)(box) and send(box,0x18b)==1:
                row = control_text(box,0x189)
                if 'PID ' in row:
                    return box,row
        box,row = until(ready_row,'single completed process row')
        safe(f'PID {child.pid}    PPID {os.getpid()} ' in row and f' :{port}' in row and
             Path(sys.executable).name.lower() in row.lower() and '[' not in row,'wrong target row')
        safe(send(box,0x186,0)==0,'selection')
        verify()
        safe(foreground()==panel and pidof(panel)==host,'selector activation')
        check(post(check(get_child(panel,2)),0xf5,0,0))
        confirm = until(lambda:dialog(CONFIRM,'confirm.process.title'),'self-drawn confirmation')
        until(lambda:foreground()==confirm and win.gui_state(confirm).get('focus')==confirm,'modal focus')
        def modal():
            verify()
            safe(pidof(panel)==pidof(confirm)==host and dialog(CONFIRM,'confirm.process.title')==confirm
                 and api(U,'GetWindow',P,P,D)(confirm,4)==panel and foreground()==confirm
                 and not api(U,'IsWindowEnabled',D,P)(panel) and get_child(panel,4)==box
                 and send(box,0x18b)==1 and send(box,0x188)==0 and control_text(box,0x189)==row,
                 'unverified modal or target changed')
        modal()
        rendered = frames.first('confirm',confirm,host)
        safe(rendered['frame_ns'],'blank confirmation')
        # AcrylicConfirmState initially selects Cancel. Verify focus change
        # in the painted button strip before pressing Enter.
        x,y,r,b = frames.bounds(confirm)
        strip = x+8,b-round(60*frames.dpi(confirm)/96),r-8,b-5
        before = frames.capture(confirm,host,strip)[0]
        trace = []
        keys(confirm,[9],trace,pid=host)
        until(lambda:(frames.capture(confirm,host,strip)[0]!=before).sum()>40,'confirmation focus indicator')
        modal()
        keys(confirm,[13],trace,pid=host)
        require(child.wait(1.5)==1,'target termination code')
        until(lambda:not endpoints(port=port),'listener retained')
        safe(pidof(panel)==host and host in job_pids(),'selector changed before close')
        check(post(panel,16,0,0))
        until(lambda:not dialog(DEV,'process.title'),'selector stayed open')
        until(lambda:all(k!=TOAST for _,_,k,_ in windows({host})),'process toast did not fade',3)
        return dict(query=f':port {port}',target=child.pid,created_100ns=born,observed=expected,exit=1,after=[],
                    confirmation=rendered,inputs=trace,selection=row)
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


class Clipboard:
    receipt_channel = False

    def __init__(self):
        safe(self.receipt_channel,'missing controller receipt channel')
        self.window = check(api(U,'CreateWindowExW',P,D,W,W,D,c.c_int,c.c_int,c.c_int,c.c_int,P,P,P,P)(
            0,'STATIC',None,0x8000000e,0,0,96,96,None,None,None,None))
        try:
            with self.open():
                empty_clipboard()
                self.seq = check(sequence())
        except BaseException:
            check(api(U,'DestroyWindow',D,P)(self.window))
            raise

    @contextmanager
    def open(self):
        safe(open_clip(self.window),'clipboard busy')
        try:
            yield
        finally:
            check(U.CloseClipboard())

    def verify(self):
        safe(sequence()==self.seq,'external clipboard change')

    def put(self, fmt, data):
        private_input()
        guard.checkpoint()
        safe(fmt in (0,8,13) and bool(fmt)==bool(data),'invalid fixture format')
        h = None
        try:
            # Stage synthetic bytes before touching the previous fixture.
            if fmt:
                h = check(api(K,'GlobalAlloc',P,D,L)(0x42,len(data)))
                ptr = check(lock(h))
                try:
                    c.memmove(ptr,data,len(data))
                finally:
                    unlock(h)
            with self.open():
                tick = self.before_write()
                check(U.EmptyClipboard())
                if fmt:
                    self.check_lock(tick)
                    safe(clip_owner()==self.window,'owner lost during write')
                    check(api(U,'SetClipboardData',P,D,P)(fmt,h))
                    h = None
                self.written(fmt,tick)
            # After unlock, compare only. Never adopt a newly observed sequence.
            self.verify()
            safe(clip_owner()==self.window,'write ownership changed')
            guard.checkpoint()
        finally:
            if h:
                api(K,'GlobalFree',P,P)(h)

    def pin_image(self):
        dib = struct.pack('<IiiHHIIiiII',40,64,64,1,32,0,16384,0,0,0,0)
        self.put(8,dib+b'\xC1\x85\x23\xff'*4096)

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
        self.verify()
        guard.checkpoint()
        return '#2385C1'
    def dev(except_w=None):
        matches = [h for h,p,k,t in windows({host}) if k==DEV and h!=except_w]
        require(len(matches)<=1,'ambiguous inspector window')
        return matches[0] if matches else None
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
            clip.put(13,'ST01\0'.encode('utf-16le'))
            before = clip.seq
            clip.put(13,'ST01\0'.encode('utf-16le'))
            increment = (clip.seq-before)&0xffffffff
            require(increment and clip_owner()==w,'sentinel owner changed')
            require(not dev(),'unexpected inspector window')
            shade = None
            affinity = D()
            if percent:
                run.mark('pixels',command='dim 40',dim=percent)
                summon(host,31,'dim 40')
                shade = until(dev,'dimmer')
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
            picker = until(lambda:dev(shade),'picker')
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
            clip.put(13,'ST01\0'.encode('utf-16le'))
            until(lambda:not toast(),'toast did not fade',3)
            run.record('pixel_samples',dim=percent,point=[x,y],picker=picked,after=read())
            until(lambda:not dev(shade),'picker stayed open')
            picker = None
            result.append(dict(point=[x,y],dim=percent,affinity=affinity.value,capture=capture,picker=picked))
        return result
    finally:
        cleanup_pixels(run,host,picker,shade,fixture,dev,sys.exc_info()[1])

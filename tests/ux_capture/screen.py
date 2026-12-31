# Purpose: private Win32 target, tagged system input, QPC and composed pixels
# Entry: Desktop and Guard
# Scope: active private desktop only, one full primary monitor
# Thread: owner pumps messages, separate desktop input observer
# Ownership: only synthetic bitmap and verified Job windows
# Failure: abort on interference, unknown owners or clipping
import sys

sys.dont_write_bytecode = True

import ctypes as c
from ctypes.wintypes import MSG
import os
import secrets
import struct
import win
from input_guard import InputGuard as Guard, PHYSICAL_RECIPES, safe as input_safe

import numpy as np
from PIL import Image
from win import (D,P,L,W,POINT,RECT,ref,api,K,U,G,require,check,pidof,foreground,
                 get_rect,is_visible,send,until,set_front,gui_state)
from visual import modifiers,send_input
from fixtures import pattern

I = c.c_int
TAG = secrets.randbits(31) | 1
dpi = api(U,'GetDpiForWindow',D,P)
affinity = api(U,'GetWindowDisplayAffinity',D,P,P)
hit = api(U,'WindowFromPoint',P,POINT)
qpc_api = api(K,'QueryPerformanceCounter',D,P)
freq = c.c_longlong()
check(api(K,'QueryPerformanceFrequency',D,P)(ref(freq)))
FREQ = freq.value
peek = api(U,'PeekMessageW',D,P,P,D,D,D)
dispatch = api(U,'DispatchMessageW',L,P)
destroy = api(U,'DestroyWindow',D,P)
delete = api(G,'DeleteObject',D,P)
select = api(G,'SelectObject',P,P,P)
blit = api(G,'BitBlt',D,P,I,I,I,I,P,I,I,D)


def qpc():
    value = c.c_longlong()
    check(qpc_api(ref(value)))
    return value.value


def pump():
    msg = MSG()
    while peek(ref(msg),None,0,0,1):
        dispatch(ref(msg))


def rect(w):
    r = RECT()
    check(get_rect(w,ref(r)))
    return r.left,r.top,r.right,r.bottom


def center(box):
    x,y,r,b = box
    return ((x+r)//2,(y+b)//2)


def keyboard(chords):
    return [struct.pack('<I4xHHII4xQ8x',1,vk,0,up,0,TAG)
            for chord in chords for up,keys in ((0,chord),(2,reversed(chord))) for vk in keys]


def mouse(flags,x=0,y=0):
    return struct.pack('<I4xiiIIIIQ',0,x,y,0,flags,0,0,TAG)


def startup_call(trace,label,fn,*args):
    if trace is None:return fn(*args)
    begin=qpc()
    value=fn(*args)
    end=qpc()
    # ShowWindow and SetFocus return previous state, not an HRESULT.
    trace.append(dict(api=label,begin_qpc=begin,end_qpc=end,returned_nonzero=bool(value)))
    return value


def exact_search_snapshot(hwnd,pid,identity,context,state=None):
    # Only the caller's retained search process and verified GUI thread; do
    # not query a foreign window's title, content or process handle.
    expected,handle,birth,thread,title=context
    input_safe(hwnd and pid==expected==identity[2] and foreground()==hwnd and pidof(hwnd)==pid
               and is_visible(hwnd) and not win.is_icon(hwnd),'post-confirm focus wrong search owner')
    input_safe(win.verify_child(handle,pid)==birth and win.wait(handle,0)==258,
               'post-confirm focus shell identity changed')
    state=win.gui_state(hwnd) if state is None else state
    klass,label=c.create_unicode_buffer(64),c.create_unicode_buffer(128)
    input_safe('error' not in state and 'focus' in state and state.get('thread')==thread==win.window_pid(hwnd,None)
               and state.get('active')==hwnd and state.get('focus') in (None,0,hwnd)
               and win.get_class(hwnd,klass,len(klass)) and klass.value=='Zed::Window'
               and win.get_title(hwnd,label,len(label)) and label.value==title,
               'post-confirm focus is not exact active search')
    input_safe(foreground()==hwnd and pidof(hwnd)==pid and is_visible(hwnd) and not win.is_icon(hwnd),
               'post-confirm foreground changed during query')
    return dict(kind='search-focused' if state['focus']==hwnd else 'search-null-focus',
                hwnd=hwnd,pid=pid,birth=birth,thread=thread)


class Desktop:
    def __init__(self,guard,shift,native_anchor=None,native_pid=None,native_focus=None,startup_qpc=None):
        self.guard = guard
        borrowed = native_anchor is not None or native_pid is not None or native_focus is not None
        require(not borrowed or (type(native_anchor) is int and native_anchor>0 and
                type(native_pid) is int and native_pid>0 and callable(native_focus)),'incomplete native anchor identity')
        self.borrowed_anchor = borrowed
        self.c17_focus_diagnostic=startup_qpc is not None
        self.anchor_pid = native_pid if borrowed else os.getpid()
        self.native_focus = native_focus
        guard.verify()
        self.width,self.height = w,h = U.GetSystemMetrics(0),U.GetSystemMetrics(1)
        require(U.GetSystemMetrics(80)==1 and w>=1120 and h>=740,'need single full test display')
        self.box = 0,0,w,h
        new = api(U,'CreateWindowExW',P,D,W,W,D,I,I,I,I,P,P,P,P)
        self.target = check(startup_call(startup_qpc,'CreateWindowExW.target',new,0x08000000,'STATIC',
                                        'WU02 target',0x8000010e,0,0,w,h,None,None,None,None))
        # WS_EX_NOACTIVATE keeps the fullscreen bitmap out of the host's
        # fullscreen-yield path. Keep this separate popup off the PU02 swatch.
        self.focus_box = w-48,h-48,w-16,h-16
        self.anchor = native_anchor if borrowed else check(startup_call(startup_qpc,'CreateWindowExW.anchor',new,
                                            0x80,'STATIC',None,0x80000104,w-48,h-48,32,32,None,None,None,None))
        if borrowed:
            require(pidof(self.anchor)==self.anchor_pid and self.anchor_pid in win.job_pids()
                    and is_visible(self.anchor) and rect(self.anchor)==self.focus_box,'invalid native anchor')
        img = pattern(w,h,shift)
        self.block = check(api(G,'CreateBitmap',P,D,D,D,D,P)(w,h,1,32,img.tobytes('raw','BGRX')))
        send(self.target,0x172,0,self.block)
        require(send(self.target,0x173),'target bitmap')
        self.dc = check(api(U,'GetDC',P,P)(None))
        self.mem = check(api(G,'CreateCompatibleDC',P,P)(self.dc))
        info = struct.pack('<IiiHHIIiiII',40,w,-h,1,32,0,0,0,0,0,0)
        bits = P()
        self.dib = check(api(G,'CreateDIBSection',P,P,P,D,P,P,D)(self.dc,info,0,ref(bits),None,0))
        self.old = check(select(self.mem,self.dib))
        self.buffer = np.ctypeslib.as_array((c.c_ubyte*(w*h*4)).from_address(bits.value)).reshape(h,w,4)
        startup_call(startup_qpc,'ShowWindow.target',U.ShowWindow,P(self.target),4)
        if not borrowed:
            startup_call(startup_qpc,'ShowWindow.anchor',U.ShowWindow,P(self.anchor),5)
        check(U.UpdateWindow(P(self.target)))
        self.focus(startup_qpc)
        require(rect(self.target)==self.box and pidof(self.target)==os.getpid(),'bad target bounds')
        require(c.WinDLL('dwmapi').DwmFlush()==0,'DWM unavailable')

    def focus(self,startup_qpc=None):
        self.guard.verify()
        if self.native_focus is not None:
            self.native_focus()
        else:
            startup_call(startup_qpc,'SetForegroundWindow.anchor',set_front,self.anchor)
            until(lambda:foreground()==self.anchor,'anchor focus')
            if hasattr(self.guard,'clear_retired_anchors'):
                self.guard.clear_retired_anchors()
            startup_call(startup_qpc,'SetFocus.anchor',api(U,'SetFocus',P,P),self.anchor)
        self.check_anchor()

    def _pointer_on_controller(self,x,y):
        self.guard.verify()
        self.check_anchor()
        gui=gui_state(self.anchor)
        pt=POINT()
        check(U.GetCursorPos(ref(pt)))
        key=api(U,'GetAsyncKeyState',c.c_short,I)
        require(gui.get('focus')==self.anchor and 'error' not in gui
                and not (gui.get('capture') or gui.get('menu') or gui.get('move_size'))
                and not any(key(k)&0x8000 for k in (1,2,4,5,6))
                and abs(pt.x-x)<=1 and abs(pt.y-y)<=1 and hit(pt)==self.anchor,
                'unverified controller click destination')

    def _deliver_anchor_click(self,x,y,tag,tick):
        # Peek only button messages for this owned HWND. Validate both actual
        # queued messages against the observed hook batch before reporting it.
        import time
        extra=api(U,'GetMessageExtraInfo',L)
        msg=MSG()
        end=time.monotonic()+.35
        for expected in (0x201,0x202):
            while not peek(ref(msg),self.anchor,0x201,0x203,1):
                self.guard.verify()
                require(time.monotonic()<end,'controller anchor click not delivered')
                time.sleep(.001)
            require(msg.hWnd==self.anchor and msg.message==expected and msg.time==tick
                    and (extra()&0xffffffff)==tag and abs(msg.pt.x-x)<=1 and abs(msg.pt.y-y)<=1,
                    'controller anchor click message identity mismatch')
            dispatch(ref(msg))

    def activate_controller_anchor(self):
        # One ordinary synthetic fixture click on OUR ALREADY foreground,
        # focused control. Never select or activate another process/window.
        # This is not operator input, a grant, or one of the five product routes.
        win.private_input()
        owner=os.getpid()
        require(not self.borrowed_anchor and self.anchor_pid==owner,'not an owned controller anchor')
        self.check_anchor()
        x,y=center(self.focus_box)
        def verify_mouse(trace,count):
            require(trace.get('hwnd')==self.anchor and trace.get('pid')==owner and
                    trace.get('expected')==trace.get('sent')==trace.get('observed')==trace.get('mouse')==count and
                    trace.get('keyboard')==0 and trace.get('clock_matched') is True and
                    type(trace.get('marker')) is int and 0<trace['marker']<=0xffffffff and
                    type(trace.get('tick')) is int and 0<trace['tick']==trace.get('after_tick'),
                    'unattributed controller anchor input')
        move_trace={}
        start=self.move(x,y,self.anchor,self.anchor,{owner},move_trace)
        verify_mouse(move_trace,1)
        self._pointer_on_controller(x,y)
        trace={}
        sent=self.inject([mouse(2),mouse(4)],self.anchor,{owner},trace)
        verify_mouse(trace,2)
        require(move_trace['marker']!=trace['marker'],'controller marker reuse')
        self._deliver_anchor_click(x,y,trace['marker'],trace['tick'])
        self._pointer_on_controller(x,y)
        self.check_anchor()
        return dict(mode='tagged-controller-anchor-click',hwnd=self.anchor,pid=owner,
                    move_qpc=start,click_qpc=sent,delivered_qpc=qpc(),tick=trace['tick'],
                    move_marker=move_trace['marker'],move_tick=move_trace['tick'],marker=trace['marker'],
                    point=[x,y],observed=2,clock_matched=True,message_tag_matched=True)

    def attach_native_anchor(self,hwnd,pid,focus_callback):
        self.guard.verify()
        old = self.anchor
        require(not self.borrowed_anchor and self.anchor_pid==os.getpid()==pidof(old)
                and type(hwnd) is int and hwnd>0 and hwnd not in (old,self.target)
                and type(pid) is int and pid!=self.anchor_pid and pid in win.job_pids()
                and callable(focus_callback),'invalid native anchor handoff')
        require(pidof(hwnd)==pid and is_visible(hwnd) and not win.is_icon(hwnd)
                and rect(hwnd)==self.focus_box and foreground()==hwnd and gui_state(hwnd).get('focus')==hwnd
                and hit(POINT(*center(self.focus_box)))==hwnd,'unverified native anchor handoff')
        # Destroy only the old Python-owned window after verifying the borrowed
        # replacement. The verifier alone controls its own anchor lifetime.
        check(destroy(old))
        self.anchor,self.anchor_pid,self.borrowed_anchor,self.native_focus = hwnd,pid,True,focus_callback
        self.check_anchor()

    def check_anchor(self):
        a = self.anchor
        self.guard.verify()
        require(a!=self.target and is_visible(a) and pidof(a)==getattr(self,'anchor_pid',os.getpid())
                and rect(a)==self.focus_box and self.focus_box!=self.box
                and hit(POINT(*center(self.focus_box)))==a,'anchor identity or bounds lost')
        require(foreground()==a and gui_state(a).get('focus')==a,'anchor focus lost')

    def inspect(self,pids,window=None):
        self.guard.verify()
        pump()
        front = foreground()
        require(not front or pidof(front) in pids,'foreign foreground')
        # Enumerate in z-order. Never query titles or pixels of an unknown window.
        seen = []
        @c.WINFUNCTYPE(I,P,L)
        def visit(w,_):
            if is_visible(w):
                seen.append((w,pidof(w)))
            return True
        check(U.EnumWindows(visit,0))
        require(all(p in pids for _,p in seen),'foreign window on private desktop')
        require((self.target,os.getpid()) in seen and rect(self.target)==self.box,'lost target')
        require((self.anchor,self.anchor_pid) in seen and rect(self.anchor)==self.focus_box,
                'lost nonfullscreen anchor')
        if window:
            require(window in [h for h,p in seen] and pidof(window) in pids,'missing owned window')
            passed = False
            for h,_ in seen:
                if h==window:
                    passed=True
                    break
                if h==self.target:
                    break
                a,b,r,t = rect(window)
                x,y,j,k = rect(h)
                require(min(j,r)<=max(a,x) or min(k,t)<=max(b,y),'occluded surface')
            require(passed,'surface behind target')
        return front

    def grab(self,box):
        x,y,r,b = box
        require(0<=x<r<=self.width and 0<=y<b<=self.height,'capture outside fixture')
        check(blit(self.mem,0,0,r-x,b-y,self.dc,x,y,0x40cc0020))
        check(G.GdiFlush())
        stamp = qpc()
        return stamp,self.buffer[:b-y,:r-x].copy()

    def inject(self,events,front,pids,trace=None):
        require(self.inspect(pids)==front and not modifiers(),'unsafe input focus or held modifiers')
        require(gui_state(front).get('focus')==front,'unverified keyboard focus')
        if front==self.anchor:
            self.check_anchor()
        require(front!=self.target,'fullscreen background cannot receive input')
        def emit(count,data,size):
            nonlocal start
            start = qpc()
            return send_input(count,data,size)
        start = None
        self.guard.send(emit,len(events),b''.join(events),40,front,pidof(front),trace)
        self.guard.verify()
        return start

    def inject_wu02_unicode(self,front,pids,trace):
        require(front not in (self.anchor,self.target) and self.inspect(pids)==front
                and not modifiers() and gui_state(front).get('focus')==front,
                'unsafe fixed Unicode search target')
        start=self.guard.send_wu02_unicode(send_input,front,pidof(front),trace)
        self.guard.verify()
        return start

    def inject_physical(self,action,front,pids,bridge,trace=None,search_context=None):
        require(type(action) is int and action in PHYSICAL_RECIPES,'unsupported physical recipe')
        identity = tuple(bridge.identity)
        require(self.borrowed_anchor and len(identity)==4 and identity[0]==self.anchor_pid
                and identity[3]==front==self.anchor and set(identity[:3])<=set(pids),
                'unverified physical bridge anchor')
        require(self.inspect(pids)==front and not modifiers(),'unsafe physical input focus or held modifiers')
        self.check_anchor()
        failure=[]
        require(search_context is None or (action==1 and search_context[0]==identity[2]
                and search_context[2]==bridge.births[2]),'invalid retained search completion context')
        def focus_check(post=False,recovering=False):
            hwnd = foreground()
            if post and not hwnd:
                return dict(kind='no-foreground')
            if post:
                input_safe(hwnd!=self.target,'post-confirm focus background fixture')
                input_safe(is_visible(hwnd),'post-confirm focus invisible window')
                input_safe(not win.is_icon(hwnd),'post-confirm focus iconic window')
            else:
                require(hwnd and hwnd!=self.target and is_visible(hwnd) and not win.is_icon(hwnd),
                        'physical focus unavailable')
            pid = pidof(hwnd)
            (input_safe if post else require)(pid in identity[:3] and pid in pids and pid in win.job_pids(),
                                             'foreign physical focus owner')
            state=gui_state(hwnd)
            focus=state.get('focus')
            if post:
                input_safe('error' not in state and 'focus' in state,'post-confirm focus GUI query failed')
                if recovering or not focus:
                    return exact_search_snapshot(hwnd,pid,identity,search_context,state)
            same=bool(focus and pidof(focus)==pid)
            anchor_ok=pid!=identity[0] or hwnd==focus==self.anchor
            if not (same and anchor_ok):
                if action==1 and getattr(self,'c17_focus_diagnostic',False) and not failure:
                    reason=('query-error' if 'error' in state else 'null-focus' if not focus else
                            'different-focus-pid' if not same else 'not-exact-anchor')
                    failure.append(dict(observed_qpc=qpc(),role=('bridge','host','shell')[identity[:3].index(pid)],
                                        foreground_is_anchor=hwnd==self.anchor,active_is_foreground=state.get('active')==hwnd,
                                        focus_is_foreground=focus==hwnd,reason=reason))
                require(False,'unverified physical keyboard focus')
            return dict(kind='strict') if post else (hwnd,pid)
        try:
            args=(action,bridge,front,self.anchor_pid,focus_check,trace)
            if search_context is not None:
                start=self.guard.send_physical(*args,post_confirm=lambda pending:focus_check(True,pending))
            else:
                start=self.guard.send_physical(*args)
        except BaseException:
            if failure:
                # No I/O on the hook thread or between gesture edges. Preserve the original error.
                try:self.guard.run.record('physical-focus-failure',**failure[0])
                except Exception:pass
            raise
        self.guard.verify()
        return start

    def move(self,x,y,owner,front,pids,trace=None):
        require(hit(POINT(x,y))==owner and pidof(owner) in pids,'pointer occluded')
        dx,dy = int((x+.5)*65536/self.width),int((y+.5)*65536/self.height)
        stamp = self.inject([mouse(0x8001,dx,dy)],front,pids,trace)
        pt = POINT()
        check(U.GetCursorPos(ref(pt)))
        require(abs(pt.x-x)<=1 and abs(pt.y-y)<=1 and hit(pt)==owner,'pointer destination')
        return stamp

    def close(self):
        check(select(self.mem,self.old))
        check(delete(self.dib))
        check(api(G,'DeleteDC',D,P)(self.mem))
        check(api(U,'ReleaseDC',D,P,P)(None,self.dc))
        old = send(self.target,0x172,0,0)
        if old and (old & 0xffffffff)!=(self.block & 0xffffffff):
            delete(old)
        check(delete(self.block))
        if not self.borrowed_anchor:
            check(destroy(self.anchor))
        elif hasattr(self.guard,'retire_anchor'):
            self.guard.retire_anchor(self.anchor)
        check(destroy(self.target))


def image(frame):
    return Image.fromarray(frame[:,:,2::-1].copy())

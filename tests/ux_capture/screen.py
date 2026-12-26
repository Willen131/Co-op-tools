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
from input_guard import InputGuard as Guard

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


class Desktop:
    def __init__(self,guard,shift):
        self.guard = guard
        guard.verify()
        self.width,self.height = w,h = U.GetSystemMetrics(0),U.GetSystemMetrics(1)
        require(U.GetSystemMetrics(80)==1 and w>=1120 and h>=740,'need single full test display')
        self.box = 0,0,w,h
        new = api(U,'CreateWindowExW',P,D,W,W,D,I,I,I,I,P,P,P,P)
        self.target = check(new(0x08000000,'STATIC','WU02 target',0x8000010e,0,0,w,h,None,None,None,None))
        # WS_EX_NOACTIVATE keeps the fullscreen bitmap out of the host's
        # fullscreen-yield path. Keep this separate popup off the PU02 swatch.
        self.focus_box = w-48,h-48,w-16,h-16
        self.anchor = check(new(0x80,'STATIC',None,0x80000104,w-48,h-48,32,32,None,None,None,None))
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
        U.ShowWindow(P(self.target),4)
        U.ShowWindow(P(self.anchor),5)
        check(U.UpdateWindow(P(self.target)))
        self.focus()
        require(rect(self.target)==self.box and pidof(self.target)==os.getpid(),'bad target bounds')
        require(c.WinDLL('dwmapi').DwmFlush()==0,'DWM unavailable')

    def focus(self):
        self.guard.verify()
        set_front(self.anchor)
        until(lambda:foreground()==self.anchor,'anchor focus')
        api(U,'SetFocus',P,P)(self.anchor)
        self.check_anchor()

    def check_anchor(self):
        a = self.anchor
        self.guard.verify()
        require(a!=self.target and is_visible(a) and pidof(a)==os.getpid()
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
        require((self.anchor,os.getpid()) in seen and rect(self.anchor)==self.focus_box,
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

    def move(self,x,y,owner,front,pids):
        require(hit(POINT(x,y))==owner and pidof(owner) in pids,'pointer occluded')
        dx,dy = int((x+.5)*65536/self.width),int((y+.5)*65536/self.height)
        stamp = self.inject([mouse(0x8001,dx,dy)],front,pids)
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
        check(destroy(self.anchor))
        check(destroy(self.target))


def image(frame):
    return Image.fromarray(frame[:,:,2::-1].copy())

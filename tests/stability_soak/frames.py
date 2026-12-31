# Purpose: first composed content evidence and timing gates
# Entry: capture, observe and summarize
# Scope: job-owned client rectangles on private desktop only
# Thread: input thread, QPC using perf_counter_ns
# Ownership: no desktop-wide capture and no display-affinity changes
# Failure: only the WDA=17 picker may supply a verified presentation fence
import sys

sys.dont_write_bytecode = True

import ctypes as c
import hashlib
import math
import struct
import time
import numpy as np
import input_guard as guard
from input_guard import safe
from win import (api,U,G,P,D,POINT,RECT,ref,check,require,pidof,foreground,get_rect,
                 is_visible,is_icon,job_pids,gui_state)

qpc = time.perf_counter_ns
hit = api(U,'WindowFromPoint',P,POINT)
previous = api(U,'GetWindow',P,P,D)
dpi = api(U,'GetDpiForWindow',D,P)
affinity = api(U,'GetWindowDisplayAffinity',D,P,P)


def bounds(w):
    origin,r = POINT(),RECT()
    check(api(U,'ClientToScreen',D,P,P)(w,ref(origin)))
    check(api(U,'GetClientRect',D,P,P)(w,ref(r)))
    return origin.x,origin.y,origin.x+r.right,origin.y+r.bottom


def unobscured(w,pid,box,transparent=False):
    guard.checkpoint()
    if not guard.active:
        import win
        win.confirm_desktop('Default')
        safe(foreground()==w,'cold window not foreground')
    x,y,r,b = box
    safe(pidof(w)==pid and pid in job_pids() and is_visible(w) and not is_icon(w),'lost visual target')
    l,t,right,bottom = bounds(w)
    safe(0<=x<r<=U.GetSystemMetrics(0) and 0<=y<b<=U.GetSystemMetrics(1)
         and l<=x and t<=y and right>=r and bottom>=b,'invalid client crop')
    above = previous(w,3)
    visited = set()
    while above:
        safe(above not in visited and len(visited)<4096,'unstable Z-order')
        visited.add(above)
        if is_visible(above):
            z = RECT()
            safe(get_rect(above,ref(z)),'cannot verify occlusion')
            safe(z.right<=x or z.bottom<=y or z.left>=r or z.top>=b,'occluded visual target')
        above = previous(above,3)
    if not transparent:
        safe(hit(POINT((x+r)//2,(y+b)//2))==w,'wrong window under crop')


def display_policy(w):
    policy = D()
    c.set_last_error(0)
    if affinity(w,ref(policy)):
        return policy.value
    # Non-layered HWNDs can reject the query with ERROR_INVALID_PARAMETER.
    safe(c.get_last_error()==87,'cannot determine display affinity')
    return None


def capture(w,pid,box,transparent=False):
    unobscured(w,pid,box,transparent)
    safe(not display_policy(w),'capture protected')
    x,y,right,bottom = box
    width,height = right-x,bottom-y
    screen = check(api(U,'GetDC',P,P)(None))
    dc = bmp = old = None
    select = api(G,'SelectObject',P,P,P)
    try:
        dc = check(api(G,'CreateCompatibleDC',P,P)(screen))
        info = struct.pack('<IiiHHIIiiII',40,width,-height,1,32,0,0,0,0,0,0)
        bits = P()
        bmp = check(api(G,'CreateDIBSection',P,P,P,D,P,P,D)(screen,info,0,ref(bits),None,0))
        old = check(select(dc,bmp))
        check(api(G,'BitBlt',D,P,D,D,D,D,P,c.c_int,c.c_int,D)(dc,0,0,width,height,screen,x,y,0x40cc0020))
        check(G.GdiFlush())
        stamp = qpc()
        pixels = np.ctypeslib.as_array((D*(width*height)).from_address(bits.value)).reshape(height,width)&0xffffff
    finally:
        if old:
            select(dc,old)
        if bmp:
            api(G,'DeleteObject',D,P)(bmp)
        if dc:
            api(G,'DeleteDC',D,P)(dc)
        api(U,'ReleaseDC',D,P,P)(None,screen)
    unobscured(w,pid,box,transparent)
    return pixels,stamp


def content(name,img,baseline=None):
    if name=='result':
        rows = np.array_split(img,3)
        return len({hashlib.sha256(row.tobytes()).digest() for row in rows})==3 and all(
            content('result-row',row) for row in rows)
    if name=='F3':
        return np.mean(img==0x2385c1)>.4
    if name=='F1':
        if baseline is not None and img.shape==baseline.shape and baseline.max()!=baseline.min():
            # The snip HUD draws 46% #111111 over the captured source outside the snapped window.
            channels = [(img>>s)&255 for s in (0,8,16)]
            matches = [np.abs(a.astype('i4')-(((baseline>>s)&255)*.54+17*.46))<5
                       for a,s in zip(channels,(0,8,16))]
            if np.mean(np.logical_and.reduce(matches))>.70 and np.mean(img!=baseline)>.70:
                return True
        if baseline is not None and (img.shape!=baseline.shape or np.mean(img!=baseline)<.40):
            return False
        # Auto-snap leaves the selected window or monitor undimmed; verify the
        # genuine 212x192 DIP dark #232220 magnifier lens card and its text rows.
        h,w = img.shape[:2]
        if h<120 or w<140:
            return False
        b,g,r = img&255,(img>>8)&255,(img>>16)&255
        card = (np.abs(r.astype('i4')-35)<=14)&(np.abs(g.astype('i4')-34)<=14)&(np.abs(b.astype('i4')-32)<=14)
        if np.mean(card)<.35:
            return False
        band = img[int(h*.62):int(h*.98),int(w*.04):int(w*.96)]
        grey = ((band&255)+((band>>8)&255)+((band>>16)&255)).astype('i4')//3
        bright = grey>=135
        edges = np.abs(np.diff(grey,axis=1))>35
        return bool(np.mean(card[int(h*.62):int(h*.98),int(w*.04):int(w*.96)])>.40
                    and np.mean(bright)>=.015 and np.count_nonzero(edges)>=40
                    and np.count_nonzero(np.any(edges,axis=1))>=10)
    if baseline is not None and baseline.shape==img.shape and np.mean(img!=baseline)<.15:
        return False
    # Text/icon interiors produce many short, high-contrast edges, unlike a frame border.
    grey = ((img&255)+((img>>8)&255)+((img>>16)&255)).astype('i4')//3
    edges = np.abs(np.diff(grey,axis=1))>25
    return np.count_nonzero(edges)>55 and np.count_nonzero(np.any(edges,axis=1))>6


def region(w):
    l,t,r,b = bounds(w)
    scale = dpi(w)/96
    inset = max(3,round(scale*5))
    return l+inset,t+inset,min(r-inset,l+round(580*scale)),min(b-inset,t+round(170*scale))


def reference(home,pid,hidden):
    # Reuse the overlap with the verified home. Never sample the unowned desktop.
    l,t,r,b = bounds(home)
    x,y,right,bottom = region(hidden)
    box = max(l,x),max(t,y),min(r,right),min(b,bottom)
    if box[2]-box[0]>=120 and box[3]-box[1]>=32:
        return dict(box=box,baseline=capture(home,pid,box)[0])
    return {}


def observe(name,w,pid,baseline=None,box=None,transparent=False,evidence=None):
    guard.checkpoint()
    if name in ('home','F1','Alt+X','Alt+Space','confirm','result') and foreground()!=w:
        return
    policy = display_policy(w)
    if name=='Ctrl+Alt+Shift+C' or policy:
        # The protected picker paints before SetCapture. Record that lifecycle
        # separately, never promote its focus/capture state to pixel evidence.
        safe(name=='Ctrl+Alt+Shift+C' and policy==17,'unexpected protected target')
        state = gui_state(w)
        if foreground()!=w or state.get('capture')!=w or state.get('focus')!=w:
            return
        safe(pidof(w)==pid and pid in job_pids() and is_visible(w) and not is_icon(w),
             'unverified picker window')
        return dict(source='protected',affinity=policy,hwnd=w,pid=pid,foreground=w,
                    visible=True,gui=state,observed_ns=qpc(),frame_ns=None)
    if baseline is not None and name!='F1':
        l,t,r,b = bounds(w)
        if not (l<=box[0]<box[2]<=r and t<=box[1]<box[3]<=b):
            box = baseline = None
    if box is None:
        box = region(w)
    img,stamp = capture(w,pid,box,transparent)
    if not content(name,img,baseline):
        return
    raw=img.tobytes()
    if evidence is not None:
        require(name=='home','only cold home may retain composed client evidence')
        with evidence.open('xb') as output:
            output.write(raw)
    return dict(source='composed-client',box=list(box),dpi=dpi(w),affinity=policy,sha256=hashlib.sha256(raw).hexdigest(),
                frame_ns=stamp,hwnd=w,pid=pid,foreground=foreground(),visible=True)


def first(name,w,pid,**kwargs):
    start = qpc()
    fast_end = start + 50_000_000
    end = start + (1_500_000_000 if name=='home' else 500_000_000)
    while True:
        now = qpc()
        if now>=end:
            break
        sample = observe(name,w,pid,**kwargs)
        if sample:
            return sample
        time.sleep(0 if now<fast_end else .001)
    if name=='F3':
        try:
            box = kwargs.get('box') or region(w)
            img,_ = capture(w,pid,box,kwargs.get('transparent',False))
            vals,cnts = np.unique(img,return_counts=True)
            top = sorted(zip(cnts.tolist(),[f'0x{v:06x}' for v in vals.tolist()]),reverse=True)[:5]
            sys.stderr.write(f'F3 no-content box={box} bounds={bounds(w)} top={top}\n')
        except Exception as exc:
            sys.stderr.write(f'F3 no-content diag err={exc!r}\n')
    return dict(source='no-content',hwnd=w,pid=pid,foreground=foreground(),visible=bool(is_visible(w)),
                frame_ns=None,observed_ns=qpc())


def timing(i,name,start,frame):
    end = frame['frame_ns']
    ms = (end-start)/1e6 if end is not None else None
    return dict(i=i,name=name,start_ns=start,frame=frame,ms=ms,
                ok=ms is not None and 0<ms<=35,limit_ms=35)


def summarize(records):
    def stats(items):
        values = sorted(r['ms'] for r in items if r['ms'] is not None)
        def pct(p):
            return values[math.ceil(len(values)*p)-1] if values else None
        return dict(requests=len(items),missing=len(items)-len(values),
                    failed=sum(not r['ok'] for r in items),late=sum(v>35 for v in values),
                    p50_ms=pct(.50),p95_ms=pct(.95),max_ms=pct(1),
                    below_ms={str(t):sum(v<t for v in values) for t in (10,16,20,25,30)})
    return dict(total=stats(records),tools={k:stats([r for r in records if r['name']==k])
                                           for k in sorted({r['name'] for r in records})})


def picker_bound(frame,start,pid,w,born,generation,target):
    import picker_present as pp
    gui = frame.get('gui') or {}
    require(set(frame)=={'source','affinity','hwnd','pid','foreground','visible','gui','observed_ns',
                         'frame_ns','submission'}
            and all(type(n) is int and n>0 for n in (start,pid,w,born,generation,target,
            frame.get('observed_ns'),frame.get('foreground'),gui.get('focus'),gui.get('capture')))
            and frame.get('visible') is True and frame.get('pid')==pid and frame.get('hwnd')==w
            and type(frame.get('affinity')) is int and frame['affinity']==17
            and frame['foreground']==gui['focus']==gui['capture']==w and not gui.get('error'),
            'unverified protected picker ownership or focus')
    end = pp.audit(frame.get('submission'),start,pid,w,born,generation,target)
    require(start<frame['observed_ns']<=end,'picker observation outside request')
    return end


def attach_picker(frame,submission,start,pid,w,born,generation,target):
    import picker_present as pp
    require(frame['source']=='protected' and frame['frame_ns'] is None,'wrong picker observation')
    frame['submission'] = submission
    if type(submission.get('composed_frame_ns')) is int:
        end = picker_bound(frame,start,pid,w,born,generation,target)
        frame.update(source=pp.SOURCE,frame_ns=end)


def audit_frame(row,start,pid,w,*,born=None,generation=None,target=None):
    import picker_present as pp
    frame = row['frame']
    if row['name']==pp.KEY:
        require(frame.get('source')==pp.SOURCE and
                frame.get('frame_ns')==picker_bound(frame,start,pid,w,born,generation,target),
                'missing picker presentation')
    else:
        require(frame.get('source')=='composed-client' and 'submission' not in frame and
                frame.get('affinity',0)==0 and len(bytes.fromhex(frame['sha256']))==32,
                'unverified composed client')
    require(all(type(n) is int and n>0 for n in (pid,w,start,frame.get('pid'),frame.get('hwnd'),
                frame.get('frame_ns'),row.get('start_ns'))) and frame['visible'] is True
            and frame['pid']==pid and frame['hwnd']==w and row['ok'] is True and type(row['ms']) is float and
            {k:v for k,v in row.items() if k!='time_ns'}==timing(row['i'],row['name'],start,frame),
            'unverified or late first frame')

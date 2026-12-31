# Purpose: protected picker presentation upper bound and WU02 canvas witness
# Entry: Channel, swatch, audit, audit_canvas
# Scope: private offline Job, one local inbound pipe instance per hotkey
# Thread: controller only, no callbacks into the picker
# Ownership: synthetic STATIC bitmap, process handles retained by caller
# Failure: never substitute submission or window visibility for composed pixels
import sys

sys.dont_write_bytecode = True

from contextlib import contextmanager
import ctypes as c
import hashlib
import io
import math
import os
import secrets
import struct
import time
import numpy as np

import frames
import win
from input_guard import safe
from win import api, U, K, G, P, D, W, POINT, ref, check, require

SWITCH = 'COOP_PICKER_DIAG'
KEY = 'Ctrl+Alt+Shift+C'
WIRE = struct.Struct('<10Q')
HEADER = struct.Struct('<24Q')
SOURCE = 'picker/visible-present-upper-bound'
CANVAS_SOURCE = 'picker/AcrylicSurface'
PROP = 'CoopTools.Picker.WU02'
ACCENTS = {'clay-light':(201,100,66),'clay-dark':(219,133,102),
           'blue-light':(0,103,192),'blue-dark':(96,184,240)}
THEMES = (None,*ACCENTS)
FIELDS = ('version pid created_100ns hwnd fixture generation qpc_hz sample_qpc submit_qpc '
          'matched_cells visible_qpc repaint_qpc frame_before refresh_before vblank_before '
          'frame_after compose_qpc present_id present_refresh fence_qpc dpi width height theme_id').split()
WITNESS = 'vblank_qpc refresh compose_seen_qpc frame_seen frame_confirmed'.split()
MAX_CANVAS = 284*348*4*16
FREQ = c.c_longlong()
check(api(K,'QueryPerformanceFrequency',D,P)(ref(FREQ)))
HZ = FREQ.value


def verify(raw, peer, pid, born, hwnd, target, generation, start_ns, observed_ns):
    # Legacy submission-only parser. No live channel or presentation audit accepts v1.
    require(len(raw)==WIRE.size,'unexpected message size')
    version,writer,created,window,fixture,serial,hz,sample,submit,match = WIRE.unpack(raw)
    require(version==1 and peer==writer==pid>0 and created==born>0,'wrong writer or process lifetime')
    require(window==hwnd>0 and fixture==target>0 and window!=fixture,'wrong picker or fixture')
    require(serial==generation>0 and hz==HZ>0,'wrong generation or clock')
    require(type(start_ns) is int and type(observed_ns) is int and
            0<start_ns*hz<sample*10**9<submit*10**9<=observed_ns*hz,'stale or impossible submission')
    require(match==1,'first sample differs from owned swatch')
    elapsed = submit*10**9-start_ns*hz
    return dict(source='picker/EndDraw',pid=pid,created_100ns=born,hwnd=hwnd,fixture=target,
                generation=serial,qpc_hz=hz,sample_qpc=sample,submit_qpc=submit,
                start_ns=start_ns,observed_ns=observed_ns,fixture_match=True,
                submit_ms=elapsed/(hz*10**6),submit_within_35ms=elapsed<=35_000_000*hz,
                visible_window_ms=(observed_ns-start_ns)/10**6,composed_frame_ns=None)


def _timing():
    # SDK dwmapi.h uses pack(1). Only global fields are valid for a NULL HWND.
    info = c.create_string_buffer(292)
    struct.pack_into('<I',info,0,len(info))
    require(api(c.WinDLL('dwmapi'),'DwmGetCompositionTimingInfo',c.c_long,P,P)(None,info)==0,
            'DWM timing unavailable')
    return tuple(struct.unpack_from('<Q',info,i)[0] for i in (28,36,48,56,88))


def _proof(header,witness,peer,pid,born,hwnd,target,generation,start_ns,observed_ns,theme,sha):
    require(all(type(v) is int and 0<=v<2**63 for v in
                (*header,*witness,peer,pid,born,hwnd,target,generation,start_ns,observed_ns)),
            'invalid picker identity or clock type')
    (version,writer,created,window,fixture,serial,hz,sample,submit,count,visible_at,repaint,
     frame0,refresh0,blank0,frame,compose,present,flip,fence,dpi,width,height,theme_id) = header
    blank,refresh,seen,latest,confirmed = witness
    require(version==2 and peer==writer==pid>0 and created==born>0 and 0<window==hwnd!=target
            and fixture==target>0 and generation==serial>0 and hz==HZ>0 and count==121,
            'unbound picker writer, fixture, clock or generation')
    # Windows 11 Build 26300+ scopes DWM cFrame/cRefresh per process, so bind
    # writer and witness across processes via the global QPC compose clock.
    require(0<start_ns*hz<sample*10**9 and sample<submit<visible_at<repaint<compose<fence and
            fence*10**9<=observed_ns*hz and 0<blank0<=visible_at and repaint<blank and
            max(blank,seen)*10**9<=observed_ns*hz and compose<=seen and
            0<refresh0 and 0<refresh and 0<frame0<frame and 0<latest,
            'stale or impossible picker presentation')
    require(confirmed<=latest and ((0<present<=0xffffffff and 0<flip<=0xffffffff) or
            (present==flip==0 and 0<confirmed==latest)),'missing presentation confirmation')
    require(theme_id<len(THEMES) and THEMES[theme_id]==theme and 96<=dpi<=384 and
            (width,height)==tuple((n*dpi+48)//96 for n in (284,348)),'wrong picker theme or geometry')
    require((theme is None and sha is None) or
            (theme is not None and type(sha) is str and len(sha)==64 and sha!='0'*64 and
             all(v in '0123456789abcdef' for v in sha)),
            'missing or unexpected picker canvas')
    elapsed = submit*10**9-start_ns*hz
    return dict(zip(FIELDS+WITNESS,(*header,*witness)),source=SOURCE,peer=peer,fixture_match=True,
                start_ns=start_ns,observed_ns=observed_ns,composed_frame_ns=observed_ns,
                submit_ms=elapsed/(hz*10**6),submit_within_35ms=elapsed<=35_000_000*hz,
                visible_window_ms=(visible_at*10**9-start_ns*hz)/(hz*10**6),
                theme=theme,canvas_source=CANVAS_SOURCE if theme else None,canvas_sha256=sha)


def audit(submission,start_ns,pid,hwnd,born=None,generation=None,target=None,theme=None):
    s = submission
    require(type(s) is dict and all(k in s for k in FIELDS+WITNESS),'missing picker evidence')
    expected = _proof(tuple(s[k] for k in FIELDS),tuple(s[k] for k in WITNESS),s.get('peer'),pid,
                      s['created_100ns'] if born is None else born,hwnd,s['fixture'] if target is None else target,
                      s['generation'] if generation is None else generation,start_ns,s.get('observed_ns'),
                      theme,s.get('canvas_sha256'))
    require(s==expected and all(type(s[k]) is type(v) for k,v in expected.items()),
            'inconsistent picker presentation record')
    return expected['composed_frame_ns']


def _rgb_digest(rgb,theme,dpi):
    # Inspect all 121 cell interiors, panel brightness, reading and accent text.
    def at(dip):
        return dip*dpi//96
    for j in range(11):
        for i in range(11):
            x,y = 21+22*i,16+22*j
            require(np.all(rgb[at(y+4):at(y+17),at(x+4):at(x+17)]==(35,133,193)),
                    'picker fixture grid mismatch')
    panel = rgb[at(20):at(250),at(6):at(14)]
    dark = theme.endswith('-dark')
    require(np.median(panel)<60 if dark else np.median(panel)>160,'wrong picker brightness')
    reading = rgb[at(266):at(290),at(80):at(204)]
    require(np.count_nonzero(np.all(reading>160 if dark else reading<95,axis=2))>=12,
            'missing picker reading')
    accent = rgb[at(292):at(316)].astype(np.int16)
    require(np.count_nonzero(np.max(np.abs(accent-ACCENTS[theme]),axis=2)<=14)>=12,'wrong picker accent')
    return hashlib.sha256(rgb.tobytes()).hexdigest()


def audit_canvas(submission,png_bytes,theme):
    from PIL import Image
    s = submission
    require(type(s) is dict and type(theme) is str and theme in ACCENTS and type(png_bytes) is bytes and
            0<len(png_bytes)<=MAX_CANVAS and png_bytes.endswith(b'\x00\x00\x00\x00IEND\xaeB`\x82'),
            'invalid picker PNG')
    audit(s,s.get('start_ns'),s.get('pid'),s.get('hwnd'),theme=theme)
    try:
        with Image.open(io.BytesIO(png_bytes),formats=['PNG']) as image:
            require(image.size==(s['width'],s['height']) and image.mode=='RGB' and image.n_frames==1,
                    'unexpected picker PNG format')
            image.verify()
        with Image.open(io.BytesIO(png_bytes),formats=['PNG']) as image:
            require(_rgb_digest(np.asarray(image),theme,s['dpi'])==s['canvas_sha256'],'picker canvas changed')
    except (OSError,ValueError,SyntaxError,Image.DecompressionBombError) as error:
        raise RuntimeError('invalid picker PNG') from error
    return True


def fixture_at_cursor(target):
    point = POINT()
    cls = c.create_unicode_buffer(32)
    check(U.GetCursorPos(ref(point)))
    safe((point.x,point.y)==(96,96) and win.pidof(target)==os.getpid() and
         win.get_class(target,cls,len(cls)) and cls.value.upper()=='STATIC' and
         api(U,'GetWindowLongW',c.c_long,P,c.c_int)(target,-16)&31==14 and win.send(target,0x173) and
         win.is_visible(target) and not win.is_icon(target) and
         all(frames.hit(POINT(x,y))==target for x in range(91,102) for y in range(91,102)),
         'synthetic picker point lost')


def summary(submissions):
    # Never contribute these times to a composed-frame percentile or release decision.
    values = sorted(row['submit_ms'] for row in submissions if row.get('source') in ('picker/EndDraw',SOURCE))
    return dict(requests=len(submissions),unverified=len(submissions)-len(values),limit_ms=35,
                late=sum(v>35 for v in values),below_16ms=sum(v<16 for v in values),
                p50_ms=values[math.ceil(.5*len(values))-1] if values else None,
                p95_ms=values[math.ceil(.95*len(values))-1] if values else None,
                max_ms=values[-1] if values else None,
                composition='separate audit' if any(s.get('source')==SOURCE for s in submissions) else 'unverified')


def visible(w,pid,handle,born):
    win.private_input()
    safe(pid in win.job_pids() and win.wait(handle,0)==258 and
         win.verify_child(handle,pid)==born and win.pidof(w)==pid,'picker process changed')
    state = win.gui_state(w)
    cloaked = D()
    hr = api(c.WinDLL('dwmapi'),'DwmGetWindowAttribute',c.c_long,P,D,P,D)(w,14,ref(cloaked),4)
    safe(hr==0 and not cloaked.value and win.foreground()==w and win.is_visible(w)
         and not win.is_icon(w) and frames.display_policy(w)==17 and
         state.get('capture')==state.get('focus')==w,'picker visibility, protection or focus lost')
    x,y,r,b = frames.bounds(w)
    safe(0<=x<r<=U.GetSystemMetrics(0) and 0<=y<b<=U.GetSystemMetrics(1) and
         r-x>=250 and b-y>=310 and frames.hit(POINT((x+r)//2,(y+b)//2))==w,'picker clipped or obscured')
    above = frames.previous(w,3)
    seen = set()
    while above:
        safe(above not in seen and len(seen)<4096,'unstable picker Z order')
        seen.add(above)
        if win.is_visible(above):
            rect = win.RECT()
            safe(win.get_rect(above,ref(rect)) and
                 (rect.right<=x or rect.bottom<=y or rect.left>=r or rect.top>=b),'obscured picker')
        above = frames.previous(above,3)
    return frames.dpi(w),r-x,b-y


def parse(raw,witness,peer,pid,born,hwnd,target,generation,start_ns,observed_ns,theme,geometry):
    require(type(raw) is bytes and HEADER.size<=len(raw)<=HEADER.size+MAX_CANVAS and
            type(witness) is tuple and len(witness)==5,'malformed picker evidence')
    header = HEADER.unpack_from(raw)
    dpi,width,height,_ = header[-4:]
    require(theme in THEMES and THEMES.index(theme)==header[-1] and 96<=dpi<=384 and
            (width,height)==tuple((n*dpi+48)//96 for n in (284,348)) and (dpi,width,height)==geometry and
            len(raw)==HEADER.size+(width*height*4 if theme else 0),'picker payload size or geometry')
    canvas = sha = None
    if theme:
        canvas = np.frombuffer(raw,dtype=np.uint8,offset=HEADER.size).reshape(height,width,4)
        require(np.all(canvas[:,:,:3]<=canvas[:,:,3:4]),'invalid premultiplied picker canvas')
        sha = _rgb_digest(canvas[:,:,2::-1],theme,dpi)
    proof = _proof(header,witness,peer,pid,born,hwnd,target,generation,start_ns,observed_ns,theme,sha)
    audit(proof,start_ns,pid,hwnd,born,generation,target,theme)
    return proof,canvas


class Channel:
    def __init__(self,env,theme=None):
        require(theme in THEMES,'unknown picker theme')
        self.theme = theme
        self.canvas = None
        self.serial = 0
        self.pipe = None
        self.enabled = os.environ.get(SWITCH)=='1'
        for name in list(env):
            if name.upper() in ('COOP_PICKER_SESSION','COOP_PICKER_CANVAS',SWITCH):
                del env[name]
        if self.enabled:
            self.token = secrets.token_hex(16)
            env.update(COOP_PICKER_DIAG='1',COOP_PICKER_SESSION=self.token)
            if theme:
                win.private_input()
                env['COOP_PICKER_CANVAS'] = f'{theme}:{os.getpid()}:{win.creation(-1)}:{win.private_desktop}'

    @contextmanager
    def arm(self,target):
        win.private_input()
        fixture_at_cursor(target)
        require(self.enabled and self.pipe is None,'unarmed picker controller')
        create = api(K,'CreateNamedPipeW',P,W,D,D,D,D,D,D,P)
        # FIRST_PIPE_INSTANCE | INBOUND, message mode, NOWAIT, REJECT_REMOTE_CLIENTS.
        self.limit = HEADER.size+(MAX_CANVAS if self.theme else 0)
        pipe = create(r'\\.\pipe\CoopTools.Picker.'+self.token,0x80001,0xf,1,0,self.limit,0,None)
        require(pipe and pipe!=P(-1).value,'cannot acquire exclusive picker pipe')
        self.pipe,self.target = pipe,target
        self.serial += 1
        self.used = False
        marked = False
        try:
            if self.theme:
                require(not api(U,'GetPropW',P,P,W)(target,PROP),'picker target already marked')
                check(api(U,'SetPropW',D,P,W,P)(target,PROP,self.serial))
                marked = True
            yield self
        finally:
            self.pipe = None
            self.canvas = None
            try:
                if marked:
                    safe(api(U,'RemovePropW',P,P,W)(target,PROP)==self.serial,'picker target marker lost')
            finally:
                check(win.close(pipe))

    def collect(self,w,pid,handle,born,start_ns):
        require(self.pipe,'picker channel closed')
        geometry = visible(w,pid,handle,born)
        fixture_at_cursor(self.target)
        peer,n,available,left = D(),D(),D(),D()
        try:
            require(not self.used,'duplicate picker collection')
            self.used = True
            now_start = time.perf_counter_ns()
            fast_end = now_start+50_000_000
            deadline = now_start+250_000_000
            peek = api(K,'PeekNamedPipe',D,P,P,D,P,P,P)
            while True:
                check(peek(self.pipe,None,0,None,ref(available),ref(left)))
                if available.value:
                    break
                now = time.perf_counter_ns()
                require(now<deadline,'missing picker presentation')
                time.sleep(0 if now<fast_end else .001)
            check(api(K,'GetNamedPipeClientProcessId',D,P,P)(self.pipe,ref(peer)))
            require(peer.value==pid,'untrusted pipe writer')
            require(HEADER.size<=available.value==left.value<=self.limit,'duplicate or partial picker presentation')
            raw = c.create_string_buffer(available.value)
            check(api(K,'ReadFile',D,P,P,D,P,P)(self.pipe,raw,len(raw),ref(n),None))
            require(n.value==len(raw),'truncated picker presentation')
            header = HEADER.unpack_from(raw)
            witness = _timing()
            # Layered windows lack a DXGI flip ID. Require the observer's DWM
            # compose clock to reach header compose_qpc with its latest frame confirmed.
            while not header[17] and (witness[2]<header[16] or not 0<witness[4]==witness[3]):
                require(time.perf_counter_ns()<deadline,'DWM frame not confirmed')
                time.sleep(.001)
                witness = _timing()
            # DwmGetCompositionTimingInfo may report the upcoming VBlank/compose
            # tick on Build 26300+ (240Hz); cross that fixed snapshot in real time.
            target_qpc = max(witness[0],witness[2])
            observed_ns = time.perf_counter_ns()
            while observed_ns*HZ<target_qpc*10**9:
                require(observed_ns<deadline,'DWM witness clock ahead')
                time.sleep(0)
                observed_ns = time.perf_counter_ns()
            result,canvas = parse(raw.raw,witness,peer.value,pid,born,w,self.target,self.serial,
                                  start_ns,observed_ns,self.theme,geometry)
        except (OSError,RuntimeError) as error:
            self.canvas = None
            return dict(source='unverified',reason=str(error),generation=self.serial,composed_frame_ns=None)
        finally:
            safe(visible(w,pid,handle,born)==geometry,'picker geometry changed')
            fixture_at_cursor(self.target)
        self.canvas = canvas
        return result


@contextmanager
def swatch(home,pid,channel):
    # Nonactivating and temporary so the injection still targets the verified shell.
    from visual import move
    import input_guard
    input_guard.checkpoint()
    win.private_input()
    safe(win.foreground()==home and win.pidof(home)==pid,'fixture needs focused home')
    new = api(U,'CreateWindowExW',P,D,W,W,D,c.c_int,c.c_int,c.c_int,c.c_int,P,P,P,P)
    target = check(new(0x08000088,'STATIC',None,0x8000010e,48,48,96,96,None,None,None,None))
    bitmap = None
    try:
        bitmap = check(api(G,'CreateBitmap',P,D,D,D,D,P)(96,96,1,32,b'\xc1\x85\x23\0'*96*96))
        win.send(target,0x172,0,bitmap)
        require(c.c_void_p(win.send(target,0x173)).value==bitmap,'swatch installation')
        U.ShowWindow(P(target),4)
        check(U.UpdateWindow(P(target)))
        require(c.WinDLL('dwmapi').DwmFlush()==0,'swatch composition')
        frames.unobscured(target,os.getpid(),(91,91,102,102))
        move(POINT(96,96),home,pid)
        with channel.arm(target) as armed:
            yield armed
    finally:
        win.send(target,0x172,0,0)
        check(api(U,'DestroyWindow',D,P)(target))
        if bitmap:
            check(api(G,'DeleteObject',D,P)(bitmap))

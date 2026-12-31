# Purpose: verify GPUI interactions using owned client pixels
# Entry: UI.route, appearance, palette and switches
# Scope: visible shell with default layout, no persisted screenshots
# Thread: interactive runner
# Ownership: input only with verified foreground and hit target
# Failure: unknown layout, stale frame and colour mismatches fail
import sys

sys.dont_write_bytecode = True

import configparser
import ctypes as c
import hashlib
import json
import os
from pathlib import Path
import time
import win
import input_guard as guard
from input_guard import Interference as PointerInterference, safe
import numpy as np
import frames
from win import (api,U,P,D,POINT,RECT,check,require,ref,pidof,foreground,until,is_icon)

# ThemeTokens accent, primary pairs
THEMES = {
    'clay-light':(0xc96442,0xc96442),'blue-light':(0x0067c0,0x0067c0),
    'blue-dark':(0x60b8f0,0x2c83d2),'clay-dark':(0xdb8566,0xc46a4a)
}
ROUTES = ['home','capture','search','translate','input','window','settings']
SEARCH_KEYS = ('file_search','content_search','launcher','quick_look','cli_mcp','todo_sync')
# Surface, segment trough, text-2 (off track/knob), on thumb.
CONTROLS = {
    'clay-light':(0xffffff,0xf3f1ec,0x5e5b55,0xffffff),
    'blue-light':(0xffffff,0xf3f3f3,0x5d5d5d,0xffffff),
    'clay-dark':(0x2e2d2b,0x383735,0xb4b0a9,0xffffff),
    'blue-dark':(0x353537,0x3e3e41,0xc9c9cc,0x101418)
}
get_key = api(U,'GetAsyncKeyState',c.c_short,c.c_int)
send_input = api(U,'SendInput',D,D,P,c.c_int)


def inject(count,data,size,w,pid,trace=None):
    safe(guard.active,'missing private input guard')
    return guard.active.send(send_input,count,data,size,w,pid,trace)


def move(point,w,pid):
    import struct
    width,height = U.GetSystemMetrics(0),U.GetSystemMetrics(1)
    safe(0<=point.x<width and 0<=point.y<height,'pointer outside primary display')
    x,y = (int((v+.5)*65536/n) for v,n in ((point.x,width),(point.y,height)))
    inject(1,struct.pack('<I4xiiII16x',0,x,y,0,0x8001),40,w,pid)


def modifiers():
    return [k for k in (16,17,18,91,92,*range(160,166)) if get_key(k)&0x8000]


def keys(w, chord, trace=None,*,pid):
    import struct
    def event(k, flags):
        return struct.pack('<I4xHHI24x',1,k,0,flags)
    chords = [chord] if isinstance(chord[0],int) else chord
    events = []
    for combo in chords:
        events.extend(event(k,0) for k in combo)
        events.extend(event(k,2) for k in reversed(combo))
    payload = b''.join(events)
    # Ordinary UI navigation must never stand in for a declared ST01 product gesture.
    if guard.active and type(getattr(getattr(guard.active,'run',None),'data',None)) is dict and guard.active.run.data.get('mode')=='full':
        from st01_bridge import CHORDS
        safe(not any(combo in (v[0] for v in CHORDS.values()) for combo in chords),
             'declared ST01 gesture requires native authentication')
    if [18,32] in chords:
        safe(guard.active,'missing search input guard').before_search()
    guard.checkpoint()
    held = modifiers()
    front = foreground()
    if trace is not None:
        entry = dict(chords=chords,expected=len(events),foreground=front,held=held,
                     time_ns=time.time_ns())
        trace.append(entry)
    safe(front==w and not held,'unsafe keyboard target or held key')
    c.set_last_error(0)
    count = inject(len(events),payload,40,w,pid,entry if trace is not None else None)
    error = c.get_last_error()
    if trace is not None:
        entry.update(sent=count,winerror=error,after_foreground=foreground(),after_held=modifiers())
    if count != len(events):
        raise RuntimeError(f'partial SendInput {count}/{len(events)}, WinError {error}')
    try:
        until(lambda:not modifiers(),'stuck modifier',.3,interval=.001)
    except TimeoutError as error:
        raise PointerInterference('held modifier after input') from error


def segments(indices):
    if not len(indices):
        return []
    return [(int(group[0]),int(group[-1])+1) for group in np.split(indices,np.where(np.diff(indices)>1)[0]+1)]


def bars(mask, min_width=45):
    # Long opaque spans at the top/bottom edge of a selected rounded button.
    result = []
    for y in np.where(mask.sum(axis=1)>=min_width)[0]:
        for a,b in segments(np.flatnonzero(mask[y])):
            if b-a>=min_width and not any(abs(x-a)<10 and abs(t-y)<32 for x,t,_ in result):
                result.append((a,int(y),b))
    return result


def fingerprint(img):
    return hashlib.sha256(img.tobytes()).hexdigest()[:20]


def near(pixels,rgb,tolerance):
    return np.logical_and.reduce([np.abs(((pixels>>shift)&255).astype(np.int16)
                                         -((rgb>>shift)&255))<=tolerance for shift in (16,8,0)])


def nav_center(index):
    return 72+40*index+(38 if index else 0)


def navigation(img,theme):
    # In client DIPs the 3x16 marker sits on the leading edge, not on the
    # glyph. Reject intermediate stretched frames and duplicate markers.
    if img.shape[0]<390 or img.shape[1]<202:
        return
    mask = near(img[48:375,10:18],THEMES[theme][0],10)
    # At fractional DPI an antialiased round end can occupy only the centre
    # sample. Measure the ends separately from the solid three-pixel core.
    ends = near(img[48:375,12:15],THEMES[theme][0],18)
    spans = segments(np.flatnonzero(ends.any(axis=1)))
    if len(spans)!=1:
        return
    a,b = spans[0]
    y = 48+(a+b)//2
    i = min(range(len(ROUTES)),key=lambda j:abs(y-nav_center(j)))
    core = mask[a+2:b-2]
    if not (14<=b-a<=18 and abs(y-nav_center(i))<=2 and
            np.all(core[:,2:5].sum(axis=1)>=2) and np.max(core.sum(axis=1))<=4):
        return
    # Sample the blank end of the row against the adjacent empty gap.
    # Comparing like columns avoids depending on a particular Mica wallpaper.
    base = img[y+20,177:201].astype(np.int32)
    dark = theme.endswith('dark')
    target = 0
    for s in (0,8,16):
        channel = ((base>>s)&255)
        target += np.rint(channel*(.94 if dark else .95)+(15.3 if dark else 0)).astype(np.int32)<<s
    band = img[y-17:y+18,177:201]
    if np.mean(near(band,target,5))<.85:
        return
    return i,y


# Widths follow coop_segmented_control's label metrics, plus 24 DIP padding.
SEGMENTS = {'zh':((79,92),(52,52,79)), 'en':((92,115),(62,55,123))}


def segment_row(img,theme,widths,selected,expected_y):
    surface,tile,_,_ = CONTROLS[theme]
    # Sample the clear cap above the label. The active slider is surface,
    # every inactive slot is tile. Require tile at the gutter as well.
    right = img.shape[1]-61
    left = right-sum(widths)
    ys = np.arange(expected_y-35,expected_y+85)
    good = near(img[ys,left+4],surface if selected==0 else tile,3)
    for slot,w in enumerate(widths):
        rgb = surface if slot==selected else tile
        good &= near(img[ys,left+9:left+w-9],rgb,3).mean(axis=1)>.9
        left += w
    spans = segments(ys[good])
    for a,b in spans:
        if b-a<3:
            continue
        x = right-sum(widths)
        # The slider shadow darkens the two-DIP gutter above the active
        # slot. Require the unshadowed trough on inactive slots separately.
        for top in range(a-3,a):
            if near(img[top,x+5:right-5],tile,14).mean()>.9:
                return (x,top+17,right)
    return None


def settings_markers(img,theme,lang):
    nav = navigation(img,theme)
    if not nav or nav[0]!=ROUTES.index('settings'):
        return
    palette,mode = theme.split('-')
    a,b = SEGMENTS[lang]
    first = segment_row(img,theme,a,int(palette=='blue'),197)
    if not first:
        return
    second = segment_row(img,theme,b,int(mode=='dark'),first[1]+61)
    if not second or abs(second[1]-first[1]-61)>5:
        return
    y = second[1]+61
    button = (img.shape[1]-223,y,img.shape[1]-59)
    # Language label and disclosure glyph must both be visible.
    ink = ~near(img[y-9:y+10,button[0]+4:button[2]-4],CONTROLS[theme][0],24)
    if ink[:,:125].sum()>=25 and ink[:,125:].sum()>=4:
        return [first,second,button]


def search_switches(img,theme):
    nav = navigation(img,theme)
    if not nav or nav[0]!=ROUTES.index('search'):
        return
    accent = THEMES[theme][0]
    surface,_,off,on_thumb = CONTROLS[theme]
    # After scrolling to the end of the list, recover the common axis
    # from the 40x20 switches. Off is a hollow track with a dark knob.
    for x in range(img.shape[1]-85,img.shape[1]-70):
        rows = []
        for enabled,left,right in ((True,accent,on_thumb),(False,off,surface)):
            pixels = near(img[85:,x-11:x-8],left,3).all(axis=1)
            pixels &= near(img[85:,x+8:x+11],right,3).all(axis=1)
            for a,b in segments(np.flatnonzero(pixels)):
                if not (8 if not enabled else 9)<=b-a<=16:
                    continue
                y = (a+b)//2+85
                # Both caps, including the outer stroke, must exist.
                edge = accent if enabled else off
                if enabled:
                    caps = all(near(img[y-1:y+2,z:z+3],edge,8).any() for z in (x-21,x+18))
                else:
                    # At 125% DPI nearest-neighbor decimation can skip a 1px vertical edge
                    # at row y; check both rounded pill caps across the curved arc.
                    caps = all(near(img[y-7:y+8,z:z+4],edge,40).any() for z in (x-21,x+17))
                if caps:
                    rows.append((y,enabled))
        rows.sort()
        if len(rows)==len(SEARCH_KEYS) and all(b[0]-a[0]>=40 for a,b in zip(rows,rows[1:])):
            return tuple(state for _,state in rows),[(x,y) for y,_ in rows],(img.shape[1]-98,rows[0][0]-60)


def saved_switches(data,expected):
    # SettingsStore replaces hotkeys.ini first, then settings.json. On load
    # the host binding overrides file_search, so verify both representations.
    try:
        enabled = json.loads((data/'settings.json').read_text(encoding='utf8'))['enabled_tools']
        values = {key:enabled[key] for key in SEARCH_KEYS}
        if any(values[k] is not state for k,state in zip(SEARCH_KEYS,expected)):
            return
        ini = configparser.ConfigParser(interpolation=None)
        ini.read_string((data/'hotkeys.ini').read_text(encoding='utf8'))
        active = json.loads((data/'hotkeys.effective.json').read_text(encoding='utf8'))
        if (ini['file_search']['enabled']==str(int(expected[0])) and
                active.get('file_search')==(['Alt','Space'] if expected[0] else [])):
            return values
    except (FileNotFoundError,PermissionError):
        return


class UI:
    def __init__(self,w,pid):
        self.w,self.pid = w,pid
        self.scale = api(U,'GetDpiForWindow',D,P)(w)/96
        origin, rect = POINT(),RECT()
        check(api(U,'ClientToScreen',D,P,P)(w,ref(origin)))
        check(api(U,'GetClientRect',D,P,P)(w,ref(rect)))
        self.x,self.y = origin.x,origin.y
        self.width,self.height = round(rect.right/self.scale),round(rect.bottom/self.scale)
        require(self.width>=1000 and self.height>=650 and self.x>=0 and self.y>=0 and
                self.x+rect.right<=U.GetSystemMetrics(0) and self.y+rect.bottom<=U.GetSystemMetrics(1),
                'need fully visible home on primary monitor')
        self.bbox = self.x,self.y,self.x+rect.right,self.y+rect.bottom
        self._ys = np.clip(((np.arange(self.height)+.5)*(rect.bottom/self.height)).astype(np.intp),0,rect.bottom-1)
        self._xs = np.clip(((np.arange(self.width)+.5)*(rect.right/self.width)).astype(np.intp),0,rect.right-1)
        self.parked = None
        self.theme,self.lang = 'clay-light','zh'
        self.base = until(lambda:self.indicator_origin(self.frame()),'initial navigation marker',5)
        # Let the initial Mica transition settle before taking any timed baseline.
        time.sleep(.4)
        require(self.indicator_origin(self.frame())==self.base,'unstable home navigation')
        self.current = 0

    def guard(self,pointer_stage=None):
        guard.checkpoint()
        pt = POINT()
        check(api(U,'ClientToScreen',D,P,P)(self.w,ref(pt)))
        owner = pidof(self.w)==self.pid
        front = foreground()==self.w
        restored = owner and not is_icon(self.w)
        origin = (pt.x,pt.y)==(self.x,self.y)
        valid = owner and front and restored and origin
        if pointer_stage is not None:
            rect = RECT()
            size = owner and api(U,'GetClientRect',D,P,P)(self.w,ref(rect)) and (
                self.x+rect.right,self.y+rect.bottom)==self.bbox[2:]
            if not (valid and size):
                detail = dict(stage=pointer_stage,owner_match=owner,foreground_shell=front,
                              restored=restored,origin_match=origin,size_match=bool(size))
                raise PointerInterference('shell moved or lost focus '+json.dumps(detail))
        safe(valid,'shell moved or lost focus')

    def frame(self):
        self.guard()
        pixels,self.frame_ns = frames.capture(self.w,self.pid,self.bbox)
        if pixels.shape==(self.height,self.width):
            return pixels
        return pixels[np.ix_(self._ys,self._xs)]

    def crop(self,x0,y0,x1,y1):
        self.guard()
        ys,xs = self._ys[y0:y1],self._xs[x0:x1]
        py0,py1 = int(ys[0]),int(ys[-1])+1
        px0,px1 = int(xs[0]),int(xs[-1])+1
        pixels,ns = frames.capture(self.w,self.pid,(self.x+px0,self.y+py0,self.x+px1,self.y+py1))
        if pixels.shape==(y1-y0,x1-x0):
            return pixels,ns
        return pixels[np.ix_(ys-py0,xs-px0)],ns

    def indicator_origin(self,img):
        marker = navigation(img,self.theme)
        return marker[1] if marker and marker[0]==0 else None

    def check_pointer(self,target,stage):
        self.guard(stage)
        actual = POINT()
        check(U.GetCursorPos(ref(actual)))
        matches = (actual.x,actual.y)==(target.x,target.y)
        inside = self.x<=actual.x<self.bbox[2] and self.y<=actual.y<self.bbox[3]
        hit = inside and api(U,'WindowFromPoint',P,POINT)(actual)==self.w
        front = foreground()==self.w
        if not (hit and front and (matches or stage in ('before move','before park','after park'))):
            # Report only owned client pixels. Never persist a foreign hit or position.
            detail = dict(stage=stage,cursor_match=matches,hit_shell=hit,foreground_shell=front,
                          expected_client_px=(target.x-self.x,target.y-self.y),
                          actual_client_px=(actual.x-self.x,actual.y-self.y) if hit else None)
            raise PointerInterference('control changed '+stage+' '+json.dumps(detail))

    def click(self,x,y):
        import struct
        events = b''.join(struct.pack('<I16xI16x',0,f) for f in (2,4))
        if self.parked is None:
            self.guard('before move')
        else:
            self.check_pointer(self.parked,'before move')
        target = POINT(self.x+round(x*self.scale),self.y+round(y*self.scale))
        require(self.x<=target.x<self.bbox[2] and self.y<=target.y<self.bbox[3],
                'control outside client')
        safe(api(U,'WindowFromPoint',P,POINT)(target)==self.w,'occluded control')
        move(target,self.w,self.pid)
        self.check_pointer(target,'after move')
        # Let GPUI process WM_MOUSEMOVE against the newly rendered control tree.
        time.sleep(.035)
        self.check_pointer(target,'before click')
        sent = inject(2,events,40,self.w,self.pid)
        require(sent==2,'mouse input incomplete')
        time.sleep(.032)
        self.check_pointer(target,'before park')
        park = POINT(self.x+int(235*self.scale),self.y+int(46*self.scale))
        safe(api(U,'WindowFromPoint',P,POINT)(park)==self.w,'occluded parking point')
        move(park,self.w,self.pid)
        self.parked = park
        self.check_pointer(park,'after park')

    def route(self,i):
        before = self.frame()[95:320,270:-60]
        y = self.base+nav_center(i)-nav_center(0)
        self.click(88,y)
        def selected():
            img = self.frame()
            marker = navigation(img,self.theme)
            content = img[95:320,270:-60]
            if not marker or marker[0]!=i or abs(marker[1]-y)>5:
                return None
            if self.current!=i and np.count_nonzero(content!=before)<300:
                return None
            return fingerprint(content)
        try:
            digest = until(selected,'no transition to '+ROUTES[i])
        except TimeoutError:
            img = self.frame()
            ends = near(img[48:375,12:15],THEMES[self.theme][0],18)
            spans = segments(np.flatnonzero(ends.any(axis=1)))
            base_px = img[y+20,177:201].astype(np.int32)
            dark = self.theme.endswith('dark')
            tgt = 0
            for s in (0,8,16):
                ch = (base_px>>s)&255
                tgt += np.rint(ch*(.94 if dark else .95)+(15.3 if dark else 0)).astype(np.int32)<<s
            bm = float(np.mean(near(img[y-17:y+18,177:201],tgt,5)))
            sys.stderr.write(f'route({i},{ROUTES[i]},{self.theme}) timeout y={y} spans={spans} bm={bm:.3f} b0={hex(int(base_px[0]))} p0={hex(int(img[y,185]))} diff={int(np.count_nonzero(img[95:320,270:-60]!=before))}\n')
            raise
        self.current = i
        return digest

    def palette(self,trace,*,open_authenticated):
        x = self.width//2
        rx0,ry0,rx1,ry1 = 36,80,x+250,420
        sx0,sx1 = 0,144
        mx0,mx1 = x-250-rx0,x+250-rx0
        my0,my1 = 90-ry0,310-ry0
        def grab():
            roi,ns = self.crop(rx0,ry0,rx1,ry1)
            return roi[:,sx0:sx1],roi[my0:my1,mx0:mx1],ns
        before_side,before_mid,_ = grab()
        q = np.s_[0:28,:]
        sel = np.s_[47:86,:]
        ren = np.s_[20:220,:]
        def difference():
            side,mid,ns = grab()
            self.frame_ns = ns
            lhs = np.mean(before_side!=side)
            center = np.mean(before_mid[q]!=mid[q])
            return float(lhs),float(center),(side,mid)
        def markers(pair):
            _,mid = pair
            return (float(np.mean(near(mid[q],0xffffff,9))),
                    float(np.mean(near(mid[sel],0xf6e7df,3))))
        open_authenticated()
        def opened():
            side,mid,ns = grab()
            center = float(np.mean(before_mid[q]!=mid[q]))
            if center<=.90:
                return None
            left = float(np.mean(before_side!=side))
            if left<=.90:
                return None
            rendered = mid[ren]
            if len(np.unique(rendered))<=40:
                return None
            surface,row = markers((side,mid))
            if surface>.75 and row>.75:
                self.frame_ns = ns
                return [left,center,fingerprint(rendered)],(surface,row),rendered
        fast_end = time.perf_counter() + .05
        found = None
        while time.perf_counter() < fast_end:
            found = opened()
            if found:
                break
            time.sleep(0)
        proof,coverage,rendered = found if found else until(opened,'palette not rendered',interval=.001)
        self.palette_frame = dict(source='composed-client',frame_ns=self.frame_ns,hwnd=self.w,
                                  pid=self.pid,foreground=foreground(),visible=True,box=self.bbox,
                                  sha256=hashlib.sha256(rendered.tobytes()).hexdigest())
        keys(self.w,[27],trace,pid=self.pid)
        # Only summarize the guarded client frames already used for the verdict.
        # Marker coverage distinguishes a lingering modal from a changed baseline.
        samples = []
        last = None
        def closed():
            nonlocal last
            left,center,last = difference()
            if trace:
                samples.append(dict(ms=round((time.perf_counter()-start)*1000,2),
                                    left=left,center=center,markers=markers(last)))
            return max(left,center)<.12
        start = time.perf_counter()
        try:
            until(closed,'palette did not close')
        except TimeoutError:
            if trace:
                detail = dict(baseline_markers=markers((before_side,before_mid)),open_markers=coverage,
                              open_diff=proof[:2],samples=samples)
                if last is not None:
                    # Count larger channel shifts separately without tolerating any
                    # drift in the actual exact-pixel comparison above.
                    detail['last_diff_gt2'] = [
                        float(np.mean(~near(last[0],before_side.astype(np.int32),2))),
                        float(np.mean(~near(last[1][q],before_mid[q].astype(np.int32),2)))]
                trace[-1]['palette_close'] = detail
            raise
        return proof

    def switches(self):
        root = Path(os.environ['COOP_PORTABLE_DIR'])
        data = root/'data'
        require(win.private_desktop and root.name==win.private_desktop
                and root.parent==Path(__file__).resolve().parents[2]/'.build/u4soak'
                and (root/'portable.flag').is_file() and data.resolve()==data
                and all((data/name).resolve()==data/name for name in ('settings.json','hotkeys.ini','hotkeys.effective.json')),
                'switch verification requires the active portable sandbox')

        def scroll_bottom():
            import struct
            self.guard('before move')
            target = POINT(self.x+round(450*self.scale),self.y+round(390*self.scale))
            safe(api(U,'WindowFromPoint',P,POINT)(target)==self.w,'occluded search list')
            move(target,self.w,self.pid)
            self.check_pointer(target,'after move')
            payload = struct.pack('<I4xiiiI16x',0,0,0,-1200,0x0800)
            require(inject(1,payload,40,self.w,self.pid)==1,'search scroll failed')
            time.sleep(.35)
            park = POINT(self.x+int(235*self.scale),self.y+int(46*self.scale))
            safe(api(U,'WindowFromPoint',P,POINT)(park)==self.w,'occluded parking point')
            move(park,self.w,self.pid)
            self.parked = park
            self.check_pointer(park,'after park')

        def ready(expected,action,probe=None):
            scrolled = False
            misses = 0
            def match():
                nonlocal scrolled,misses
                layout = search_switches(self.frame(),self.theme)
                if layout and layout[0]==expected:
                    return layout[1:]
                if not layout:
                    misses += 1
                    if not scrolled and misses>=5:
                        scrolled = True
                        scroll_bottom()
            try:
                return until(match,'search switch mismatch '+action+' '+str(expected))
            except TimeoutError:
                img = self.frame()
                px,py = probe if probe else (img.shape[1]-78,390)
                sys.stderr.write(f'switches({action}) timeout nav={navigation(img,self.theme)} pt=({px},{py}) row={[hex(int(v)) for v in img[py,px-22:px+23:2]]}\n')
                raise

        def save(expected,action):
            # The debounced store writes both the INI and the JSON without
            # a manual save button. Verify the host's effective bindings too.
            return until(lambda:saved_switches(data,expected),'settings not saved '+action)

        self.route(ROUTES.index('search'))
        if not search_switches(self.frame(),self.theme):
            scroll_bottom()
        all_on = (True,)*len(SEARCH_KEYS)
        points,toolbar = ready(all_on,'initial')
        require(not (data/'settings.json').exists() or saved_switches(data,all_on),
                'initial saved search switches disagree with UI')
        disabled,saved = [],[]
        for j,key in enumerate(SEARCH_KEYS):
            self.click(*points[j])
            expected = (False,)*(j+1)+all_on[j+1:]
            ready(expected,'after disabling '+key,points[j])
            disabled.append(points[j])
            saved.append(save(expected,key))
            points,toolbar = ready(expected,'after saving '+key,points[j])
        self.click(*toolbar)
        ready(all_on,'after bulk enable')
        restored = save(all_on,'bulk enable')
        points,_ = ready(all_on,'after saving bulk enable')
        self.parked = None
        return dict(disabled=disabled,enabled_count=len(points),saved=saved,restored=restored)

    def controls(self, theme, lang):
        return settings_markers(self.frame(),theme,lang)

    def appearance(self,theme,lang):
        controls = until(lambda:self.controls(self.theme,self.lang),'settings markers')
        for category in ('palette','mode','language'):
            old = self.theme.split('-')
            new = theme.split('-')
            a,b,d = controls
            if category=='palette' and old[0]!=new[0]:
                x,y = a[0]+SEGMENTS[self.lang][0][0]+20 if new[0]=='blue' else a[0]+20,a[1]
                self.theme = new[0]+'-'+old[1]
            elif category=='mode' and old[1]!=new[1]:
                x,y = b[0]+SEGMENTS[self.lang][1][0]+20 if new[1]=='dark' else b[0]+20,b[1]
                self.theme = old[0]+'-'+new[1]
            elif category=='language' and self.lang!=lang:
                x,y = d[2]-60,d[1]
                before = self.frame()
                self.click(x,y)
                area = np.s_[y+20:y+120,x-80:x+20]
                until(lambda:np.count_nonzero(before[area]!=self.frame()[area])>300,'language popup')
                # Trigger half-height + anchored offset + padding + half a row.
                y += 16+36+4+16+32*(2 if lang=='en' else 0)
                self.lang = lang
            else:
                continue
            self.click(x,y)
            controls = until(lambda:self.controls(self.theme,self.lang),'missing '+category+' transition')
        return controls

# Purpose: production host, warm GPUI and native tool scene driver
# Entry: Session.run
# Scope: validated Job descendants and the synthetic owner only
# Thread: serialized actions, OCR completion observer
# Ownership: retained process handles and fresh per-theme artifacts
# Failure: retain partial results, hard stop on unverifiable ownership
import sys

sys.dont_write_bytecode = True

import ctypes as c
from contextlib import nullcontext
import json
import os
from pathlib import Path
import re
import struct
import traceback
import subprocess
import threading
import time

import numpy as np
import picker_capture
import picker_present
import win
from win import (api,U,K,D,P,W,L,ref,check,require,until,clock,job_pids,owned_process,close,
                 windows,foreground,is_visible,post,process_status,pidof,get_times,wait,summon)
from faults import Clipboard, DEV, clip_owner
from visual import ROUTES,navigation,THEMES as PALETTE_COLORS
from fixtures import HOST,SHELL,FILES,SCENES,REVIEW_SCENES,fixture,scene_content,digest,validate,safe
from screen import (Desktop,qpc,FREQ,dpi,rect,center,keyboard,mouse,image,affinity,
                    hit,POINT,pump)

GPUI = dict(home='Co-op Tools',search='Co-op Tools · 全局秒搜',ocr='Co-op Tools · 识字工作台',
            clipboard='Co-op Tools · 剪贴板时间轴')
NATIVE = dict(host='CoopTools.Host.v1',f1='CoopTools.CaptureSnip',f3='CoopTools.Pin',
              toolbar='CoopTools.Pin.Hover',recorder='CoopTools.CaptureStudio',
              picker=DEV,toast='CoopTools_AcrylicToastHud_v1',
              scroll='CoopTools.Scroll',region='CoopTools.Ocr.Selection',inspector=DEV,
              lock='CoopTools.FileLocksmith',confirm='CoopTools_AcrylicConfirmDialog_v1',
              keycast='CoopTools.KeycastOverlay',ribbon='CoopTools.DialogRibbon',
              snap='CoopTools.Gesture.Panel')
KEYS = {'search-empty':[18,32],'f1':[112],'f3':[114],'picker':[17,18,16,67],'clipboard':[18,86]}


BINDINGS = {'search-empty':('file_search',['Alt','Space']), 'f1':('snip',['F1']),
            'f3':('pin',['F3']), 'picker':('color_picker',['Ctrl','Alt','Shift','C']),
            'clipboard':('clipboard',['Alt','V'])}


def failure(error):
    # No exception repr, locals, titles or clipboard-derived messages.
    stack = traceback.extract_tb(error.__traceback__)
    reason = str(error).lower()
    category = next((category for category,words in (
        ('focus',('focus','foreground')),('desktop',('desktop',)),
        ('clipboard',('clipboard',)),('clock',('tick','clock','lastinputinfo')),
        ('hook',('hook','observer','injection','hardware input','sendinput')),
        ('binding',('binding',)),('ownership',('identity','owner','pid','job','target')))
        if any(word in reason for word in words)),'operation')
    return dict(type=type(error).__name__,category=category,frames=[
        f'{Path(f.filename).name}:{f.lineno}:{f.name}' for f in stack])


def search_route(lines,start,end):
    # MSVC steady_clock uses QPC. Discard startup/warmup and unrelated tools.
    route = []
    for line in lines:
        m = re.fullmatch(r't_us=(\d+) tool=1 stage=(hook_message|reject|show|signaled|pipe_write|pipe_done) '
                         r'elapsed_us=\d+ status=(\d+)',line.strip())
        if m and start<=int(m[1])<=end:
            route.append(dict(stage=m[2],t_us=int(m[1]),ok=int(m[3])==0))
    return route


class FixtureClipboard(Clipboard):
    def put(self,fmt,data):
        super().put(fmt,data)
        with self.open():
            self.verify()
            require(clip_owner()==self.window,'clipboard writer changed')


def born(handle):
    times = (c.c_ulonglong*4)()
    check(get_times(handle,*(ref(times,i*8) for i in range(4))))
    return times[0]


def theme_pixels(frame,theme,dpi_value=96,origin=(0,0),route="home"):
    # Sample client DIPs. Require visual.navigation's contiguous selected
    # neutral band and 3x16 accent marker in the requested row.
    x,y = origin
    xs = x+np.floor((np.arange(202)+.5)*dpi_value/96).astype(int)
    ys = y+np.floor((np.arange(391)+.5)*dpi_value/96).astype(int)
    if min(origin)<0 or not dpi_value or xs[-1]>=frame.shape[1] or ys[-1]>=frame.shape[0]:
        return dict(matches=False)
    b,g,r = frame[np.ix_(ys,xs)][:,:,:3].astype(np.uint32).transpose(2,0,1)
    nav = navigation((r<<16)|(g<<8)|b,theme)
    return dict(matches=bool(nav and nav[0]==ROUTES.index(route)),route=route,
                home_band_y=int(nav[1]) if nav else None)


class ResultWatch:
    # A read-only observer. The shell removes each atomic result immediately after consuming it.
    def __init__(self,data):
        self.root = data/'ocr/jobs'
        self.root.mkdir(parents=True,exist_ok=True)
        self.before = set(self.root.glob('job-ocr_*'))
        self.done = threading.Event()
        self.seen = self.result = self.error = self.completed = None
        self.worker = threading.Thread(target=self.watch,daemon=True)
        self.worker.start()

    def watch(self):
        try:
            while not self.done.is_set():
                fresh = set(self.root.glob('job-ocr_*'))-self.before
                if fresh:
                    require(len(fresh)==1,'ambiguous OCR jobs')
                    folder = next(iter(fresh))
                    self.seen = folder.name
                    # Share DELETE so the shell's normal cleanup is not blocked.
                    h = api(K,'CreateFileW',P,W,D,D,P,D,D,P)(str(folder/'result.json'),0x80000000,7,None,3,0,None)
                    if h!=P(-1).value:
                        try:
                            self.completed = qpc()
                            buf,n = c.create_string_buffer(1024*1024),D()
                            check(api(K,'ReadFile',D,P,P,D,P,P)(h,buf,len(buf),ref(n),None))
                            self.result = json.loads(buf.raw[:n.value])
                            return
                        finally:
                            close(h)
                elif self.seen:
                    self.completed = qpc()
                    return
                time.sleep(.001)
        except Exception as e:
            self.error = failure(e)

    def finish(self,guard):
        try:
            limit = clock()+32
            while self.worker.is_alive() and clock()<limit:
                guard.verify()
                pump()
                time.sleep(.01)
        finally:
            self.done.set()
            self.worker.join(1)
        return self.result or {}


class Session:
    def __init__(self,run,theme,guard):
        self.runlog,self.theme = run,theme
        self.out = run.root/theme
        self.root = self.out/'portable'
        self.data = self.root/'data'
        self.procs = {}
        self.guard = guard
        self.host = self.clip = self.screen = self.child = None
        self.report = run.report['themes'][theme] = dict(scenes={},processes=[],cleanup=False)
        self.samples = self.report['scenes']

    def log(self,what,**kw):
        require(kw.setdefault('theme',self.theme)==self.theme,'event theme mismatch')
        self.runlog.event(what,**kw)

    def members(self):
        self.guard.verify()
        if self.clip:
            self.clip.verify()
        current = job_pids()
        require(os.getpid() in current,'lost nested Job')
        for pid,(h,name,t) in self.procs.items():
            require(pid in current and wait(h,0)==258 and born(h)==t,'product process lost: '+name)
        for pid in current-{os.getpid()}-self.procs.keys():
            h = check(api(K,'OpenProcess',P,D,D,D)(0x1000,False,pid))
            try:
                buf,size = c.create_unicode_buffer(32768),D(32768)
                check(api(K,'QueryFullProcessImageNameW',D,P,D,W,P)(h,0,buf,ref(size)))
                path = Path(buf.value)
                require(path.name in FILES and path.parent==self.root,'unexpected process image')
                stamp = born(h)
                require(stamp>=self.earliest,'stale process')
            finally:
                close(h)
            h = owned_process(pid,path)
            require(stamp==born(h),'PID reuse')
            self.procs[pid] = h,path.name,stamp
            self.log('process',pid=pid,created=stamp,image=path.name)
        return current

    def find(self,key,hidden=False):
        pids = self.members()
        expected = SHELL if key in GPUI else HOST
        subset = {p for p in pids if p in self.procs and self.procs[p][1]==expected}
        if expected==HOST:
            require(subset=={self.child.pid},'wrong host PID')
        else:
            require(len(subset)<=1,'ambiguous shell PID')
        found = [w for w,p,k,t in windows(subset,not hidden)
                 if (t==GPUI[key] if key in GPUI else k==NATIVE[key])]
        require(len(found)<=1,'ambiguous window '+key)
        if found:
            require(pidof(found[0]) in subset,'window PID changed')
        return found[0] if found else None

    def wait(self,seconds):
        end = clock()+seconds
        while clock()<end:
            self.guard.verify()
            self.clip.verify()
            pump()
            time.sleep(.004)

    def baseline(self):
        self.screen.inspect(self.members())
        stamp,pixels = self.screen.grab(self.screen.box)
        self.screen.inspect(self.members())
        return pixels

    def begin(self,scene,action):
        allowed = REVIEW_SCENES if self.runlog.report.get('review') else SCENES
        require(scene in allowed and scene not in self.samples,'duplicate scene')
        rec = self.samples[scene] = dict(scene=scene,action=action,ms=None)
        front = foreground()
        require(not front or pidof(front) in self.members(),'action foreground lost')
        self.log('action',scene=scene,action=action,foreground=front)
        return rec

    def save(self,rec,frame,suffix=''):
        p = self.out/(rec['scene']+suffix+'.png')
        with p.open('xb') as f:
            image(frame).save(f,format='PNG',compress_level=1)
        rec['file'+suffix] = dict(name=p.name,sha256=digest(p))

    def stable_frame(self,key,w,end,rec):
        while clock()<end:
            before = rect(w)
            x,y,r,b = before
            if 0<=x<r<=self.screen.width and 0<=y<b<=self.screen.height and min(r-x,b-y)>=16:
                sample = self.frame(key,w,before)
                if sample and clock()<end:
                    return sample
                rec['discarded_moving'] = rec.get('discarded_moving',0)+1
            else:
                self.members()
                require(w==self.find(key),'window identity changed')
                rec['discarded_bounds'] = rec.get('discarded_bounds',0)+1
            pump()
            time.sleep(.001)
        return None

    def frame(self,key,w,box=None):
        front = self.screen.inspect(self.members(),w)
        require(w==self.find(key),'window identity changed')
        if box is None:
            box = rect(w)
        elif rect(w)!=box:
            return None
        focused = key in ('home','search','ocr','f1','picker')
        require(not focused or front==w,'capture focus lost')
        a = D()
        c.set_last_error(0)
        ok = affinity(w,ref(a))
        error = 0 if ok else c.get_last_error()
        evidence = dict(hwnd=w,pid=pidof(w),rect=box,dpi=dpi(w),foreground=front,
                        visible=bool(is_visible(w)),wda=a.value if ok else None,
                        layer='GPUI' if key in GPUI else 'native')
        if key=='picker' or not ok or a.value:
            evidence['affinity_error'] = error
            return qpc(),None,evidence
        if key=='home':
            pt = POINT()
            check(api(U,'ClientToScreen',D,P,P)(w,ref(pt)))
            evidence['client_offset'] = pt.x-box[0],pt.y-box[1]
        capture_start = qpc()
        stamp,frame = self.screen.grab(box)
        evidence['capture_ms'] = (stamp-capture_start)*1000/FREQ
        after = self.screen.inspect(self.members(),w)
        require(w==self.find(key) and pidof(w)==evidence['pid'],'window identity changed')
        require(not focused or after==w,'capture focus lost')
        if rect(w)!=box or dpi(w)!=evidence['dpi']:
            return None
        return stamp,frame,evidence

    def observe(self,rec,key,start,base,settle=.24,seconds=5,suffix='',expected=None):
        rec.update(start_qpc=start,matched=False,focus_seen=False,content_seen=False,samples=0)
        previous = start
        end = clock()+seconds
        first = None
        pixels = None
        w = None
        while clock()<end:
            sample_start = qpc()
            pump()
            w = self.find(key)
            require(not expected or expected==w,'result surface changed')
            if not w:
                time.sleep(.001)
                continue
            rec.setdefault('matched_qpc',qpc())
            rec.update(matched=True,matched_hwnd=w,matched_pid=pidof(w))
            if foreground()==w:
                rec['focus_seen'] = True
            elif key in ('home','search','ocr','f1','picker'):
                if rec['focus_seen']:
                    raise RuntimeError('scene focus lost')
                time.sleep(.001)
                continue
            sample = self.stable_frame(key,w,end,rec)
            if sample is None:
                break
            stamp,pixels,e = sample
            x,y,r,b = e['rect']
            rec.update(e,samples=rec['samples']+1,sample_ms=(stamp-sample_start)*1000/FREQ,
                       sample_gap_ms=(stamp-previous)*1000/FREQ)
            previous = stamp
            if pixels is None:
                rec.update(source='WDA/identity-only' if e['wda'] else 'affinity unavailable',
                           observed_qpc=stamp)
                self.log('protected',**rec)
                return w
            ready = scene_content(rec['scene'],pixels,base[y:b,x:r],e['dpi'],PALETTE_COLORS[self.theme][0])
            rec.update(validation_ms=(qpc()-stamp)*1000/FREQ,content_seen=ready)
            if ready:
                first = pixels
                rec.update(source='screen SRCCOPY|CAPTUREBLT',first_qpc=stamp,
                           ms=(stamp-start)*1000/FREQ,first_rect=e['rect'])
                self.log('first',**rec)
                break
            time.sleep(.001)
        if first is None:
            rec.update(timeout=True,source='no verified changed content')
            if pixels is not None:
                self.save(rec,pixels,suffix+'-unverified')
            self.log('timeout',**rec)
            return w
        if settle:
            self.wait(settle)
            self.save(rec,first,'-first')
            settled = self.stable_frame(key,w,end,rec)
            if settled is None:
                rec.update(timeout=True,settle_timeout=True)
                self.log('timeout',**rec)
                return w
            stamp,pixels,e = settled
            e['settled_capture_ms'] = e.pop('capture_ms',None)
            require(pixels is not None,'protection changed')
            rec.update(e,settled_qpc=stamp)
        self.save(rec,pixels,suffix)
        if key=='home':
            rec['theme_pixels'] = theme_pixels(pixels,self.theme,e['dpi'],e['client_offset'])
        self.log('frame',**rec)
        return w

    def dismiss(self,key,w):
        if w:
            require(self.find(key)==w,'dismiss target changed')
            check(post(w,16,0,0))
            until(lambda:not self.find(key),key+' close',4)
        self.screen.focus()
        self.wait(.16)

    def binding(self,scene,rec):
        key,expected = BINDINGS[scene]
        def bound():
            pump()
            self.screen.check_anchor()
            require(self.find('host',True)==self.host and pidof(self.host)==self.child.pid,
                    'host identity lost')
            try:
                state = json.loads(safe(self.data/'hotkeys.effective.json').read_text(encoding='utf-8-sig'))
            except (FileNotFoundError,PermissionError):
                return False
            actual = state.get(key)
            require(actual in (None,[],expected),'unexpected effective binding')
            return actual==expected
        rec.update(binding=key,bound=False)
        until(bound,'effective binding unavailable',3)
        self.guard.before_search()
        require(bound(),'binding lost after hook rearm')
        rec.update(bound=True,binding_qpc=qpc(),hook_rearmed=True,anchor=self.screen.anchor,
                   host_pid=self.child.pid)
        self.log('bound',**rec)

    def open(self,scene,key,tool=None):
        require(not self.find(key),'already visible '+key)
        self.screen.focus()
        base = self.baseline()
        rec = self.begin(scene,KEYS.get(scene) or ['Summon',*tool])
        self.screen.check_anchor()
        if tool:
            start = qpc()
            summon(self.child.pid,*tool)
            rec.update(ack_qpc=qpc())
        else:
            self.binding(scene,rec)
            rec['dispatch_start_qpc'] = qpc()
            trace = rec.setdefault('gesture',{}) if scene=='picker' else None
            start = self.screen.inject(keyboard([KEYS[scene]]),self.screen.anchor,self.members(),trace)
        return self.observe(rec,key,start,base,0 if key=='ocr' else .24)

    def startup(self):
        validate(self.root,self.runlog.report['baseline'])
        for path in ('portable.flag','data/pure_offline.flag','data/search-fixture.flag'):
            require((self.root/path).read_bytes()==b'1','missing guard flag')
        event = api(K,'OpenEventW',P,D,D,W)(0x100000,0,r'Local\CoopTools.Host.v1')
        if event:
            close(event)
            raise RuntimeError('existing host')
        require(c.get_last_error()==2,'ambiguous host')
        self.clip = FixtureClipboard()
        self.screen = Desktop(self.guard,len(self.runlog.report['themes'])-1)
        self.earliest = born(-1)
        # Let the fixture reach the compositor before validating the swatch.
        for _ in range(2):
            require(c.WinDLL('dwmapi').DwmFlush()==0,'fixture composition')
        base = self.baseline()
        require(tuple(base[96,96,:3])==(193,133,35),'synthetic target RGB')
        self.report['target'] = dict(scene='target',hwnd=self.screen.target,pid=os.getpid(),
                                     anchor=self.screen.anchor,anchor_rect=rect(self.screen.anchor),
                                     dpi=dpi(self.screen.target),point=[96,96],rgb='#2385C1')
        self.save(self.report['target'],base)
        rec = self.begin('home',['CoopTools.exe'])
        env = {k:v for k,v in os.environ.items() if not k.upper().startswith(('COOP_','COOPTOOLS_','WU02_'))}
        env['COOP_HOTKEY_DIAG'] = '1'
        if self.runlog.report.get('review'):
            profile = self.root/'home'
            for leaf in ('Desktop','Documents','Downloads','roaming','local','tmp'):
                (profile/leaf).mkdir(parents=True,exist_ok=True)
            env.update(USERPROFILE=str(profile),HOME=str(profile),APPDATA=str(profile/'roaming'),
                       LOCALAPPDATA=str(profile/'local'),TEMP=str(profile/'tmp'),TMP=str(profile/'tmp'))
        self.report['host_routing'] = 'portable/data/hotkey-diag.log'
        self.picker_channel = picker_present.Channel(env,theme=self.theme)
        self.report['picker_diagnostics'] = self.picker_channel.enabled
        with (self.out/'host.log').open('xb') as log:
            start = qpc()
            self.child = subprocess.Popen([self.root/HOST],cwd=self.root,env=env,
                                          stdin=subprocess.DEVNULL,stdout=log,stderr=log)
        w = self.observe(rec,'home',start,base,.45,15)
        self.host = until(lambda:self.find('host',True),'host window')
        require(pidof(self.host)==self.child.pid,'host PID')
        require(w,'missing home')
        self.dismiss('home',w)

    def search(self):
        w = self.open('search-empty','search')
        self.samples['search-empty']['observation_end_qpc'] = qpc()
        if w and self.samples['search-empty'].get('file'):
            require(self.find('search')==w and foreground()==w,'search focus')
            base = self.baseline()
            rec = self.begin('search-results','unicode wuxsample')
            events = [struct.pack('<I4xHHI24x',1,0,ord(ch),flags) for ch in 'wuxsample' for flags in (4,6)]
            start = self.screen.inject(events,w,self.members())
            self.observe(rec,'search',start,base,.45)
        self.dismiss('search',w)

    def ocr(self,blank):
        scene = 'ocr-empty' if blank else 'ocr-loading'
        name = 'blank.png' if blank else 'table.png'
        watch = ResultWatch(self.data)
        try:
            w = self.open(scene,'ocr',(12,str(self.data/name)))
            if not w:
                self.dismiss('ocr',w)
                return
            initial = self.baseline()
            result = watch.finish(self.guard)
        finally:
            watch.done.set()
            watch.worker.join(1)
        opening = self.samples[scene]
        opening['job_completed_qpc'] = watch.completed
        if blank:
            rec = self.samples[scene] = dict(scene=scene,opening=opening,ms=None)
        else:
            opening['before_result'] = bool(watch.completed and
                    opening.get('first_qpc',watch.completed)<watch.completed)
            rec = self.begin('ocr-text','OCR job completion')
        rec.update(job_completed_qpc=watch.completed,watch_error=watch.error,
                   request_qpc=opening['start_qpc'])
        rec['result_verified'] = (result.get('error')=='no_text' if blank else
            result.get('status')=='ok' and bool(result.get('blocks')) and
            any(t in result.get('text','').upper() for t in ('ALPHA','DELTA','MODEL','OMEGA','238')))
        self.observe(rec,'ocr',opening['start_qpc'],initial,settle=0,
                     suffix='-final' if blank else '',expected=w)
        if watch.completed and rec.get('first_qpc'):
            rec['completion_to_frame_ms'] = (rec['first_qpc']-watch.completed)*1000/FREQ
        self.log('ocr-result',**rec)
        self.dismiss('ocr',w)

    def pin(self):
        img = fixture('table').resize((480,240))
        import io
        buf = io.BytesIO()
        img.save(buf,'BMP')
        self.clip.put(8,buf.getvalue()[14:])
        w = self.open('f3','f3')
        if w:
            base = self.baseline()
            rec = self.begin('f3-toolbar','hover pin')
            start = self.screen.move(*center(rect(w)),w,self.screen.anchor,self.members())
            self.observe(rec,'toolbar',start,base)
        self.dismiss('f3',w)

    def snip(self):
        s = self.screen
        w = self.open('f1','f1')
        if w:
            require(foreground()==w,'F1 focus')
            x,y = s.width//4,s.height//5
            r,b = 3*s.width//4,s.height*3//5
            s.move(x,y,w,w,self.members())
            require(hit(POINT(r,b))==w,'F1 selection occluded')
            dx,dy = int((r+.5)*65536/s.width),int((b+.5)*65536/s.height)
            self.log('drag',start=[x,y],end=[r,b])
            s.inject([mouse(2),mouse(0x8001,dx,dy),mouse(4)],w,self.members())
            self.wait(.25)
            scale = dpi(w)/96
            wide = s.width/scale >= 988
            pos = (round((x+r)/2-(457 if wide else 323 if s.width/scale >= 718 else 158)*scale),
                   round(b+(34 if wide else 33)*scale))
            base = self.baseline()
            rec = self.begin('f1-hover',['hover',*pos])
            start = s.move(*pos,w,w,self.members())
            self.observe(rec,'f1',start,base,.6,2)
            base = self.baseline()
            rec = self.begin('f1-secondary',['click',*pos])
            require(hit(POINT(*pos))==w,'F1 button occluded')
            start = s.inject([mouse(2),mouse(4)],w,self.members())
            self.observe(rec,'f1',start,base,.3,2)
        self.dismiss('f1',w)

    def picker(self):
        s = self.screen
        s.focus()
        s.move(96,96,s.target,s.anchor,self.members())
        for _ in range(2):
            before = self.clip.seq
            self.clip.put(13,'WU02\0'.encode('utf-16le'))
        increment = (self.clip.seq-before)&0xffffffff
        base = self.baseline()
        with (self.picker_channel.arm(s.target) if self.picker_channel.enabled else nullcontext()) as armed:
            w = self.open('picker','picker')
            if w:
                row = self.samples['picker']
                require(row.get('wda')==17 and row.get('pid')==self.child.pid
                        and row['foreground']==w and row['visible'],'unverified picker protection or PID')
                until(lambda:win.gui_state(w).get('capture')==w,'picker capture')
                require(s.inspect(self.members(),w)==w,'picker foreground changed')
                row['gui'] = win.gui_state(w)
                require(row['gui'].get('focus')==row['gui'].get('capture')==w,'picker focus changed')
            if w and armed:
                handle,_,created = self.procs[self.child.pid]
                picker_capture.collect(self,row,armed,handle,created)
                require(s.inspect(self.members(),w)==w,'picker foreground changed')
                self.log('picker-submission',**row)
        if w:
            self.wait(.15)
            require(not self.find('toast') and self.find('picker')==w and foreground()==w,
                    'stale toast or picker focus lost')
            gui = win.gui_state(w)
            policy = D()
            require(gui.get('focus')==gui.get('capture')==w and affinity(w,ref(policy))
                    and policy.value==17,'picker protection or focus changed before copy')
            pt = POINT()
            check(U.GetCursorPos(ref(pt)))
            require((pt.x,pt.y)==(96,96),'picker point changed')
            rec = self.begin('toast','verified picker WM_KEYDOWN Enter')
            row.update(sequence_before=self.clip.seq,sequence_increment=increment)
            start = qpc()
            color = self.clip.picked(self.child.pid,w,increment)
            row.update(copy_start_qpc=start,copy_end_qpc=qpc(),sequence_after=self.clip.seq)
            rec.update(picker_hwnd=w,copy_sequence=self.clip.seq)
            require(color=='#2385C1','synthetic swatch result mismatch')
            row.update(point=[96,96],copied=color,corroboration=picker_capture.WRITER)
            self.log('picker-copy',**row)
            self.observe(rec,'toast',start,base,.26,1.25)
        self.wait(.1)

    def finish(self):
        steps = self.report['cleanup_steps'] = {}
        errors = []
        def attempt(name,action):
            try:
                action()
                steps[name] = True
            except BaseException as error:
                steps[name] = failure(error)
                errors.append(error)

        def shutdown():
            if self.child and self.child.poll() is None:
                pid = self.child.pid
                require(pid in job_pids(),'host outside job')
                hwnd = next((h for h,p,k,t in windows({pid},False) if k==NATIVE['host']),None)
                require(hwnd and pidof(hwnd)==pid and (not self.host or hwnd==self.host),
                        'unverified shutdown target')
                check(post(hwnd,16,0,0))
                self.child.wait(8)
            if self.child:
                require(self.child.returncode==0,'host exit')

        def collect(pid,h,name,t):
            try:
                wait(h,3000)
                state = process_status(h)
                self.report['processes'].append(dict(pid=pid,image=name,creation=t,**state))
                require(state.get('exit_code')==0,'abnormal exit')
            finally:
                close(h)

        # Verify the picker while its owner HWND and PID are still available.
        if self.clip:
            attempt('clipboard',self.clip.cleanup)
        attempt('shutdown',shutdown)
        for pid,(h,name,t) in self.procs.items():
            attempt('process_'+str(pid),lambda:collect(pid,h,name,t))
        attempt('job_drained',lambda:require(job_pids()=={os.getpid()},'Job not drained'))
        if self.screen:
            attempt('targets',self.screen.close)
        search = self.samples.get('search-empty',{})
        if 'dispatch_start_qpc' in search:
            try:
                with safe(self.data/'hotkey-diag.log').open(encoding='ascii') as log:
                    search['host_route'] = search_route(log,search['dispatch_start_qpc']*10**6//FREQ,
                        search.get('observation_end_qpc',qpc())*10**6//FREQ)
            except (OSError,UnicodeError,RuntimeError):
                search['host_route'] = None
        self.report['cleanup'] = not errors
        self.log('cleanup',processes=self.report['processes'],steps=steps,ok=not errors)
        if errors:
            raise errors[0]

    def run(self):
        try:
            self.startup()
            if not self.runlog.report.get('review'):
                self.search()
                self.ocr(False)
                self.ocr(True)
                self.clip.put(13,'WU02 ALPHA 238\0'.encode('utf-16le'))
                self.wait(.2)
                self.dismiss('clipboard',self.open('clipboard','clipboard'))
            self.dismiss('recorder',self.open('recorder','recorder',(14,'show')))
            self.pin()
            self.snip()
            self.picker()
            if self.runlog.report.get('review'):
                self.wait(2.)
                self.review_huds()
        except BaseException as error:
            self.report['first_failure'] = failure(error)
            try:
                self.finish()
            except BaseException as cleanup_error:
                self.report['cleanup_failure'] = failure(cleanup_error)
            raise
        self.finish()

    def review_huds(self):
        import socket
        s = self.screen
        self.dismiss('scroll',self.open('scroll','scroll',(9,'manual 90 110 560 290')))
        # Filter the list to the synthetic loopback listener.
        with socket.socket() as listener:
            listener.bind(('127.0.0.1',0))
            listener.listen(1)
            query = ':port '+str(listener.getsockname()[1])
            self.dismiss('inspector',self.open('inspector','inspector',(30,query)))
        s.focus()
        for arg in ('mode all_keys','pos bottom_center','show'):
            summon(self.child.pid,17,arg)
        try:
            base = self.baseline()
            rec = self.begin('keycast','synthetic K')
            start = s.inject(keyboard([[75]]),s.anchor,self.members())
            self.observe(rec,'keycast',start,base,.16,2)
        finally:
            summon(self.child.pid,17,'hide')
        s.focus()
        base = self.baseline()
        rec = self.begin('region','OCR region drag')
        start = qpc()
        summon(self.child.pid,12,'region')
        w = until(lambda:self.find('region'),'OCR selection')
        require(s.inspect(self.members(),w)==w,'OCR selection focus')
        # Capture the selection before release, then cancel without submission.
        for msg,x,y in ((0x201,s.width//4,s.height//4),(0x200,3*s.width//4,3*s.height//5)):
            require(w==self.find('region'),'OCR selection lost')
            check(post(w,msg,1,x|(y<<16)))
            self.wait(.06)
        self.observe(rec,'region',start,base,.24,3,expected=w)
        self.dismiss('region',w)
        self.review_lock()
        self.review_ribbon()
        self.review_snap()

    def review_lock(self):
        import win32gui
        # Only this controller holds the new fixture. Cancel the confirmation
        # with Esc, never dispatch an unlock or force request.
        path = self.data/'review-document.tmp'
        h = api(K,'CreateFileW',P,W,D,D,P,D,D,P)(str(path),0xc0000000,0,None,1,0x80,None)
        require(h and h!=P(-1).value,'exclusive file fixture')
        try:
            base = self.baseline()
            rec = self.begin('lock','scan fixture')
            start = qpc()
            summon(self.child.pid,27,'scan '+str(path))
            panel = until(lambda:self.find('lock'),'lock window',4)
            def ready():
                button = win32gui.GetDlgItem(panel,106)
                return foreground()==panel and button and win32gui.IsWindowEnabled(button)
            until(ready,'lock owner not selected',6)
            self.observe(rec,'lock',start,base,.25,3,expected=panel)
            base = self.baseline()
            rec = self.begin('confirm','open confirmation, cancel only')
            x,y,_,_ = win32gui.GetWindowRect(win32gui.GetDlgItem(panel,106))
            require(ready() and panel==self.find('lock'),'lock panel lost')
            x,y = win32gui.ScreenToClient(panel,(x+12,y+12))
            start = qpc()
            for msg,b in ((0x201,1),(0x202,0)):
                check(post(panel,msg,b,x|(y<<16)))
            w = self.observe(rec,'confirm',start,base,.28,3)
            if w:
                require(win32gui.GetWindow(w,4)==panel and self.find('confirm')==w,'wrong modal owner')
                check(post(w,0x100,27,1))
                until(lambda:not self.find('confirm'),'confirmation cancel')
            self.dismiss('lock',panel)
        finally:
            close(h)

    def review_ribbon(self):
        import uuid
        import win32gui
        title = 'Co-op Tools · 打开文件'
        # Show runs a nested message loop. Keep the capture controller on its
        # own thread and never let it wait for a modal return before WM_CLOSE.
        def dialog(folder):
            ole = c.WinDLL('ole32')
            create = api(ole,'CoCreateInstance',c.c_long,P,P,D,P,P)
            item = api(c.WinDLL('shell32'),'SHCreateItemFromParsingName',c.c_long,W,P,P,P)
            iid = lambda value: c.create_string_buffer(uuid.UUID(value).bytes_le)
            def com(obj, index, *args):
                address = c.cast(obj,c.POINTER(c.POINTER(P)))[0][index]
                return c.WINFUNCTYPE(c.c_long,P,*args)(address)
            def succeeded(hr):
                if hr < 0:
                    raise OSError(f'file dialog HRESULT {hr & 0xffffffff:08x}')
            picker, directory = P(),P()
            succeeded(ole.CoInitializeEx(None,2))
            try:
                succeeded(create(iid('DC1C5A9C-E88A-4DDE-A5A1-60F82A20AEF7'),None,1,
                                 iid('D57C7288-D4AD-4768-BE02-9D969532D960'),ref(picker)))
                succeeded(item(str(folder),None,iid('43826D1E-E718-42EE-BC55-A1E261C37BFE'),ref(directory)))
                # No recent-documents entry, no cwd change, existing local files only.
                succeeded(com(picker,9,D)(picker,0x02001848))
                succeeded(com(picker,12,P)(picker,directory))
                succeeded(com(picker,17,W)(picker,title))
                com(picker,3,P)(picker,None)
            finally:
                for obj in (directory,picker):
                    if obj: com(obj,2)(obj)
                ole.CoUninitialize()

        def own():
            w = win32gui.FindWindow('#32770',title)
            return w if w and pidof(w)==os.getpid() else None

        for index,name in enumerate(('产品资料','设计素材','项目归档')):
            folder = self.data/'演示'/name
            folder.mkdir(parents=True)
            thread = threading.Thread(target=dialog,args=(folder,),daemon=True)
            thread.start()
            try:
                w = until(own,'private file dialog',6)
                until(lambda:foreground()==w,'file dialog focus')
                self.wait(.65)
                require(own()==foreground()==w,'private dialog changed')
                summon(self.child.pid,4,'jump '+str(folder))
                if index != 2:
                    continue
                self.wait(2)
                baseline = self.baseline()
                rec = self.begin('ribbon','ribbon on private dialog')
                start = qpc()
                require(own()==foreground()==w,'private dialog changed')
                summon(self.child.pid,4,'ribbon')
                bar = self.observe(rec,'ribbon',start,baseline,.32,4)
                if bar and rec.get('file') and not rec.get('timeout'):
                    # Keep the verified bar and the synthetic chooser's upper
                    # area together. Reject any unrelated foreground change.
                    require(own()==foreground()==w,'private dialog changed')
                    self.screen.inspect(self.members(),bar)
                    a,t,r,_ = rect(w)
                    x,y,u,v = rect(bar)
                    box = (min(a,x),min(t,y),max(r,u),max(t+round(183*dpi(w)/96),v))
                    stamp,frame = self.screen.grab(box)
                    self.screen.inspect(self.members(),bar)
                    require(own()==foreground()==w and bar==self.find('ribbon'),'lost private chooser')
                    self.save(rec,frame,'-context')
                    rec.update(context_qpc=stamp,context_rect=box)
                    self.runlog.flush()
            finally:
                w = own()
                if w:
                    check(post(w,16,0,0))
                thread.join(3)
                require(not thread.is_alive(),'file dialog did not close')
                self.screen.focus()

    def review_snap(self):
        import win32gui
        from visual import send_input
        # A separate GUI thread services Windows' modal caption drag loop.
        ready,stop = threading.Event(),threading.Event()
        owned = []
        def fixture_window():
            import win32api
            wc = win32gui.WNDCLASS()
            wc.hInstance = win32api.GetModuleHandle(None)
            wc.lpszClassName = 'CoopDragFixture'
            wc.lpfnWndProc = win32gui.DefWindowProc
            wc.hbrBackground = 6
            win32gui.RegisterClass(wc)
            w = win32gui.CreateWindowEx(0,wc.lpszClassName,'Co-op review',0x10cf0000,
                                        260,180,480,330,0,0,0,None)
            owned.append(w)
            try:
                win.set_front(w)
                api(U,'SetFocus',P,P)(w)
                ready.set()
                while not stop.wait(.004):
                    pump()
            finally:
                win32gui.DestroyWindow(w)
                win32gui.UnregisterClass(wc.lpszClassName,wc.hInstance)
        thread = threading.Thread(target=fixture_window,daemon=True)
        thread.start()
        require(ready.wait(3),'caption fixture')
        w = owned[0]
        s = self.screen
        def tagged(events):
            require(w in owned and s.inspect(self.members())==w and pidof(w)==os.getpid(),
                    'lost private drag window')
            self.guard.send(send_input,len(events),b''.join(events),40,w,os.getpid())
        try:
            summon(self.child.pid,23,'halves')
            x,y = rect(w)[:2]
            start = x+120,y+round(15*dpi(w)/96)
            require(win32gui.SendMessage(w,0x84,0,start[0]|(start[1]<<16))==2,'no caption')
            s.move(*start,w,w,self.members())
            base = self.baseline()
            rec = self.begin('snap','Shift + drag')
            shift,release = keyboard([[16]])
            stamp = qpc()
            tagged([shift,mouse(2)])
            try:
                self.wait(.12)
                tagged([mouse(0x8001,16384,32768)])
                self.wait(.16)
                self.observe(rec,'snap',stamp,base,.8,3)
            finally:
                tagged([mouse(4),release])
        finally:
            stop.set()
            thread.join(3)
            require(not thread.is_alive(),'caption fixture did not close')
            self.screen.focus()

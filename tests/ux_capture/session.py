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
from types import SimpleNamespace

import numpy as np
import picker_capture
import picker_present
import win
from win import (api,U,K,D,P,W,L,ref,check,require,until,clock,job_pids,owned_process,close,
                 windows,foreground,is_visible,post,process_status,pidof,get_times,wait,summon)
from faults import Clipboard, DEV, clip_owner, clip_opener
from visual import ROUTES,navigation,THEMES as PALETTE_COLORS
from fixtures import (HOST,SHELL,FILES,SCENES,REVIEW_SCENES,THEMES,ROOT,COLD_STAGE,WARM_STAGE,
                      COLD_ARTIFACTS,BRIDGE_PATH,CAPTURE_PROTOCOL,fixture,scene_content,digest,validate,safe)
from native_bridge import Bridge
from wait_probe import wait_enabled,collect_wait
from tsf_probe import tsf_enabled,collect_tsf,collect_failed_tsf
from point_probe import (ime_probe_mode,search_probe_enabled,parse_ime_prewarm,read_ime_prewarm,
                         read_search_trace,read_ocr_debug_log,OcrDebugger)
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
PHYSICAL_ACTIONS = {'search-empty':(1,1,1),'f1':(2,7,0),'f3':(3,10,0),'picker':(4,29,3),'clipboard':(5,20,1)}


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
    if isinstance(error,win.SummonStatusError):
        return dict(type=type(error).__name__,category='operation',summon=dict(tool=error.tool,status=error.status),
                    frames=[f'{Path(f.filename).name}:{f.lineno}:{f.name}' for f in stack])
    if getattr(error,'wu02_stage',None)=='exact-foreground-grant':
        return dict(type=type(error).__name__,category='focus',stage=error.wu02_stage,
                    winerror=error.winerror,frames=[
                    f'{Path(f.filename).name}:{f.lineno}:{f.name}' for f in stack])
    result = dict(type=type(error).__name__,category=category,frames=[
        f'{Path(f.filename).name}:{f.lineno}:{f.name}' for f in stack])
    if category=='clipboard':
        result.update(win.clipboard_failure_metadata(error))
    return result


def search_route(lines,start,end):
    # MSVC steady_clock uses QPC. Discard startup/warmup and unrelated tools.
    route = []
    for line in lines:
        m = re.fullmatch(r't_us=(\d+) tool=1 stage=(hook_message|reject|show|signaled|pipe_write|pipe_done) '
                         r'elapsed_us=\d+ status=(\d+)',line.strip())
        if m and start<=int(m[1])<=end:
            route.append(dict(stage=m[2],t_us=int(m[1]),ok=int(m[3])==0))
    return route


def physical_route(lines,scene,start,end):
    # Match only the current fixture tool and actual host event clock. A
    # registered WM_HOTKEY and low-level fallback are distinct routes.
    _,tool,_=PHYSICAL_ACTIONS[scene]
    route=[]
    for line in lines:
        m=re.fullmatch(r't_us=(\d+) tool=(\d+) stage=(message|hook_message|reject|dispatch|dispatched|show|signaled|pipe_write|pipe_done) '
                       r'elapsed_us=\d+ status=(\d+)',line.strip())
        if m and int(m[2])==tool and start<=int(m[1])<=end:
            route.append(dict(stage=m[3],t_us=int(m[1]),ok=int(m[4])==0))
    return route


class FixtureClipboard(Clipboard):
    def put(self,fmt,data,*,settle=None):
        require(fmt!=0 or settle is None,'unexpected CLEAR settle callback')
        super().put(fmt,data)
        if fmt==0:
            self.confirm_cleared_unlocked()
            return
        with (self.open() if settle is None else self.settled_readback(settle)):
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
    # Event-driven read-only observer with a zero-byte DELETE_ON_CLOSE latch for WU02 fixtures.
    class _Ov(c.Structure): _fields_ = [('Internal',P),('InternalHigh',P),('Offset',D),('OffsetHigh',D),('hEvent',P)]
    def __init__(self,data):
        self.root = data/'ocr/jobs'; self.root.mkdir(parents=True,exist_ok=True)
        self.before,self._armed,self._lock = set(self.root.glob('job-ocr_*')),threading.Event(),threading.Lock()
        self._stop_h,self.done = check(api(K,'CreateEventW',P,P,D,D,W)(None,1,0,None)),threading.Event()
        orig = self.done.set
        def _stop():
            orig()
            with self._lock: self._stop_h and api(K,'SetEvent',D,P)(self._stop_h)
        self.done.set = _stop; self.seen = self.result = self.error = self.completed = None
        self.worker = threading.Thread(target=self.watch,daemon=True); self.worker.start(); self._armed.wait(2)
    def watch(self):
        inv,ev,armed,ov = P(-1).value,None,False,self._Ov(); dh = latch = inv
        create,rdc = api(K,'CreateFileW',P,W,D,D,P,D,D,P),api(K,'ReadDirectoryChangesW',D,P,P,D,D,D,P,P,P)
        read_f,get_ov = api(K,'ReadFile',D,P,P,D,P,P),api(K,'GetOverlappedResult',D,P,P,P,D)
        try:
            latch = create(str(self.root/'.result_watch.latch'),0x40000000,5,None,2,0x04000102,None); require(latch!=inv,'open OCR watch latch')
            dh = create(str(self.root),1,7,None,3,0x42000000,None); require(dh!=inv,'open OCR jobs watch dir')
            ev = check(api(K,'CreateEventW',P,P,D,D,W)(None,1,0,None))
            buf,ov.hEvent,handles = c.create_string_buffer(65536),ev,(P*2)(ev,self._stop_h)
            def arm(): api(K,'ResetEvent',D,P)(ev); ov.Internal = ov.InternalHigh = 0; check(rdc(dh,buf,len(buf),1,0x13,None,ref(ov),None))
            arm(); armed = True; self._armed.set()
            while not self.done.is_set():
                fresh = set(self.root.glob('job-ocr_*'))-self.before
                if fresh:
                    require(len(fresh)==1,'ambiguous OCR jobs'); folder = next(iter(fresh)); self.seen = folder.name
                    for _ in range(12):
                        h = create(str(folder/'result.json'),0x80000000,7,None,3,0,None)
                        if h!=inv:
                            try:
                                self.completed,chunks,rb,n = qpc(),[],c.create_string_buffer(65536),D()
                                while check(read_f(h,rb,len(rb),ref(n),None)) and n.value: chunks.append(rb.raw[:n.value])
                                if chunks: self.result = json.loads(b''.join(chunks)); return
                            finally: close(h)
                        elif c.get_last_error()!=32: break
                        time.sleep(.0005)
                elif self.seen: self.completed = qpc(); return
                res = api(K,'WaitForMultipleObjects',D,D,P,D,D)(2,handles,0,0xffffffff)
                if res==1 or self.done.is_set(): return
                require(res==0,'OCR watch wait failed'); check(get_ov(dh,ref(ov),ref(D()),0)); armed = False; arm(); armed = True
        except Exception as e: self.error = failure(e)
        finally:
            self._armed.set()
            if dh!=inv: armed and (api(K,'CancelIoEx',D,P,P)(dh,ref(ov)),get_ov(dh,ref(ov),ref(D()),1)); close(dh)
            with self._lock: stop_h,self._stop_h = self._stop_h,None
            for h in (ev,latch,stop_h): h and h!=inv and close(h)
    def finish(self,guard):
        try:
            limit = clock()+32
            while self.worker.is_alive() and clock()<limit: guard.verify(); pump(); time.sleep(.01)
        finally: self.done.set(); self.worker.join(1)
        return self.result or {}


class Session:
    def __init__(self,run,theme,guard,phase=None):
        self.runlog,self.theme = run,theme
        self.phase=phase
        self.out = run.root/theme
        self.root = self.out/(COLD_STAGE if phase=='cold' else WARM_STAGE)
        self.data = self.root/'data'
        self.procs = {}
        self.retired_guards = {}
        self.guard = guard
        self.host = self.clip = self.screen = self.child = self.bridge = None
        if phase=='cold':
            require(theme not in run.report['themes'],'duplicate cold cohort')
            self.group=run.report['themes'][theme]=dict(scenes={},processes=[],cleanup=False)
            self.report=self.group['cold_home']=dict(stage=COLD_STAGE,processes=[],cleanup=False)
            self.out=self.out/COLD_ARTIFACTS
            self.out.mkdir()
        elif phase=='warm':
            self.group=self.report=run.report['themes'][theme]
            require(self.group['cold_home']['cleanup'] is True and set(self.group['scenes'])=={'home'}
                    and not self.group['processes'],'warm phase requires independently drained cold cohort')
            self.warm=self.group['warm_verifier']=dict(stage=WARM_STAGE,protocol=1)
        else:
            self.group=self.report=run.report['themes'][theme]=dict(scenes={},processes=[],cleanup=False)
        self.samples=self.group['scenes']

    def log(self,what,**kw):
        require(kw.setdefault('theme',self.theme)==self.theme,'event theme mismatch')
        self.runlog.event(what,**kw)

    def members(self):
        self.guard.verify()
        if self.clip:
            self.clip.verify()
        # The key-release helper is deliberately prewarmed, then exits on
        # TrimMemory when all held-key masks are empty. No visual product may
        # disappear early, and only an already-verified retained guard may retire.
        for retry in range(2):
            current = job_pids()
            require(os.getpid() in current,'lost nested Job')
            retiring = []
            recheck = False
            for pid,(h,name,t) in self.procs.items():
                state = wait(h,0)
                require(born(h)==t,'product process birth changed: '+name)
                if pid in self.retired_guards:
                    require(name=='CoopTools_KeyGuard.exe' and pid not in current and state==0
                            and api(K,'GetProcessId',D,P)(h)==pid,'retired guard identity or PID changed')
                    continue
                if pid in current and state==258:
                    continue
                require(name=='CoopTools_KeyGuard.exe' and state==0
                        and api(K,'GetProcessId',D,P)(h)==pid,'product process lost: '+name)
                if pid in current:
                    # A Job snapshot may have preceded the signaled exit. Re-read
                    # once and validate every member again, never return a dead PID.
                    require(retry==0,'exited guard still in Job')
                    recheck = True
                    break
                proof = process_status(h)
                exited = proof.get('exit_time_ns')
                require(proof.get('running') is False and type(proof.get('exit_code')) is int
                        and proof['exit_code']==0 and proof.get('exit_hex')=='0x00000000'
                        and type(exited) is int and exited>0
                        and exited>=(t-116444736000000000)*100,'abnormal or unverified guard exit')
                stamp = qpc()
                require(type(stamp) is int and stamp>0,'missing guard retirement clock')
                retiring.append((pid,dict(pid=pid,image=name,creation=t,**proof,
                                          retired_while_running=True,retired_qpc=stamp)))
            if not recheck:
                break
            self.guard.verify()
            if self.clip:
                self.clip.verify()
        bridge=getattr(self,'bridge',None)
        bridge_pids=set()
        if bridge:
            bridge.verify()
            require(bridge.pid in current and bridge.pid not in self.procs,'lost retained native bridge membership')
            bridge_pids={bridge.pid}
        for pid in current-{os.getpid()}-self.procs.keys()-bridge_pids:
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
            try:
                require(stamp==born(h),'PID reuse')
            except BaseException:
                close(h)
                raise
            self.procs[pid] = h,path.name,stamp
            self.log('process',pid=pid,created=stamp,image=path.name)
        for pid,proof in retiring:
            # Keep the original handle and PID reserved until final collection.
            # In particular a reappearing retired PID is never a new product.
            self.retired_guards[pid] = proof
            self.log('process-retired',**proof)
        return current

    def find(self,key,hidden=False):
        pids = self.members()
        expected = SHELL if key in GPUI else HOST
        subset = {p for p in pids if p in self.procs and self.procs[p][1]==expected}
        if expected==HOST:
            require(subset=={self.child.pid},'wrong host PID')
        else:
            require(len(subset)<=1,'ambiguous shell PID')
        search_point=key=='search' and getattr(self,'point_empty_proof',False)
        found = [w for w,p,k,t in windows(subset,not hidden)
                 if (t==GPUI[key] if key in GPUI else k==NATIVE[key]) and (not search_point or k=='Zed::Window')]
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

    def rejected_clipboard_reader(self, opener, pid):
        # Failure-only metadata. Never inspect a foreign process/window or
        # clipboard data. Retained product readers are still rejected here.
        if pid==0:
            return 'lookup-unavailable'
        try:
            known = self.procs.get(pid)
            bridge = self.bridge
            if known and known[1]==SHELL:
                handle,_,birth = known
                label = 'owned-shell'
            elif bridge and pid==bridge.pid and bridge.handle:
                handle,birth = bridge.handle,bridge.birth
                label = 'owned-bridge'
            else:
                return 'unknown-or-external'
            if (win.verify_child(handle,pid)==birth and wait(handle,0)==258
                    and clip_opener()==opener and pidof(opener)==pid):
                return label
        except Exception:
            # The original rejection must always survive a diagnostic error.
            pass
        return 'unknown-or-external'

    def settle_clipboard_readback(self, checkpoint):
        # Guard the synthetic writer's original lease throughout setup, before
        # starting any action clock. No OpenClipboard polling or data reads.
        # Only the current, completed put_private publication has a calibrated
        # marked payload. Live product history ingestion retains strict refusal.
        delta=getattr(self.clip,'_private_delta',None)
        private=type(delta) is int and delta>0
        def sample(opener,pending):
            return win.clipboard_reader_sample(opener,self.child,self.members,self.procs,HOST,
                                               self.rejected_clipboard_reader,clip_opener,
                                               checkpoint=checkpoint if private else None,pending=pending)
        count,released=win.settle_fixture_readers(checkpoint,self.guard.verify,sample,clip_opener,clock,pump,time.sleep)
        self.log('clipboard-readback-settle',owned_readers=count,transient_releases=released)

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

    def point_focus_side(self,w,pid):
        # Bracket an OS snapshot on the verified shell thread. Only report target
        # comparisons, never foreign HWNDs, PIDs, window titles, or content.
        begin=qpc()
        expected=self.warm['shell_gui']['tid']
        require(pidof(w)==pid==self.warm['shell_pid'] and self.procs[pid][1:]==(SHELL,self.warm['shell_birth']),
                'point keyboard target identity changed')
        before=foreground()==w
        state=win.gui_state(w)
        after=foreground()==w
        return dict(begin_qpc=begin,end_qpc=qpc(),thread=expected if state.get('thread')==expected else 0,
                    foreground_is_target=before and after,gui_query_ok='error' not in state,
                    active_is_target=state.get('active')==w,focus_is_target=state.get('focus')==w)

    def frame(self,key,w,box=None):
        front = self.screen.inspect(self.members(),w)
        require(w==self.find(key),'window identity changed')
        if box is None:
            box = rect(w)
        elif rect(w)!=box:
            return None
        focused = key in ('home','search','ocr','f1','picker','region')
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
        point_focus=key=='search' and getattr(self,'point_empty_proof',False)
        if point_focus:
            # The original grab and its GDI completion clock are unchanged.
            sample=dict(hwnd=w,pid=evidence['pid'],birth=self.warm['shell_birth'],
                        before=self.point_focus_side(w,evidence['pid']))
        capture_start = qpc()
        stamp,frame = self.screen.grab(box)
        if point_focus:
            sample['after']=self.point_focus_side(w,evidence['pid'])
            evidence['point_focus_sample']=sample
        evidence['capture_ms'] = (stamp-capture_start)*1000/FREQ
        after = self.screen.inspect(self.members(),w)
        require(w==self.find(key) and pidof(w)==evidence['pid'],'window identity changed')
        require(not focused or after==w,'capture focus lost')
        if rect(w)!=box or dpi(w)!=evidence['dpi']:
            return None
        return stamp,frame,evidence

    def observe(self,rec,key,start,base,settle=.24,seconds=5,suffix='',expected=None):
        rec.update(start_qpc=start,matched=False,focus_seen=False,content_seen=False,samples=0)
        # Read-only diagnostics. A bounded aggregate for each stage, with no
        # per-iteration logging, foreign HWND details or change to the sample clock.
        trace = rec['observer_qpc'] = dict(entry=qpc(),iterations=0,unmatched=0,
            unfocused=0,first_foreground_qpc=None,phases={})
        def measured(stage,fn,*args):
            begin = qpc()
            try:
                return fn(*args)
            except BaseException:
                trace['failed_phase'] = stage  # static label only, never exception data
                raise
            finally:
                end = qpc()
                row = trace['phases'].get(stage)
                if row is None:
                    row = trace['phases'][stage] = dict(count=0,total_ticks=0,
                        begin=begin,end=end,iteration=trace['iterations'])
                row['count'] += 1
                row['total_ticks'] += end-begin
                if end-begin>row['end']-row['begin']:
                    row.update(begin=begin,end=end,iteration=trace['iterations'])
        previous = start
        end = clock()+seconds
        first = None
        pixels = None
        w = None
        while clock()<end:
            sample_start = qpc()
            trace['iterations'] += 1
            measured('pump',pump)
            w = measured('find',self.find,key)
            require(not expected or expected==w,'result surface changed')
            if not w:
                trace['unmatched'] += 1
                measured('sleep',time.sleep,.001)
                continue
            rec.setdefault('matched_qpc',qpc())
            rec.update(matched=True,matched_hwnd=w,matched_pid=pidof(w))
            if measured('foreground',foreground)==w:
                if not rec['focus_seen']:
                    trace['first_foreground_qpc'] = qpc()
                rec['focus_seen'] = True
            elif key in ('home','search','ocr','f1','picker','region'):
                if rec['focus_seen']:
                    raise RuntimeError('scene focus lost')
                trace['unfocused'] += 1
                measured('sleep',time.sleep,.001)
                continue
            sample = measured('stable_frame',self.stable_frame,key,w,end,rec)
            if sample is None:
                break
            stamp,pixels,e = sample
            focus_sample=e.pop('point_focus_sample',None)
            x,y,r,b = e['rect']
            rec.update(e,samples=rec['samples']+1,sample_ms=(stamp-sample_start)*1000/FREQ,
                       sample_gap_ms=(stamp-previous)*1000/FREQ)
            previous = stamp
            if pixels is None:
                rec.update(source='WDA/identity-only' if e['wda'] else 'affinity unavailable',
                           observed_qpc=stamp)
                self.log('protected',**rec)
                return w
            ready = measured('validate',scene_content,rec['scene'],pixels,base[y:b,x:r],
                             e['dpi'],PALETTE_COLORS[self.theme][0])
            rec.update(validation_ms=(qpc()-stamp)*1000/FREQ,content_seen=ready)
            if ready:
                # Never retry a pixel-valid first frame to obtain better keyboard timing.
                if focus_sample is not None:
                    rec['first_search_focus']=focus_sample
                first = pixels
                rec.update(source='screen SRCCOPY|CAPTUREBLT',first_qpc=stamp,
                           ms=(stamp-start)*1000/FREQ,first_rect=e['rect'])
                self.log('first',**rec)
                break
            measured('sleep',time.sleep,.001)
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
            e.pop('point_focus_sample',None) # settled focus cannot replace first-frame evidence
            e['settled_capture_ms'] = e.pop('capture_ms',None)
            require(pixels is not None,'protection changed')
            rec.update(e,settled_qpc=stamp)
            if key=='region':
                x,y,r,b = e['rect']
                ready = scene_content(rec['scene'],pixels,base[y:b,x:r],e['dpi'],PALETTE_COLORS[self.theme][0])
                rec['settled_content_seen'] = ready
                if not ready:
                    rec.update(timeout=True,source='no verified settled content')
                    self.save(rec,pixels,suffix+'-unverified')
                    self.log('timeout',**rec)
                    return w
                self.save(rec,base,'-base')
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
        bridge=getattr(self,'bridge',None)
        def product_handoff(mode):
            proof=bridge.handoff(mode)
            rec['foreground_handoff']=proof
            self.log('foreground-handoff',scene=scene,phase=self.phase,**proof)
            require(proof['status'] in (0,1),'Windows rejected exact product foreground handoff')
        if tool:
            if bridge and key=='ocr' and tool[0]==12:
                product_handoff(2)
            start = qpc()
            summon(self.child.pid,*tool)
            rec.update(ack_qpc=qpc())
        else:
            self.binding(scene,rec)
            rec['dispatch_start_qpc'] = qpc()
            bridge=getattr(self,'bridge',None)
            trace = rec.setdefault('gesture',{}) if scene=='picker' or bridge else None
            if bridge:
                action,_,_=PHYSICAL_ACTIONS[scene]
                shell=bridge.identity[2]
                search=(shell,self.procs[shell][0],self.warm['shell_birth'],self.warm['shell_gui']['tid'],GPUI['search']) if action==1 else None
                start=self.screen.inject_physical(action,self.screen.anchor,self.members(),bridge,trace,search)
                if action==1:
                    product_handoff(1)
            else:
                start = self.screen.inject(keyboard([KEYS[scene]]),self.screen.anchor,self.members(),trace)
        result=self.observe(rec,key,start,base,0 if key=='ocr' else .24)
        if not tool and getattr(self,'bridge',None):
            rec['observation_end_qpc']=qpc()
        if scene in ('search-empty','ocr-loading') and hasattr(self,'point_bases'):
            self.point_bases[scene]=base
        return result

    def wait_warm_shell_gui(self,pid,birth):
        from native_bridge import warm_shell_observation
        # GPUI opens a (hidden) actual home window even in --start-hidden mode
        # before reading show events. Do not wait for warm fixture scenes,
        # make anything visible, or add preparation to the cold cohort.
        begin=qpc()
        missing=0
        def probe():
            nonlocal missing
            win.private_input()
            require(pid in self.members() and self.procs[pid][1:]==(SHELL,birth),
                    'retained warm shell lost before GUI readiness')
            for hwnd,owner,cls,_ in windows({pid},False):
                if cls!='Zed::Window': continue
                actual=D()
                tid=check(win.window_pid(hwnd,ref(actual)))
                thread=check(api(K,'OpenThread',P,D,D,D)(0x100800,False,tid))
                try:
                    same=api(K,'GetProcessIdOfThread',D,P)(thread)
                    desk=win.desktop_name(api(U,'GetThreadDesktop',P,D)(tid))
                    state=win.gui_state(hwnd)
                    handle=self.procs[pid][0]
                    require(actual.value==owner and pidof(hwnd)==pid and wait(thread,0)==258 and
                            wait(handle,0)==258,'warm shell GUI handle changed')
                    row=(hwnd,owner,cls,tid,bool(is_visible(hwnd)),same,born(handle),desk,
                         state.get('thread')==tid and 'error' not in state)
                    proof=warm_shell_observation(pid,birth,win.private_desktop,[row])
                    proof.update(probe_qpc=begin,observed_qpc=qpc(),empty_samples=missing)
                    return proof
                finally:
                    close(thread)
            missing+=1
            return None
        return until(probe,'warm shell GUI queue on the private desktop',12.)

    def startup(self):
        validate(self.root,self.runlog.report['baseline'])
        phase=getattr(self,'phase',None)
        if phase:
            self.guard.verify()
            require(job_pids()=={os.getpid()},'stage requires independently drained Job')
            require(safe(self.data/'hotkeys.ini').read_text(encoding='ascii')=='[color_picker]\nmods=7\nkey=67\n',
                    'staged hotkey fixture differs')
            (self.warm if phase=='warm' else self.report)['stage_verified_qpc']=qpc()
        for path in ('portable.flag','data/pure_offline.flag','data/search-fixture.flag'):
            require((self.root/path).read_bytes()==b'1','missing guard flag')
        event = api(K,'OpenEventW',P,D,D,W)(0x100000,0,r'Local\CoopTools.Host.v1')
        if event:
            close(event)
            raise RuntimeError('existing host')
        require(c.get_last_error()==2,'ambiguous host')
        self.clip = FixtureClipboard()
        anchor_trace=[] if phase in ('cold','warm') and self.runlog.report.get('diagnostic_point')=='search-empty' else None
        self.screen = Desktop(self.guard,len(self.runlog.report['themes'])-1,startup_qpc=anchor_trace)
        if anchor_trace is not None:
            self.log('controller-window-setup',phase=phase,calls=anchor_trace)
        self.earliest = born(-1)
        # Let the fixture reach the compositor before validating the swatch.
        for _ in range(2):
            require(c.WinDLL('dwmapi').DwmFlush()==0,'fixture composition')
        base = self.baseline()
        require(tuple(base[96,96,:3])==(193,133,35),'synthetic target RGB')
        def target(frame):
            self.report['target'] = dict(scene='target',hwnd=self.screen.target,pid=os.getpid(),
                                         anchor=self.screen.anchor,anchor_rect=rect(self.screen.anchor),
                                         dpi=dpi(self.screen.target),point=[96,96],rgb='#2385C1')
            if phase:
                self.report['target']['anchor_pid']=self.screen.anchor_pid
            self.save(self.report['target'],frame)
        env = {k:v for k,v in os.environ.items() if not k.upper().startswith(('COOP_','COOPTOOLS_','WU02_'))}
        env['COOP_HOTKEY_DIAG'] = '1'
        run_report = self.runlog.report
        if phase=='cold':
            env['COOP_GPUI_ENTRY_RECEIPT']='1'
            if (run_report.get('diagnostic_theme')==self.theme and run_report.get('release_pass') is False
                    and run_report.get('review') is False):
                env['COOP_GPUI_STARTUP_TRACE']='1'
        ime_mode=ime_probe_mode(run_report,phase,self.theme) if 'diagnostic_ime_probe' in run_report else None
        if ime_mode:
            env['COOP_WU02_IME_PROBE']=ime_mode
            if os.environ.get('WU02_IME_NATIVE_RUN') and phase=='warm':
                diagnostic_path=str(ROOT/'tests'/'ime_probe')
                if diagnostic_path not in sys.path:sys.path.insert(0,diagnostic_path)
                import c19_live
                require(c19_live.authorized(run_report,phase,self.theme),'invalid explicit native IME scope')
                import c33_edit
                c33_edit.exercise(self)
                self.ime_native=c19_live
                env['COOP_WU02_IME_COMPOSE']='1'
        if tsf_enabled(run_report,phase,self.theme):
            env['COOP_WU02_TSF_PROBE']='1'
        if wait_enabled(run_report,phase,self.theme):
            env['COOP_WU02_WAIT_PROBE']='1'
        if 'diagnostic_search_probe' in run_report and search_probe_enabled(run_report,phase,self.theme):
            env['COOP_WU02_SEARCH_PROBE']='1'
        if (phase=='warm' and self.theme in THEMES and run_report.get('diagnostic_theme')==self.theme
                and run_report.get('review') is False and run_report.get('release_pass') is False):
            # Only this opt-in diagnostic cohort incurs lifecycle file writes.
            if run_report.get('diagnostic_point') in ('search-empty','search-results','ocr-first','ocr-after-search'):
                env['COOP_WU02_FOCUS_PROBE']='1'
            else:
                env['COOP_GPUI_PANIC_TRACE']='1'
                env['COOP_WU02_OCR_TRACE']='1'
        if self.runlog.report.get('review'):
            profile = self.root/'home'
            for leaf in ('Desktop','Documents','Downloads','roaming','local','tmp'):
                (profile/leaf).mkdir(parents=True,exist_ok=True)
            env.update(USERPROFILE=str(profile),HOME=str(profile),APPDATA=str(profile/'roaming'),
                       LOCALAPPDATA=str(profile/'local'),TEMP=str(profile/'tmp'),TMP=str(profile/'tmp'))
        self.report['host_routing'] = self.root.name+'/data/hotkey-diag.log'
        self.picker_channel = picker_present.Channel(env,theme=self.theme)
        self.report['picker_diagnostics'] = self.picker_channel.enabled
        if phase=='warm':
            self.screen.check_anchor()
            self.bridge=Bridge(ROOT/BRIDGE_PATH,self.root,self.runlog.report['id'],self.theme,
                               win.private_desktop,env,self.guard,self.screen,
                               lambda t,row:self.warm.update(gui_ready_qpc=t,anchor_activation=row))
            self.warm.update(bridge_path=BRIDGE_PATH,bridge_sha256=self.bridge.sha256,
                             bridge_size=self.bridge.size,bridge_pid=self.bridge.pid,
                             bridge_birth=self.bridge.birth,bridge_launch_qpc=self.bridge.launch_qpc,
                             exact_grant_qpc=self.bridge.grant_qpc)
            bridge_pid,host_pid,shell_pid,anchor=self.bridge.hello()
            _,host_birth,shell_birth=self.bridge.births
            if env.get('COOP_GPUI_PANIC_TRACE')=='1':
                self.warm['expected_lifecycle_log']=f'{self.root.name}/gpui-lifecycle-{shell_pid}.log'
            self.child=SimpleNamespace(pid=host_pid)
            pids=self.members()
            require({bridge_pid,host_pid,shell_pid}<=pids
                    and self.procs[host_pid][1:]==(HOST,host_birth)
                    and self.procs[shell_pid][1:]==(SHELL,shell_birth)
                    and self.bridge.bounds==self.screen.focus_box,'native warm identity differs from retained products')
            self.host=until(lambda:self.find('host',True),'warm host window')
            require(pidof(self.host)==host_pid and not self.find('home'),'warm home must not be shown or scored')
            self.screen.attach_native_anchor(anchor,bridge_pid,self.bridge.focus)
            gui=self.wait_warm_shell_gui(shell_pid,shell_birth)
            self.warm['shell_gui']=gui
            self.log('warm-shell-gui',phase='warm',**gui)
            base=self.baseline()
            require(tuple(base[96,96,:3])==(193,133,35),'synthetic warm target RGB')
            target(base)
            if ime_mode:
                marker=qpc()
                self.warm['ime_prewarm_check']=dict(path=WARM_STAGE+'/ime-prewarm.qpc',observed_qpc=marker,
                                                   status='missing-or-invalid')
                # Existing warm boundary only. Missing/failed restoration is
                # diagnostic failure and must not send a product gesture.
                proof=read_ime_prewarm(self.root/'ime-prewarm.qpc',ime_mode,FREQ,self.bridge.grant_qpc,marker)
                self.warm['ime_prewarm_check']['status']='verified'
                self.warm['ime_prewarm']=proof
                self.log('warm-ime-prewarm',phase='warm',observed_qpc=marker,**proof)
            self.warm.update(host_pid=host_pid,shell_pid=shell_pid,host_birth=host_birth,shell_birth=shell_birth,
                             anchor_hwnd=anchor,anchor_rect=self.bridge.bounds,ready_qpc=qpc())
            self.log('warm-ready',**self.warm)
            return
        target(base)
        rec=self.begin('home',['CoopTools.exe'])
        with (self.out/'host.log').open('xb') as log:
            if phase=='cold':
                self.report['launch_unix_ns']=time.time_ns()
            start = qpc()
            if phase=='cold':
                self.report['launch_qpc']=start
            self.child = subprocess.Popen([self.root/HOST],cwd=self.root,env=env,
                                          stdin=subprocess.DEVNULL,stdout=log,stderr=log)
        w = self.observe(rec,'home',start,base,.45,15)
        self.host = until(lambda:self.find('host',True),'host window')
        require(pidof(self.host)==self.child.pid,'host PID')
        require(w,'missing home')
        if phase=='cold':
            shell_pid=pidof(w)
            require(self.procs[shell_pid][1]==SHELL and self.procs[self.child.pid][1]==HOST,
                    'cold home process mismatch')
            self.report.update(host_pid=self.child.pid,shell_pid=shell_pid)
            from gates import cold_start
            self.report['cold_start']=cold_start.build(self.root,shell_pid,self.procs[shell_pid][2],
                rec['start_qpc'],rec['first_qpc'],FREQ)
        self.dismiss('home',w)

    def search(self,*,results=True,point=False):
        w = self.open('search-empty','search')
        self.samples['search-empty']['observation_end_qpc'] = qpc()
        if results and w and self.samples['search-empty'].get('file'):
            require(self.find('search')==w and foreground()==w,'search focus')
            base = self.baseline()
            rec = self.begin('search-results','unicode wuxsample')
            rec['gesture']={}
            rec['unicode_call_entry_qpc']=qpc()
            start = self.screen.inject_wu02_unicode(w,self.members(),rec['gesture'])
            self.observe(rec,'search',start,base,.45)
            if point:
                self.point_bases['search-results']=base
        if getattr(self,'ime_native',None):
            require(point and not results and w and self.samples['search-empty'].get('file'),'unverified native IME search target')
            self.ime_native.exercise(self,w)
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
        if hasattr(self,'point_bases'):
            self.point_bases[rec['scene']]=initial
        if getattr(self,'_ocr_debugger',None) is not None:
            rec.update(watched_job=watch.seen,ocr_outcome=result.get('error' if blank else 'status'))
        if watch.completed and rec.get('first_qpc'):
            rec['completion_to_frame_ms'] = (rec['first_qpc']-watch.completed)*1000/FREQ
        self.log('ocr-result',**rec)
        self.dismiss('ocr',w)

    def pin(self):
        img = fixture('table').resize((480,240))
        import io
        buf = io.BytesIO()
        img.save(buf,'BMP')
        self.clip.put_private(8,buf.getvalue()[14:],settle=self.settle_clipboard_readback)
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
            increment=self.clip.put_private(13,'WU02\0'.encode('utf-16le'),settle=self.settle_clipboard_readback)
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
            bridge=getattr(self,'bridge',None)
            if bridge:
                try:
                    bridge.finish()
                finally:
                    if hasattr(bridge,'exit_proof'):
                        self.warm['bridge_exit']=bridge.exit_proof
                return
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
                row = dict(pid=pid,image=name,creation=t,**state)
                retired = self.retired_guards.get(pid)
                if retired:
                    row.update(retired_while_running=True,retired_qpc=retired['retired_qpc'])
                self.report['processes'].append(row)
                if retired:
                    require(name=='CoopTools_KeyGuard.exe' and born(h)==t
                            and api(K,'GetProcessId',D,P)(h)==pid and row==retired,
                            'retired guard proof changed')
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
        phase=getattr(self,'phase',None)
        if phase=='warm':
            # HotkeyDiag has drained after the retained host exits. Record its
            # actual file hash and each fixed tool's fresh route; a registered
            # route may legitimately have zero low-level bitmap bits.
            try:
                route_file=safe(self.data/'hotkey-diag.log')
                self.report['host_routing_sha256']=digest(route_file)
                lines=route_file.read_text(encoding='ascii').splitlines()
                for name in PHYSICAL_ACTIONS:
                    row=self.samples.get(name,{})
                    if row.get('gesture',{}).get('physical_receipt') and row.get('observation_end_qpc'):
                        row['host_route']=physical_route(lines,name,row['start_qpc']*10**6//FREQ,
                                                         row['observation_end_qpc']*10**6//FREQ)
            except (OSError,UnicodeError,RuntimeError):
                self.report['host_routing_sha256']=None
        if phase:
            attempt('stage_final',lambda:validate(self.root,self.runlog.report['baseline']))
            attempt('guard_final',self.guard.verify)
        self.report['cleanup'] = not errors
        if not errors and phase=='cold':
            self.report.update(completed_qpc=qpc(),completed_unix_ns=time.time_ns())
        elif not errors and phase=='warm':
            self.warm['completed_qpc']=qpc()
        self.log('cleanup',processes=self.report['processes'],steps=steps,ok=not errors)
        if errors:
            raise errors[0]

    def run_cold(self):
        require(self.phase=='cold','invalid cold phase')
        try:
            self.startup()
        except BaseException as error:
            self.report['first_failure']=failure(error)
            try:
                self.finish()
            except BaseException as cleanup_error:
                self.report['cleanup_failure']=failure(cleanup_error)
            raise
        self.finish()

    def make_ocr_debugger(self):
        require(self.phase=='warm' and self.runlog.report.get('diagnostic_point')=='ocr-after-search'
                and self.runlog.report.get('review') is False and self.runlog.report.get('release_pass') is False
                and self.runlog.report.get('diagnostic_theme')==self.theme,'invalid exact host debug scope')
        self.guard.verify()
        self.screen.check_anchor()
        win.private_input()
        pid=self.warm['host_pid']; creation=self.warm['host_birth']
        require(pid==self.child.pid and pid in self.members() and win.job and pid in job_pids(),
                'host outside exact retained Job')
        handle,name,identity=self.procs[pid]
        require(name==HOST and identity==creation==born(handle) and win.verify_child(handle,pid)==identity,
                'retained host identity differs')
        observer=OcrDebugger(self,handle,pid,creation)
        self._ocr_debugger=observer # retain native library even when detaching fails
        return observer

    def run_ocr_debug_point(self):
        observer=self.make_ocr_debugger()
        primary=False
        try:
            observer.start()
            self.search(results=True,point=True)
            self.ocr(False)
            self.ocr(True)
        except BaseException:
            primary=True
            raise
        finally:
            try:
                observer.stop()
            except BaseException as error:
                self.warm['ocr_debugger_stop_failure']=failure(error)
                if not primary:
                    raise

    def run_point(self,point):
        r=self.runlog.report
        require(self.phase=='warm' and r.get('diagnostic_point')==point and point in ('search-empty','search-results','ocr-first','ocr-after-search')
                and r.get('review') is False and r.get('release_pass') is False and r.get('diagnostic_theme')==self.theme,
                'invalid live point phase or scope')
        self.point_bases={}
        self.point_empty_proof=point=='search-empty'
        try:
            self.startup()
            if point=='ocr-first':
                self.ocr(False)
            elif point=='ocr-after-search':
                self.run_ocr_debug_point()
            else:
                self.search(results=point=='search-results',point=True)
            for name,base in self.point_bases.items():
                row=self.samples[name]
                if 'first_rect' in row:
                    x,y,right,bottom=row['first_rect']
                    self.save(row,base[y:bottom,x:right],'-point-baseline')
            self.point_bases.clear()
            if tsf_enabled(r,self.phase,self.theme):
                collect_tsf(self)
            if wait_enabled(r,self.phase,self.theme):
                collect_wait(self)
            collect_search='diagnostic_search_probe' in r and search_probe_enabled(r,self.phase,self.theme)
        except BaseException as error:
            self.report['first_failure']=failure(error)
            try:
                self.finish()
            except BaseException as cleanup_error:
                self.report['cleanup_failure']=failure(cleanup_error)
            if tsf_enabled(r,self.phase,self.theme):
                collect_failed_tsf(self) # Read a bounded staged prefix only; never masks the original error.
            raise
        self.finish()
        if getattr(self,'ime_native',None):
            self.ime_native.after_drain(self)
        if collect_search:
            # Retained windows may flush their ring only on orderly teardown.
            # No writer remains after verified Job drain. Use the actual
            # completion QPC, not an extra wait or an extended clock bound.
            try:
                self.warm['search_input_trace']=read_search_trace(self.root/'search-input.qpc',FREQ,
                    self.warm['ready_qpc'],self.warm['completed_qpc'])
            except BaseException as error:
                self.report['first_failure']=failure(error)
                raise

    def run(self):
        try:
            self.startup()
            if not self.runlog.report.get('review'):
                self.search()
                self.ocr(False)
                self.ocr(True)
                # This one sample exercises real product history. Exclusion would silently show an empty panel.
                self.clip.put(13,'WU02 ALPHA 238\0'.encode('utf-16le'),settle=self.settle_clipboard_readback)
                self.dismiss('clipboard',self.open('clipboard','clipboard'))
            self.dismiss('recorder',self.open('recorder','recorder',(14,'show')))
            self.pin()
            self.snip()
            if self.runlog.report.get('review'):
                self.dismiss('scroll',self.open('scroll','scroll',(9,'manual 90 110 560 290')))
            self.region()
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
        self.review_lock()
        self.review_ribbon()
        self.review_snap()

    def region(self):
        s = self.screen
        s.focus()
        base = self.baseline()
        rec = self.begin('region',['Summon',12,'region'])
        start = qpc()
        summon(self.child.pid,12,'region')
        rec['ack_qpc'] = qpc()
        w = until(lambda:self.find('region'),'OCR selection')
        require(s.inspect(self.members(),w)==w and rect(w)==s.box,'OCR selection focus or bounds')
        # Observe a deterministic drag on the synthetic bitmap only. Close
        # the picker before mouse-up, so no OCR job or real data is submitted.
        selection = (s.width//4,s.height//4,3*s.width//4,3*s.height//5)
        rec['selection'] = list(selection)
        for msg,x,y in ((0x201,*selection[:2]),(0x200,*selection[2:])):
            require(w==self.find('region') and foreground()==w,'OCR selection lost')
            check(post(w,msg,1,x|(y<<16)))
            if msg==0x200:
                rec['drag_qpc'] = qpc()
            self.wait(.06)
        self.observe(rec,'region',start,base,.24,3,expected=w)
        self.dismiss('region',w)
        rec['dismissed'] = True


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

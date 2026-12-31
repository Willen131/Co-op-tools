# Purpose: complete live ST-01 transitions, sampling and release assertions
# Entry: exercise
# Scope: explicitly disposable desktop with no other running Co-op Tools
# Thread: main runner plus endpoint sampler
# Ownership: only job descendants under portable root
# Failure: actual output required per operation and every matrix cell
import sys

sys.dont_write_bytecode = True

import ctypes as c
from contextlib import nullcontext
import hashlib
import json
import os
import subprocess
import threading
import time
import traceback
import st01_bridge as st01
import idle_threads
import win
import frames
import picker_present
import input_guard as guard
from input_guard import safe
from win import (api,U,K,P,W,D,RECT,ref,require,check,post,send,until,clock,
                 pidof,windows,foreground,is_visible,is_icon,job_pids,
                 owned_process,wait,close,sample,cpu_times,endpoints,get_rect,kernel_pipe,gui_state,
                 confirm_desktop,private_input,get_child,process_status)
from visual import UI,THEMES,ROUTES,keys,modifiers,fingerprint,get_key
from faults import Clipboard,DEV,TOAST,port_test,pixels,sequence
from gates import cold_start, measure_idle

HOT = {
    'F1': ([112],'host','CoopTools.CaptureSnip',''),
    'Alt+V': ([18,86],'shell','','Co-op Tools · 剪贴板时间轴'),
    'F3': ([114],'host','CoopTools.Pin',''),
    'Ctrl+Alt+Shift+C': ([17,18,16,67],'host',DEV,''),
    'Ctrl+K': ([17,75],'shell','',''),
    'Alt+Space': ([18,32],'shell','','Co-op Tools · 全局秒搜')
}
STORM = tuple(HOT)
HOT['Alt+X'] = ([18,88],'shell','','Co-op Tools · 识字工作台')
BINDINGS = dict(zip(HOT,('snip','clipboard','pin','color_picker',None,'file_search','ocr')))
POOL = {'home':'Co-op Tools',**{key:HOT[key][3] for key in ('Alt+Space','Alt+V','Alt+X')}}
SAMPLE_MS = 200


def effective(data):
    path = data/'hotkeys.effective.json'
    safe(path.resolve()==path,'redirected effective bindings')
    bindings = json.loads(path.read_text(encoding='utf-8-sig'))
    result = {}
    for name,key in BINDINGS.items():
        if key is None:
            result[name] = HOT[name][0]
            continue
        caps = bindings.get(key)
        # This sandbox requests the alternate picker chord explicitly. Never
        # send a system-reserved Win+C or an arbitrary chord from a file.
        safe(caps==name.split('+'),'unexpected or unbound hotkey '+key)
        codes = {'Ctrl':17,'Alt':18,'Shift':16,'F1':112,'F3':114,'Space':32}
        result[name] = [codes[cap] if cap in codes else ord(cap) for cap in caps]
    return result


def pool_windows(ws):
    pool = {}
    for name,title in POOL.items():
        matches = [(w,p) for w,p,k,t in ws if t==title]
        safe(len(matches)<=1,'duplicate '+name)
        if not matches:
            return
        pool[name] = matches[0]
    safe(len({p for w,p in pool.values()})==1 and len({w for w,p in pool.values()})==4,
         'ambiguous prewarm pool')
    return pool



class TrayIcon(list):
    """Preserve the rectangle interface, carrying this exact callback's diagnostics."""

    def __init__(self,rect,timing):
        super().__init__(rect)
        self.timing = timing


def tray(hwnd,pid):
    # NOTIFYICONIDENTIFIER (v4) plus a real host tray callback. Never click Explorer.
    timing = dict(call_begin_ns=frames.qpc(),hwnd=hwnd,pid=pid)
    buf = c.create_string_buffer(40)
    import struct
    struct.pack_into('<I4xQI',buf,0,40,hwnd,1)
    rect = RECT()
    query = api(c.WinDLL('shell32'),'Shell_NotifyIconGetRect',c.c_long,P,P)
    timing['api_ready_ns'] = frames.qpc()
    timing['icon_query_begin_ns'] = frames.qpc()
    rc = query(buf,ref(rect))
    timing['icon_query_end_ns'] = frames.qpc()
    require(rc==0 and rect.right>rect.left and rect.bottom>rect.top,
            f'missing live tray icon hr={rc & 0xffffffff:#x}')
    confirm_desktop('Default')
    require(pidof(hwnd)==pid and pid in job_pids(),'tray owner changed')
    timing['validation_done_ns'] = frames.qpc()
    x,y = (rect.left+rect.right)//2,(rect.top+rect.bottom)//2
    icon = [rect.left,rect.top,rect.right,rect.bottom]
    wp = (x & 0xffff)|((y & 0xffff)<<16)
    timing.update(rect=icon,message=0x800a,wparam=wp,lparam=0x10203)
    timing['post_begin_ns'] = frames.qpc()
    check(post(hwnd,0x800a,wp,0x10203))
    timing['post_return_ns'] = frames.qpc()
    return TrayIcon(icon,timing)


def tray_extra_identity(pid,sample_ns):
    """A failure-only exact Job member snapshot, never a process scan."""
    row = dict(pid=pid,status='unavailable')
    h = None
    step = 'OpenProcess'
    try:
        h = api(K,'OpenProcess',P,D,D,D)(0x101000,False,pid)
        if not h:
            row.update(step=step,winerror=c.get_last_error())
            return row
        step = 'job_identity'
        born = win.verify_child(h,pid)
        # A PID could have exited since QueryInformationJobObject. Verify the
        # still-open process belongs to this exact Job and predates that sample
        # before inspecting image or parent data.
        require(116444736000000000<born and (born-116444736000000000)*100<=sample_ns,
                'process born after membership sample')
        row['created_100ns'] = born
        step = 'image'
        name,n = c.create_unicode_buffer(32768),D(32768)
        check(api(K,'QueryFullProcessImageNameW',D,P,D,W,P)(h,0,name,ref(n)))
        require(0<n.value<len(name) and bool(name.value),'missing process image')
        row['image'] = name.value
        step = 'parent'
        class ProcessBasicInfo(c.Structure):
            _fields_ = [('ExitStatus',c.c_long),('PebBaseAddress',P),
                        ('AffinityMask',c.c_size_t),('BasePriority',c.c_long),
                        ('UniqueProcessId',c.c_size_t),('InheritedFromUniqueProcessId',c.c_size_t)]
        info = ProcessBasicInfo()
        rc = api(c.WinDLL('ntdll'),'NtQueryInformationProcess',c.c_long,P,c.c_int,P,D,P)(
            h,0,ref(info),c.sizeof(info),None)
        require(rc==0 and info.UniqueProcessId==pid and
                0<info.InheritedFromUniqueProcessId<2**32 and info.InheritedFromUniqueProcessId!=pid,
                'unverified process parent')
        row['parent_pid'] = int(info.InheritedFromUniqueProcessId)
        step = 'process_status'
        row.update(process=process_status(h),status='verified')
    except Exception as exc:
        row.update(step=step,error=f'{type(exc).__name__}: {exc}')
    finally:
        if h:
            win.close(h)
    return row


class Session:
    def __init__(self,run,clip):
        self.run,self.clip = run,clip
        self.pids,self.procs,self.hwnd = {},{},{}
        self.stop = threading.Event()
        self.error = None
        self.samples = 0
        self.thread = None
        self.peaks = {}
        self.children = set()
        self.pool = {}
        self.bridge = None
        self.hot = []
        self.born = {}
        self.shell_sampled = threading.Event()
        self.closing = threading.Event()
        self.monitor_failure = None
        self.blocked = None
        self.mark = run.mark
        self.run.on_failure = self.snapshot

    def phase(self,name,fn):
        if self.blocked:
            self.run.data.setdefault('not_run_reason',{})[name] = self.blocked
            return
        def checked():
            if name!='shutdown' or not self.closing.is_set():
                self.check_processes()
            result = fn()
            if name!='shutdown' and not self.blocked and not self.closing.is_set():
                self.check_processes()
            return result
        return self.run.phase(name,checked)

    def snapshot(self,phase):
        states = {}
        for name,h in self.procs.items():
            states[name] = dict(pid=self.pids.get(name),hwnd=self.hwnd.get(name),**process_status(h))
        if any(not state['running'] for state in states.values()):
            self.blocked = f'process exited during {phase}'
        event = dict(phase=phase,last_action=self.run.action,processes=states)
        if phase in ('storm','pages','idle') and 'shell' in self.hwnd:
            try:
                event['desktop'] = self.input_state()
            except Exception as exc:
                event['desktop_error'] = repr(exc)
            if self.run.action is not None:
                self.run.action['failure_state'] = event.get('desktop',event.get('desktop_error'))
        self.run.record('processes',**event)
        self.run.data.setdefault('process_history',[]).append(event)
        return states

    def host(self):
        status = self.run.data['startup'] = dict(ready=False)
        self.child = None
        try:
            return self._launch(status)
        except BaseException as e:
            if self.bridge is not None:
                state=process_status(self.procs['host']) if 'host' in self.procs else {}
                status.update(error=repr(e),exit_code=state.get('exit_code'),running=state.get('running'))
            else:
                code = self.child.poll() if self.child else None
                status.update(error=repr(e),exit_code=code,running=self.child is not None and code is None)
            raise
        finally:
            self.run.flush()

    def _launch(self,status):
        event = api(K,'OpenEventW',P,D,D,W)(0x100000,0,r'Local\CoopTools.Host.v1')
        if event:
            close(event)
        require(not event and c.get_last_error()==2,'existing host or ambiguous single instance')
        # Exercise the supported alternate picker chord without competing for the system Win+C binding.
        (self.run.root/'data/hotkeys.ini').write_text('[color_picker]\nmods=7\nkey=67\n',encoding='ascii')
        if self.run.data['mode']=='tray':
            (self.run.root/'data/destroy_ui.flag').touch()
        self.run.call('host','--verify-portable')
        self.mark('startup',command='--tray')
        self.run.data['stderr'] = dict(host='host.stderr.log',
            shell='unavailable: production host starts GUI child without handle inheritance')
        env = os.environ.copy()
        env.pop('COOP_GPUI_ENTRY_RECEIPT',None)
        if self.run.data['mode']=='tray':
            env['COOP_GPUI_ENTRY_RECEIPT']='1'
        if self.run.data['mode']=='full':
            self.picker_channel = picker_present.Channel(env)
        else:
            env.pop(picker_present.SWITCH,None)
        if self.run.data['mode']=='full':
            # The dedicated native verifier owns only the inner product Job.
            # Use the original Home on the same disposable desktop, never a verifier anchor.
            require(not (self.run.root/'data/hotkey-diag.log').exists(),'stale host route log')
            env['COOP_HOTKEY_DIAG']='1'
            self.bridge=st01.Bridge(self.run,env)
            self.run.data['st01_verifier']=dict(session=self.run.root.name,file=self.bridge.file,
                baseline_sha256=self.run.data['baseline']['sha256'],peer=dict(self.bridge.peer))
            self.run.data['stderr']['host']='unavailable: native verifier starts host without inherited stderr'
            pid=self.bridge.ids[1]
        else:
            with (self.run.root/'host.stderr.log').open('xb') as log:
                self.child = subprocess.Popen([self.run.exe['host'],'--tray'],cwd=self.run.root,
                                              env=env,stdin=subprocess.DEVNULL,stdout=subprocess.DEVNULL,stderr=log)
            pid = self.child.pid
        status['pid'] = pid
        self.pids['host'] = pid
        self.procs['host'] = owned_process(pid,self.run.exe['host'])
        self.born['host'] = win.creation(self.procs['host'])
        self.thread = threading.Thread(target=self.monitor,daemon=True)
        self.thread.start()
        def ready():
            if self.bridge:
                require(win.wait(self.procs['host'],0)==258 and self.born['host']==self.bridge.peer['host_birth'],
                        'ST01 retained host exited or birth mismatch')
            else:
                require(self.child.poll() is None,f'host exited {self.child.returncode}')
            ws = windows({pid},False)
            status['windows'] = [(w,k,t) for w,p,k,t in ws if k in ('CoopTools.Host.v1','#32770')]
            for w,_,k,t in ws:
                if k=='#32770' and is_visible(w):
                    status['dialog'] = t
                    item = get_child(w,0xffff)
                    if item and pidof(item)==pid:
                        buf = c.create_unicode_buffer(512)
                        send(item,13,len(buf),c.addressof(buf))
                        status['message'] = buf.value
                    raise RuntimeError('host startup dialog: '+status.get('message',t))
            hwnd = next((w for w,p,k,t in ws if k=='CoopTools.Host.v1'),None)
            if not hwnd:
                return
            try:
                close(kernel_pipe(pid,50))
            except OSError as e:
                status['last_pipe_error'] = e.winerror
                if e.winerror not in (2,121,231):
                    raise
                return
            return hwnd
        self.hwnd['host'] = until(ready,'host window and owned kernel pipe not ready',10)
        send(self.hwnd['host'])
        if self.run.data['mode']=='full':
            self.prewarm()
            require(self.pids['shell']==self.bridge.ids[2] and self.pool['home']==self.bridge.ids[3] and
                    self.born['shell']==self.bridge.peer['shell_birth'],'ST01 HELLO differs from independent prewarm')
        status.update(ready=True,pipe_server_pid=pid,hwnd=self.hwnd['host'])
        return pid

    def bind_shell(self,w,pid):
        h = owned_process(pid,self.run.exe['shell'])
        self.procs['shell'] = h
        self.born['shell'] = win.creation(h)
        safe(self.born['shell']>=self.born['host'],'shell predates host')
        self.hwnd['shell'],self.pids['shell'] = w,pid

    def prewarm(self):
        def discover():
            ws = windows(job_pids()-{os.getpid(),self.pids['host']},False)
            safe(not any(is_visible(w) for w,p,k,t in ws if t in POOL.values()),'prewarm flash')
            return pool_windows(ws)
        pool = until(discover,'incomplete hidden prewarm pool',12)
        self.pool = {key:w for key,(w,p) in pool.items()}
        self.bind_shell(*pool['home'])
        require(self.shell_sampled.wait(1.5),self.error or 'missing shell baseline')
        self.hidden_pool()
        self.run.data['prewarm'] = dict(hwnd=self.pool,pid=self.pids['shell'],created_100ns=self.born,
                                       sample=sample(self.procs['shell']))
        self.run.record('prewarm',**self.run.data['prewarm'])

    def hidden_pool(self):
        actual = pool_windows(windows({self.pids['shell']},False))
        safe(actual and self.pool=={key:w for key,(w,p) in actual.items()}
             and not any(is_visible(w) for w in self.pool.values()),'hidden pool changed')

    def reading(self,name,h):
        status = process_status(h)
        if status['running']:
            try:
                return sample(h)
            except OSError as exc:
                # GUI teardown can precede the process signal. Only ERROR_INVALID_PARAMETER
                # during an initiated close may use the next sampling interval for confirmation.
                if not self.closing.is_set() or getattr(exc,'winerror',None)!=87:
                    raise
                detail = dict(process=name,pid=self.pids[name],error=repr(exc),
                              traceback=traceback.format_exc(),failed_ns=time.time_ns())
                signal = wait(h,SAMPLE_MS)
                status = process_status(h)
                self.run.record('sample_exit',**detail,status=status,wait_result=signal)
                if signal!=0 or status['running']:
                    raise
        require(self.closing.is_set() and status['exit_code']==0,
                f'{name} PID {self.pids[name]} unexpected exit {status["exit_hex"]}')

    def monitor(self):
        stage = 'job'
        try:
            while not self.stop.is_set():
                stage = 'job'
                pids = dict(self.pids)
                with self.run.target_lock:
                    children = job_pids()-{os.getpid()}
                    target = self.run.target
                    excluded = target.pid if target and target.poll() is None else None
                queried = (children-{excluded})|set(pids.values())
                self.children.update(queried)
                stage = 'endpoints'
                ports = endpoints(queried)
                self.run.record('endpoints',pids=pids,job=sorted(children),excluded_target=excluded,
                                queried=sorted(queried),tcp_udp_v4_v6=ports)
                require(not ports,'application listener detected')
                self.samples += 1
                readings = {}
                deadline = clock()+SAMPLE_MS/1000
                for name,pid in pids.items():
                    if name not in self.hwnd:
                        continue
                    stage = f'sample {name} PID {pid}'
                    values = self.reading(name,self.procs[name])
                    if values is None:
                        continue
                    readings[name] = dict(pid=pid,**values)
                    peak = self.peaks.setdefault(name,{})
                    for key,value in values.items():
                        peak[key] = max(value,peak.get(key,0))
                if readings:
                    self.run.record('resources_curve',**readings)
                if 'shell' in readings:
                    self.shell_sampled.set()
                self.stop.wait(max(0,deadline-clock()))
        except BaseException as e:
            self.error = f'{stage}: {e!r}'
            self.monitor_failure = dict(stage=stage,error=repr(e),traceback=traceback.format_exc(),
                                        time_ns=time.time_ns(),action=self.run.action)
            self.run.record('monitor_failure',detail=self.monitor_failure)

    def check_processes(self):
        guard.checkpoint()
        for name,h in self.procs.items():
            if name in self.born:
                try:
                    safe(win.verify_child(h,self.pids[name])==self.born[name],'process identity lost')
                except Exception as error:
                    raise guard.Interference('lost job or process identity') from error
            state = process_status(h)
            require(state['running'],f'{name} PID {self.pids[name]} exited {state.get("exit_hex")}')

    def live(self):
        self.check_processes()
        require(not self.error,str(self.error))
        for name in self.procs:
            safe(pidof(self.hwnd[name])==self.pids[name],name+' HWND replaced')
            send(self.hwnd[name],ms=1400)

    def establish_tray_foreground(self,w,pid):
        # This is only the precondition for timed restores, not a cold-frame
        # or tray timing result. Native activation requests do not manufacture
        # keyboard/mouse input; Windows remains free to refuse the request.
        handle,born = self.procs['shell'],self.born['shell']
        tick = observed_tick = guard.last_input()
        direct = granted = None
        restored = False

        def owned():
            nonlocal observed_tick
            confirm_desktop('Default')
            observed_tick = guard.last_input()
            safe(observed_tick==tick,'external input during tray foreground setup')
            # bind_shell retains the exact staged-image process handle in its
            # Job. Recheck its identity and the specific visible HWND at use.
            safe(0<pid<0xffffffff and self.pids['shell']==pid and self.hwnd['shell']==w
                 and wait(handle,0)==258 and win.verify_child(handle,pid)==born
                 and pidof(w)==pid and is_visible(w) and not is_icon(w),
                 'tray foreground target is no longer the owned live shell')

        try:
            owned()
            if foreground()==w:
                restored = True
                return
            direct = bool(api(U,'SetForegroundWindow',D,P)(w))
            owned()
            if not direct and foreground()!=w:
                # Permission, if available, belongs only to this exact live
                # shell. The real host callback lets production activate it.
                # No broad grant, input injection or added timed tray cycle.
                granted = bool(api(U,'AllowSetForegroundWindow',D,D)(pid))
                owned()
                require(granted,'Windows denied native tray foreground activation')
                self.live()
                owned()
                tray(self.hwnd['host'],self.pids['host'])
                owned()

            def activated():
                owned()
                return foreground()==w
            until(activated,'Windows did not activate the owned tray shell')
            owned()
            safe(foreground()==w,'owned tray shell lost foreground during setup')
            restored = True
        finally:
            # The native supervisor retains its original input stamp and
            # clipboard sequence throughout; this local check never resets it.
            self.run.record('tray_focus',pid=pid,hwnd=w,native_direct=direct,
                            exact_grant=granted,foreground_verified=restored,
                            input_tick_before=tick,input_tick_observed=observed_tick)

    def start_shell(self,via_tray=False):
        self.live()
        if not via_tray:
            self.hidden_pool()
        self.mark('home',via='WM_LBUTTONDBLCLK' if via_tray else 'WM_APP+11')
        start = frames.qpc()
        if via_tray:
            # The old launch timestamp stays before every oracle, including this
            # new negative check: no shell, cached process or helper may exist.
            before = sorted(job_pids())
            safe(before==sorted([os.getpid(),self.pids['host']]),'cold launch requires host-only Job')
            freq = cold_start.frequency_for_ns()
            icon = tray(self.hwnd['host'],self.pids['host'])
            self.run.data['initial_icon'] = list(icon)
        else:
            private_input()
            start = frames.qpc()
            check(post(self.hwnd['host'],0x800b,0,0))
        def locate():
            targets = job_pids()-{os.getpid(),self.pids['host']}
            return next(((w,p) for w,p,k,t in windows(targets) if t=='Co-op Tools'),None)
        w,pid = until(locate,'GPUI home',12,interval=.001)
        if via_tray:
            locate_done = frames.qpc()
            self.bind_shell(w,pid)
            bind_done = frames.qpc()
            confirm_desktop('Default')
            capture_begin = frames.qpc()
            frame = frames.first('home',w,pid,evidence=self.run.root/'cold-home-pixels.bin')
            capture_return = frames.qpc()
            cold = self.run.data['cold'] = dict(start_ns=start,frame=frame,
                ms=(frame['frame_ns']-start)/1e6 if frame['frame_ns'] else None)
            cold.update(controller_pid=os.getpid(),prelaunch_job_pids=before,fresh_copy_total_ms=cold['ms'])
            # A process entry is never a frame. Pair it with the independently
            # observed first screen pixels and the original retained process birth.
            if frame['frame_ns']:
                cold['cold_start'] = cold_start.build(self.run.root,pid,self.born['shell'],
                    cold_start.tick(start,freq),cold_start.tick(frame['frame_ns'],freq),freq)
            # Diagnostic sub-intervals never rebase the original whole-path span.
            # The retained process creation FILETIME is a separate clock from QPC.
            callback = getattr(icon,'timing',None)
            if callback is not None:
                cold['timing'] = dict(prepare_start_ns=start,callback=callback,
                    locate_done_ns=locate_done,bind_done_ns=bind_done,
                    capture_begin_ns=capture_begin,frame_ns=frame['frame_ns'],
                    capture_return_ns=capture_return,host_creation_100ns=self.born['host'],
                    shell=dict(hwnd=w,pid=pid,creation_100ns=self.born['shell']))
            require(self.shell_sampled.wait(1.5),self.error or 'missing shell baseline')
            self.live()
            # A visible HWND can precede the first GPUI draw and initial Show(home).
            # Finish cold launch before timing any minimize/restore pair.
            time.sleep(.5)
            self.live()
            confirm_desktop('Default')
            self.establish_tray_foreground(w,pid)
        else:
            safe((w,pid)==(self.pool['home'],self.pids['shell']),'home was recreated')
            self.focus()
            self.measure(0,'home',[dict(qpc_ns=start)],frames.first('home',w,pid))
            self.ui = UI(w,pid)
            self.mark('home',command='WM_CLOSE')
            check(post(w,16,0,0))
            until(lambda:not is_visible(w),'home did not hide')
            self.hidden_pool()
            self.live()
            start = frames.qpc()
            check(post(self.hwnd['host'],0x800b,0,0))
            until(lambda:is_visible(w) and foreground()==w,'hidden home did not return',interval=.001)
            self.measure(-3,'home',[dict(qpc_ns=start)],frames.first('home',w,pid))
            self.focus()
            until(lambda:self.ui.indicator_origin(self.ui.frame()),'reused home content')
        return dict(hwnd=w,pid=pid,hidden_reuse=not via_tray)

    def tray_cycles(self):
        self.start_shell(via_tray=True)
        shell,host = self.hwnd['shell'],self.hwnd['host']
        for i in range(50,1001,50):
            confirm_desktop('Default')
            self.live()
            require(foreground()==shell and not is_icon(shell),'lost tray target')
            self.mark('tray',i=i)
            start = clock()
            deadline = start+1.5
            minimize_ms = None
            step = 'minimize'
            try:
                check(post(shell,0x112,0xf020,0))
                # IsIconic can change before the foreground handoff finishes.
                until(lambda:is_icon(shell) and foreground()!=shell,'minimize',deadline-clock())
                minimize_ms = 1000*(clock()-start)
                step = 'restore'
                icon = tray(host,self.pids['host'])
                until(lambda:foreground()==shell and not is_icon(shell) and is_visible(shell),
                      'tray did not restore and activate shell',deadline-clock())
            except Exception:
                self.run.record('tray_failure',i=i,step=step,ms=1000*(clock()-start),
                                minimize_ms=minimize_ms,pid=pidof(shell),
                                iconic=bool(is_icon(shell)),visible=bool(is_visible(shell)),
                                active=foreground()==shell)
                raise
            ms = 1000*(clock()-start)
            require(ms<1500 and pidof(shell)==self.pids['shell'],'slow or replaced tray target')
            self.run.record('tray',i=i,tray_callback_restore_ms=ms,minimize_ms=minimize_ms,rect=icon,
                            hwnd=self.hwnd,pids=self.pids,foreground=foreground())
        self.closing.set()
        check(post(shell,16,0,0))
        require(wait(self.procs['shell'],5000)==0 and process_status(self.procs['shell'])['exit_code']==0,
                'destroy_ui did not exit cleanly')
        time.sleep(2)
        start = clock()
        while True:
            expected = {os.getpid(),self.pids['host']}
            members = job_pids()
            if members!=expected:
                # The gate has already failed. Metadata queries are deliberately
                # absent from every successful timing and idle sample.
                sampled = time.time_ns()
                extra = []
                for pid in sorted(members-expected):
                    try:
                        extra.append(tray_extra_identity(pid,sampled))
                    except Exception as exc:
                        extra.append(dict(pid=pid,status='unavailable',error=repr(exc)))
                try:
                    self.run.record('tray_descendants',expected=sorted(expected),observed=sorted(members),
                                    sample_ns=sampled,extra=extra)
                except Exception as exc:
                    self.run.data['tray_descendants_diagnostic_error'] = repr(exc)
            require(members==expected,'unexpected post-exit descendants')
            elapsed = clock()-start
            self.run.record('tray_idle',pid=self.pids['host'],elapsed_s=elapsed,
                            shell=process_status(self.procs['shell']),**sample(self.procs['host']))
            if elapsed>=10:
                break
            time.sleep(.2)
        idle_measure = self.measure_tray_idle()
        return dict(cycles=20,hwnd=self.hwnd,ui_exit=True,idle_measure=idle_measure)

    def tray_idle_state(self):
        # The native supervisor independently polls Default, the original input
        # tick and the clipboard sequence every 25ms throughout this tray stage.
        # Never open/read/clear clipboard content or enumerate external windows.
        confirm_desktop('Default')
        require(self.run.data['mode']=='tray' and self.closing.is_set() and not modifiers(),
                'not in the quiet post-exit tray stage')
        pid = self.pids['host']
        tick,seq = guard.last_input(),sequence()
        host = self.procs['host']
        shell = process_status(self.procs['shell'])
        children = job_pids()
        require(children=={os.getpid(),pid} and pidof(self.hwnd['host'])==pid
                and win.verify_child(host,pid)==self.born['host']
                and process_status(host)['running'] is True and shell['running'] is False
                and shell['exit_code']==0 and seq>0 and not self.error,
                'unverified quiet tray process or clipboard sequence')
        confirm_desktop('Default')
        safe(guard.last_input()==tick and sequence()==seq and not modifiers(),
             'input or clipboard changed during tray identity check')
        return dict(desktop='Default',input_tick=tick,clipboard_sequence=seq,controller_pid=os.getpid(),
                    job_pids=sorted(children),host_pid=pid,host_hwnd=self.hwnd['host'],
                    host_creation_100ns=self.born['host'],shell_pid=self.pids['shell'],shell_exit_code=0)

    def measure_tray_idle(self):
        # Run the exact standalone measure_idle algorithm here while the original
        # host remains alive. A subprocess would contaminate Job membership and
        # risk crossing host shutdown; no extra PID is created.
        self.mark('tray',command='measure_idle')
        path = self.run.root/'idle-measure.json'
        report = measure_idle.new_report()
        evidence = report['guard'] = dict(checkpoints=0)
        try:
            pid = self.pids['host']
            exe = self.run.exe['host']
            binding = report['binding'] = dict(session=self.run.root.name,pid=pid,
                       image=str(exe.relative_to(measure_idle.ROOT)),creation_100ns=self.born['host'],
                       host_sha256=self.run.data['files']['host']['sha256'],
                       baseline_sha256=self.run.data['baseline']['sha256'])
            def binary_unchanged():
                with exe.open('rb') as f:
                    require(hashlib.file_digest(f,'sha256').hexdigest()==binding['host_sha256'],
                            'tray idle host binary changed')
            binary_unchanged()
            before = evidence['before'] = self.tray_idle_state()
            def checkpoint():
                safe(self.tray_idle_state()==before,'input, clipboard or tray ownership changed during measurement')
                evidence['checkpoints'] += 1
            code = measure_idle.measure([pid],report,checkpoint=checkpoint,
                                        observe=idle_threads.tray_observer(self,report))
            report.update(passed=code==0,exit_code=code)
            evidence['after'] = self.tray_idle_state()
            safe(evidence['after']==before,'input, clipboard or tray ownership changed after measurement')
            require(evidence['checkpoints']>=measure_idle.WINDOW+1,'missing idle measurement guard checks')
            require(code==0,'idle measurement exceeded CPU, GPU or tray memory limit')
            require(len(report['targets'])==1 and report['targets'][0]['pid']==pid
                    and report['targets'][0]['image']==binding['image'],'idle measurement target mismatch')
            binary_unchanged()
            require(measure_idle.verify_report(report),'unverified idle measurement')
        except BaseException as error:
            report.update(passed=False,exit_code=1 if report.get('exit_code')==1 else 2,
                          error=str(error) or type(error).__name__)
            raise
        finally:
            # Fresh run directory, exclusive creation only. Retain partial raw
            # samples and a failed status even when a guard or PDH call aborts.
            with path.open('x',encoding='utf8') as f:
                json.dump(report,f,ensure_ascii=False,indent=2,allow_nan=False)
        raw = path.read_bytes()
        return dict(name=path.name,size=len(raw),sha256=hashlib.sha256(raw).hexdigest())

    def wait_feedback(self):
        # Pin creation publishes a click-through toast. Wait outside the
        # measured hotkey lifecycle before inspecting the home client.
        def clear():
            self.check_processes()
            return not any(k==TOAST for w,p,k,t in windows({self.pids['host']}))
        until(clear,'feedback retained',3)

    def focus(self):
        w = self.hwnd['shell']
        try:
            until(lambda:foreground()==w and not is_icon(w) and gui_state(w).get('focus')==w,
                  'cannot safely focus shell',interval=.001)
        except TimeoutError as error:
            raise guard.Interference('lost shell focus') from error
        safe(pidof(w)==self.pids['shell'] and gui_state(w).get('focus')==w,'shell lost focus')
        self.clip.verify()

    def input_state(self):
        shell = self.hwnd['shell']
        front = foreground()
        gui = gui_state(shell)
        overlays = []
        for w,p,k,t in windows(set(self.pids.values()),False):
            if w in self.hwnd.values():
                continue
            for name,(_,proc,cls,title) in HOT.items():
                if p==self.pids[proc] and (cls or title) and (not cls or k==cls) and (not title or t==title):
                    overlays.append(dict(name=name,hwnd=w,pid=p,visible=bool(is_visible(w))))
                    break
        rect = RECT()
        bounds = [rect.left,rect.top,rect.right,rect.bottom] if get_rect(shell,ref(rect)) else None
        held = modifiers()+[k for k in (27,32,67,75,86,88,112,114) if get_key(k)&0x8000]
        return dict(foreground=front,foreground_pid=pidof(front) if front else None,
                    foreground_gui=gui_state(front) if front and front!=shell and pidof(front) in self.pids.values() else None,
                    shell=shell,shell_pid=pidof(shell),visible=bool(is_visible(shell)),
                    iconic=bool(is_icon(shell)),bounds=bounds,gui=gui,overlays=overlays,held=held)

    def ready(self,state):
        gui = state['gui']
        w = self.hwnd['shell']
        return (state['foreground']==w and state['foreground_pid']==state['shell_pid']==self.pids['shell']
                and state['visible'] and not state['iconic'] and not state['held']
                and not any(v['visible'] for v in state['overlays'])
                and gui.get('active')==w and gui.get('focus')==w
                and not (gui['flags'] & 0x1e or gui['capture'] or gui['menu'] or gui['move_size']))

    def settle(self,started):
        # WM_CLOSE can hide the popup before activation and key-up delivery finish.
        # Require two consecutive observations within the same lifecycle budget.
        previous = None
        def restored():
            nonlocal previous
            self.check_processes()
            state = self.input_state()
            stable = self.ready(state) and previous==state
            previous = state
            return state if stable else None
        try:
            return until(restored,'shell focus or overlay did not settle',1.5-(clock()-started))
        except TimeoutError as error:
            if guard.active:
                raise guard.Interference('shell focus or overlay did not settle') from error
            raise

    def targets(self,name):
        _,proc,cls,title = HOT[name]
        return [(w,bool(is_visible(w))) for w,p,k,t in windows({self.pids[proc]},False)
                if (not cls or k==cls) and (not title or t==title) and w!=self.hwnd[proc]]

    def match(self,name):
        return [w for w,visible in self.targets(name) if visible]

    def open_window(self,name):
        seen = self.run.action.setdefault('observed',{}).setdefault(name,[])
        def locate():
            self.check_processes()
            matches = self.targets(name)
            front = foreground()
            state = dict(foreground=front,matches=matches,gui=gui_state(front) if front else None)
            if not seen or seen[-1]['state']!=state:
                seen.append(dict(time_ns=time.time_ns(),state=state))
            hs = [w for w,visible in matches if visible]
            require(len(hs)<=1,'ambiguous '+name)
            if hs:
                if self.pool and name=='F3':
                    safe(front!=hs[0] and pidof(front)==self.pids['shell'],'no-activate target stole focus')
                if self.pool and name=='Alt+V':
                    safe(front in (self.hwnd['shell'],hs[0]),'unexpected foreground during Alt+V')
                if name in ('Alt+Space','Alt+X'):
                    # Search requests focus on creation. Posting WM_CLOSE while it is
                    # still activating can race the subsequent return to the main HWND.
                    if front!=hs[0] or state['gui'].get('focus')!=hs[0]:
                        return None
                rect = RECT()
                check(get_rect(hs[0],ref(rect)))
                if rect.right-rect.left>=32 and rect.bottom-rect.top>=32:
                    return hs[0]
        w = until(locate,name+' did not produce expected window',interval=.001)
        if self.pool:
            safe(pidof(w)==self.pids[HOT[name][1]] and self.pool.get(name,w)==w,'wrong wake target')
        return w

    def close_window(self,name,w):
        guard.checkpoint()
        safe(pidof(w)==self.pids[HOT[name][1]] and self.match(name)==[w],'target changed')
        check(post(w,16,0,0))
        def closed():
            self.check_processes()
            return not self.match(name)
        until(closed,name+' did not close')
        if name in self.pool:
            safe(self.targets(name)==[(self.pool[name],False)],'auxiliary HWND not retained')

    def measure(self,i,name,trace,frame):
        row = frames.timing(i,name,trace[0]['qpc_ns'],frame)
        self.hot.append(row)
        self.run.record('hot',**row)

    def search_result(self,w):
        pid = self.pids['shell']
        def height():
            _,top,_,bottom = frames.bounds(w)
            return (bottom-top)*96/frames.dpi(w)
        def result():
            # Three distinct file rows, never the single calculator or empty state.
            # Compact 58 + divider + pivot 30 + 3*52 + padding 8, optional status 28.
            safe(foreground()==w and pidof(w)==pid,'search target changed')
            h = height()
            if min(abs(h-253),abs(h-281))>2:
                return
            x,y,right,_ = frames.bounds(w)
            scale = frames.dpi(w)/96
            box = x+round(45*scale),y+round(94*scale),right-round(25*scale),y+round(250*scale)
            return frames.observe('result',w,pid,box=box)
        trace = []
        until(lambda:abs(height()-58)<=2,'compact search')
        # Switch only this sandbox search window to an installed English layout
        # (0x0409) when active CJK IMEs (e.g. Sogou Pinyin) would buffer raw VK
        # U4NEEDLE into IME composition instead of delivering ASCII characters.
        tid = api(U,'GetWindowThreadProcessId',D,P,P)(w,None)
        get_hkl = api(U,'GetKeyboardLayout',P,D)
        if tid and ((get_hkl(tid) or 0) & 0xffff) != 0x0409:
            arr = (P*16)()
            count = api(U,'GetKeyboardLayoutList',c.c_int,c.c_int,P)(16,arr)
            en_hkl = next((arr[k] for k in range(max(0,min(count,16))) if arr[k] and (arr[k] & 0xffff)==0x0409),None)
            if en_hkl:
                check(post(w,0x0050,0,en_hkl))
                until(lambda:get_hkl(tid)==en_hkl,'english search layout',.5,interval=.002)
        # Send U4NEEDLE one key per SendInput batch (2 events, <1ms << 15.625ms
        # Windows tick) so each batch stays inside a single aligned tick.
        for ch in 'U4NEEDLE':
            keys(w,[[ord(ch)]],trace,pid=pid)
        rendered = until(result,'single synthetic search result',3,interval=.001)
        latency = (rendered['frame_ns']-trace[0]['qpc_ns'])/1e6
        keys(w,[[17,65]],trace,pid=pid)
        keys(w,[[8]],trace,pid=pid)
        until(lambda:abs(height()-58)<=2,'search failed to collapse')
        return dict(query='u4needle',rows=3,ms=latency,below_10ms=latency<10,frame=rendered,inputs=trace)

    def product_keys(self,name,chords,trace):
        action=next((a for a,n in st01.NAMES.items() if n==name),None)
        safe(action is not None and self.bridge is not None,'missing ST01 authenticated verifier')
        return st01.perform(self,action,chords,trace)

    def observed_route(self,trace):
        self.run.record('st01_route_windows',product_ordinal=trace[0]['product_ordinal'],
                        end_qpc=guard.physical_qpc())

    def auxiliary(self):
        results = {}
        for i,name in enumerate(('Alt+X','Alt+Space'),1):
            self.mark('auxiliary',name=name)
            trace = self.run.action['inputs'] = []
            self.settle(clock())
            options = frames.reference(self.hwnd['shell'],self.pids['shell'],self.pool[name])
            self.product_keys(name,[effective(self.run.root/'data')[name]],trace)
            w = self.open_window(name)
            frame = frames.first(name,w,self.pids['shell'],**options)
            self.measure(-i,name,trace,frame)
            self.observed_route(trace)
            results[name] = dict(hwnd=w,inputs=trace)
            try:
                if name=='Alt+Space':
                    results[name]['result'] = self.search_result(w)
            finally:
                self.close_window(name,w)
            self.settle(clock())
        return results

    def storm(self):
        self.mark('storm',command='pin_image')
        self.clip.pin_image()
        counts = {key:0 for key in STORM}
        errors = []
        names = list(STORM)
        slowest = 0
        for i in range(1000):
            name = names[i%len(names)]
            self.mark('storm',i=i+1,name=name)
            self.live()
            self.clip.verify()
            started = clock()
            trace = self.run.action['inputs'] = []
            try:
                before = self.run.action['before'] = self.settle(started)
                binding = effective(self.run.root/'data')[name]
                self.run.action['effective'] = binding
                if name=='Ctrl+K':
                    proof = self.ui.palette(trace,open_authenticated=lambda:self.product_keys(name,[binding],trace))
                    self.ui.palette_frame['affinity'] = frames.display_policy(self.hwnd['shell'])
                    self.measure(i+1,name,trace,self.ui.palette_frame)
                else:
                    safe(not self.match(name),'stale '+name)
                    options = {}
                    home,pid = self.hwnd['shell'],self.pids['shell']
                    if name in self.pool:
                        options = frames.reference(home,pid,self.pool[name])
                    if name=='F1':
                        pt = win.POINT()
                        check(U.GetCursorPos(ref(pt)))
                        sw,sh = U.GetSystemMetrics(0),U.GetSystemMetrics(1)
                        scale = frames.dpi(home)/96
                        gap,lw,lh = 20*scale,212*scale,192*scale
                        lx = pt.x+gap if pt.x+gap+lw<=sw else pt.x-gap-lw
                        ly = pt.y+gap if pt.y+gap+lh<=sh else pt.y-gap-lh
                        lx = max(0.0,min(lx,max(0.0,sw-lw)))
                        ly = max(0.0,min(ly,max(0.0,sh-lh)))
                        box = (round(lx),round(ly),round(lx+lw),round(ly+lh))
                        bx0,by0,bx1,by1 = self.ui.bbox
                        if bx0<=box[0] and by0<=box[1] and box[2]<=bx1 and box[3]<=by1:
                            options = dict(box=box,baseline=frames.capture(home,pid,box)[0])
                        else:
                            options = dict(box=box)
                    context = nullcontext()
                    if name==picker_present.KEY and self.picker_channel.enabled:
                        self.ui.parked = None
                        context = picker_present.swatch(home,pid,self.picker_channel)
                    with context as armed:
                        fixture = armed.target if armed else None
                        self.product_keys(name,[binding],trace)
                        w = self.open_window(name)
                        owner = self.pids[HOT[name][1]]
                        frame = frames.first(name,w,owner,**options)
                        if armed and frame['source']=='protected':
                            frames.unobscured(w,owner,frames.bounds(w))
                            start = trace[0]['qpc_ns']
                            born = self.born['host']
                            submission = armed.collect(w,owner,self.procs['host'],born,start)
                            frames.unobscured(w,owner,frames.bounds(w))
                            frames.attach_picker(frame,submission,start,owner,w,born,counts[name]+1,fixture)
                        self.measure(i+1,name,trace,frame)
                        proof = dict(hwnd=w,pid=pidof(w),open_ms=1000*(clock()-started),target=HOT[name][2:])
                        if armed:
                            proof['fixture'] = fixture
                        self.close_window(name,w)
                self.observed_route(trace)
                restored = self.settle(started)
                elapsed = (clock()-started)*1000
                slowest = max(slowest,elapsed)
                require(elapsed<1500 and not modifiers(),f'latency/key release {elapsed:.3f} ms')
                self.run.record('storm',i=i+1,name=name,elapsed_ms=elapsed,proof=proof,ok=True,
                                inputs=trace,before=before,restored=restored)
                counts[name] += 1
            except BaseException as e:
                if not self.hot or self.hot[-1]['i']!=i+1:
                    start = trace[0].get('qpc_ns') if trace else None
                    row = frames.timing(i+1,name,start,dict(source='failed',frame_ns=None,error=repr(e)))
                    self.hot.append(row)
                    self.run.record('hot',**row)
                self.run.record('storm',i=i+1,name=name,elapsed_ms=(clock()-started)*1000,ok=False,error=str(e))
                errors.append(name)
                # A window failure is not an invitation to inject Escape, cancel a
                # modal loop, or advance to the next authenticated gesture.
                if not isinstance(e,Exception):
                    raise
                raise guard.Interference(f'ST01 {name} target failed: {e}') from e
            if name=='F3':
                self.wait_feedback()
            if (i+1)%50==0:
                self.focus()
                self.mark('switches',i=i+1)
                proof = self.ui.switches()
                self.run.record('lifecycle',i=i+1,module=proof)
                self.ui.route(0)
                self.burst(i+1)
        stuck = modifiers()
        self.run.data['storm_summary'] = dict(success=counts,failed=len(errors),max_ms=slowest,stuck=stuck)
        require(not stuck and sum(counts.values())+len(errors)==1000,'incomplete hotkey storm')
        if errors:
            return None
        return counts

    def burst(self,index):
        self.clip.verify()
        names = ('F3','Alt+V')
        self.mark('burst',i=index,names=names)
        require(all(not self.match(n) for n in names),'stale burst window')
        start = clock()
        # Queue both chords before waiting on either window.
        before = self.run.action['before'] = self.settle(start)
        trace = self.run.action['inputs'] = []
        bindings = effective(self.run.root/'data')
        self.product_keys('F3+Alt+V',[bindings[n] for n in names],trace)
        handles = {n:self.open_window(n) for n in names}
        require(all(is_visible(w) for w in handles.values()),'no overlapping windows')
        self.observed_route(trace)
        for n,w in handles.items():
            self.close_window(n,w)
        restored = self.settle(start)
        ms = (clock()-start)*1000
        require(ms<1500 and not modifiers(),'slow simultaneous lifecycle')
        self.run.record('lifecycle',i=index,overlap_ms=ms,windows=handles,inputs=trace,
                        before=before,restored=restored)
        self.wait_feedback()

    def pages(self,slopes,steady):
        self.mark('pages',route=6)
        self.live()
        self.focus()
        self.ui.route(6)
        curve = []
        for i in range(1,101):
            for theme in THEMES:
                translated = set()
                for lang in ('en','zh'):
                    self.live()
                    self.mark('pages',round=i,theme=theme,language=lang)
                    markers = self.ui.appearance(theme,lang)
                    label = fingerprint(self.ui.frame()[55:335,58:198])
                    translated.add(label)
                    hashes = {name:self.ui.route(j) for j,name in enumerate(ROUTES)}
                    require(len(set(hashes.values()))==7,'duplicate page content')
                    self.run.record('pages',round=i,theme=theme,language=lang,markers=markers,
                                    sidebar=label,pages=hashes)
                require(len(translated)==2,'unchanged translated sidebar')
            row = {name:dict(pid=self.pids[name],**sample(h)) for name,h in self.procs.items()}
            row['round'] = i
            curve.append(row)
            self.run.record('curve',**row)
        rates = slopes(curve)
        self.run.data['slope_per_round_21_100'] = rates
        require(steady(rates),'private working set or handle growth exceeded steady-state limit')
        return dict(rounds=len(curve),cells=800,pages=5600,languages=['en','zh'],themes=list(THEMES))

    def idle(self,cpu_percent):
        self.mark('idle')
        self.live()
        conditions = dict(pids=dict(self.pids),created_100ns=dict(self.born),warmup_s=2,requested_s=10,
            monitor_interval_ms=SAMPLE_MS,normalization='one core',limit_percent=.05,
            preceding={k:self.run.data['phases'][k] for k in ('storm','pages')})
        evidence = self.run.data['idle'] = conditions.copy()
        time.sleep(2)
        def capture(label):
            point = evidence[label] = dict(time_ns=time.time_ns(),qpc_ns=time.perf_counter_ns(),
                                           samples=self.samples,identity={},raw_100ns={})
            for n,h in self.procs.items():
                born=win.verify_child(h,self.pids[n])
                require(born==self.born[n] and wait(h,0)==258,'idle retained process identity changed')
                point['identity'][n]=dict(pid=self.pids[n],created_100ns=born)
                point['raw_100ns'][n] = cpu_times(h)
            totals = {n:sum(v.values()) for n,v in point['raw_100ns'].items()}
            evidence[label+'_100ns'] = totals
            return totals
        evidence['desktop_before'] = self.input_state()
        threads_before = idle_threads.snapshot(self)
        before = capture('before')
        start = clock()
        guard.sleep(10)
        end = clock()
        seconds = end-start
        evidence['interval'] = dict(start_s=start,end_s=end)
        evidence['seconds'] = seconds
        after = capture('after')
        threads_after = idle_threads.snapshot(self)
        evidence['desktop_after'] = self.input_state()
        for label in ('before','after'):
            self.run.record('idle',point=label,**conditions,seconds=seconds,interval=evidence['interval'],
                            desktop=evidence['desktop_'+label],reading=evidence[label])
        delta = {n:after[n]-before[n] for n in before}
        cpu = {n:cpu_percent(v,seconds) for n,v in delta.items()}
        evidence.update(delta_100ns=delta,percent=cpu,combined_percent=sum(cpu.values()),display=f'{sum(cpu.values()):.1f}%')
        self.run.flush()
        idle_threads.save(self.run,threads_before,threads_after)
        self.live()
        require(sum(cpu.values())<.05,'combined CPU does not round to 0.0% of one core')
        return cpu

    def shutdown(self):
        if self.run.data['mode']=='tray' and self.closing.is_set():
            safe(pidof(self.hwnd['host'])==self.pids['host'],'tray host changed')
        else:
            self.live()
        self.mark('shutdown',command='WM_CLOSE')
        self.closing.set()
        check(post(self.hwnd['host'],16,0,0))
        codes = {}
        for name,h in self.procs.items():
            require(wait(h,5000)==0,name+' shutdown timeout')
            code = D()
            check(api(K,'GetExitCodeProcess',D,P,P)(h,ref(code)))
            codes[name] = code.value
            require(code.value==0,f'{name} abnormal exit {code.value}')
        require(not modifiers(),'stuck modifiers')
        return codes

    def recover(self):
        # Never look up a replacement PID. The containing Job owns any survivors.
        self.closing.set()
        states = {}
        for name,h in self.procs.items():
            if process_status(h)['running']:
                w,pid = self.hwnd.get(name),self.pids[name]
                require(w and pid in job_pids() and pidof(w)==pid and wait(h,0)==258,
                        name+' recovery target changed')
                self.mark('recovery',command='WM_CLOSE',pid=pid,hwnd=w)
                check(post(w,16,0,0))
                require(wait(h,5000)==0,name+' recovery timeout')
            states[name] = process_status(h)
        return states

    def finish(self):
        if self.hot:
            self.run.data['hot_summary'] = frames.summarize(self.hot)
            self.run.data['picker_submissions'] = picker_present.summary([
                r['frame'].get('submission',{}) for r in self.hot if r['name']==picker_present.KEY])
        self.stop.set()
        if self.thread:
            self.thread.join(3)
            require(not self.thread.is_alive(),'monitor did not stop')
        if self.monitor_failure:
            self.run.data['monitor_failure'] = self.monitor_failure
        self.run.on_failure = None
        try:
            self.snapshot('finish')
        finally:
            for h in self.procs.values():
                close(h)
        require(self.thread and not self.error and self.samples,self.error or 'no endpoint samples')
        return dict(endpoint_samples=self.samples,pids=self.pids,queried=sorted(self.children),
                    sampled_peaks=self.peaks,created_100ns=self.born)

    def cleanup(self):
        try:
            self.cleanup_processes()
        finally:
            if self.bridge is not None:
                def close_native():
                    normal=(self.run.data['phases']['shutdown']=='passed' and not self.bridge.failed
                            and self.bridge.ordinal==len(st01.ORDER))
                    try:
                        result=self.bridge.finish(normal)
                    finally:
                        self.run.data['st01_bridge_exit']=dict(self.bridge.exit_evidence)
                    require(normal,'incomplete authenticated ST01 sequence')
                    self.run.data['st01_route_log']=st01.route_file(self.run.root)
                    return result
                self.run.phase('st01_verifier_cleanup',close_native)

    def cleanup_processes(self):
        if self.procs and self.run.data['phases']['shutdown']!='passed':
            self.run.on_failure = None
            self.run.phase('recovery',self.recover)
        if self.thread:
            self.run.phase('monitor',self.finish)
        else:
            self.run.on_failure = None
            for h in self.procs.values():
                close(h)


def device(run):
    result = json.loads(run.call('probe','device'))
    require(result==dict(hr='8899000C',draws=5,generation=3),'missing device recovery evidence')
    return result


def exercise_tray(run):
    confirm_desktop('Default')
    check(api(U,'SetProcessDpiAwarenessContext',D,P)(-4))
    require(not modifiers(),'held modifiers')
    session = Session(run,None)
    try:
        if session.phase('startup',session.host):
            session.phase('tray',session.tray_cycles)
            session.phase('shutdown',session.shutdown)
    finally:
        session.cleanup()


def exercise(run,slopes,steady,cpu_percent):
    private_input()
    check(api(U,'SetProcessDpiAwarenessContext',D,P)(-4))
    require(not modifiers(),'held modifiers')
    run.phase('device',lambda:device(run))
    quiet = run.data['private_input_tick']
    safe(guard.last_input()==quiet,'unexpected input before startup')
    clip = Clipboard()
    session = Session(run,clip)
    try:
        host = session.phase('startup',session.host)
        if not host:
            return
        safe(guard.last_input()==quiet,'external input during startup')
        with guard.InputGuard(run):
            interactive(session,slopes,steady,cpu_percent)
    finally:
        try:
            session.cleanup()
        finally:
            run.phase('clipboard_cleanup',clip.cleanup)


def interactive(session,slopes,steady,cpu_percent):
    run,clip,host = session.run,session.clip,session.pids['host']
    def ingest():
        session.mark('clipboard',command='ingestion')
        return clip.ingestion(run.root,host)
    session.phase('clipboard',ingest)
    session.phase('port',lambda:port_test(run,host))
    session.phase('pixels',lambda:(session.wait_feedback(),pixels(host,clip,run))[1])
    if session.phase('home',session.start_shell):
        session.phase('auxiliary',session.auxiliary)
        session.phase('storm',session.storm)
        session.phase('pages',lambda:session.pages(slopes,steady))
        session.phase('idle',lambda:session.idle(cpu_percent))
    session.phase('shutdown',session.shutdown)

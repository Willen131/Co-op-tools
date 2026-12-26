# Purpose: correlate last-input ticks with runner-tagged low-level input events
# Entry: InputGuard around the private interactive payload
# Scope: only the supervisor's disposable input desktop
# Thread: main injector and a hook message pump
# Ownership: no external keys, pointer coordinates or window text recorded
# Failure: uncorrelated input and lost authority abort all interactive phases
import sys

sys.dont_write_bytecode = True

import ctypes as c
from ctypes.wintypes import MSG
import secrets
import struct
import threading
import time
import win
from win import U,K,D,L,P,api,ref,check

class Interference(BaseException):
    pass


def safe(value,reason):
    if not value:
        raise Interference(reason)
    return value


def last_input():
    info = (D*2)(8,0)
    safe(api(U,'GetLastInputInfo',D,P)(info),'GetLastInputInfo unavailable')
    return info[1]


def tick():
    return api(K,'GetTickCount',D)()


def tagged(payload,token,stamp):
    data = bytearray(payload)
    for i in range(0,len(data),40):
        keyboard = struct.unpack_from('<I',data,i)[0]==1
        struct.pack_into('<I',data,i+(16 if keyboard else 24),stamp)
        struct.pack_into('<Q',data,i+(24 if keyboard else 32),token)
    return bytes(data)


class Batch:
    def __init__(self,token,stamp,expected,kinds=None):
        self.token,self.stamp,self.expected = token,stamp,expected
        self.kinds = kinds
        self.seen = 0
        self.first_hook = self.last_hook = None

    def observe(self,token,stamp,injected,now,keyboard=None):
        safe(injected and token==self.token and stamp==self.stamp and
             ((now-self.stamp)&0xffffffff)<=300 and self.seen<self.expected and
             (keyboard is None or self.kinds[self.seen]==keyboard),
             'unattributed injection' if injected else 'external hardware input')
        # Only timestamp events that already passed attribution. Do not retain
        # external input details or perform I/O inside either hook.
        self.last_hook = (now, time.perf_counter_ns())
        if self.seen == 0:
            self.first_hook = self.last_hook
        self.seen += 1


active = None
closed_observer = None


def cleanup_tick(initial):
    # ST-01 closes its observer before cleanup, while WU02 keeps it active.
    # Neither may adopt a new clock value just because the clipboard is empty.
    if active:
        active.verify()
        return active.last
    if closed_observer is None:
        expected = initial
    else:
        expected,valid = closed_observer
        safe(valid,'unverified clock at observer shutdown')
    safe(last_input()==expected,'input changed outside observer lifetime')
    return expected


def checkpoint():
    if active:
        try:
            active.verify()
        except Exception as error:
            raise Interference('cannot verify input ownership') from error


def sleep(seconds):
    if not active:
        return time.sleep(seconds)
    end = time.perf_counter()+seconds
    while (remaining:=end-time.perf_counter())>0:
        checkpoint()
        time.sleep(min(.025,remaining))
    checkpoint()


class InputGuard:
    def __init__(self,run):
        self.run = run
        self.batch = self.error = None
        self.ready = threading.Event()
        self.rearmed = threading.Event()
        self.thread = threading.Thread(target=self.pump,daemon=True)
        self.last = last_input()
        if isinstance(run.data,dict) and 'private_input_tick' in run.data:
            safe(self.last==run.data['private_input_tick'],'input changed before hook installation')

    def pump(self):
        handles = []
        forward = api(U,'CallNextHookEx',L,P,c.c_int,L,L)
        install = api(U,'SetWindowsHookExW',P,c.c_int,P,P,D)
        def callback(keyboard):
            @c.WINFUNCTYPE(L,c.c_int,L,L)
            def receive(code,msg,address):
                if code==0:
                    try:
                        # KBDLLHOOKSTRUCT and MSLLHOOKSTRUCT on Win64.
                        flags = D.from_address(address+(8 if keyboard else 12)).value
                        stamp = D.from_address(address+(12 if keyboard else 16)).value
                        extra = c.c_uint64.from_address(address+(16 if keyboard else 24)).value
                        injected = bool(flags & (16 if keyboard else 1))
                        batch = safe(self.batch,'external injected input' if injected else 'external hardware input')
                        batch.observe(extra,stamp,injected,tick(),keyboard)
                    except BaseException as error:
                        self.error = self.error or (str(error) if isinstance(error,Interference) else 'hook callback failed')
                return forward(None,code,msg,address)
            return receive
        hooks = [callback(True),callback(False)]
        try:
            win.private_input()
            self.tid = api(K,'GetCurrentThreadId',D)()
            msg = MSG()
            api(U,'PeekMessageW',D,P,P,D,D,D)(ref(msg),None,0,0,0)
            for kind,fn in zip((13,14),hooks):
                handles.append(check(install(kind,fn,api(K,'GetModuleHandleW',P,P)(None),0)))
            self.ready.set()
            while True:
                result = api(U,'GetMessageW',c.c_int,P,P,D,D)(ref(msg),None,0,0)
                if result==0:
                    break
                safe(result>0,'hook pump failed')
                if msg.message==0x8001:
                    # The host can reinstall its consuming Alt+Space hook after
                    # fullscreen changes and settings reloads. Observe first.
                    new = check(install(13,hooks[0],api(K,'GetModuleHandleW',P,P)(None),0))
                    handles.append(new)
                    check(api(U,'UnhookWindowsHookEx',D,P)(handles[0]))
                    handles[0] = handles.pop()
                    self.rearmed.set()
        except BaseException as error:
            self.error = self.error or 'hook pump failed'
        finally:
            for h in handles:
                if not api(U,'UnhookWindowsHookEx',D,P)(h):
                    self.error = self.error or 'hook removal failed'
            self.ready.set()

    def __enter__(self):
        global active,closed_observer
        safe(active is None,'duplicate input observer')
        closed_observer = (self.last,False)
        self.thread.start()
        try:
            safe(self.ready.wait(2),'input hook timeout')
            active = self
            self.verify()
        except BaseException as error:
            self.__exit__(type(error),error,None)
            raise
        return self

    def __exit__(self,*exc):
        global active,closed_observer
        active = None
        try:
            alive = self.thread.is_alive()
            posted = False
            if alive and hasattr(self,'tid'):
                posted = bool(api(U,'PostThreadMessageW',D,D,D,L,L)(self.tid,0x12,0,0))
                self.thread.join(2)
            stopped = not self.thread.is_alive()
            issues = self.issues(check_thread=False)
            if not alive or not posted or not stopped:
                issues['observer'] = 'hook shutdown failed'
            closed_observer = (self.last,not issues)
            self.run.record('input_guard',error=self.error,stopped=stopped,last_tick=self.last,issues=issues)
            safe(not issues,next(iter(issues.values()),'input guard failed'))
        except BaseException:
            if not exc[0]:
                raise

    def issues(self,check_thread=True):
        issues = {}
        try:
            win.private_input()
        except Exception:
            issues['desktop'] = 'input desktop changed'
        if self.error or (check_thread and not self.thread.is_alive()):
            issues['hook'] = self.error or 'input hook lost'
        try:
            if last_input()!=self.last:
                issues['clock'] = 'unattributed GetLastInputInfo change'
        except (Exception,Interference):
            issues['clock'] = 'GetLastInputInfo unavailable'
        try:
            front = win.foreground()
            if front and win.pidof(front) not in win.job_pids():
                issues['focus'] = 'foreign foreground window'
        except Exception:
            issues['focus'] = 'foreground ownership unknown'
        return issues

    def verify(self):
        issues = self.issues()
        if issues:
            self.run.record('input_failure',issues=issues)
            raise Interference(next(iter(issues.values())))

    def before_search(self):
        checkpoint()
        self.rearmed.clear()
        safe(api(U,'PostThreadMessageW',D,D,D,L,L)(self.tid,0x8001,0,0)
             and self.rearmed.wait(.5),'keyboard hook lost during search')
        checkpoint()

    def send(self,fn,count,data,size,w,pid,trace=None):
        checkpoint()
        safe(size==40 and len(data)==count*size and pid in win.job_pids() and
             win.pidof(w)==pid and win.foreground()==w and win.is_visible(w) and
             not win.is_icon(w) and win.gui_state(w).get('focus')==w,'unsafe input target')
        kinds = [struct.unpack_from('<I',data,i)[0] for i in range(0,len(data),40)]
        safe(count and all(k in (0,1) for k in kinds),'unsupported INPUT type')
        stamp = tick()
        safe(stamp,'zero input stamp would request system timestamp')
        batch = Batch(secrets.randbits(63) or 1,stamp,count,kinds)
        data = tagged(data,batch.token,stamp)
        self.batch = batch
        evidence = dict(hwnd=w,pid=pid,marker=batch.token,before_tick=self.last,tick=stamp,expected=count,
                        keyboard=sum(kinds),mouse=count-sum(kinds))
        if trace is not None:
            trace.update(evidence)
        transitions = []
        phase = 'preflight'
        def sample():
            actual = last_input()
            if not transitions or transitions[-1][0] != actual:
                transitions.append((actual, time.perf_counter_ns(), batch.seen))
            return actual
        try:
            safe(not self.error,self.error or 'input hook lost')
            safe(win.foreground()==w and win.pidof(w)==pid and
                 win.gui_state(w).get('focus')==w,'input focus lost')
            safe(sample()==self.last,'input clock changed before send')
            phase = 'send'
            evidence['qpc_ns'] = time.perf_counter_ns()
            sent = fn(count,data,size)
            deadline = time.perf_counter()+.30
            phase = 'observe'
            evidence['send_return_ns'] = time.perf_counter_ns()
            # Hook delivery and the system last-input clock can settle in
            # either order. Only the old tick -> our exact stamp is legal.
            current = sample()
            while not self.error and sent==count and time.perf_counter()<deadline and (
                    batch.seen<sent or current!=stamp):
                if current not in (self.last,stamp):
                    break
                time.sleep(.001)
                updated = sample()
                if current==stamp and updated!=stamp:
                    current = updated
                    break
                current = updated
            evidence.update(sent=sent,observed=batch.seen,clock_matched=current==stamp)
            if self.error:
                phase = 'hook_rejected'
            elif sent != count:
                phase = 'partial_send'
            elif current not in (self.last, stamp):
                phase = 'unexpected_tick'
            elif len(transitions) > 2:
                phase = 'tick_reverted'
            elif batch.seen != sent:
                phase = 'hook_incomplete'
            elif current != stamp:
                phase = 'previous_tick_timeout'
            else:
                phase = 'matched'
            safe(sent==count==batch.seen and not self.error,self.error or 'incomplete tagged SendInput')
            safe(current==stamp,'last input not attributable to batch')
            evidence['after_tick'] = current
            self.last = stamp
            return sent
        except Interference as error:
            evidence['failure'] = str(error)
            raise
        finally:
            self.batch = None
            evidence['input_timing'] = dict(phase=phase, exit_ns=time.perf_counter_ns(),
                                            first_hook=batch.first_hook, last_hook=batch.last_hook,
                                            transitions=transitions)
            if trace is not None:
                trace.update(evidence)
            self.run.record('injections',**evidence,error=self.error)

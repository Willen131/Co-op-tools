# Purpose: fixed native physical gesture bridge, not a general injection channel.
# Entry: Protocol and Bridge (fixed WU02 verifier gestures).
# Thread: serialized controller requests and bounded inherited-pipe transport.
# Ownership: exact native bridge handle, its job members, ephemeral receipts.
# Scope: verified dedicated WU02 controller, inherited named handles only.
# Failure: malformed, stale or foreign replies permanently invalidate the bridge.
import struct
import time

HEADER=struct.Struct('<4sHHII')
IDENTITY=struct.Struct('<4I4Q4i')
READY=struct.Struct('<8I5Q8I8Q2Q')
SENT=struct.Struct('<8I6Q8B24B')
HANDOFF=struct.Struct('<4I5Q4I3Q')


def require(condition,reason):
    if not condition:
        raise RuntimeError(reason)


BOOT=struct.Struct('<4sIIIQQ')


def grant_ready(wire,pid,birth,anchor,check_thread,grant):
    # Input-free barrier: a PID returned by CreateProcess does not establish
    # that its Win32 thread or message queue exists yet.
    require(len(wire)==BOOT.size,'truncated native GUI readiness')
    tag,version,peer,thread,created,front=BOOT.unpack(wire)
    require(tag==b'WUQ1' and version==1 and peer==pid and thread>0 and
            created==birth and front==anchor,'native GUI readiness identity mismatch')
    check_thread(thread)
    grant(pid)  # Exactly once. A Windows refusal is final.


def warm_shell_observation(pid,birth,desktop,rows):
    # An image-matching, live Job PID is not a USER message queue. A real
    # hidden GPUI window from this shell establishes readiness without sending
    # input, activating a window, probing ASFW, or submitting any warm-up show.
    for hwnd,owner,cls,thread,visible,thread_pid,created,desk,queue in rows:
        if cls!='Zed::Window': continue
        require(all(type(n) is int and n>0 for n in (hwnd,pid,thread,birth)) and
                owner==thread_pid==pid and created==birth and visible is False and
                desk==desktop and desktop.startswith('CoopSoak-') and queue is True,
                'unverified warm shell GUI identity or private thread queue')
        return dict(hwnd=hwnd,pid=pid,tid=thread,birth=birth,hidden=True,queue=True,same_desktop=True)
    return None


def rollback_child(process):
    # Popen owns the exact kernel process handle, even if independent image
    # verification failed before we obtained our second, query-only handle.
    if process is not None:
        if process.poll() is None:
            process.terminate()
        process.wait(timeout=4)


class Protocol:
    def __init__(self,write,read_exact,clock=time.monotonic):
        self.write,self.read_exact,self.clock=write,read_exact,clock
        self.sequence=0
        self.identity=self.births=self.bounds=self.pending=None
        self.failed=self.stopped=False
        self.handoff_ready=None
        self.ocr_handoffs=0

    def _usable(self):
        require(not self.failed and not self.stopped,'native bridge no longer usable')

    def _exchange(self,op,body,size,timeout=.5):
        self._usable()
        require(self.sequence<0xffffffff,'native bridge sequence exhausted')
        self.sequence+=1
        seq=self.sequence
        deadline=self.clock()+timeout
        try:
            self.write(HEADER.pack(b'WU02',1,op,seq,len(body))+body,deadline)
            header=self.read_exact(HEADER.size,deadline)
            require(len(header)==HEADER.size and HEADER.unpack(header)==(b'WU02',1,op|0x8000,seq,size),
                    'invalid native bridge reply frame')
            response=self.read_exact(size,deadline)
            require(len(response)==size and self.clock()<=deadline,'truncated or late native bridge reply')
            return response
        except BaseException:
            self.failed=True
            raise

    def _identity(self,body):
        status,bridge,host,shell,anchor,a,b,c,left,top,right,bottom=IDENTITY.unpack(body)
        try:
            require(status==0 and min(bridge,host,shell,anchor,a,b,c)>0 and len({bridge,host,shell})==3
                    and a<=b<=c and right-left==bottom-top==32,'invalid native bridge identity')
            return (bridge,host,shell,anchor),(a,b,c),(left,top,right,bottom)
        except BaseException:
            self.failed=True
            raise

    def hello(self):
        self._usable()
        require(self.sequence==0 and self.identity is None,'native bridge already initialized')
        self.identity,self.births,self.bounds=self._identity(self._exchange(1,b'',IDENTITY.size,20.))
        return self.identity

    def _ready(self):
        self._usable()
        require(self.identity is not None,'native bridge not initialized')

    def focus(self):
        self._ready()
        require(self.pending is None,'native bridge ticket still pending')
        identity=self._identity(self._exchange(2,b'',IDENTITY.size))
        if identity!=(self.identity,self.births,self.bounds):
            self.failed=True
            raise RuntimeError('native bridge focus changed process or anchor identity')
        self.handoff_ready=(2,0,0,0)
        return self.identity

    def prepare(self,action,prior):
        self._ready()
        require(self.pending is None,'native bridge ticket still pending')
        require(type(action) is int and 1<=action<=5 and type(prior) is int and 0<=prior<=0xffffffff,
                'invalid fixed native gesture or input tick')
        self.handoff_ready=None
        body=self._exchange(3,struct.pack('<II',action,prior),READY.size)
        fields=READY.unpack(body)
        try:
            require(fields[0] in (0,1),'unknown native prepare status')
            if fields[0]==0:
                require(fields[1]==action and fields[2:5]==self.identity[:3]
                        and fields[7]==prior and fields[8]==self.identity[3] and fields[9]==self.sequence,
                        'invalid native prepare ticket identity')
                self.pending=(self.sequence,action)
        except BaseException:
            self.failed=True
            raise
        return body

    def _ticket(self,ticket):
        self._ready()
        require(type(ticket) is int and self.pending is not None and ticket==self.pending[0],
                'stale native bridge ticket')
        return self.pending[1]

    def send(self,ticket):
        action=self._ticket(ticket)
        self.pending=None
        body=self._exchange(4,struct.pack('<I',ticket),SENT.size)
        fields=SENT.unpack(body)
        try:
            require(fields[0] in (0,1),'unknown native send status')
            if fields[0]==0:
                require(fields[1]==action and fields[8]==ticket,'invalid native sent identity')
                if action==1:
                    self.handoff_ready=(1,fields[13],ticket,fields[9])
        except BaseException:
            self.failed=True
            raise
        return body

    def handoff(self,mode):
        self._ready()
        require(type(mode) is int and mode in (1,2) and self.pending is None and
                self.handoff_ready is not None and self.handoff_ready[0]==mode and
                (mode!=2 or self.ocr_handoffs<2),'unavailable shell foreground handoff')
        _,receipt,ticket,start=self.handoff_ready
        self.handoff_ready=None
        if mode==2: self.ocr_handoffs+=1
        body=self._exchange(7,struct.pack('<I',mode),HANDOFF.size)
        try:
            kind,status,pid,error,birth,anchor,front,stamp,source,*pre=HANDOFF.unpack(body)
            require(kind==mode and status in (0,1,2) and pid==self.identity[2] and birth==self.births[2]
                    and anchor==self.identity[3] and front>0 and stamp>0 and source==receipt and
                    (error==0 if status!=2 else True) and
                    (mode==1 and 0<source<=stamp or mode==2 and source==0 and status!=1) and
                    (front!=anchor if status==1 else front==anchor),'invalid shell foreground handoff proof')
            if mode==1:
                ps,pe,pp,seq,pb,pa,pq=pre
                require(ps==0 and pe==0
                        and pp==pid and pb==birth and pa==anchor and seq==ticket
                        and 0<pq<=start<=receipt,'invalid search pregrant proof')
            else:
                require(not any(pre),'unexpected OCR pregrant proof')
            return dict(mode=kind,status=status,target_pid=pid,winerror=error,target_birth=birth,
                        owner_anchor=anchor,foreground_hwnd=front,grant_qpc=stamp,receipt_qpc=source,
                        **dict(zip(('pregrant_status','pregrant_winerror','pregrant_target_pid',
                                    'pregrant_prepare_sequence','pregrant_target_birth',
                                    'pregrant_owner_anchor','pregrant_qpc'),pre)))
        except BaseException:
            self.failed=True
            raise

    def cancel(self,ticket):
        self._ticket(ticket)
        self.pending=None
        body=self._exchange(5,struct.pack('<I',ticket),4)
        if body!=b'\0'*4:
            self.failed=True
            raise RuntimeError('native bridge ticket cancellation failed')

    def stop(self):
        self._ready()
        require(self.pending is None,'native bridge ticket still pending')
        body=self._exchange(6,b'',4,12.)
        if body!=b'\0'*4:
            self.failed=True
            raise RuntimeError('native bridge graceful stop failed')
        self.stopped=True
# Entry: Protocol and Bridge (fixed WU02 verifier gestures).
# Thread: serialized controller requests, bounded inherited-pipe transport.
# Ownership: exact native bridge handle, its job members, ephemeral receipts.


class Bridge:
    # The sole live transport.  A fresh pair of byte pipes has only one small
    # outstanding request; parent endpoints are explicitly non-inheritable.
    def __init__(self,exe,stage,uid,theme,desktop,env,guard,screen,on_activation):
        import ctypes as c
        import os
        import subprocess
        import uuid
        import win
        from screen import qpc
        from fixtures import ROOT,BRIDGE_PATH,THEMES,safe,digest

        self.win,self.c,self.guard=win,c,guard
        self.process=self.handle=self.input=self.output=None
        self.pid=self.birth=None
        self._sending=self._stopping=False
        self.protocol=Protocol(self._write,self._read)
        require(str(uuid.UUID(uid))==uid and theme in THEMES and desktop==win.private_desktop
                and exe==ROOT/BRIDGE_PATH and stage==ROOT/'.build/wu02'/uid/theme/'portable',
                'unverified native bridge scope')
        safe(exe);safe(stage)
        self.path=exe
        self.sha256=digest(exe)
        self.size=exe.stat().st_size
        win.private_input();guard.verify();screen.check_anchor()
        require(win.pidof(screen.anchor)==os.getpid() and win.job_pids()=={os.getpid()},
                'native bridge requires isolated controller anchor and drained Job')
        K,U,D,P,api,check,ref=win.K,win.U,win.D,win.P,win.api,win.check,win.ref
        class SA(c.Structure):
            _fields_=[('size',D),('descriptor',P),('inherit',D)]
        sa=SA(c.sizeof(SA),None,1)
        handles=set()
        def pipe():
            a,b=P(),P()
            check(api(K,'CreatePipe',D,P,P,P,D)(ref(a),ref(b),ref(sa),4096))
            handles.update((a.value,b.value))
            return a.value,b.value
        def duplicate(source,rights):
            h=P()
            check(api(K,'DuplicateHandle',D,P,P,P,P,D,D,D)(-1,source,-1,ref(h),rights,1,0))
            handles.add(h.value)
            return h.value
        try:
            child_read,self.input=pipe()
            self.output,child_write=pipe()
            for h in (self.input,self.output):
                check(api(K,'SetHandleInformation',D,P,D,D)(h,1,0))
            controller=duplicate(-1,0x101000)
            query_job=duplicate(win.job,0x4)
            inherited=[child_read,child_write,controller,query_job]
            require(len(set(inherited))==4 and not set(inherited)&{self.input,self.output},'duplicate pipe endpoints')
            tid=api(K,'GetCurrentThreadId',D)()
            start=subprocess.STARTUPINFO(lpAttributeList={'handle_list':inherited})
            self.launch_qpc=qpc()
            self.process=subprocess.Popen([str(exe),'--wu02-bridge','--dedicated-empty-test-session',
                uid,theme,desktop,*map(str,inherited),str(tid)],cwd=stage,env=env,
                startupinfo=start,close_fds=True,creationflags=subprocess.DETACHED_PROCESS)
            # Close inherited duplicates immediately; only the two parent pipe
            # ends survive. A failed CloseHandle is also a construction failure.
            for h in inherited:
                handles.remove(h)
                check(win.close(h))
            self.pid=self.process.pid
            self.handle=win.owned_process(self.pid,exe)
            self.birth=win.creation(self.handle)
            require(digest(exe)==self.sha256 and exe.stat().st_size==self.size,'bridge bytes changed at launch')
            self.verify()
            wire=self._read(BOOT.size,time.monotonic()+6.)
            def check_thread(thread):
                win.private_input();guard.verify();self.verify()
                h=check(api(K,'OpenThread',P,D,D,D)(0x0800,False,thread))
                try:
                    require(api(K,'GetProcessIdOfThread',D,P)(h)==self.pid and
                            win.desktop_name(api(U,'GetThreadDesktop',P,D)(thread))==desktop and
                            win.job_pids()=={os.getpid(),self.pid},'native GUI peer identity changed')
                    screen.check_anchor()
                    require(win.pidof(screen.anchor)==os.getpid() and win.foreground()==screen.anchor,
                            'controller anchor lost before exact foreground grant')
                finally:
                    win.close(h)
            def grant(peer):
                c.set_last_error(0)
                if not api(U,'AllowSetForegroundWindow',D,D)(peer):
                    denied=c.WinError(c.get_last_error())
                    denied.wu02_stage='exact-foreground-grant'
                    raise denied
            def activate(thread):
                check_thread(thread)
                self.gui_ready_qpc=qpc()
                self.activation=screen.activate_controller_anchor()
                guard.run.record('warm-anchor-activation',**self.activation)
                on_activation(self.gui_ready_qpc,self.activation)
                check_thread(thread)
            grant_ready(wire,self.pid,self.birth,screen.anchor,activate,grant)
            self.grant_qpc=qpc()
            # The grant is exact-PID and once, before HELLO creates a window.
            handles.remove(self.input);handles.remove(self.output)
        except BaseException as original:
            try:
                rollback_child(self.process)
                if self.process is not None:
                    win.until(lambda:self.process.pid not in win.job_pids(),'native bootstrap Job drain',4.)
            except BaseException as cleanup:
                raise original from cleanup
            finally:
                for h in handles: win.close(h)
                self.input=self.output=None
                if self.handle: win.close(self.handle);self.handle=None
            raise


    @property
    def identity(self): return self.protocol.identity

    @property
    def births(self): return self.protocol.births

    @property
    def bounds(self): return self.protocol.bounds

    def verify(self):
        w=self.win
        require(self.handle and w.api(w.K,'GetProcessId',w.D,w.P)(self.handle)==self.pid
                and w.creation(self.handle)==self.birth,'native bridge process identity changed')
        state=w.wait(self.handle,0)
        require(state==258 and self.pid in w.job_pids() or self._stopping and state==0,
                'native bridge lost from Job')

    def _checkpoint(self,deadline):
        if time.monotonic()>deadline: raise TimeoutError('native bridge response deadline')
        self.verify()
        w=self.win
        if self._sending:
            # SEND is the one operation where a proven physical ticket can
            # advance the clock. The same live observer owns all edge/clock
            # validation; never compare against its stale previous tick here.
            from input_guard import last_input
            batch=self.guard.batch
            w.private_input()
            require(batch is not None and batch.armed and not batch.failed and not batch.sealed
                    and not self.guard.error and self.guard.thread.is_alive(),
                    'physical observer or desktop lost during native SEND')
            batch.sample_clock(last_input())
            front=w.foreground()
            require(front and w.pidof(front) in self.identity[:3],'foreign native SEND foreground')
        else:
            self.guard.verify()

    def _write(self,data,deadline):
        w,c=self.win,self.c
        self._checkpoint(deadline)
        require(len(data)<=24,'invalid bridge request size')
        n=w.D()
        buf=c.create_string_buffer(data,len(data))
        w.check(w.api(w.K,'WriteFile',w.D,w.P,w.P,w.D,w.P,w.P)(self.input,buf,len(data),w.ref(n),None))
        require(n.value==len(data),'partial native bridge request')

    def _read(self,count,deadline):
        from screen import pump
        w,c=self.win,self.c
        require(type(count) is int and 0<count<=READY.size,'invalid reply size')
        buf=c.create_string_buffer(count)
        while True:
            self._checkpoint(deadline)
            available=w.D()
            w.check(w.api(w.K,'PeekNamedPipe',w.D,w.P,w.P,w.D,w.P,w.P,w.P)(
                    self.output,None,0,None,w.ref(available),None))
            if available.value>=count:
                n=w.D()
                w.check(w.api(w.K,'ReadFile',w.D,w.P,w.P,w.D,w.P,w.P)(self.output,buf,count,w.ref(n),None))
                require(n.value==count,'partial native bridge reply')
                return buf.raw
            pump()
            time.sleep(.001)

    def hello(self):
        ident=self.protocol.hello()
        require(ident[0]==self.pid and self.births[0]==self.birth,'native HELLO process differs from retained handle')
        self.verify()
        return ident

    def focus(self): return self.protocol.focus()
    def prepare(self,action,prior): return self.protocol.prepare(action,prior)

    def send(self,seq):
        self._sending=True
        try: return self.protocol.send(seq)
        finally: self._sending=False

    def cancel(self,seq): return self.protocol.cancel(seq)
    def handoff(self,mode): return self.protocol.handoff(mode)

    def _close_pipes(self):
        for attr in ('input','output'):
            h=getattr(self,attr)
            if h:
                setattr(self,attr,None)
                self.win.close(h)

    def finish(self):
        # A failed/invalid stream is never reused. Closing the private pipes
        # makes the helper unwind its own Job; the supervisor independently
        # verifies a complete drain and marks failed cleanup if any remains.
        w=self.win
        try:
            self._stopping=True
            self.protocol.stop()
        finally:
            self._close_pipes()
            try:
                w.wait(self.handle,4000)
                state=w.process_status(self.handle)
                self.exit_proof=dict(pid=self.pid,image=self.path.name,creation=self.birth,**state)
                require(w.api(w.K,'GetProcessId',w.D,w.P)(self.handle)==self.pid
                        and w.creation(self.handle)==self.birth and state.get('running') is False
                        and state.get('exit_code')==0 and self.pid not in w.job_pids(),
                        'unverified native bridge exit')
            finally:
                if self.handle:
                    w.close(self.handle);self.handle=None

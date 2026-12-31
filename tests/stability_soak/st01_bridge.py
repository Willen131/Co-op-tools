# Purpose: authenticated fixed ST01 gestures and raw evidence replay
# Entry: Bridge, perform and audit_inputs
# Scope: one supervisor-owned disposable ST01 desktop and frozen stage only
# Thread: serialized controller and existing independent hook observer
# Ownership: retained local verifier identity, inherited pipes and matched fixture receipts
# Failure: stale identity, missing input edges or incomplete cleanup reject release
"""Dedicated ST01 transport and evidence. No caller-selected keys, HWNDs, executable, or focus operation."""
import ctypes as c
import hashlib
import os
from pathlib import Path
import re
import struct
import subprocess
import time

import input_guard as g
import win
from win import require

ROOT=Path(__file__).resolve().parents[2]
OUT=ROOT/'.build'/'u4soak'
EXE=OUT/'physical'/'coop_physical_verifier.exe'
HEADER=struct.Struct('<4sHHII')
HELLO=struct.Struct('<6I4Q')
DWORD=struct.Struct('<I')
RECIPES={**g.PHYSICAL_RECIPES,6:(18,88,0x10058,0x10012),7:(17,75,0x1004b,0x10011),
         8:(114,0x10072,18,86,0x10056,0x10012)}
NAMES={1:'Alt+Space',2:'F1',3:'F3',4:'Ctrl+Alt+Shift+C',5:'Alt+V',6:'Alt+X',7:'Ctrl+K',8:'F3+Alt+V'}
CYCLE=(2,5,3,4,7,1)
ORDER=(6,1)+tuple(a for i in range(1000) for a in ((CYCLE[i%6],8) if i%50==49 else (CYCLE[i%6],)))
CHORDS={1:[[18,32]],2:[[112]],3:[[114]],4:[[17,18,16,67]],5:[[18,86]],6:[[18,88]],
        7:[[17,75]],8:[[114],[18,86]]}


def digest(path):
    with path.open('rb') as src:
        return hashlib.file_digest(src,'sha256').hexdigest()


def identity(wire,pid,birth):
    require(type(wire) is bytes and len(wire)==HELLO.size,'invalid ST01 HELLO size')
    status,verifier,host,shell,vtid,htid,home,a,b,d=HELLO.unpack(wire)
    require(status==0 and type(pid) is int and type(birth) is int and (verifier,a)==(pid,birth)
            and min(verifier,host,shell,vtid,htid,home,a)>0 and len({verifier,host,shell})==3
            and vtid!=htid and a<=b<=d,'invalid ST01 HELLO identity')
    return dict(verifier_pid=verifier,host_pid=host,shell_pid=shell,verifier_tid=vtid,
                home_tid=htid,home_hwnd=home,verifier_birth=a,host_birth=b,shell_birth=d)


class Ticket(g.PhysicalTicket):

    @classmethod
    def parse_checked(cls,wire,action,prior,ids,now,ordinal):
        g.safe(type(ordinal) is int and 1<=ordinal<=len(ORDER),'invalid ST01 product ordinal')
        result=cls._decode(wire,action,prior,ids,now,RECIPES,ordinal)
        result.ordinal=ordinal
        return result


def _aux_target(action,pool):
    if action==6: return pool['Alt+X']
    if action in (5,8): return pool.get('Alt+V',0)
    return 0


class Batch(g.PhysicalBatch):
    def __init__(self,ticket,focus_check,aux,home_tid):
        super().__init__(ticket,focus_check)
        self.aux,self.home_tid=aux,home_tid

    def checked_focus(self,focus,code):
        t=self.ticket
        front,shell=t.identity[3],t.identity[2]
        g.safe(type(focus) is tuple and len(focus)==5 and all(type(x) is int and x>0 for x in focus),
               'missing actual ST01 foreground, focus or thread')
        w,p,active,focused,tid=focus
        # Alt+X, Alt+V and F3+Alt+V may activate their independently identified
        # shell overlay only on genuine release edges after their invoker.
        aux_after=3 if t.action==8 else t.invoker
        g.safe(w==active==focused and p==shell and tid==self.home_tid and
               (w==front or (t.action in (5,6,8) and self.raw>aux_after and code&0x10000 and
                             w==self.aux and self.aux!=front)),
               'ST01 event not on its authenticated Home or exact release target')
        return dict(hwnd=w,pid=p,active=active,focus=focused,thread=tid)

    def confirm(self,wire,final_tick,now):
        p=super().confirm(wire,final_tick,now)
        p['home_hwnd']=p.pop('anchor')
        p.update(scope='ST01',product_ordinal=self.ticket.ordinal,home_tid=self.home_tid,aux_hwnd=self.aux,
                 tag_sha256=[hashlib.sha256(struct.pack('<Q',v)).hexdigest()
                             for v in self.ticket.raw_tags+self.ticket.mask_tags])
        return p


class Bridge:
    def __init__(self,run,env):
        self.run=run; self.proc=self.handle=self.inp=self.out=None
        self.session,self.sequence,self.ordinal,self.pending,self.failed=run.root.name,0,0,None,False
        self.ids=None
        require(re.fullmatch(r'CoopSoak-\{[0-9A-F]{8}(?:-[0-9A-F]{4}){3}-[0-9A-F]{12}\}',self.session)
                and run.data['mode']=='full' and run.root==OUT/self.session and run.root.resolve()==run.root
                and win.private_desktop==self.session and EXE.resolve()==EXE and EXE.is_file(),
                'ST01 requires exact dedicated full stage and native verifier')
        win.private_input()
        require(win.job_pids()=={os.getpid()},'ST01 startup Job not drained')
        self.file=dict(name=EXE.name,sha256=digest(EXE),size=EXE.stat().st_size)
        require(self.file['size']>0,'empty ST01 verifier')
        self.quiet=g.last_input()
        require(self.quiet==run.data['private_input_tick'],'input changed before ST01 startup')
        self.pid=self.birth=0
        api,K,D,P,ref,check=win.api,win.K,win.D,win.P,win.ref,win.check
        class SA(c.Structure):
            _fields_=[('size',D),('descriptor',P),('inherit',D)]
        sa=SA(c.sizeof(SA),None,1)
        handles=set()
        def pipe():
            a,b=P(),P()
            check(api(K,'CreatePipe',D,P,P,P,D)(ref(a),ref(b),ref(sa),4096))
            handles.update((a.value,b.value))
            return a.value,b.value
        def dup(h,rights):
            out=P()
            check(api(K,'DuplicateHandle',D,P,P,P,P,D,D,D)(-1,h,-1,ref(out),rights,1,0))
            handles.add(out.value)
            return out.value
        try:
            rx,self.inp=pipe(); self.out,tx=pipe()
            for h in (self.inp,self.out): check(api(K,'SetHandleInformation',D,P,D,D)(h,1,0))
            inherited=[rx,tx,dup(-1,0x101000),dup(win.job,4)]
            tid=api(K,'GetCurrentThreadId',D)()
            require(len(handles)==6 and tid,'invalid ST01 transfer handles')
            start=subprocess.STARTUPINFO(lpAttributeList={'handle_list':inherited})
            self.proc=subprocess.Popen([str(EXE),'--st01-bridge','--dedicated-empty-test-session',
                self.session,*map(str,inherited),str(tid)],cwd=run.root,env=env,startupinfo=start,
                close_fds=True,creationflags=subprocess.DETACHED_PROCESS)
            for h in inherited: handles.remove(h); check(win.close(h))
            self.pid=self.proc.pid
            self.handle=win.owned_process(self.pid,EXE)
            self.birth=win.creation(self.handle)
            require(self.file['sha256']==digest(EXE) and self.file['size']==EXE.stat().st_size,'ST01 verifier changed')
            self.peer=identity(self.exchange(1,b'',HELLO.size,30),self.pid,self.birth)
            self.ids=(self.pid,self.peer['host_pid'],self.peer['shell_pid'],self.peer['home_hwnd'])
            require(win.job_pids()=={os.getpid(),*self.ids[:3]} and g.last_input()==self.quiet,
                    'unexpected ST01 HELLO job member or input')
            for thread,owner in ((self.peer['verifier_tid'],self.pid),(self.peer['home_tid'],self.ids[2])):
                h=check(api(K,'OpenThread',P,D,D,D)(0x0800,False,thread))
                try:
                    require(api(K,'GetProcessIdOfThread',D,P)(h)==owner and
                            win.desktop_name(api(win.U,'GetThreadDesktop',P,D)(thread))==self.session,
                            'ST01 native thread identity or desktop mismatch')
                finally:
                    win.close(h)
            self.check_home(False)
            handles.remove(self.inp); handles.remove(self.out)
        except BaseException:
            for h in handles: win.close(h)
            self.inp=self.out=None
            try:
                if self.proc is not None:
                    if self.proc.poll() is None: self.proc.terminate()
                    self.proc.wait(timeout=4)
            finally:
                if self.handle: win.close(self.handle); self.handle=None
            raise

    def check_home(self,visible):
        _,_,shell,home=self.ids
        require(win.pidof(home)==shell and win.window_pid(home,None)==self.peer['home_tid']
                and bool(win.is_visible(home))==visible and not win.is_icon(home)
                and win.desktop_name(win.api(win.U,'GetThreadDesktop',win.P,win.D)(self.peer['home_tid']))==self.session,
                'ST01 Home identity or visibility changed')
        cls,title=c.create_unicode_buffer(128),c.create_unicode_buffer(128)
        require(win.get_class(home,cls,len(cls))>0 and cls.value=='Zed::Window' and
                win.get_title(home,title,len(title))>0 and title.value=='Co-op Tools','ST01 Home replaced')

    def exchange(self,op,payload,size,timeout=.5):
        require(not self.failed and self.sequence<0xffffffff,'unusable ST01 channel')
        self.sequence+=1
        end=time.monotonic()+timeout
        api,K,D,P,ref,check=win.api,win.K,win.D,win.P,win.ref,win.check
        try:
            win.private_input()
            require(win.verify_child(self.handle,self.pid)==self.birth and win.wait(self.handle,0)==258,
                    'ST01 verifier identity changed')
            data=HEADER.pack(b'ST01',1,op,self.sequence,len(payload))+payload
            n=D(); buf=c.create_string_buffer(data,len(data))
            check(api(K,'WriteFile',D,P,P,D,P,P)(self.inp,buf,len(data),ref(n),None))
            require(n.value==len(data),'short ST01 write')
            def read(length):
                buf=c.create_string_buffer(length)
                while time.monotonic()<end:
                    win.private_input()
                    if op==1: require(g.last_input()==self.quiet,'input during ST01 launch')
                    elif op==4:
                        b=g.active.batch
                        g.safe(isinstance(b,Batch) and b.armed and not b.sealed and not b.failed and
                               not g.active.error and g.active.thread.is_alive(),'ST01 observer lost')
                        b.sample_clock(g.last_input())
                    elif g.active: g.active.verify()
                    check(api(K,'PeekNamedPipe',D,P,P,D,P,P,P)(self.out,None,0,None,ref(n),None))
                    if n.value>=length:
                        check(api(K,'ReadFile',D,P,P,D,P,P)(self.out,buf,length,ref(n),None))
                        require(n.value==length and time.monotonic()<=end,'short/late ST01 read')
                        return buf.raw
                    time.sleep(.001)
                raise TimeoutError('ST01 command timed out')
            require(HEADER.unpack(read(HEADER.size))==(b'ST01',1,op|0x8000,self.sequence,size),
                    'invalid ST01 reply frame')
            return read(size)
        except BaseException:
            self.failed=True
            raise

    def prepare(self,action,before):
        require(self.pending is None and self.ordinal<len(ORDER) and type(action) is int and
                action==ORDER[self.ordinal],'wrong ST01 gesture order')
        self.ordinal+=1
        wire=self.exchange(3,struct.pack('<II',action,before),g.READY.size)
        self.pending=self.sequence
        return wire

    def send(self,seq):
        require(type(seq) is int and self.pending==seq,'replayed ST01 send')
        self.pending=None
        return self.exchange(4,DWORD.pack(seq),g.SENT.size)

    def finish(self,complete):
        self.exit_evidence=dict(pid=self.pid,creation_100ns=self.birth,completed_ordinals=self.ordinal,
                                drained=False,exit_code=None)
        try:
            if complete:
                require(self.ordinal==len(ORDER) and self.pending is None and not self.failed,
                        'incomplete ST01 gesture ledger')
                require(self.exchange(6,b'',4,4)==bytes(4),'ST01 stop refused')
        finally:
            for name in ('inp','out'):
                h=getattr(self,name)
                if h: win.close(h); setattr(self,name,None)
            try:
                self.exit_evidence['exit_code']=self.proc.wait(timeout=5)
                require(win.api(win.K,'GetProcessId',win.D,win.P)(self.handle)==self.pid and
                        win.creation(self.handle)==self.birth,'ST01 verifier exit identity mismatch')
                win.until(lambda:win.job_pids()=={os.getpid()},'ST01 verifier or product Jobs not drained',4)
                self.exit_evidence['drained']=True
                require(not complete or self.exit_evidence['exit_code']==0,'ST01 verifier exited abnormally')
            finally:
                if self.handle: win.close(self.handle); self.handle=None
        return dict(self.exit_evidence)


def perform(session,action,chords,trace):
    bridge=session.bridge
    ob=g.safe(g.active,'ST01 observer absent')
    g.safe(isinstance(bridge,Bridge) and not bridge.failed and ob.batch is None and type(action) is int and
           action in RECIPES and chords==CHORDS[action] and type(trace) is list,'invalid ST01 request')
    bridge.check_home(True)
    verifier,host,shell,home=bridge.ids
    peer=bridge.peer
    for name,pid in (('host',host),('shell',shell)):
        g.safe(pid==session.pids[name] and
               win.verify_child(session.procs[name],pid)==session.born[name]==peer[name+'_birth']
               and win.wait(session.procs[name],0)==258,'ST01 product identity changed')
    g.safe(session.hwnd['shell']==home==session.pool['home'] and session.born['shell']==peer['shell_birth'],
           'ST01 retained Home mismatch')
    if action==1: ob.before_search()
    ob.verify()
    aux=_aux_target(action,session.pool)
    def focus():
        w=win.foreground()
        g.safe(w and w in (home,aux) and win.pidof(w)==shell,'unexpected ST01 foreground')
        state=win.gui_state(w)
        g.safe(not state.get('error') and not(state.get('flags',-1)&0x1e)
               and not any(state.get(k) for k in ('capture','menu','move_size')),
               'captured or modal ST01 focus')
        return w,shell,state.get('active'),state.get('focus'),state.get('thread')
    from visual import modifiers
    held=modifiers()
    g.safe(not held and focus()==(home,shell,home,home,peer['home_tid']),'unsafe ST01 focused Home')
    evidence=dict(mode='st01-authenticated',hwnd=home,pid=shell,foreground=home,held=held,chords=chords,
                  before_tick=ob.last,verifier_pid=verifier,recipe=action,request_ns=time.time_ns())
    trace.append(evidence)
    phase='prepare'; batch=None
    try:
        wire=bridge.prepare(action,ob.last)
        t=Ticket.parse_checked(wire,action,ob.last,bridge.ids,g.tick64(),bridge.ordinal)
        key=(verifier,t.sequence)
        tags=set(t.raw_tags+t.mask_tags)
        g.safe(t.sequence==bridge.pending and key not in ob.physical_tickets and not tags&ob.physical_tags
               and not tags&ob.legacy_tags,'replayed ST01 physical ticket or previously issued nonce')
        ob.physical_tickets.add(key); ob.physical_tags.update(tags)
        batch=Batch(t,focus,aux,peer['home_tid'])
        ob.batch=batch
        g.safe(not ob.error and g.last_input()==ob.last and focus()==(home,shell,home,home,peer['home_tid']),
               'ST01 input clock or focus changed after prepare')
        phase='send'
        batch.arm()
        response=bridge.send(t.sequence)
        phase='observe'
        while True:
            g.safe(not ob.error and not batch.failed and ob.thread.is_alive(),'ST01 hook failed')
            now,current=g.tick64(),g.last_input()
            batch.sample_clock(current)
            g.safe(now<t.expiry,'ST01 hook deadline expired')
            if batch.terminal_clock(response,current): break
            time.sleep(.001)
        proof=batch.confirm(response,current,now)
        win.private_input()
        front=win.foreground()
        g.safe(not ob.error and front and win.pidof(front) in (host,shell) and g.last_input()==current,
               'ST01 authority lost at completion')
        ob.last=current
        hz=c.c_longlong()
        g.safe(win.api(win.K,'QueryPerformanceFrequency',win.D,win.P)(win.ref(hz)) and hz.value>0,
               'ST01 unknown QPC frequency')
        n=proof['raw_inserted']+(proof['mask_receipt'] or {}).get('inserted',0)
        evidence.update(product_ordinal=bridge.ordinal,prepare_sequence=t.sequence,expected=batch.expected,
                        observed=batch.seen,sent=n,keyboard=n,mouse=0,clock_matched=True,after_tick=current,
                        qpc_ns=proof['send_begin_qpc']*10**9//hz.value,qpc_frequency=hz.value,
                        physical_receipt=proof)
        phase='matched'
    except BaseException as exc:
        bridge.failed=True
        ob.error=ob.error or (str(exc) if isinstance(exc,g.Interference) else 'ST01 protocol or receipt failed')
        evidence.update(failure=ob.error)
        if batch is not None:
            evidence.update(observed_before_failure=batch.seen,accepted_edges=list(batch.edges))
        raise
    finally:
        ob.batch=None
        evidence['input_timing']=dict(phase=phase,exit_ns=time.perf_counter_ns(),
                                      clock_transitions=list(batch.clock) if batch else [ob.last])
        session.run.record('injections',**evidence,error=ob.error)


def audit(proof,action,ids,tid,aux,ordinal):
    """Replay only recorded facts; the synthetic tokens below never enter a live transport."""
    try:
        require(type(proof) is dict and type(ordinal) is int and 1<=ordinal<=len(ORDER)
                and type(action) is int and action==ORDER[ordinal-1] and proof['product_ordinal']==ordinal
                and proof['scope']=='ST01' and proof['home_tid']==tid and proof['aux_hwnd']==aux,
                'ST01 evidence scope, order or product identity mismatch')
        n=len(RECIPES[action]); m=2 if action==1 else 0
        digests=proof['tag_sha256']
        require(type(digests) is list and len(digests)==n+m==len(set(digests))
                and all(type(h) is str and re.fullmatch('[0-9a-f]{64}',h) for h in digests),'ST01 nonce ledger')
        raw=proof['raw_receipt']; mask=proof['mask_receipt']
        tags=tuple(range(11,11+n)); masks=(91,92)[:m]
        send_clock='send_clock_format' in proof
        require(not send_clock or (type(proof['send_clock_format']) is int
                and proof['send_clock_format']==g.SEND_CLOCK_FORMAT
                and 'prepare_stamp_tick64' in proof),'ST01 invalid clock format')
        gen=((g.SEND_CLOCK_FORMAT<<32)|ordinal) if send_clock else ordinal
        ready=g.READY.pack(0,proof['recipe'],proof['bridge_pid'],proof['host_pid'],proof['shell_pid'],
                proof['raw_observed'],proof['mask_observed'],proof['native_before_tick'],proof['home_hwnd'],
                proof['prepare_sequence'],gen,proof['expiry_tick64'],
                proof['prepare_stamp_tick64'] if send_clock else proof['raw_stamp_tick64'],
                *proof['raw_codes'],*([0]*(8-n)),*tags,*([0]*(8-n)),*masks,*([0]*(2-m)))
        t=Ticket.parse_checked(ready,action,proof['native_before_tick'],ids,proof['prepared_tick64'],ordinal)
        batch=Batch(t,None,aux,tid); batch.arm()
        for e in proof['edges']:
            require(e['tag_matched'] is True and type(e['index']) is int and e['index']>=0 and
                    e['kind'] in ('raw','mask'),'ST01 unverified hook tag')
            marker=(tags if e['kind']=='raw' else masks)[e['index']]
            batch.observe(marker,e['tick'],e['flags'],e['observed_tick'],e['keyboard'],e['code'],e['qpc'],
                          tuple(e[k] for k in ('hwnd','pid','active','focus','thread')))
        for stamp in proof['clock_transitions']: batch.sample_clock(stamp)
        alt=(g.MASK_RECEIPT.pack(*raw,mask['state'],mask['inserted'],mask['recovery'],mask['reserved'],
                                 mask['begin_qpc'],mask['end_qpc']) if action==1 else bytes(24))
        sent=g.SENT.pack(proof['native_status'],proof['recipe'],proof['raw_inserted'],proof['raw_observed'],
            proof['host_receipt_length'],proof['mask_observed'],proof['native_before_tick'],proof['native_after_tick'],
            proof['prepare_sequence'],proof['send_begin_qpc'],proof['send_end_qpc'],proof['send_begin_tick64'],
            proof['send_end_tick64'],proof['receipt_qpc'],*raw,*([0]*(8-n)),*alt)
        rebuilt=batch.confirm(sent,proof['observed_final_tick'],proof['validated_tick64'])
        del rebuilt['tag_sha256']
        require(g._same_physical_record(rebuilt,{k:v for k,v in proof.items() if k!='tag_sha256'}),
                'ST01 receipt fields conflict with observations')
        return True
    except (KeyError,TypeError,ValueError,OverflowError,IndexError,struct.error,g.Interference) as exc:
        raise RuntimeError('invalid ST01 evidence') from exc


def audit_inputs(stream,initial,final,peer,pool):
    ids=(peer['verifier_pid'],peer['host_pid'],peer['shell_pid'],peer['home_hwnd'])
    require(ids[3]==pool['home'],'ST01 audit wrong Home')
    last,legacy,physical,nonces=initial,set(),{},set()
    last_send=0
    for item in stream:
        require(item.get('error') is None and all(type(item.get(k)) is int for k in
                ('before_tick','after_tick','sent','expected','observed')) and item['before_tick']==last and
                item['sent']==item['expected']==item['observed']>0,'incomplete input observation')
        if item.get('mode')=='st01-authenticated':
            ordinal=len(physical)+1
            require(ordinal<=len(ORDER),'unexpected extra ST01 injection')
            act=ORDER[ordinal-1]; proof=item['physical_receipt']
            audit(proof,act,ids,peer['home_tid'],_aux_target(act,pool),ordinal)
            tags=set(proof['tag_sha256'])
            require(all(type(item.get(k)) is int for k in ('qpc_frequency','qpc_ns','product_ordinal',
                    'prepare_sequence','recipe','verifier_pid','keyboard','mouse','hwnd','pid','foreground')) and item['qpc_frequency']>0 and
                    item['qpc_ns']==proof['send_begin_qpc']*10**9//item['qpc_frequency'] and
                    item['input_timing']['phase']=='matched' and
                    item['input_timing']['clock_transitions']==proof['clock_transitions'] and
                    item['prepare_sequence']==proof['prepare_sequence']==2*ordinal and
                    item['verifier_pid']==ids[0] and item['product_ordinal']==ordinal and
                    item['recipe']==act and item['chords']==CHORDS[act] and 'marker' not in item and
                    item['held']==[] and item['foreground']==item['hwnd']==ids[3] and item['pid']==ids[2]
                    and item['clock_matched'] is True and item['after_tick']==proof['observed_final_tick'] and
                    item['before_tick']==proof['native_before_tick'] and item['mouse']==0 and
                    item['sent']==item['keyboard']==proof['raw_observed']+proof['mask_observed'] and
                    not tags&nonces and last_send<proof['send_begin_qpc'],'invalid or replayed ST01 injection')
            nonces.update(tags); physical[ordinal]=item; last_send=proof['receipt_qpc']
        else:
            require('mode' not in item and type(item['marker']) is int and item['marker']>0 and
                    item['marker'] not in legacy and item['tick']==item['after_tick'] and
                    item.get('clock_matched') is True and 'physical_receipt' not in item,
                    'invalid synthetic navigation input')
            legacy.add(item['marker'])
        last=item['after_tick']
    require(last==final and len(physical)==len(ORDER),'ST01 clock discontinuity or missing authenticated gesture')
    return physical


def link(trace,record,action):
    require(type(trace) is dict and action==record['recipe'] and g._same_physical_record(
            trace,{k:v for k,v in record.items() if k not in ('error','time_ns')}),
            'ST01 action trace differs from independent injection log')


ROUTE_TOOLS={1:((1,1),),2:((7,0),),3:((10,0),),4:((29,3),),5:((20,1),),6:((12,1),),
             7:((3,1),),8:((10,0),(20,3))}
_ROUTE_LINE=re.compile(r't_us=(\d+) tool=(\d+) stage=(message|hook_message|reject) elapsed_us=\d+ status=(\d+)')


def audit_routes(lines,physical,windows):
    # The host log comes from the retained product. Observed UI alone does
    # not distinguish a registered WM_HOTKEY from a consuming low-level hook.
    from bisect import bisect_left,bisect_right
    parsed=[]
    for text in lines:
        match=_ROUTE_LINE.fullmatch(text.strip())
        if match:
            at,tool,stage,status=match.groups()
            parsed.append((int(at),int(tool),stage,int(status)))
    require(parsed,'missing host routing diagnostics')
    parsed.sort(key=lambda row:row[0])  # Preserve the original product order for equal microseconds.
    ticks=[v[0] for v in parsed]
    previous=0; count=0
    require(len(windows)==len(physical)==len(ORDER),'missing ST01 observation interval')
    for ordinal,window in enumerate(windows,1):
        item=physical[ordinal]; p=item['physical_receipt']; hz=item['qpc_frequency']
        act=item['recipe']; end=window['end_qpc']; start=p['send_begin_qpc']
        require(window['product_ordinal']==ordinal and type(end) is int and
                previous<start<=p['receipt_qpc']<=end,'stale or overlapping ST01 gesture observation')
        previous=end
        inside=parsed[bisect_left(ticks,start*10**6//hz):bisect_right(ticks,end*10**6//hz)]
        expected=ROUTE_TOOLS[act]
        require(len(inside)==len(expected),'missing, rejected, unexpected or repeated ST01 product route')
        for (_,tool,stage,status),(expected_tool,invoker) in zip(inside,expected):
            require(tool==expected_tool and stage in ('message','hook_message') and status==0 and
                    (stage=='message' or p['raw_receipt'][invoker]&1),'unverified ST01 host route or invoking edge')
            count+=1
    return count


def route_file(root):
    path=root/'data/hotkey-diag.log'
    require(path.is_file() and path.resolve()==path,'missing or redirected ST01 route log')
    return dict(path='data/hotkey-diag.log',size=path.stat().st_size,sha256=digest(path))


def audit_session(root,data,monitor,pool):
    v=data.get('st01_verifier'); require(type(v) is dict,'missing authenticated ST01 verifier')
    session=root.name
    require(root==OUT/session and root.resolve()==root and re.fullmatch(
        r'CoopSoak-\{[0-9A-F]{8}(?:-[0-9A-F]{4}){3}-[0-9A-F]{12}\}',session)
        and data['mode']=='full' and v['session']==session and
        type(v['baseline_sha256']) is str and re.fullmatch('[0-9a-f]{64}',v['baseline_sha256'])
        and v['baseline_sha256']==data['baseline']['sha256'],'unbound ST01 session')
    peer=v['peer']
    keys=('verifier_pid','host_pid','shell_pid','verifier_tid','home_tid','home_hwnd',
          'verifier_birth','host_birth','shell_birth')
    require(type(peer) is dict and set(peer)==set(keys) and all(type(peer[k]) is int and peer[k]>0 for k in keys),
            'invalid ST01 peer identity evidence')
    wire=HELLO.pack(0,*(peer[k] for k in keys))
    require(peer==identity(wire,peer['verifier_pid'],peer['verifier_birth'])
            and EXE.is_file() and EXE.resolve()==EXE and
            v['file']==dict(name=EXE.name,size=EXE.stat().st_size,sha256=digest(EXE)) and
            peer['home_hwnd']==pool['home'] and
            all(peer[k+'_pid']==monitor['pids'][k] and peer[k+'_birth']==monitor['created_100ns'][k]
                for k in ('host','shell')),'ST01 verifier, monitor or Home identity mismatch')
    expected=dict(pid=peer['verifier_pid'],creation_100ns=peer['verifier_birth'],exit_code=0,
                  drained=True,completed_ordinals=len(ORDER))
    require(g._same_physical_record(data.get('st01_bridge_exit'),expected) and
            g._same_physical_record(data['checks'].get('st01_verifier_cleanup'),expected) and
            data['phases'].get('st01_verifier_cleanup')=='passed','missing native ST01 verified cleanup')
    return peer

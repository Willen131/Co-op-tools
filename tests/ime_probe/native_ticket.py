# Purpose: authenticate each native IME edge and advance the input clock only on full proof.
# Entry: ImeBatch and issue(session-owned diagnostic DLL, fixed stage, retained identity).
# Scope: fixed N/I then SPACE only, no arbitrary key/payload or external clipboard.
# Ownership: independent hook compares fresh per-edge nonces; published rows omit keys and tags.
# Thread: existing private hook thread and serialized controller; no new hooks or idle work.
# Failure: foreign, out-of-order, partial, recycled or expired edges poison the observer.
import ctypes as c
import threading
import time
from input_guard import FixedTypingObserver,last_input,tick64,physical_qpc,safe,Interference

class Result(c.Structure):
    _fields_=[('inserted',c.c_uint32),('reserved',c.c_uint32),('begin',c.c_uint64),('end',c.c_uint64),
              ('begin_tick',c.c_uint64),('end_tick',c.c_uint64)]

class ImeBatch(FixedTypingObserver):
    def __init__(self,stage,tags,identity,check,prior):
        self.stage,self.tags,self.identity,self.focus_check,self.prior=stage,tags,identity,check,prior
        self.plan=((78,49),(73,23)) if stage==1 else ((32,57),) if stage==2 else ()
        self.edges=[];self.chain=[];self.failed=False;self.sealed=False;self.lock=threading.Lock()
        safe(self.plan and len(tags)==len(self.plan)*2 and len(set(t&0xffffffff for t in tags))==len(tags),
             'invalid fixed native IME ticket')
        self.arm=tick64();self.begin=physical_qpc()
    def sample(self):
        with self.lock:self._sample()
    def _sample(self):
        v=last_input()
        if not self.chain or self.chain[-1]!=v:self.chain.append(v)
    def observe(self,tag,stamp,flags,now,keyboard,vk,scan,qpc,focus):
        with self.lock:
            try:
                n=len(self.edges);safe(not self.failed and not self.sealed and n<len(self.tags)
                    and focus==self.identity and keyboard is True and tag==self.tags[n]
                    and self.arm<=now<self.arm+300 and 0<=stamp<=0xffffffff
                    and (not n or now>=self.edges[-1]['observed_tick64']), 'unattributed or expired native IME edge')
                key,sc=self.plan[n//2]
                safe(vk==key,'native IME vk_mismatch')
                safe(scan==sc,'native IME scan_mismatch')
                safe(flags==(0x90 if n%2 else 0x10),'native IME flags_mismatch')
                safe(self.begin<=qpc and (not n or self.edges[-1]['qpc']<=qpc),'native IME qpc_order')
                actual=now-((now-stamp)&0xffffffff)
                safe(self.arm<=actual<=now and (not n or actual>=self.last_stamp64),'native IME edge clock mismatch')
                self.last_stamp64=actual;self._sample()
                self.edges.append(dict(index=n,nonce_matched=True,tick=stamp,stamp64=actual,observed_tick64=now,qpc=qpc))
            except BaseException:
                self.failed=True;raise
    def seal(self,native):
        with self.lock:
            now=tick64();stamp=physical_qpc();self._sample();n=len(self.tags)
            safe(not self.failed and not self.sealed and native.inserted==len(self.edges)==n and
                 self.arm<=native.begin_tick<=native.end_tick<=now<self.arm+300 and
                 self.begin<=native.begin<=self.edges[0]['qpc']<=self.edges[-1]['qpc']<=native.end<=stamp and
                 self.edges[-1]['observed_tick64']<=now and
                 all(native.begin_tick<=e['stamp64']<=native.end_tick and
                     e['observed_tick64']>=e['stamp64'] for e in self.edges),'unverified native input receipt')
            expected=[self.prior]
            for e in self.edges:
                if e['tick']!=expected[-1]:expected.append(e['tick'])
            it=iter(expected)
            safe(self.chain[0]==self.prior and self.chain[-1]==expected[-1] and all(any(t==v for v in it) for t in self.chain),
                 'unattributed native IME clock change')
            self.sealed=True;h,p,t,b=self.identity
            return dict(stage=self.stage,hwnd=h,pid=p,tid=t,birth=b,inserted=n,edges=list(self.edges),
                        arm_tick64=self.arm,begin_tick64=native.begin_tick,end_tick64=native.end_tick,receipt_tick64=now,
                        prior_tick=self.prior,final_tick=self.chain[-1],transitions=list(self.chain),
                        send_begin_qpc=native.begin,send_end_qpc=native.end,receipt_qpc=stamp)

def issue(guard,stage,identity,check,native,process,job,path,attempt):
    attempt.update(stage=stage,native_call_started=False,ordered_hook_edges=0)
    guard.verify();safe(guard.batch is None and not guard.error and guard.thread.is_alive() and check()==identity,
                        'unavailable native IME observer')
    count=4 if stage==1 else 2 if stage==2 else 0
    tags=tuple(guard.legacy_token(63) for _ in range(count)) # non-reused tokens, not legacy send
    batch=ImeBatch(stage,tags,identity,check,guard.last)
    h,pid,tid,birth=identity
    guard.batch=batch
    try:
        batch.sample();safe(batch.chain==[guard.last] and check()==identity and not guard.error,'IME clock changed before send')
        out=Result()
        attempt['native_call_started']=True
        sent=native(stage,process,job,h,pid,tid,birth,str(path),guard.last,batch.arm,(c.c_uint64*count)(*tags),count,c.byref(out))
        attempt.update(native_return=int(sent),inserted=int(out.inserted),native_begin_qpc=int(out.begin),native_end_qpc=int(out.end))
        safe(sent==1 and out.inserted==count and out.reserved==0,'native IME send refused or partial')
        while True:
            batch.sample()
            safe(not guard.error and not batch.failed and tick64()<batch.arm+300,'native IME observer failed or expired')
            if len(batch.edges)==count and batch.chain[-1]==batch.edges[-1]['tick']:break
            time.sleep(.001)
        safe(check()==identity,'IME target changed before confirmation')
        proof=batch.seal(out)
        safe(not guard.error and guard.thread.is_alive() and last_input()==proof['final_tick'],'native IME authority lost')
        guard.last=proof['final_tick'];return proof
    except BaseException as exc:
        guard.error=guard.error or (str(exc) if isinstance(exc,Interference) else 'fixed native IME receipt rejected')
        raise
    finally:
        attempt['ordered_hook_edges']=len(batch.edges)
        guard.batch=None

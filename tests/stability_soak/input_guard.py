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


def tagged(payload,token,stamp,mouse_token=None):
    data = bytearray(payload)
    for i in range(0,len(data),40):
        keyboard = struct.unpack_from('<I',data,i)[0]==1
        struct.pack_into('<I',data,i+(16 if keyboard else 24),stamp)
        marker = token if keyboard or mouse_token is None else mouse_token
        struct.pack_into('<Q',data,i+(24 if keyboard else 32),marker)
    return bytes(data)


class Batch:
    def __init__(self,token,stamp,expected,kinds=None,mouse_token=None):
        self.token,self.stamp,self.expected = token,stamp,expected
        self.mouse_token = token if mouse_token is None else mouse_token
        self.kinds = kinds
        self.seen = 0
        self.first_hook = self.last_hook = None

    def observe(self,token,stamp,injected,now,keyboard=None,lower=False):
        reason = 'unattributed injection' if injected else 'external hardware input'
        safe(self.seen<self.expected,reason)
        expected_device = self.kinds[self.seen] if self.kinds is not None else keyboard
        safe(keyboard is None or expected_device==keyboard,reason)
        # The mouse hook can expose only a DWORD. Match a separately issued
        # DWORD marker exactly; never accept truncation of a keyboard marker.
        mouse = expected_device==0
        marker = self.mouse_token if mouse else self.token
        safe(injected and not lower and type(token) is int and token==marker and
             (not mouse or 0<token<=0xffffffff) and stamp==self.stamp and
             ((now-self.stamp)&0xffffffff)<=300,reason)
        # Only timestamp events that already passed attribution. Do not retain
        # external input details or perform I/O inside either hook.
        self.last_hook = (now, time.perf_counter_ns())
        if self.seen == 0:
            self.first_hook = self.last_hook
        self.seen += 1


# Fixed WU02 recipes only. This path cannot forward arbitrary INPUT packets.
PHYSICAL_RECIPES = {
    1:(18,32,0x10020,0x10012), 2:(112,0x10070), 3:(114,0x10072),
    4:(17,18,16,67,0x10043,0x10010,0x10012,0x10011),
    5:(18,86,0x10056,0x10012),
}
SELF_TAG = 0x434f4f5053454c46
MASK_CODES = (0xe8,0x100e8)
LLKHF_KNOWN = 0x01|0x02|0x10|0x20|0x80
MAX_DWORD,MAX_QWORD,MAX_QPC = 0xffffffff,0xffffffffffffffff,0x7fffffffffffffff
READY = struct.Struct('<8I5Q8I8Q2Q')
SENT = struct.Struct('<8I6Q8B24B')
MASK_RECEIPT = struct.Struct('<8B2Q')
# Fixed WU02 wire discriminator; ST01 keeps its independent product ordinal.
SEND_CLOCK_FORMAT = 0x43313901


def tick64():
    return api(K,'GetTickCount64',c.c_uint64)()


def physical_qpc():
    value = c.c_longlong()
    safe(api(K,'QueryPerformanceCounter',D,P)(ref(value)) and value.value>0,'physical input QPC unavailable')
    return value.value


def physical_qpc_hz():
    freq = c.c_longlong()
    safe(api(K,'QueryPerformanceFrequency',D,P)(ref(freq)) and freq.value>0,'physical input QPC frequency unavailable')
    return freq.value


def qpc_ns(value):
    return value*1000000000//physical_qpc_hz()


def physical_code(vk,flags):
    vk = {0xa0:16,0xa1:16,0xa2:17,0xa3:17,0xa4:18,0xa5:18}.get(vk,vk)
    return vk | (0x10000 if flags&0x80 else 0)


# The only Windows-assigned timestamp batch is the fixed WU02 search fixture.
# Every packet has its own nonce; actual LL hook timestamp, not GetTickCount
# at callback time, must account for the final GetLastInputInfo value.
WU02_UNICODE = tuple((ord(ch),up) for ch in 'wuxsample' for up in (False,True))


def _clock_subsequence(values,expected):
    pos = 0
    for value in values:
        while pos<len(expected) and value!=expected[pos]:
            pos += 1
        if pos==len(expected):
            return False
        pos += 1
    return True


class FixedTypingObserver:
    # Marker for the two fixed private typing fixtures only (never a sender).
    # The selected observer independently verifies its exact recipe and identity.
    pass


class Wu02UnicodeBatch(FixedTypingObserver):
    def __init__(self,tags,prior,identity):
        safe(type(tags) is tuple and len(tags)==len(WU02_UNICODE)
             and all(type(t) is int and MAX_DWORD<t<=MAX_QWORD and t!=SELF_TAG
                     and (t&MAX_DWORD) not in (0,SELF_TAG&MAX_DWORD) for t in tags)
             and len(set(tags))==len(set(t&MAX_DWORD for t in tags))==len(tags),
             'invalid fixed Unicode nonce sequence')
        safe(type(identity) is tuple and len(identity)==2 and
             type(identity[0]) is int and 0<identity[0]<=MAX_QWORD and
             type(identity[1]) is int and 0<identity[1]<=MAX_DWORD and
             type(prior) is int and 0<=prior<=MAX_DWORD,'invalid Unicode identity or prior clock')
        self.tags,self.prior,self.identity = tags,prior,identity
        self.edges,self.clock = [],[]
        self.armed=self.failed=self.sealed=False
        self.lock=threading.Lock()

    @property
    def expected(self):
        return len(WU02_UNICODE)

    @property
    def seen(self):
        return len(self.edges)

    def payload(self):
        return b''.join(struct.pack('<I4xHHII4xQ8x',1,0,scan,6 if up else 4,0,tag)
                        for (scan,up),tag in zip(WU02_UNICODE,self.tags))

    def arm(self,start_tick,start_qpc):
        with self.lock:
            safe(not self.armed and not self.failed and not self.sealed
                 and type(start_tick) is int and 0<start_tick<=MAX_QWORD-300
                 and type(start_qpc) is int and 0<start_qpc<=MAX_QPC,
                 'invalid Unicode send lifetime')
            self.start_tick,self.start_qpc=start_tick,start_qpc
            self.armed=True

    def _sample_locked(self,value):
        value = last_input() if value is None else value
        safe(type(value) is int and 0<=value<=MAX_DWORD,'invalid Unicode input clock')
        if not self.clock or self.clock[-1]!=value:
            self.clock.append(value)
        return value

    def sample_clock(self,value=None):
        with self.lock:
            return self._sample_locked(value)

    def observe(self,tag,stamp,flags,now,keyboard,vk,scan,qpc,focus,clock_value=None):
        with self.lock:
            try:
                n=self.seen
                safe(self.armed and not self.failed and not self.sealed and n<self.expected
                     and type(now) is int and self.start_tick<=now<self.start_tick+300,
                     'inactive or expired Unicode observer')
                code,up=WU02_UNICODE[n]
                safe(keyboard is True and all(type(x) is int for x in (tag,stamp,flags,vk,scan,qpc))
                     and tag==self.tags[n] and vk==0xe7 and scan==code and flags==(0x90 if up else 0x10)
                     and 0<=stamp<=MAX_DWORD and self.start_qpc<=qpc<=MAX_QPC
                     and focus==self.identity,'unauthenticated fixed Unicode packet')
                stamp64=now-(((now&MAX_DWORD)-stamp)&MAX_DWORD)
                safe(self.start_tick<=stamp64<=now and
                     (not self.edges or (stamp64>=self.edges[-1]['stamp64'] and
                                         now>=self.edges[-1]['observed_tick64'] and qpc>=self.edges[-1]['qpc'])),
                     'unattributed Unicode hook timestamp')
                current=self._sample_locked(clock_value)
                # Keep metadata only after verifying the published fixture
                # recipe; never retain the live nonce or any unrelated input.
                self.edges.append(dict(index=n,tag_matched=True,vk=vk,scan=scan,flags=flags,tick=stamp,
                                       stamp64=stamp64,observed_tick64=now,qpc=qpc,
                                       hwnd=focus[0],pid=focus[1],clock=current))
            except BaseException:
                self.failed=True
                raise

    def confirm(self,sent,final,now,send_end_qpc,receipt_qpc):
        with self.lock:
            try:
                safe(self.armed and not self.failed and not self.sealed
                     and type(sent) is int and sent==self.expected==self.seen
                     and type(now) is int and self.start_tick<=now<self.start_tick+300
                     and all(type(x) is int for x in (send_end_qpc,receipt_qpc))
                     and self.start_qpc<=send_end_qpc<=receipt_qpc<=MAX_QPC
                     and self.edges[-1]['observed_tick64']<=now
                     and self.edges[-1]['qpc']<=receipt_qpc,'incomplete fixed Unicode input')
                self._sample_locked(final)
                expected=[self.prior]
                for edge in self.edges:
                    if edge['tick']!=expected[-1]:
                        expected.append(edge['tick'])
                safe(self.clock[0]==self.prior and _clock_subsequence(self.clock,expected)
                     and final==self.edges[-1]['tick'],'unattributed Unicode input clock transition')
                self.sealed=True
                return dict(mode='wu02-fixed-unicode',hwnd=self.identity[0],pid=self.identity[1],
                            nonce_distinct=True,prior_tick=self.prior,final_tick=final,inserted=sent,
                            expected=self.expected,observed=self.seen,send_begin_tick64=self.start_tick,
                            send_begin_qpc=self.start_qpc,send_end_qpc=send_end_qpc,receipt_qpc=receipt_qpc,
                            validated_tick64=now,edges=list(self.edges),clock_transitions=list(self.clock))
            except BaseException:
                self.failed=True
                raise


def audit_wu02_unicode_receipt(proof,identity):
    # Replay accepted positions using dummy nonces, never a live nonce.
    try:
        safe(type(proof) is dict and proof['nonce_distinct'] is True
             and proof['mode']=='wu02-fixed-unicode' and type(proof['edges']) is list
             and len(proof['edges'])==len(WU02_UNICODE) and type(proof['clock_transitions']) is list
             and 0<len(proof['clock_transitions'])<=len(WU02_UNICODE)+1,
             'invalid Unicode receipt')
        tags=tuple(0x100000001+i for i in range(len(WU02_UNICODE)))
        batch=Wu02UnicodeBatch(tags,proof['prior_tick'],tuple(identity))
        batch.arm(proof['send_begin_tick64'],proof['send_begin_qpc'])
        batch.sample_clock(proof['prior_tick'])
        for i,e in enumerate(proof['edges']):
            safe(type(e['index']) is int and e['index']==i and e['tag_matched'] is True and
                 type(e['hwnd']) is int and type(e['pid']) is int,'unverified Unicode edge match')
            batch.observe(tags[i],e['tick'],e['flags'],e['observed_tick64'],True,e['vk'],e['scan'],
                          e['qpc'],(e['hwnd'],e['pid']),e['clock'])
        safe(_clock_subsequence(batch.clock,proof['clock_transitions']),'missing Unicode hook clock sample')
        batch.clock=[]
        for stamp in proof['clock_transitions']:
            batch.sample_clock(stamp)
        canonical=batch.confirm(proof['inserted'],proof['final_tick'],proof['validated_tick64'],
                                proof['send_end_qpc'],proof['receipt_qpc'])
        safe(_same_physical_record(canonical,proof),'Unicode evidence fields do not match replay')
        return canonical
    except (Interference,KeyError,IndexError,TypeError,ValueError,OverflowError,struct.error) as error:
        raise RuntimeError('invalid fixed Unicode receipt evidence') from error


class PhysicalTicket:
    @classmethod
    def parse(cls,wire,action,prior,identity,now):
        return cls._decode(wire,action,prior,identity,now,PHYSICAL_RECIPES,None)

    @classmethod
    def _decode(cls,wire,action,prior,identity,now,recipes,generation_expected):
        safe(type(action) is int and action in recipes,'unsupported physical recipe')
        safe(type(now) is int and 0<now<=MAX_QWORD and type(prior) is int and 0<=prior<=MAX_DWORD,
             'invalid physical ticket clock fields')
        safe(type(identity) in (tuple,list) and len(identity)==4 and
             all(type(p) is int and 0<p<=MAX_DWORD for p in identity[:3]) and
             type(identity[3]) is int and 0<identity[3]<=MAX_QWORD,'invalid physical ticket identity')
        safe(type(wire) is bytes and len(wire)==READY.size,'invalid physical PREPARE receipt shape')
        (status,a,bridge,host,shell,n,m,before,anchor,sequence,generation,expiry,stamp,*tail) = READY.unpack(wire)
        codes,tags,masks = tuple(tail[:8]),tuple(tail[8:16]),tuple(tail[16:18])
        expected = recipes[action]
        send_generation = (SEND_CLOCK_FORMAT if generation_expected is None
                           else (SEND_CLOCK_FORMAT<<32)|generation_expected)
        safe(status==0 and a==action and (bridge,host,shell,anchor)==tuple(identity)
             and min(bridge,host,shell,anchor)>0 and len({bridge,host,shell})==3
             and before==prior and 0<sequence<=0xffffffff and
             generation in ((0 if generation_expected is None else generation_expected),send_generation),
             'unbound physical PREPARE receipt')
        safe(n==len(expected) and m==(2 if action==1 else 0) and codes[:n]==expected
             and not any(codes[n:]) and not any(tags[n:]) and not any(masks[m:]),
             'unexpected physical recipe')
        all_tags = tags[:n]+masks[:m]
        safe(all(t and t!=SELF_TAG for t in all_tags) and len(set(all_tags))==n+m,
             'duplicate or invalid physical ticket tag')
        safe(0<stamp<=now<expiry and stamp&0xffffffff and 0<expiry-stamp<=500,
             'expired physical ticket')
        self = cls()
        self.send_clock = generation==send_generation
        self.action,self.prior,self.identity,self.sequence = action,prior,tuple(identity),sequence
        self.expiry,self.stamp,self.prepared = expiry,stamp,now
        self.codes,self.raw_tags,self.mask_tags = expected,tags[:n],masks[:m]
        self.invoker = n//2-1
        return self


class PhysicalBatch:
    def __init__(self,ticket,focus_check=None):
        self.ticket,self.focus_check = ticket,focus_check
        self.armed,self.failed,self.sealed = False,False,False
        self.raw,self.mask = 0,0
        self.edges,self.clock = [],[ticket.prior]

    @property
    def seen(self):
        return len(self.edges)

    @property
    def expected(self):
        return len(self.ticket.raw_tags)+len(self.ticket.mask_tags)

    def arm(self):
        safe(not self.armed and not self.failed and not self.sealed,'physical observer already armed')
        self.armed = True

    def sample_clock(self,stamp):
        safe(type(stamp) is int and 0<=stamp<=0xffffffff,'physical input clock unavailable')
        if not self.clock or self.clock[-1]!=stamp:
            self.clock.append(stamp)

    def checked_focus(self,focus,code):
        t = self.ticket
        bridge,host,shell,anchor = t.identity
        # The v2 Host claims every raw edge on the original verifier HWND,
        # and inserts its private mask while that foreground is still valid.
        # Only the legacy registered route can hand off later key-up edges.
        safe(type(focus) is tuple and len(focus)==2 and type(focus[0]) is int and
             0<focus[0]<=MAX_QWORD and type(focus[1]) is int and 0<focus[1]<=MAX_DWORD and
             (focus==(anchor,bridge) or (t.action!=1 and self.raw>t.invoker and code&0x10000
                                       and focus[0]!=anchor and focus[1] in (host,shell))),
             'physical input focus uncertain')
        return dict(hwnd=focus[0],pid=focus[1])

    def observe(self,tag,stamp,flags,now,keyboard,code,qpc,focus,clock_value=None):
        t = self.ticket
        try:
            safe(self.armed and not self.failed and not self.sealed and t.prepared<=now<t.expiry,
                 'inactive or expired physical observer')
            safe(all(type(x) is int for x in (tag,stamp,flags,now,code,qpc)) and
                 0<tag<=MAX_QWORD and 0<=stamp<=MAX_DWORD and 0<=flags<=MAX_DWORD and
                 flags&~LLKHF_KNOWN==0 and 0<now<=MAX_QWORD and 0<qpc<=MAX_QPC,
                 'invalid physical edge fields')
            safe(keyboard is True and flags&0x10 and not flags&0x02,
                 'hardware or lower-integrity physical input')
            safe(bool(code&0x10000)==bool(flags&0x80) and
                 (not self.edges or qpc>=self.edges[-1]['qpc'] and
                      (not t.send_clock or now>=self.edges[-1]['observed_tick'])),'incorrect physical edge')
            focus_record = self.checked_focus(focus,code)
            if self.raw<len(t.raw_tags) and tag==t.raw_tags[self.raw]:
                # For the SEND-stamped format, these observations remain provisional:
                # confirm binds every edge to the subsequently returned native window.
                stamp64 = now-(((now&MAX_DWORD)-stamp)&MAX_DWORD)
                timed = t.prepared<=stamp64<=now if t.send_clock else stamp==(t.stamp&MAX_DWORD)
                safe(code==t.codes[self.raw] and timed,'raw physical edge mismatch')
                kind,index = 'raw',self.raw
                self.raw += 1
            elif self.mask<len(t.mask_tags) and tag==t.mask_tags[self.mask]:
                stamp64 = now-(((now&0xffffffff)-stamp)&0xffffffff)
                safe(self.raw>t.invoker and code==MASK_CODES[self.mask] and t.stamp<=stamp64<=now,
                     'unauthenticated or premature physical mask edge')
                kind,index = 'mask',self.mask
                self.mask += 1
            else:
                safe(False,'unknown, duplicate or out-of-order physical input tag')
            if clock_value is not None:
                self.sample_clock(clock_value)
            # Only known fixture events are retained, never external keys or details.
            # Never persist a live ticket nonce. Retain only its matched position,
            # original hook properties, and the authenticated match fact.
            self.edges.append(dict(kind=kind,index=index,code=code,tag_matched=True,flags=flags,keyboard=keyboard,
                                   tick=stamp,observed_tick=now,qpc=qpc,**focus_record))
        except BaseException:
            self.failed = True
            raise

    def failure_diagnostic(self,wire):
        # Failure-only. Snapshot only edges that already passed exact tag,
        # recipe, desktop and focus checks. Never record a nonce, arbitrary
        # key, window detail, raw response bytes or unaccepted hook event.
        t = self.ticket
        edges = [{k:e[k] for k in ('kind','index','tick','observed_tick','qpc')}
                 for e in list(self.edges)]
        row = dict(edges=edges,raw_observed=sum(e['kind']=='raw' for e in edges),
                   mask_observed=sum(e['kind']=='mask' for e in edges),
                   prepared_tick64=t.prepared,expiry_tick64=t.expiry)
        if type(wire) is not bytes or len(wire)!=SENT.size:
            return row
        (status,action,inserted,n,length,m,before,after,sequence,start,end,start_tick,end_tick,
         receipt,*_) = SENT.unpack(wire)
        expected_length = 24 if t.action==1 else len(t.raw_tags)
        # Validate the fixed header, identity and bounded clocks before
        # retaining purely numeric metadata. Not a confirmed receipt:
        # hook completion, input-clock attribution and payload audits still
        # belong exclusively to confirm(); this never updates last input.
        if (status in (0,1) and action==t.action and sequence==t.sequence and before==t.prior
                and n==len(t.raw_tags) and m==len(t.mask_tags) and inserted<=n
                and length in (0,expected_length) and (status!=0 or inserted==n and length==expected_length)
                and 0<start<=end<=receipt<=MAX_QPC and t.prepared<=start_tick<=end_tick<t.expiry):
            row['native_send_shape'] = dict(status=status,raw_inserted=inserted,raw_count=n,
                mask_count=m,receipt_length=length,before_tick=before,after_tick=after,
                send_begin_qpc=start,send_end_qpc=end,receipt_qpc=receipt,
                send_begin_tick64=start_tick,send_end_tick64=end_tick)
        return row

    def send_clock_matches(self,wire,final_tick):
        # No inference from callback time alone: the terminal OS-stamped key-up
        # (or authenticated last Alt+Space mask) must have the actual event time.
        t=self.ticket
        if (not self.armed or self.failed or self.seen!=self.expected or self.raw!=len(t.codes)
                or self.mask!=len(t.mask_tags) or type(wire) is not bytes or len(wire)!=SENT.size
                or type(final_tick) is not int or final_tick==t.prior):
            return False
        status,action,inserted,n,length,m,before,after,seq,q0,q1,begin,end,qr,*_=SENT.unpack(wire)
        if not (status==0 and action==t.action and inserted==n==self.raw and m==self.mask
                and length==(24 if m else n) and before==t.prior and after==final_tick and seq==t.sequence
                and t.prepared<=begin<=end<t.expiry and 0<q0<=q1<=qr):
            return False
        terminal=[]
        for edge in self.edges:
            at=edge['observed_tick']
            event=at-(((at&MAX_DWORD)-edge['tick'])&MAX_DWORD)
            if not (begin<=event<=end and q0<=edge['qpc']<=(q1 if edge['kind']=='raw' else qr)):
                return False
            if edge['kind']=='raw' and edge['index']!=n-1:
                if event!=begin:
                    return False
            elif edge['index']==(m-1 if edge['kind']=='mask' else n-1):
                terminal.append((event,at))
        # Tick slots are not provenance. A carry presents only with the same
        # independently authenticated event tick, hook observation and native clock.
        latest=max(event for event,_ in terminal)
        return any(event==latest and (event&MAX_DWORD)==final_tick and
                   (event==begin or event==at) for event,at in terminal)

    def terminal_clock(self,wire,final_tick):
        if self.seen!=self.expected or not self.edges:
            return False
        if self.ticket.send_clock:
            return self.send_clock_matches(wire,final_tick)
        if final_tick==self.edges[-1]['tick']:
            return True
        # The v2 Alt+Space route has raw events explicitly stamped at PREPARE
        # and two Host mask events with OS-assigned times. GetLastInputInfo need
        # not follow the last hook message's time: the last mask may remain the
        # session clock after both authenticated raw key-up events. Accept only
        # that final mask, corroborated by native SEND and the actual clock.
        t = self.ticket
        if t.action!=1 or self.raw!=4 or self.mask!=2 or self.edges[-1]['kind']!='raw' or final_tick==t.prior:
            return False
        mask = next(e for e in reversed(self.edges) if e['kind']=='mask')
        now,stamp = mask['observed_tick'],mask['tick']
        stamp64 = now-(((now&0xffffffff)-stamp)&0xffffffff)
        if final_tick!=stamp or not t.stamp<stamp64<=now or type(wire) is not bytes or len(wire)!=SENT.size:
            return False
        status,action,inserted,n,length,m,before,after,sequence,*_ = SENT.unpack(wire)
        return (status==0 and action==1 and inserted==n==4 and length==24 and m==2
                and before==t.prior and after==final_tick and sequence==t.sequence)

    def confirm(self,wire,final_tick,now):
        t = self.ticket
        safe(not self.sealed,'physical receipt already consumed')
        self.sealed = True
        safe(self.armed and not self.failed and type(now) is int and now<t.expiry and self.seen==self.expected
             and self.raw==len(t.raw_tags) and self.mask==len(t.mask_tags), 'incomplete physical input')
        safe(not t.send_clock or self.edges[-1]['observed_tick']<=now,
             'physical receipt validated before last hook')
        safe(type(wire) is bytes and len(wire)==SENT.size,'invalid physical SEND receipt shape')
        (status,action,inserted,n,length,m,before,after,sequence,start,end,start_tick,end_tick,receipt,*tail)=SENT.unpack(wire)
        raw,alt = tuple(tail[:8]),bytes(tail[8:])
        expected = [t.prior]
        for e in self.edges:
            if e['tick']!=expected[-1]: expected.append(e['tick'])
        self.sample_clock(final_tick)
        # Last-input can advance before its hook is delivered, or return to the
        # exact old raw timestamp after auto-timestamped mask input. Every sampled
        # transition must still be an ordered subsequence of accepted edges.
        pos = 0
        for stamp in self.clock:
            while pos<len(expected) and expected[pos]!=stamp: pos += 1
            safe(pos<len(expected),'unattributed physical input clock transition')
            pos += 1
        safe(self.terminal_clock(wire,final_tick) and after in expected,'unattributed final physical input clock')
        safe(status==0 and action==t.action and inserted==n==self.raw and m==self.mask
             and before==t.prior and sequence==t.sequence and all(0<=b<=31 for b in raw[:n])
             and not any(raw[n:]) and 0<start<=end<=receipt<=MAX_QPC
             and t.prepared<=start_tick<=end_tick<t.expiry and end_tick<=now
             and all(start<=e['qpc']<=receipt for e in self.edges),'unverified native physical SEND')
        mask_proof = None
        if t.action==1:
            seen0,seen1,seen2,seen3,state,count,recovery,reserved,begin,finish = MASK_RECEIPT.unpack(alt)
            safe(length==24 and (seen0,seen1,seen2,seen3)==raw[:4] and all(b&1 for b in raw[:4])
                 and state==2 and count==2 and recovery==reserved==0
                 and start<=begin<=finish<=receipt and
                 all(begin<=e['qpc']<=receipt for e in self.edges if e['kind']=='mask'),
                 'unverified native AltSpace mask receipt')
            mask_proof = dict(state=state,inserted=count,recovery=recovery,reserved=reserved,
                              begin_qpc=begin,end_qpc=finish)
        else:
            safe(length==n and not any(alt),'unexpected native mask receipt')
        return dict(recipe=t.action,bridge_pid=t.identity[0],host_pid=t.identity[1],shell_pid=t.identity[2],
                    anchor=t.identity[3],prepare_sequence=t.sequence,expiry_tick64=t.expiry,
                    raw_stamp_tick64=start_tick if t.send_clock else t.stamp,
                    **(dict(send_clock_format=SEND_CLOCK_FORMAT,prepare_stamp_tick64=t.stamp) if t.send_clock else {}),
                    prepared_tick64=t.prepared,validated_tick64=now,observed_final_tick=final_tick,
                    native_status=status,ticket_tags_distinct=True,
                    raw_codes=list(t.codes),raw_observed=self.raw,mask_observed=self.mask,raw_inserted=inserted,
                    raw_receipt=list(raw[:n]),mask_receipt=mask_proof,host_receipt_length=length,
                    send_begin_qpc=start,send_end_qpc=end,send_begin_tick64=start_tick,send_end_tick64=end_tick,
                    receipt_qpc=receipt,native_before_tick=before,native_after_tick=after,
                    edges=list(self.edges),clock_transitions=list(self.clock))


def _same_physical_record(a,b):
    if type(a) is not type(b): return False
    if type(a) is dict:
        return a.keys()==b.keys() and all(_same_physical_record(a[k],b[k]) for k in a)
    if type(a) is list:
        return len(a)==len(b) and all(_same_physical_record(x,y) for x,y in zip(a,b))
    return a==b


def audit_physical_receipt(proof,action,identity):
    # Pure evidence replay: never reconstruct/input a live nonce. Fixed synthetic
    # indices stand for the runtime authenticated matches recorded in edges.
    # Cross-check identity and the actual product route separately in the gate.
    try:
        safe(type(proof) is dict and type(action) is int and action in PHYSICAL_RECIPES
             and proof['ticket_tags_distinct'] is True,'invalid physical evidence')
        n = len(PHYSICAL_RECIPES[action]); m = 2 if action==1 else 0
        identity = tuple(identity)
        tags = tuple(range(1,n+1)); masks = (17,18)[:m]
        ready = READY.pack(0,proof['recipe'],proof['bridge_pid'],proof['host_pid'],proof['shell_pid'],
                           proof['raw_observed'],proof['mask_observed'],proof['clock_transitions'][0],
                           proof['anchor'],proof['prepare_sequence'],proof.get('send_clock_format',0),
                           proof['expiry_tick64'],proof.get('prepare_stamp_tick64',proof['raw_stamp_tick64']),
                           *proof['raw_codes'],*([0]*(8-n)),*tags,*([0]*(8-n)),*masks,*([0]*(2-m)))
        ticket = PhysicalTicket.parse(ready,action,proof['native_before_tick'],identity,proof['prepared_tick64'])
        batch = PhysicalBatch(ticket); batch.arm()
        for e in proof['edges']:
            safe(e['tag_matched'] is True and type(e['index']) is int and e['index']>=0 and
                 e['kind'] in ('raw','mask') and all(type(e[k]) is int for k in ('hwnd','pid')),
                 'unverified physical edge match')
            fake_tag = (tags if e['kind']=='raw' else masks)[e['index']]
            batch.observe(fake_tag,e['tick'],e['flags'],e['observed_tick'],e['keyboard'],e['code'],e['qpc'],
                          (e['hwnd'],e['pid']))
        for stamp in proof['clock_transitions']: batch.sample_clock(stamp)
        raw = proof['raw_receipt']
        mask = proof['mask_receipt']
        alt = MASK_RECEIPT.pack(*raw,mask['state'],mask['inserted'],mask['recovery'],mask['reserved'],
                                mask['begin_qpc'],mask['end_qpc']) if action==1 else bytes(24)
        wire = SENT.pack(proof['native_status'],proof['recipe'],proof['raw_inserted'],proof['raw_observed'],
                         proof['host_receipt_length'],proof['mask_observed'],proof['native_before_tick'],
                         proof['native_after_tick'],proof['prepare_sequence'],proof['send_begin_qpc'],proof['send_end_qpc'],
                         proof['send_begin_tick64'],proof['send_end_tick64'],proof['receipt_qpc'],
                         *raw,*([0]*(8-n)),*alt)
        canonical = batch.confirm(wire,proof['observed_final_tick'],proof['validated_tick64'])
        safe(_same_physical_record(canonical,proof),'physical evidence fields do not match replay')
        return canonical
    except (Interference,KeyError,IndexError,TypeError,ValueError,OverflowError,struct.error) as error:
        raise RuntimeError('invalid native physical receipt evidence') from error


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


def await_search_focus(guard,batch,proof,sample,evidence):
    # Only after the original six edges and native SEND are sealed. Keep the
    # hook armed (extra edges fail) and the OLD last-input clock uncommitted.
    safe(guard.batch is batch and batch.sealed and not batch.failed and batch.ticket.action==proof['recipe']==1,
         'unverified post-confirm search scope')
    hz=physical_qpc_hz()
    limit=proof['send_begin_qpc']+15*hz//1000
    samples=[]; target=None
    def authority():
        safe(guard.batch is batch and batch.sealed and not batch.failed and not guard.error
             and guard.thread.is_alive() and last_input()==proof['observed_final_tick'],
             'post-confirm focus input authority lost')
        win.private_input()
        now=tick64()
        safe(now<batch.ticket.expiry==proof['expiry_tick64'],'post-confirm focus ticket expired')
        return now
    while True:
        first_tick=authority(); begin=physical_qpc()
        safe(proof['receipt_qpc']<=begin and (not samples or samples[-1]['end_qpc']<=begin<=limit),
             'post-confirm focus deadline or clock changed')
        row=sample(bool(samples))
        final_tick=authority(); end=physical_qpc()
        safe(begin<=end and first_tick<=final_tick,'post-confirm focus clock changed')
        if not samples and row['kind']=='strict':
            return # Existing strict path has no retry or new score.
        safe(row['kind'] in ('no-foreground','search-null-focus','search-focused'),'unknown post-confirm focus state')
        if row['kind']!='no-foreground':
            if target is None: target=row['hwnd']
            safe(row['hwnd']==target,'post-confirm search HWND changed')
        row=dict(row,begin_qpc=begin,end_qpc=end,tick64=final_tick,clock_tick=proof['observed_final_tick'])
        samples.append(row)
        evidence['post_confirm_focus_attempt']=list(samples)
        safe(end<=limit,'post-confirm focus deadline exceeded')
        if row['kind']=='search-focused':
            safe(len(samples)>=2,'post-confirm focus missing pending sample')
            evidence['post_confirm_focus']=dict(samples=samples)
            del evidence['post_confirm_focus_attempt']
            return
        safe(len(samples)<32 and end<limit,'post-confirm focus unresolved')
        time.sleep(.001)


class InputGuard:
    def __init__(self,run):
        self.run = run
        self.batch = self.error = None
        self.physical_tags,self.physical_tickets = set(),set()
        self.legacy_tags,self.legacy_low_tags = set(),set()
        self.retired_anchors = set()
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
                        if isinstance(batch,FixedTypingObserver):
                            safe(keyboard and msg in (0x100,0x101) and
                                 bool(flags&0x80)==(msg==0x101),'unexpected fixed typing keyboard message')
                            focus=batch.focus_check()
                            batch.observe(extra,stamp,flags,tick64(),True,D.from_address(address).value,
                                          D.from_address(address+4).value,physical_qpc(),focus)
                        elif isinstance(batch,PhysicalBatch):
                            safe(keyboard and msg in (0x100,0x101,0x104,0x105) and
                                 bool(flags&0x80)==(msg in (0x101,0x105)), 'unexpected physical keyboard message')
                            vk = D.from_address(address).value
                            focus = batch.focus_check()
                            batch.observe(extra,stamp,flags,tick64(),keyboard,physical_code(vk,flags),
                                          physical_qpc(),focus,clock_value=last_input())
                        else:
                            batch.observe(extra,stamp,injected,tick(),keyboard,lower=bool(flags&2))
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

    def retire_anchor(self,hwnd):
        if type(hwnd) is int and hwnd>0:
            self.retired_anchors.add(hwnd)

    def clear_retired_anchors(self):
        self.retired_anchors.clear()

    def _retired_destroyed_anchor(self,hwnd):
        # Win11 Build 26300 can transiently return an already-destroyed owned
        # fixture anchor from GetForegroundWindow() between theme teardown and
        # SetForegroundWindow(). Reject every live handle, valid PID/TID, or
        # unverified HWND.
        if hwnd not in self.retired_anchors or win.is_window(hwnd):
            return False
        c.set_last_error(0)
        pid = D()
        tid = win.window_pid(hwnd,ref(pid))
        err = c.get_last_error()&0xffffffff
        return not tid and not pid.value and err==1400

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
            if front:
                if win.pidof(front) in win.job_pids():
                    self.retired_anchors.discard(front)
                elif not self._retired_destroyed_anchor(front):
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

    def legacy_token(self,bits):
        # Avoid cross-batch replays and even low-DWORD aliases between devices.
        # A random, independent mouse token is not a shortened keyboard token.
        for _ in range(64):
            token = secrets.randbits(bits)
            low = token&0xffffffff
            if (0<token<(1<<bits) and (bits==32 or token>0xffffffff) and
                    token!=SELF_TAG and low not in (0,SELF_TAG&0xffffffff) and
                    token not in self.physical_tags and token not in self.legacy_tags and low not in self.legacy_low_tags):
                self.legacy_tags.add(token)
                self.legacy_low_tags.add(low)
                return token
        safe(False,'could not issue unique private input marker')

    def _aligned_tick(self,w,pid):
        # Wait up to one 15.625ms Windows tick so legacy SendInput begins right
        # after a fresh tick transition instead of straddling a boundary.
        start = tick()
        deadline = time.perf_counter()+.020
        current = start
        for _ in range(40):
            if current and current!=start:
                break
            if time.perf_counter()>=deadline:
                break
            checkpoint()
            safe(not self.error,self.error or 'input hook lost')
            safe(pid in win.job_pids() and win.pidof(w)==pid and win.foreground()==w and
                 win.is_visible(w) and not win.is_icon(w) and
                 win.gui_state(w).get('focus')==w,'input focus lost')
            time.sleep(.0005)
            current = tick()
        return current

    def send(self,fn,count,data,size,w,pid,trace=None):
        checkpoint()
        safe(size==40 and len(data)==count*size and pid in win.job_pids() and
             win.pidof(w)==pid and win.foreground()==w and win.is_visible(w) and
             not win.is_icon(w) and win.gui_state(w).get('focus')==w,'unsafe input target')
        kinds = [struct.unpack_from('<I',data,i)[0] for i in range(0,len(data),40)]
        safe(count and all(k in (0,1) for k in kinds),'unsupported INPUT type')
        stamp = self._aligned_tick(w,pid)
        safe(stamp,'zero input stamp would request system timestamp')
        keyboard_token = self.legacy_token(63) if any(kinds) else None
        mouse_token = self.legacy_token(32) if not all(kinds) else None
        # Preserve the existing batch marker used for log correlation. A mouse-
        # only batch uses its actual DWORD, mixed batches use the keyboard marker.
        batch = Batch(keyboard_token or mouse_token,stamp,count,kinds,mouse_token=mouse_token)
        data = tagged(data,batch.token,stamp,mouse_token)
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
            safe(current==stamp and len(transitions)<=2,'last input not attributable to batch')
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


    def send_wu02_unicode(self,fn,w,pid,trace=None):
        checkpoint()
        # This entry takes no arbitrary keyboard payload. The desktop driver
        # gives it only the already-verified search window's HWND/PID.
        def focus_check():
            win.private_input()
            safe(win.foreground()==w and win.pidof(w)==pid and pid in win.job_pids()
                 and win.is_visible(w) and not win.is_icon(w)
                 and win.gui_state(w).get('focus')==w,'fixed Unicode target lost')
            return w,pid
        safe(self.batch is None and not self.error and self.thread.is_alive(),'Unicode observer unavailable')
        focus_check()
        tags=tuple(self.legacy_token(63) for _ in WU02_UNICODE)
        batch=Wu02UnicodeBatch(tags,self.last,(w,pid))
        data=batch.payload()
        batch.focus_check=focus_check
        self.batch=batch
        evidence=dict(hwnd=w,pid=pid,mode='wu02-fixed-unicode',before_tick=self.last,tick=0,
                      expected=batch.expected,keyboard=batch.expected,mouse=0)
        phase='preflight'
        try:
            safe(focus_check()==(w,pid) and batch.sample_clock()==self.last and not self.error,
                 'Unicode input clock changed before send')
            deadline=time.perf_counter()+.30
            phase='send'
            start_tick=tick64()
            start=physical_qpc()
            batch.arm(start_tick,start)
            sent=fn(batch.expected,data,40)
            end=physical_qpc()
            evidence.update(qpc_ns=qpc_ns(start),sent=sent)
            phase='observe'
            safe(type(sent) is int and sent==batch.expected,'partial Unicode SendInput')
            while True:
                safe(not self.error and not batch.failed,self.error or 'Unicode input hook rejected')
                current=batch.sample_clock()
                now=tick64()
                safe(now<start_tick+300 and time.perf_counter()<deadline,'fixed Unicode input expired')
                if batch.seen==batch.expected and current==batch.edges[-1]['tick']:
                    break
                if batch.seen==batch.expected:
                    safe(current in (batch.prior,*(e['tick'] for e in batch.edges)),
                         'unattributed Unicode input clock transition')
                time.sleep(.001)
            focus_check()
            safe(not self.error and last_input()==current,'Unicode input authority lost')
            proof=batch.confirm(sent,current,tick64(),end,physical_qpc())
            safe(not self.error and self.thread.is_alive(),'Unicode input observer lost')
            evidence.update(after_tick=current,clock_matched=True,observed=batch.seen,unicode_receipt=proof)
            self.last=current
            phase='matched'
            return start
        except BaseException as error:
            self.error=self.error or (str(error) if isinstance(error,Interference) else 'fixed Unicode input failed')
            evidence['failure']=self.error
            raise
        finally:
            self.batch=None
            evidence.update(observed=batch.seen,input_timing=dict(phase=phase,clock_transitions=list(batch.clock),
                                                                 edges=list(batch.edges)))
            if trace is not None:
                trace.update(evidence)
            self.run.record('injections',**evidence,error=self.error)


    def send_physical(self,action,bridge,w,pid,focus_check,trace=None,post_confirm=None):
        checkpoint()
        safe(post_confirm is None or action==1 and callable(post_confirm),'invalid post-confirm focus scope')
        safe(type(action) is int and action in PHYSICAL_RECIPES,'unsupported physical recipe')
        identity = tuple(bridge.identity)
        safe(len(identity)==4 and (pid,w)==(identity[0],identity[3]) and self.batch is None
             and all(p in win.job_pids() for p in identity[:3]) and focus_check()==(w,pid),
             'unverified physical input target')
        ticket = batch = response = None
        issued = False
        evidence = dict(hwnd=w,pid=pid,before_tick=self.last,mode='physical-ticket')
        phase = 'prepare'
        try:
            ticket = PhysicalTicket.parse(bridge.prepare(action,self.last),action,self.last,identity,tick64())
            # Legacy receipts remain replayable, but a stale native verifier
            # cannot send on the live C19 path. The finally branch cancels.
            safe(ticket.send_clock,'obsolete physical SEND clock format')
            key = (ticket.identity[0],ticket.sequence)
            tags = set(ticket.raw_tags+ticket.mask_tags)
            safe(key not in self.physical_tickets and not (tags&self.physical_tags),'replayed physical ticket')
            self.physical_tickets.add(key); self.physical_tags.update(tags)
            batch = PhysicalBatch(ticket,focus_check)
            self.batch = batch
            evidence.update(marker=len(self.physical_tickets),tick=ticket.stamp&0xffffffff,
                            expected=batch.expected,keyboard=batch.expected,mouse=0)
            safe(not self.error and last_input()==self.last and focus_check()==(w,pid),
                 'physical preflight focus or input clock changed')
            phase = 'send'
            batch.arm()
            issued = True
            response = bridge.send(ticket.sequence)
            phase = 'observe'
            while True:
                safe(not self.error,self.error or 'physical hook lost')
                now,current = tick64(),last_input()
                batch.sample_clock(current)
                safe(now<ticket.expiry,'physical observer expired')
                if batch.terminal_clock(response,current):
                    break
                time.sleep(.001)
            proof = batch.confirm(response,current,now)
            if post_confirm is not None:
                await_search_focus(self,batch,proof,post_confirm,evidence)
                safe(not self.error and last_input()==current,'physical input authority lost after completion')
            else:
                # Fast product overlays (clipboard/picker) may already be mid cross-process
                # SetForegroundWindow/SetFocus handoff right after the sealed receipt.
                settle_end = time.perf_counter()+.015
                while True:
                    thread = getattr(self,'thread',None)
                    safe(not self.error and (thread is None or thread.is_alive()) and last_input()==current,
                         'physical input authority lost at completion')
                    try:
                        if focus_check()[1] in identity[:3]:
                            break
                    except RuntimeError as err:
                        if (str(err) not in ('physical focus unavailable','unverified physical keyboard focus')
                                or time.perf_counter()>=settle_end or tick64()>=ticket.expiry):
                            raise
                        time.sleep(0)
                        continue
                    safe(False,'physical input authority lost at completion')
            win.private_input()
            evidence.update(qpc_ns=qpc_ns(proof['send_begin_qpc']),tick=proof['raw_stamp_tick64']&MAX_DWORD,
                            after_tick=current,clock_matched=True,
                            sent=proof['raw_inserted']+(proof['mask_receipt'] or {}).get('inserted',0),
                            observed=batch.seen,physical_receipt=proof)
            self.last = current
            phase = 'matched'
            return proof['send_begin_qpc']
        except BaseException as error:
            self.error = self.error or (str(error) if isinstance(error,Interference) else 'physical bridge failed')
            evidence['failure'] = self.error
            if batch is not None:
                try:
                    evidence['physical_failure_diagnostic'] = batch.failure_diagnostic(response)
                except BaseException:
                    pass  # diagnostic must not replace the original fail-closed error
            raise
        finally:
            if ticket is not None and not issued:
                try: bridge.cancel(ticket.sequence)
                except BaseException: self.error = self.error or 'physical ticket cancellation failed'
            self.batch = None
            evidence['input_timing'] = dict(phase=phase,exit_ns=time.perf_counter_ns(),
                                            clock_transitions=batch.clock if batch is not None else [self.last])
            if trace is not None: trace.update(evidence)
            self.run.record('injections',**evidence,error=self.error)

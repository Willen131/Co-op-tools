# Purpose: reject malformed, replayed or substituted ST01 evidence
# Entry: unittest discovery or python -B tests/stability_soak/test_st01_authenticated.py
# Scope: offline synthetic protocol and observation fixtures only
# Thread: serial unittest assertions over in-memory evidence
# Ownership: mock identities, timestamps, recipe tags and diagnostics
# Failure: foreign input, partial observations and ambiguous routes cannot pass
# Offline adversarial fixtures for the ST01 controller. Never open the desktop or an input pipe.
import copy
import struct
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock,patch

import input_guard as guard
import st01_bridge as s

IDS = (10,20,30,500)
BIRTHS = (1000,1001,1002)
HELLO = (0,*IDS[:3],15,35,IDS[3],*BIRTHS)


def ticket(action=1, ordinal=1):
    codes = s.RECIPES[action]
    n,m = len(codes),2 if action==1 else 0
    d = [0,action,*IDS[:3],n,m,100,IDS[3],22,ordinal,650,200,
         *codes,*([0]*(8-n)),*range(61,61+n),*([0]*(8-n)),*([94,95] if m else [0,0])]
    return d


def checked(fields=None,action=1):
    fields = ticket(action) if fields is None else fields
    return s.Ticket.parse_checked(guard.READY.pack(*fields),action,100,IDS,201,1)


class Receipts(unittest.TestCase):
    def test_ordinal_and_recipes(self):
        self.assertEqual(len(s.ORDER),1022)
        self.assertEqual(s.ORDER[:8],(6,1,2,5,3,4,7,1))
        self.assertEqual(s.ORDER[52],8)
        self.assertEqual(s.ORDER.count(8),20)
        self.assertEqual(s.RECIPES[8],(114,0x10072,18,86,0x10056,0x10012))
        self.assertNotIn(8,guard.PHYSICAL_RECIPES)

    def test_hello_is_typed_and_bound(self):
        wire = s.HELLO.pack(*HELLO)
        self.assertEqual(s.identity(wire,10,1000)['home_hwnd'],500)
        for i,value in ((0,1),(1,11),(2,30),(4,0),(5,0),(6,0),(7,1010),(8,999),(9,998)):
            data=list(HELLO); data[i]=value
            with self.subTest(i=i),self.assertRaises(RuntimeError):
                s.identity(s.HELLO.pack(*data),10,1000)
        for wire2 in (wire[:-1],wire+b'x'):
            with self.assertRaises(RuntimeError): s.identity(wire2,10,1000)

    def test_ticket_scope_replay_and_malformed(self):
        checked()
        for i,value in ((0,1),(1,2),(2,11),(3,30),(4,15),(5,3),(6,1),(7,77),
                        (8,501),(9,0),(10,0),(10,2),(11,199),(12,0),(13,14),
                        (21,0),(22,61),(29,61)):
            d=ticket(); d[i]=value
            with self.subTest(i=i,value=value),self.assertRaises(guard.Interference):
                checked(d)
        with self.assertRaises(guard.Interference):
            s.Ticket.parse_checked(b'',1,100,IDS,201,1)

    def test_constrained_focus_not_merely_same_pid(self):
        t=checked(action=6)
        b=s.Batch(t,None,550,35); b.arm()
        base=(500,30,500,500,35)
        alt=(550,30,550,550,35)
        for index,focus in enumerate((base,base,alt,alt)):
            code=t.codes[index]
            b.observe(t.raw_tags[index],200,16|(128 if code>>16 else 0),202,True,code,2000+index,focus)
        for focus in ((500,30,500,600,35),(500,30,500,500,36),(501,30,501,501,35),alt):
            b=s.Batch(t,None,550,35); b.arm()
            with self.subTest(focus=focus),self.assertRaises(guard.Interference):
                b.observe(t.raw_tags[0],200,16,202,True,18,2000,focus)
        # F3+Alt+V (action=8) may release onto the authenticated Alt+V shell overlay only after V-down (edge 3).
        t8=checked(action=8)
        b8=s.Batch(t8,None,560,35); b8.arm()
        clip=(560,30,560,560,35)
        for index,focus in enumerate((base,base,base,base,clip,clip)):
            code=t8.codes[index]
            b8.observe(t8.raw_tags[index],200,16|(128 if code>>16 else 0),202,True,code,2000+index,focus)
        for bad_idx in (0,1,2,3):
            b8=s.Batch(t8,None,560,35); b8.arm()
            with self.subTest(burst_early_aux=bad_idx),self.assertRaises(guard.Interference):
                for index in range(bad_idx+1):
                    code=t8.codes[index]
                    f=clip if index==bad_idx else base
                    b8.observe(t8.raw_tags[index],200,16|(128 if code>>16 else 0),202,True,code,2000+index,f)
        # Foreign overlay (Alt+X hwnd 550) must still be rejected on F3+Alt+V release edge.
        b8=s.Batch(t8,None,560,35); b8.arm()
        with self.assertRaises(guard.Interference):
            for index,focus in enumerate((base,base,base,base,base,alt)):
                code=t8.codes[index]
                b8.observe(t8.raw_tags[index],200,16|(128 if code>>16 else 0),202,True,code,2000+index,focus)

    def test_partial_wrong_nonce_hardware_replay_unusable(self):
        t=checked(action=2)
        for kind in ('partial','replay','wrong-tag','hardware','lower','expired'):
            b=s.Batch(t,None,0,35); b.arm()
            with self.subTest(kind=kind),self.assertRaises(guard.Interference):
                args=(t.raw_tags[0]+(10 if kind=='wrong-tag' else 0),200,
                      0 if kind=='hardware' else (18 if kind=='lower' else 16),
                      655 if kind=='expired' else 202,True,t.codes[0],2000,(500,30,500,500,35))
                b.observe(*args)
                if kind=='replay': b.observe(*args)
                if kind=='partial': b.confirm(bytes(guard.SENT.size),200,203)

def proof_for(ordinal,zero_raw=False,offset=0):
    action=s.ORDER[ordinal-1]
    d=ticket(action,ordinal); d[9]=ordinal*2; d[7]+=offset; d[11]+=offset; d[12]+=offset
    for index in range(21,len(d)):
        if d[index]: d[index]+=offset
    t=s.Ticket.parse_checked(guard.READY.pack(*d),action,100+offset,IDS,201+offset,ordinal)
    aux=550 if action==6 else 0
    b=s.Batch(t,None,aux,35); b.arm()
    edges=[(tag,code,200) for tag,code in zip(t.raw_tags,t.codes)]
    if action==1: edges[2:2]=list(zip(t.mask_tags,guard.MASK_CODES,[202,202]))
    for i,(tag,code,stamp) in enumerate(edges):
        b.observe(tag,stamp+offset,16|(128 if code>>16 else 0),202+offset,True,code,1010+i+offset,
                  (500,30,500,500,35),clock_value=stamp+offset)
    n=len(t.codes); m=len(t.mask_tags)
    raw=[int(action==1 and not zero_raw)]*n
    alt=guard.MASK_RECEIPT.pack(*raw,2,2,0,0,1011+offset,1016+offset) if m else bytes(24)
    sent=guard.SENT.pack(0,action,n,n,24 if m else n,m,100+offset,200+offset,ordinal*2,1000+offset,1020+offset,
                         201+offset,202+offset,1030+offset,*raw,*([0]*(8-n)),*alt)
    return b.confirm(sent,200+offset,203+offset)


class Replay(unittest.TestCase):
    def test_mask_posthoc_independent_replay(self):
        good=proof_for(2)
        self.assertTrue(s.audit(good,1,IDS,35,0,2))
        with self.assertRaises(guard.Interference): proof_for(2,zero_raw=True)
        self.assertTrue(s.audit(proof_for(1),6,IDS,35,550,1))
        for name,change in (
                ('masked bytes absent',lambda p:p.update(mask_receipt=None)),
                ('incomplete',lambda p:p['edges'].pop()),
                ('wrong pid',lambda p:p['edges'][0].update(pid=20)),
                ('wrong Home',lambda p:p.update(home_hwnd=501)),
                ('wrong ordinal',lambda p:p.update(product_ordinal=1)),
                ('replayed digest',lambda p:p['tag_sha256'].__setitem__(0,p['tag_sha256'][1])),
                ('external active window',lambda p:p['edges'][1].update(active=550)),
                ('untagged edge',lambda p:p['edges'][2].update(tag_matched=False)),
                ('out of order',lambda p:p['edges'].reverse()),
                ('clock discontinuity',lambda p:p['clock_transitions'].insert(1,666)),
                ('mask was recovery',lambda p:p['mask_receipt'].update(recovery=1)),
                ('unclaimed raw',lambda p:p['raw_receipt'].__setitem__(0,0))):
            p=copy.deepcopy(good);change(p)
            with self.subTest(case=name),self.assertRaises(RuntimeError): s.audit(p,1,IDS,35,0,2)

    def test_record_never_matches_legacy_marker_or_substituted_action(self):
        trace=dict(product_ordinal=1,recipe=6,chords=[[18,88]],physical_receipt=proof_for(1))
        record=dict(**trace,error=None,time_ns=99)
        s.link(trace,record,6)
        for label,source,action in [('clipped',dict(recipe=6),6),('legacy',dict(marker=1),6),('other',trace,1)]:
            with self.subTest(label=label),self.assertRaises(RuntimeError): s.link(source,record,action)

    def test_full_fixture_ledger_rejects_cross_batch_replay_and_qpc_substitution(self):
        hello=s.identity(s.HELLO.pack(*HELLO),10,1000); pool={'home':500,'Alt+X':550}
        data=[]
        for ordinal,act in ((1,6),(2,1)):
            p=proof_for(ordinal,offset=(ordinal-1)*100); n=len(p['edges'])
            data.append(dict(mode='st01-authenticated',error=None,recipe=act,verifier_pid=10,product_ordinal=ordinal,
                 prepare_sequence=2*ordinal,chords=s.CHORDS[act],hwnd=500,pid=30,foreground=500,held=[],
                 expected=n,observed=n,sent=n,keyboard=n,mouse=0,clock_matched=True,qpc_frequency=10**9,
                 qpc_ns=p['send_begin_qpc'],before_tick=p['native_before_tick'],after_tick=p['observed_final_tick'],
                 physical_receipt=p,input_timing=dict(phase='matched',clock_transitions=p['clock_transitions'])))
        with patch.object(s,'ORDER',(6,1)):
            self.assertEqual(set(s.audit_inputs(data,100,300,hello,pool)),{1,2})
            for case in ('legacy','clock','ordinal','batch replay','qpc','missing'):
                rows=copy.deepcopy(data)
                if case=='legacy': rows[0]['marker']=2
                elif case=='clock': rows[1]['before_tick']=300
                elif case=='ordinal': rows[1]['product_ordinal']=1
                elif case=='batch replay':
                    rows[1]['physical_receipt']['tag_sha256'][0]=rows[0]['physical_receipt']['tag_sha256'][0]
                elif case=='qpc': rows[0]['qpc_ns']+=1
                else: rows.pop()
                with self.subTest(case=case),self.assertRaises(RuntimeError): s.audit_inputs(rows,100,300,hello,pool)

    def test_route_signed_scope_is_not_proof_of_registered_dispatch(self):
        def log(t,tool,stage='message'):
            return f't_us={t} tool={tool} stage={stage} elapsed_us=0 status=0'
        def inputs(act,raw):
            return {1:dict(recipe=act,qpc_frequency=10**6,physical_receipt=dict(
                        send_begin_qpc=100,receipt_qpc=130,raw_receipt=raw))}
        span=[dict(product_ordinal=1,end_qpc=150)]
        with patch.object(s,'ORDER',(2,)):
            item=inputs(2,[0,0])
            self.assertEqual(s.audit_routes([log(101,7)],item,span),1)
            for lines in ([],[log(99,7)],[log(101,7,'hook_message')],[log(101,10)],
                          [log(101,7,'reject')],[log(101,7),log(105,7)]):
                with self.subTest(lines=lines),self.assertRaises(RuntimeError): s.audit_routes(lines,item,span)
            self.assertEqual(s.audit_routes([log(101,7,'hook_message')],inputs(2,[1,0]),span),1)
        with patch.object(s,'ORDER',(8,)):
            item=inputs(8,[0]*6)
            self.assertEqual(s.audit_routes([log(101,10),log(105,20)],item,span),2)
            with self.assertRaises(RuntimeError): s.audit_routes([log(101,10)],item,span)
        with patch.object(s,'ORDER',(7,)):
            item=inputs(7,[0]*4)
            self.assertEqual(s.audit_routes([log(101,3)],item,span),1)
            for lines in ([],[log(99,3)],[log(110,1)],[log(101,3,'hook_message')],
                          [log(101,3,'reject')],[log(101,3),log(105,3)]):
                with self.subTest(lines=lines),self.assertRaises(RuntimeError): s.audit_routes(lines,item,span)
            self.assertEqual(s.audit_routes([log(101,3,'hook_message')],inputs(7,[0,1,0,0]),span),1)

    def test_ledger_rejects_missing_and_legacy_only(self):
        hello=s.identity(s.HELLO.pack(*HELLO),10,1000)
        pool={'home':500,'Alt+X':550}
        synthetic=dict(marker=2,before_tick=100,after_tick=101,tick=101,sent=2,expected=2,observed=2,
                       clock_matched=True,error=None)
        for stream,end in (([],100),([synthetic],101),([synthetic,synthetic],101)):
            with self.assertRaises(RuntimeError): s.audit_inputs(stream,100,end,hello,pool)


class LivePerformAndClockTests(unittest.TestCase):
    def _run_perform(self,action,ordinal,*,prior=100,prep=200,begin=200,end=200,final_tick=None,
                     native_after=None,send_clock=False,mask_ticks=(216,216),drop_edge=None,
                     bad_tag=None,clocks=None,obs_ticks=None):
        codes=s.RECIPES[action]; n=len(codes); m=2 if action==1 else 0
        tags=tuple(1000*ordinal+61+i for i in range(n))
        masks=(1000*ordinal+94,1000*ordinal+95) if m else ()
        gen=((guard.SEND_CLOCK_FORMAT<<32)|ordinal) if send_clock else ordinal
        ready_wire=guard.READY.pack(0,action,*IDS[:3],n,m,prior,IDS[3],2*ordinal,gen,prep+500,prep,
                                    *codes,*([0]*(8-n)),*tags,*([0]*(8-n)),*(masks if m else (0,0)))
        end_dw=end&guard.MAX_DWORD
        final_tick=end_dw if final_tick is None else final_tick
        native_after=final_tick if native_after is None else native_after
        raw_ticks=[begin&guard.MAX_DWORD]*(n-1)+[(end if send_clock else begin)&guard.MAX_DWORD] if send_clock else [prep&guard.MAX_DWORD]*n
        edges=list(zip(tags,codes,raw_ticks))
        if m: edges[2:2]=list(zip(masks,guard.MASK_CODES,mask_ticks))
        if drop_edge is not None: edges.pop(drop_edge)
        raw_rcpt=[int(action==1)]*n
        alt=guard.MASK_RECEIPT.pack(*raw_rcpt,2,2,0,0,1012,1013) if m else bytes(24)
        sent_wire=guard.SENT.pack(0,action,n,n,24 if m else n,m,prior,native_after,2*ordinal,1000,1020,
                                  begin,end,1030,*raw_rcpt,*([0]*(8-n)),*alt)
        hello=s.identity(s.HELLO.pack(*HELLO),10,1000)
        ob=guard.InputGuard.__new__(guard.InputGuard)
        ob.last,ob.error,ob.batch=prior,None,None
        ob.physical_tickets,ob.physical_tags,ob.legacy_tags=set(),set(),set()
        ob.thread=Mock(is_alive=Mock(return_value=True))
        ob.before_search=Mock(); ob.verify=Mock()
        bridge=s.Bridge.__new__(s.Bridge)
        bridge.failed,bridge.ids,bridge.peer,bridge.ordinal,bridge.pending=False,IDS,hello,ordinal,2*ordinal
        bridge.check_home=lambda visible:None
        bridge.prepare=lambda a,b:ready_wire
        def do_send(seq):
            self.assertEqual(seq,2*ordinal)
            for idx,(tag,code,stamp) in enumerate(edges):
                use_tag=tag+999 if bad_tag==idx else tag
                obs=end if obs_ticks is None else obs_ticks[idx]
                clk=final_tick if clocks is None else clocks[min(idx,len(clocks)-1)]
                ob.batch.observe(use_tag,stamp,16|(128 if code>>16 else 0),obs,True,code,1010+idx,
                                 (500,30,500,500,35),clock_value=clk)
            return sent_wire
        bridge.send=do_send
        session=SimpleNamespace(bridge=bridge,pids=dict(host=20,shell=30),procs=dict(host=1,shell=2),
            born=dict(host=1001,shell=1002),hwnd=dict(shell=500),pool={'home':500,'Alt+X':550},run=Mock())
        trace=[]
        tick_seq=[prep,end,prep+500]
        last_seq=[prior,final_tick,final_tick]
        with (patch.dict(sys.modules,{'visual':SimpleNamespace(modifiers=lambda:[])}),
              patch.object(guard,'active',ob),patch.object(s.time,'sleep') as sleep,
              patch.object(guard,'tick64',side_effect=lambda:tick_seq.pop(0) if len(tick_seq)>1 else tick_seq[0]),
              patch.object(guard,'last_input',side_effect=lambda:last_seq.pop(0) if len(last_seq)>1 else last_seq[0]),
              patch.multiple(s.win,private_input=Mock(),verify_child=lambda h,p:1001 if p==20 else 1002,
                             wait=lambda h,ms:258,foreground=lambda:500,pidof=lambda w:30,
                             gui_state=lambda w:dict(flags=0,active=500,focus=500,thread=35))):
            s.perform(session,action,s.CHORDS[action],trace)
        return ob,trace[0],sleep,hello

    def test_perform_alt_space_legacy_mask_cross_tick_passes_and_audits(self):
        pool={'home':500,'Alt+X':550}
        for label,mask_ticks,clocks in (
                ('both_next_tick',(216,216),(216,216,216,216,216,216)),
                ('second_mask_next_tick',(200,216),(200,200,200,216,216,216))):
            with self.subTest(case=label):
                ob,ev,sleep,hello=self._run_perform(1,2,prior=100,prep=200,begin=200,end=216,
                    final_tick=216,native_after=216,send_clock=False,mask_ticks=mask_ticks,clocks=clocks)
                sleep.assert_not_called()
                self.assertEqual((ob.last,ev['after_tick'],ev['observed'],ev['clock_matched']),(216,216,6,True))
                self.assertEqual(ev['input_timing']['phase'],'matched')
                self.assertTrue(s.audit(ev['physical_receipt'],1,IDS,35,0,2))
                p1=proof_for(1); n1=len(p1['edges'])
                e1=dict(mode='st01-authenticated',error=None,recipe=6,verifier_pid=10,product_ordinal=1,
                        prepare_sequence=2,chords=s.CHORDS[6],hwnd=500,pid=30,foreground=500,held=[],
                        expected=n1,observed=n1,sent=n1,keyboard=n1,mouse=0,clock_matched=True,qpc_frequency=10**9,
                        qpc_ns=p1['send_begin_qpc'],before_tick=100,after_tick=200,physical_receipt=p1,
                        input_timing=dict(phase='matched',clock_transitions=p1['clock_transitions']))
                ob2,ev2,_,_=self._run_perform(1,2,prior=200,prep=300,begin=300,end=316,final_tick=316,
                    native_after=316,send_clock=False,mask_ticks=(316,316),clocks=(316,)*6)
                ev2['physical_receipt']['send_begin_qpc']+=500; ev2['physical_receipt']['send_end_qpc']+=500
                ev2['physical_receipt']['receipt_qpc']+=500
                for edge in ev2['physical_receipt']['edges']: edge['qpc']+=500
                ev2['physical_receipt']['mask_receipt']['begin_qpc']+=500
                ev2['physical_receipt']['mask_receipt']['end_qpc']+=500
                ev2['qpc_ns']=ev2['physical_receipt']['send_begin_qpc']*10**9//ev2['qpc_frequency']
                with patch.object(s,'ORDER',(6,1)):
                    self.assertEqual(set(s.audit_inputs([e1,dict(ev2,error=None)],100,316,hello,pool)),{1,2})

    def test_perform_send_clock_cross_tick_and_wrap_all_recipes(self):
        pool={'home':500,'Alt+X':550}
        for act in sorted(s.RECIPES):
            for base in (200,0x1fffffff8):
                with self.subTest(action=act,base=base):
                    prior=(base-100)&guard.MAX_DWORD
                    prep,begin,end=base-16,base,base+16
                    end_dw=end&guard.MAX_DWORD
                    with patch.object(s,'ORDER',(act,)):
                        ob,ev,sleep,hello=self._run_perform(act,1,prior=prior,prep=prep,begin=begin,end=end,
                            final_tick=end_dw,native_after=end_dw,send_clock=True,mask_ticks=(end_dw,end_dw))
                        sleep.assert_not_called()
                        self.assertEqual((ob.last,ev['after_tick'],ev['clock_matched']),(end_dw,end_dw,True))
                        self.assertEqual(ev['physical_receipt']['send_clock_format'],guard.SEND_CLOCK_FORMAT)
                        self.assertTrue(s.audit(ev['physical_receipt'],act,IDS,35,550 if act==6 else 0,1))
                        self.assertEqual(set(s.audit_inputs([dict(ev,error=None)],prior,end_dw,hello,pool)),{1})

    def test_perform_and_audit_reject_missing_edge_bad_tag_or_illegal_tick(self):
        # Missing edges, forged tags, unattributed ticks and wrong native_after_tick must all fail closed.
        for label,kwargs in (
                ('missing_raw_edge',dict(action=1,ordinal=2,end=216,final_tick=216,drop_edge=-1)),
                ('missing_mask_edge',dict(action=1,ordinal=2,end=216,final_tick=216,drop_edge=3)),
                ('forged_raw_tag',dict(action=1,ordinal=2,end=216,final_tick=216,bad_tag=4)),
                ('forged_mask_tag',dict(action=1,ordinal=2,end=216,final_tick=216,bad_tag=3)),
                ('illegal_final_tick',dict(action=1,ordinal=2,end=216,final_tick=217,native_after=217)),
                ('unchanged_prior_tick',dict(action=1,ordinal=2,end=216,final_tick=100,native_after=100)),
                ('native_after_mismatch',dict(action=1,ordinal=2,end=216,final_tick=216,native_after=200)),
                ('non_alt_space_legacy_cross',dict(action=2,ordinal=3,end=216,final_tick=216,native_after=216)),
                ('send_clock_illegal_tick',dict(action=4,ordinal=1,begin=200,end=216,final_tick=217,
                                                native_after=217,send_clock=True)),
                ('send_clock_missing_edge',dict(action=8,ordinal=1,begin=200,end=216,final_tick=216,
                                                send_clock=True,drop_edge=-1))):
            with self.subTest(case=label):
                with patch.object(s,'ORDER',(kwargs['action'],)*4),self.assertRaises(guard.Interference):
                    self._run_perform(prior=100,prep=200,mask_ticks=(216,216),**kwargs)
        # Ticket.parse_checked rejects malformed SEND-clock generation values.
        for bad_gen in (guard.SEND_CLOCK_FORMAT,(guard.SEND_CLOCK_FORMAT<<32)|2,
                        ((guard.SEND_CLOCK_FORMAT+1)<<32)|1,(guard.SEND_CLOCK_FORMAT<<32)):
            with self.subTest(bad_gen=hex(bad_gen)),self.assertRaises(guard.Interference):
                d=ticket(1,1); d[10]=bad_gen; checked(d)
        # audit() and audit_inputs() reject tampered SEND-clock / cross-tick receipts.
        pool={'home':500,'Alt+X':550}
        with patch.object(s,'ORDER',(1,)):
            _,ev,_,hello=self._run_perform(1,1,prior=100,prep=200,begin=216,end=232,final_tick=232,
                                           native_after=232,send_clock=True,mask_ticks=(232,232))
            good=ev['physical_receipt']
            for label,mutate in (
                    ('bad_format_zero',lambda p:p.update(send_clock_format=0)),
                    ('bad_format_bool',lambda p:p.update(send_clock_format=True)),
                    ('bad_format_num',lambda p:p.update(send_clock_format=123)),
                    ('missing_prep_stamp',lambda p:p.pop('prepare_stamp_tick64')),
                    ('tampered_native_after',lambda p:p.update(native_after_tick=216)),
                    ('stale_raw_edge',lambda p:p['edges'][0].update(tick=200))):
                p=copy.deepcopy(good); mutate(p)
                with self.subTest(audit=label),self.assertRaises(RuntimeError):
                    s.audit(p,1,IDS,35,0,1)
            bad_item=copy.deepcopy(dict(ev,error=None))
            bad_item['after_tick']=216
            with self.assertRaises(RuntimeError):
                s.audit_inputs([bad_item],100,216,hello,pool)


if __name__=='__main__':
    unittest.main()

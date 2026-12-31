# Purpose: offline WU02 fixed physical recipe ticket/observer regression
# Entry: python -B tests/ux_capture/test_wu02_physical_input.py
# Scope: fabricated protocol and hook evidence only; no desktop or SendInput
# Thread: synchronous simulated receipt/clock delivery
# Ownership: synthetic PIDs, handles, tags and ticks only
# Failure: reject unknown or insufficient evidence without adopting its clock
import sys

sys.dont_write_bytecode = True

import copy
from pathlib import Path
import struct
import unittest
from unittest.mock import Mock, patch

sys.path[:0] = [str(Path(__file__).resolve().parent),
                str(Path(__file__).resolve().parents[1]/'stability_soak')]
import input_guard as guard
import screen

READY = struct.Struct('<8I5Q8I8Q2Q')
SENT = struct.Struct('<8I6Q8B24B')
IDENTITY = (10, 20, 30, 40)
CODES = {1:(18,32,0x10020,0x10012), 2:(112,0x10070)}
TAGS = (99101,99102,99103,99104,99201,99202)


def ready(action=1, **changes):
    codes = CODES[action]
    n, m = len(codes), 2 if action==1 else 0
    data = dict(status=0, action=action, bridge=10, host=20, shell=30, raw=n, mask=m,
                prior=900, anchor=40, sequence=19, generation=0, expiry=1500, stamp=1002,
                codes=(*codes,*([0]*(8-n))), tags=(*TAGS[:n],*([0]*(8-n))),
                masks=TAGS[4:] if m else (0,0))
    data.update(changes)
    return READY.pack(*(data[k] for k in ('status','action','bridge','host','shell','raw','mask','prior',
                         'anchor','sequence','generation','expiry','stamp')),
                      *data['codes'],*data['tags'],*data['masks'])


def receipt(action=1, **changes):
    n, m = len(CODES[action]), 2 if action==1 else 0
    mask = struct.pack('<8B2Q',1,1,1,1,2,2,0,0,102,105) if m else bytes(24)
    data = dict(status=0, action=action, inserted=n, raw=n, length=24 if m else n,
                mask=m, before=900, after=1002, sequence=19, start=99, end=107,
                start_tick=1002, end_tick=1007, receipt_qpc=110,
                bits=(1,1,1,1,0,0,0,0) if m else (0,)*8, alt=mask)
    data.update(changes)
    return SENT.pack(*(data[k] for k in ('status','action','inserted','raw','length','mask','before','after',
                      'sequence','start','end','start_tick','end_tick','receipt_qpc')),
                     *data['bits'],*data['alt'])


def synthetic_receipt(action,identity,start,sequence=1,tag_seed=10000):
    # Fabricated proof for offline release tests only. Exercise the actual
    # parser/observer; its result cannot contain the synthetic or live tags.
    bridge,host,shell,anchor = identity
    codes = guard.PHYSICAL_RECIPES[action]
    n,m = len(codes),2 if action==1 else 0
    tags = tuple(tag_seed+i for i in range(1,n+1))
    masks = tuple(tag_seed+n+i for i in range(1,m+1))
    ready = READY.pack(0,action,bridge,host,shell,n,m,4,anchor,sequence,0,500,5,
                       *codes,*([0]*(8-n)),*tags,*([0]*(8-n)),*masks,*([0]*(2-m)))
    batch = guard.PhysicalBatch(guard.PhysicalTicket.parse(ready,action,4,identity,5)); batch.arm()
    at = start
    for i,(code,tag) in enumerate(zip(codes,tags)):
        at += 1
        batch.observe(tag,5,0x90 if code&0x10000 else 0x10,6,True,code,at,(anchor,bridge))
        if m and i==1:
            at += 1
            mask_begin = at
            batch.observe(masks[0],6,0x10,6,True,0xe8,at,(anchor,bridge))
            at += 1
            mask_end = at
            batch.observe(masks[1],6,0x90,6,True,0x100e8,at,(anchor,bridge))
    for tick in ((4,5,6,5) if m else (4,5)): batch.sample_clock(tick)
    alt = struct.pack('<8B2Q',1,1,1,1,2,2,0,0,mask_begin,mask_end) if m else bytes(24)
    sent = SENT.pack(0,action,n,n,24 if m else n,m,4,5,sequence,start,at,5,6,at+2,
                     *([1]*n),*([0]*(8-n)),*alt)
    return batch.confirm(sent,5,6)


class ExactInputTests(unittest.TestCase):
    def batch(self,action=1,wire=None):
        ticket = guard.PhysicalTicket.parse(wire or ready(action),action,900,IDENTITY,1002)
        return guard.PhysicalBatch(ticket)

    # Each tuple: tag, actual input timestamp, injected flags, observer tick64,
    # keyboard device, normalized key/up code, QPC, observed foreground identity.
    sequence = [(TAGS[0],1002,16,1003,True,18,100,(40,10)),
                (TAGS[1],1002,16,1004,True,32,102,(40,10)),
                (TAGS[4],1005,16,1005,True,0xe8,103,(40,10)),
                (TAGS[5],1005,0x90,1005,True,0x100e8,104,(40,10)),
                (TAGS[2],1002,0x90,1006,True,0x10020,105,(40,10)),
                (TAGS[3],1002,0x90,1007,True,0x10012,106,(40,10))]

    def complete(self,seq=None):
        b = self.batch(); b.arm()
        for edge in self.sequence if seq is None else seq:
            b.observe(*edge)
        for stamp in (900,1002,1005,1002):
            b.sample_clock(stamp)
        return b

    def test_accepts_exact_pair_entirely_on_native_anchor(self):
        b = self.complete()
        evidence = b.confirm(receipt(),1002,1010)
        self.assertEqual(evidence['raw_observed'],4)
        self.assertEqual(evidence['mask_observed'],2)

    def test_registered_hotkey_zero_bitmap_requires_no_invented_host_claim(self):
        b = self.batch(2); b.arm()
        b.observe(TAGS[0],1002,16,1003,True,112,100,(40,10))
        b.observe(TAGS[1],1002,0x90,1004,True,0x10070,106,(41,30))
        b.sample_clock(900); b.sample_clock(1002)
        self.assertEqual(b.confirm(receipt(2),1002,1010)['raw_receipt'],[0,0])

    def test_v2_mask_and_raw_keyups_never_accept_cohort_focus_drift(self):
        for i in range(2,len(self.sequence)):
            for foreign in ((41,20),(41,30)):
                b = self.batch(); b.arm()
                for prev in self.sequence[:i]: b.observe(*prev)
                edge = list(self.sequence[i]); edge[-1] = foreign
                with self.subTest(edge=i,focus=foreign),self.assertRaises(guard.Interference): b.observe(*edge)
        proof = self.complete().confirm(receipt(),1002,1010)
        for i in range(2,len(proof['edges'])):
            altered = copy.deepcopy(proof); altered['edges'][i].update(hwnd=41,pid=30)
            with self.subTest(replayed_edge=i),self.assertRaises(RuntimeError):
                guard.audit_physical_receipt(altered,1,IDENTITY)

    def test_legacy_keyup_handoff_rejects_same_anchor_with_wrong_owner(self):
        b = self.batch(2); b.arm()
        b.observe(TAGS[0],1002,16,1003,True,112,100,(40,10))
        with self.assertRaises(guard.Interference):
            b.observe(TAGS[1],1002,0x90,1004,True,0x10070,106,(40,30))

    def test_hook_fields_reject_non_dword_mask_stamp_unknown_flags_and_invalid_hwnd(self):
        for stamp in (1005-(1<<32),1005+(1<<32)):
            b = self.batch(); b.arm()
            for edge in self.sequence[:2]: b.observe(*edge)
            edge = list(self.sequence[2]); edge[1] = stamp
            with self.subTest(stamp=stamp),self.assertRaises(guard.Interference): b.observe(*edge)
        for flags in (0x14,0x18,0x50,0x110,0x100000010,-240):
            b = self.batch(); b.arm()
            edge = list(self.sequence[0]); edge[2] = flags
            with self.subTest(flags=flags),self.assertRaises(guard.Interference): b.observe(*edge)
        for hwnd in (True,0,-1,1<<64):
            b = self.batch(2); b.arm()
            b.observe(TAGS[0],1002,16,1003,True,112,100,(40,10))
            with self.subTest(hwnd=hwnd),self.assertRaises(guard.Interference):
                b.observe(TAGS[1],1002,0x90,1004,True,0x10070,106,(hwnd,30))
        proof = self.complete().confirm(receipt(),1002,1010)
        for idx,key,value in ((2,'tick',1005+(1<<32)),(0,'flags',0x110),(0,'flags',-240)):
            altered = copy.deepcopy(proof); altered['edges'][idx][key] = value
            with self.subTest(replay=key,value=value),self.assertRaises(RuntimeError):
                guard.audit_physical_receipt(altered,1,IDENTITY)

    def test_ready_denies_wrong_identity_shape_or_reused_tags(self):
        for wire in (ready(bridge=99),ready(host=99),ready(shell=99),ready(anchor=99),
                     ready(sequence=0),ready(generation=1),ready(expiry=1002),ready(stamp=0),
                     ready(mask=1),ready(prior=901),ready(tags=(99101,99101,99103,99104,0,0,0,0)),
                     ready(masks=(TAGS[0],99202)),ready(masks=(0x434f4f5053454c46,99202)),
                     ready(codes=(18,33,0x10020,0x10012,0,0,0,0)),ready()[:-1]):
            with self.subTest(wire=wire),self.assertRaises(guard.Interference): self.batch(wire=wire)
        with self.assertRaises(guard.Interference):
            guard.PhysicalTicket.parse(ready(),6,900,IDENTITY,1010)

    def test_only_after_ready_correct_exact_edge_and_focus(self):
        b = self.batch()
        with self.assertRaises(guard.Interference): b.observe(*self.sequence[0])
        for idx,value in ((0,0x434f4f5053454c46),(0,123),(1,1001),(2,0),(2,18),(2,0x90),
                          (3,1500),(4,False),(5,32),(7,(41,30)),(7,(40,99)),(7,(0,0))):
            edge = list(self.sequence[0]); edge[idx] = value
            b = self.batch(); b.arm()
            with self.subTest(idx=idx,value=value),self.assertRaises(guard.Interference): b.observe(*edge)
        b = self.batch(); b.arm()
        with self.assertRaises(guard.Interference): b.observe(*self.sequence[2])

    def test_fail_closed_duplicate_missing_extra_unknown_or_clock(self):
        b = self.batch(); b.arm(); b.observe(*self.sequence[0])
        with self.assertRaises(guard.Interference): b.observe(*self.sequence[0])
        b = self.batch(); b.arm()
        for edge in self.sequence[:-1]: b.observe(*edge)
        with self.assertRaises(guard.Interference): b.confirm(receipt(),1002,1010)
        b = self.complete()
        with self.assertRaises(guard.Interference): b.observe(*self.sequence[-1])
        b = self.complete(); b.sample_clock(9999)
        with self.assertRaises(guard.Interference): b.confirm(receipt(),1002,1010)
        b = self.complete()
        with self.assertRaises(guard.Interference): b.confirm(receipt(),1005,1010)
        b = self.complete()
        with self.assertRaises(guard.Interference): b.confirm(receipt(),1002,1500)

    def test_actual_host_receipt_required_even_when_all_hooks_seen(self):
        for bad in (receipt(inserted=3),receipt(length=4),receipt(before=901),receipt(after=9999),
                    receipt(sequence=18),receipt(bits=(1,0,1,1,0,0,0,0)),
                    receipt(alt=struct.pack('<8B2Q',1,1,1,1,3,1,1,0,102,105)),
                    receipt(alt=struct.pack('<8B2Q',1,1,1,1,2,2,0,1,102,105)),
                    receipt(alt=struct.pack('<8B2Q',1,1,1,1,2,2,0,0,104,105)),receipt()[:-1]):
            with self.subTest(bad=bad),self.assertRaises(guard.Interference):
                self.complete().confirm(bad,1002,1010)

    def test_native_proof_replay_rejects_replaced_edges_clock_or_receipt(self):
        proof = self.complete().confirm(receipt(),1002,1010)
        self.assertTrue(all('tag' not in e for e in proof['edges']))
        self.assertEqual(guard.audit_physical_receipt(proof,1,IDENTITY),proof)
        for section,field,value in ((None,'recipe',2),(None,'native_status',1),
                (None,'bridge_pid',99),(None,'host_receipt_length',4),
                (None,'clock_transitions',[900,12345,1002]),(None,'validated_tick64',1500),
                (None,'native_after_tick',123),(None,'raw_inserted',3),(None,'ticket_tags_distinct',False),
                (None,'raw_receipt',[1,0,1,1]),(None,'observed_final_tick',1005),
                (0,'keyboard',False),(0,'flags',18),(0,'pid',99),(0,'tag',TAGS[1]),(0,'tag_matched',False),
                (2,'code',0x100e8),(2,'qpc',101),(2,'tick',9999),(2,'observed_tick',1500),
                ('mask_receipt','state',3),('mask_receipt','recovery',1)):
            bad = copy.deepcopy(proof)
            part = bad if section is None else bad['edges'][section] if type(section)is int else bad[section]
            part[field] = value
            with self.subTest(section=section,field=field),self.assertRaises(RuntimeError):
                guard.audit_physical_receipt(bad,1,IDENTITY)
        for field in ('edges','raw_receipt','mask_receipt','native_status'):
            bad = copy.deepcopy(proof); del bad[field]
            with self.assertRaises(RuntimeError): guard.audit_physical_receipt(bad,1,IDENTITY)

    # Actual C17p1 and C16p2 clock/QPC observations, with synthetic tags and
    # bound positive host receipt payload. Native failure diagnostics intentionally
    # do not preserve the live ticket tags or complete receipt bytes.
    late_mask_cases=(
        dict(prior=12024375,stamp=12025531,expiry=12026031,
             mask_ticks=(12025546,12025546),observed_ticks=(12025546,)*6,
             qpcs=(120255680396,120255686670,120255691131,120255693444,
                   120255696667,120255699144),
             send_begin=120255679126,send_end=120255702406,receipt_qpc=120255757557,
             send_tick=12025546,end_tick=12025546,
             clocks=(12024375,12025546)),
        dict(prior=6189953,stamp=6193062,expiry=6193562,
             mask_ticks=(6193062,6193078),observed_ticks=(6193062,6193062,6193078,6193078,6193078,6193078),
             qpcs=(61930979799,61930984537,61930986804,61930989999,61930997392,61931001074),
             send_begin=61930976285,send_end=61931006603,receipt_qpc=61931042275,
             send_tick=6193062,end_tick=6193078,
             clocks=(6189953,6193062,6193078)),
    )

    def late_fixture(self,c):
        prepare=ready(prior=c['prior'],stamp=c['stamp'],expiry=c['expiry'])
        mask0,mask1=c['mask_ticks']
        stamp=c['stamp']&0xffffffff
        ticks=(stamp,stamp,mask0,mask1,stamp,stamp)
        ordered_tags=(TAGS[0],TAGS[1],TAGS[4],TAGS[5],TAGS[2],TAGS[3])
        codes=(18,32,0xe8,0x100e8,0x10020,0x10012)
        edges=[(tag,t,0x90 if code&0x10000 else 0x10,now,True,code,q,(40,10))
               for tag,t,code,now,q in zip(ordered_tags,ticks,codes,c['observed_ticks'],c['qpcs'])]
        alt=struct.pack('<8B2Q',1,1,1,1,2,2,0,0,edges[2][6],edges[3][6])
        fields=dict(before=c['prior'],after=mask1,start=c['send_begin'],end=c['send_end'],
                    start_tick=c['send_tick'],end_tick=c['end_tick'],receipt_qpc=c['receipt_qpc'],alt=alt)
        return prepare,edges,fields

    def late_batch(self,c):
        prepare,edges,fields=self.late_fixture(c)
        ticket=guard.PhysicalTicket.parse(prepare,1,c['prior'],IDENTITY,c['stamp'])
        b=guard.PhysicalBatch(ticket);b.arm()
        for e in edges:b.observe(*e)
        for stamp in c['clocks']:b.sample_clock(stamp)
        return b,fields

    def test_actual_late_mask_final_input_clock_matches_native_and_replays(self):
        for c in self.late_mask_cases:
            with self.subTest(stamp=c['stamp']):
                b,fields=self.late_batch(c)
                final=c['mask_ticks'][1]
                proof=b.confirm(receipt(**fields),final,c['end_tick'])
                self.assertEqual(proof['observed_final_tick'],final)
                self.assertEqual(proof['send_begin_qpc'],c['send_begin'])
                self.assertEqual(proof['native_after_tick'],final)
                self.assertEqual(proof['clock_transitions'],list(c['clocks']))
                self.assertEqual(guard.audit_physical_receipt(proof,1,IDENTITY),proof)

    def test_live_observer_rejects_obsolete_verifier_and_cancels_before_send(self):
        # Historical late-mask evidence above keeps its exact positive replay
        # assertion. Live C19 requires a new-format verifier before injection.
        for c in self.late_mask_cases:
            with self.subTest(stamp=c['stamp']):
                prepared,_,_=self.late_fixture(c)
                g=guard.InputGuard.__new__(guard.InputGuard)
                g.last,g.error,g.batch=c['prior'],None,None
                g.physical_tickets,g.physical_tags=set(),set()
                g.run=Mock()
                bridge=Mock(identity=IDENTITY)
                bridge.prepare.return_value=prepared
                with (patch.object(guard,'checkpoint'),patch.object(guard.win,'job_pids',return_value={10,20,30}),
                      patch.object(guard,'tick64',return_value=c['stamp']),patch.object(guard.time,'sleep') as sleep):
                    with self.assertRaisesRegex(guard.Interference,'obsolete physical SEND clock format'):
                        g.send_physical(1,bridge,40,10,lambda:(40,10))
                bridge.send.assert_not_called();bridge.cancel.assert_called_once_with(19)
                sleep.assert_not_called()
                self.assertEqual(g.last,c['prior']);self.assertIsNone(g.batch)

    def test_mask_alternative_rejects_older_prior_native_only_and_unknown_transition(self):
        c=self.late_mask_cases[0];final=c['mask_ticks'][1]
        for field,bad in [('after',c['stamp']),('after',c['prior']),('after',final+1),
                          ('status',1),('sequence',20),('length',4),('inserted',3)]:
            with self.subTest(field=field,bad=bad):
                b,fields=self.late_batch(c);fields[field]=bad
                with self.assertRaises(guard.Interference):b.confirm(receipt(**fields),final,c['end_tick'])
        for final_input in (c['prior'],final+1):
            b,fields=self.late_batch(c);fields['after']=final_input
            with self.assertRaises(guard.Interference):b.confirm(receipt(**fields),final_input,c['end_tick'])
        b,fields=self.late_batch(c);b.sample_clock(final+1)
        with self.assertRaises(guard.Interference):b.confirm(receipt(**fields),final,c['end_tick'])
        b,fields=self.late_batch(c);fields['alt']=bytes(24)
        with self.assertRaises(guard.Interference):b.confirm(receipt(**fields),final,c['end_tick'])
        b,fields=self.late_batch(c);b.edges.pop();b.raw-=1
        with self.assertRaises(guard.Interference):b.confirm(receipt(**fields),final,c['end_tick'])
        b,fields=self.late_batch(c)
        with self.assertRaises(guard.Interference):b.confirm(receipt(**fields),final,c['expiry'])

    def test_mask_comparison_is_wrap_aware_and_requires_novel_last_input(self):
        # Tick64 crossed a DWORD rollover during the raw/mask batch.
        c=dict(self.late_mask_cases[0],prior=0xffffff00,stamp=0x1fffffff8,expiry=0x1fffffff8+500,
               mask_ticks=(8,8),observed_ticks=(0x200000008,)*6,
               send_tick=0x200000008,end_tick=0x200000008,clocks=(0xffffff00,8))
        b,fields=self.late_batch(c)
        proof=b.confirm(receipt(**fields),8,c['end_tick'])
        self.assertEqual(guard.audit_physical_receipt(proof,1,IDENTITY),proof)
        # An unchanged session clock cannot certify the retained mask variant.
        unchanged=dict(c,prior=8,clocks=(8,))
        b,fields=self.late_batch(unchanged)
        with self.assertRaises(guard.Interference):b.confirm(receipt(**fields),8,c['end_tick'])
        # A stamp from before PREPARE, despite numerically wrapping, is not owned.
        old=dict(c,mask_ticks=(0xfffffff7,8))
        with self.assertRaises(guard.Interference):self.late_batch(old)
        # Once the observed clock returned to raw, a second unrelated mask transition
        # cannot be accepted by recycling a mask edge used earlier in the subsequence.
        c['clocks']=(c['prior'],8,c['stamp']&0xffffffff,8)
        b,fields=self.late_batch(c)
        with self.assertRaises(guard.Interference):b.confirm(receipt(**fields),8,c['end_tick'])

    def test_two_distinct_mask_stamps_cannot_accept_earlier_mask(self):
        c=dict(self.late_mask_cases[0],mask_ticks=(12025540,12025546),clocks=(12024375,12025540))
        b,fields=self.late_batch(c);fields['after']=12025540
        with self.assertRaises(guard.Interference):b.confirm(receipt(**fields),12025540,c['end_tick'])

    def test_receipt_cannot_be_confirmed_twice(self):
        b = self.complete(); b.confirm(receipt(),1002,1010)
        with self.assertRaises(guard.Interference): b.confirm(receipt(),1002,1010)

    def test_failed_live_batch_records_only_authenticated_edges_and_native_metadata(self):
        g = guard.InputGuard.__new__(guard.InputGuard)
        g.last, g.error, g.batch = 900, None, None
        g.physical_tickets, g.physical_tags = set(), set()
        g.run = Mock()
        focus = lambda: (40, 10)
        def send(seq):
            self.assertEqual(seq, 19)
            for edge in self.sequence:
                g.batch.observe(*edge)
            g.batch.sample_clock(1002)
            return receipt(after=1005)
        bridge = Mock(identity=IDENTITY)
        bridge.prepare.return_value = ready(generation=guard.SEND_CLOCK_FORMAT)
        bridge.send.side_effect = send
        trace = {}
        with patch.object(guard, 'checkpoint'), patch.object(guard.win, 'job_pids', return_value={10,20,30}), \
             patch.object(guard, 'tick64', side_effect=[1002,1500]), \
             patch.object(guard, 'last_input', side_effect=[900,1005]), \
             self.assertRaisesRegex(guard.Interference, 'physical observer expired'):
            g.send_physical(1,bridge,40,10,focus,trace)
        self.assertEqual(g.last,900)
        self.assertIsNone(g.batch)
        self.assertNotIn('physical_receipt',trace)
        diagnostic=trace['physical_failure_diagnostic']
        self.assertEqual((diagnostic['raw_observed'],diagnostic['mask_observed']),(4,2))
        self.assertEqual([e['tick'] for e in diagnostic['edges']],[1002,1002,1005,1005,1002,1002])
        self.assertTrue(all(set(e)=={'kind','index','tick','observed_tick','qpc'} for e in diagnostic['edges']))
        self.assertEqual(diagnostic['native_send_shape']['after_tick'],1005)
        self.assertEqual(diagnostic['native_send_shape']['status'],0)
        self.assertEqual(diagnostic['expiry_tick64'],1500)
        self.assertEqual(g.run.record.call_args.kwargs['physical_failure_diagnostic'],diagnostic)
        self.assertTrue(all(str(tag) not in str(diagnostic) for tag in TAGS))

    def test_failure_diagnostic_excludes_unaccepted_edge_and_malformed_response(self):
        b=self.batch(); b.arm(); b.observe(*self.sequence[0])
        foreign=list(self.sequence[1]); foreign[0]=4455667788
        with self.assertRaises(guard.Interference):
            b.observe(*foreign)
        for bad in (None,receipt()[:-1],receipt(sequence=18),receipt(action=2),receipt(inserted=3),receipt(status=9)):
            with self.subTest(response=type(bad)):
                d=b.failure_diagnostic(bad)
                self.assertEqual((d['raw_observed'],d['mask_observed']),(1,0))
                self.assertEqual(d['edges'],[dict(kind='raw',index=0,tick=1002,observed_tick=1003,qpc=100)])
                self.assertNotIn('native_send_shape',d)
                self.assertNotIn('4455667788',str(d))
                self.assertTrue(all(str(tag) not in str(d) for tag in TAGS))
        self.assertTrue(b.failed)
        self.assertFalse(b.sealed)

    def test_native_recipe_rejects_arbitrary_input_before_bridge_command(self):
        desktop = screen.Desktop.__new__(screen.Desktop)
        desktop.guard = Mock()
        bridge = Mock(identity=IDENTITY)
        with self.assertRaises((RuntimeError,guard.Interference)):
            desktop.inject_physical([b'arbitrary INPUT'],40,{10,20,30},bridge)
        bridge.prepare.assert_not_called()
        bridge.send.assert_not_called()



class AnchorActivationTests(unittest.TestCase):
    def test_private_activation_is_one_move_then_tagged_down_up_before_delivery_proof(self):
        owner=screen.os.getpid()
        desktop=screen.Desktop.__new__(screen.Desktop)
        desktop.anchor,desktop.anchor_pid,desktop.borrowed_anchor=701,owner,False
        desktop.focus_box=(40,60,72,92)
        calls=[]
        desktop.check_anchor=lambda:calls.append('anchor')
        def move(x,y,w,f,ps,trace):
            calls.append(('move',x,y,w,f,ps))
            trace.update(hwnd=w,pid=owner,marker=500,expected=1,sent=1,observed=1,keyboard=0,mouse=1,
                         clock_matched=True,tick=602,after_tick=602)
            return 100
        desktop.move=move
        desktop._pointer_on_controller=lambda x,y:calls.append(('pointer',x,y))
        def inject(events,f,ps,trace):
            calls.append(('click',[struct.unpack_from('<I',m,20)[0] for m in events],f,ps))
            trace.update(hwnd=701,pid=owner,marker=501,expected=2,sent=2,observed=2,keyboard=0,mouse=2,
                         clock_matched=True,tick=603,after_tick=603)
            return 101
        desktop.inject=inject
        desktop._deliver_anchor_click=lambda x,y,tag,tick:calls.append(('deliver',x,y,tag,tick))
        with patch.object(screen.win,'private_input'),patch.object(screen,'qpc',return_value=120):
            row=desktop.activate_controller_anchor()
        self.assertEqual(row['mode'],'tagged-controller-anchor-click')
        self.assertEqual(row['observed'],2)
        self.assertEqual((row['move_marker'],row['move_tick'],row['marker'],row['tick']),(500,602,501,603))
        self.assertEqual(calls,['anchor',('move',56,76,701,701,{owner}),('pointer',56,76),
                                ('click',[2,4],701,{owner}),('deliver',56,76,501,603),
                                ('pointer',56,76),'anchor'])

    def test_foreign_or_borrowed_anchor_and_unattributed_click_never_certify(self):
        desktop=screen.Desktop.__new__(screen.Desktop)
        desktop.anchor,desktop.anchor_pid,desktop.borrowed_anchor=701,screen.os.getpid()+1,False
        desktop.move=Mock()
        with patch.object(screen.win,'private_input'),self.assertRaises(RuntimeError):
            desktop.activate_controller_anchor()
        desktop.move.assert_not_called()
        desktop.anchor_pid=screen.os.getpid()
        desktop.borrowed_anchor=True
        with patch.object(screen.win,'private_input'),self.assertRaises(RuntimeError):
            desktop.activate_controller_anchor()
        desktop.move.assert_not_called()
        desktop.borrowed_anchor=False
        desktop.focus_box=(40,60,72,92)
        desktop.check_anchor=Mock()
        desktop._pointer_on_controller=Mock()
        desktop._deliver_anchor_click=Mock()
        desktop.move=lambda x,y,w,f,ps,trace:trace.update(hwnd=w,pid=desktop.anchor_pid,
            marker=500,expected=1,sent=1,observed=1,keyboard=0,mouse=1,clock_matched=True,
            tick=602,after_tick=602) or 100
        desktop.inject=lambda ev,f,ps,trace:123
        with patch.object(screen.win,'private_input'),self.assertRaises(RuntimeError):
            desktop.activate_controller_anchor()
        desktop._deliver_anchor_click.assert_not_called()

if __name__ == '__main__':
    unittest.main()

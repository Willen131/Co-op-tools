# Purpose: prove fixed WU02 send-clock attribution without a live desktop
# Entry: python -B -I tests/ux_capture/test_c19_send_clock.py
# Scope: five fixed recipes, synthetic nonces, exact C18 F3 timing geometry
# Thread: deterministic hook and SEND simulation only
# Ownership: no external input, clipboard access or native process
# Failure: reject time-only explanations and incomplete or stale receipts
from pathlib import Path
import sys
import unittest
import copy
from unittest.mock import Mock, patch

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'stability_soak'))
import input_guard as g

CLOCK_MODE=0x43313901
IDENTITY=(10,20,30,40)
PRIOR,PREP,BEGIN=26033812,26035109,26035125
Q0,Q1,Q2,Q3,QR=260351454432,260351455325,260351461190,260351483974,260351489683


def fixture(action=3,*,prior=PRIOR,prepared=PREP,begin=BEGIN,later=None,hook_lag=0,stale=False):
    # These are synthetic new-mode packets, not a rewritten C18 physical receipt.
    if later is None: later=begin
    codes=g.PHYSICAL_RECIPES[action]
    n,m=len(codes),2 if action==1 else 0
    tags=tuple(101+i for i in range(n))
    masks=(201,202) if m else ()
    wire=g.READY.pack(0,action,*IDENTITY[:3],n,m,prior,IDENTITY[3],11,CLOCK_MODE,prepared+500,prepared,
                      *codes,*([0]*(8-n)),*tags,*([0]*(8-n)),*masks,*([0]*(2-m)))
    b=g.PhysicalBatch(g.PhysicalTicket.parse(wire,action,prior,IDENTITY,prepared));b.arm()
    mask_qpc=[]
    for i,(tag,code) in enumerate(zip(tags,codes)):
        terminal=i==n-1
        stamp=prepared if stale else later if terminal else begin
        qpc=Q2 if terminal else Q1+i*20
        b.observe(tag,stamp&0xffffffff,0x90 if code&0x10000 else 0x10,
                  (later if terminal else begin)+hook_lag,True,code,qpc,(40,10))
        if m and i==1:
            for j,(tag2,code2) in enumerate(zip(masks,g.MASK_CODES)):
                mask_qpc.append(qpc+1+j)
                b.observe(tag2,begin&0xffffffff,0x90 if j else 0x10,begin+hook_lag,True,code2,qpc+1+j,(40,10))
    alt=g.MASK_RECEIPT.pack(1,1,1,1,2,2,0,0,*mask_qpc) if m else bytes(24)
    end=later
    sent=g.SENT.pack(0,action,n,n,24 if m else n,m,prior,later&0xffffffff,11,Q0,Q3,begin,end,QR,
                     *([1]*n),*([0]*(8-n)),*alt)
    return b,sent,later&0xffffffff,end+hook_lag


class SendClockTests(unittest.TestCase):
    def test_same_tick_as_send_not_prepare_all_five(self):
        for action in g.PHYSICAL_RECIPES:
            with self.subTest(action=action):
                b,w,final,now=fixture(action)
                proof=b.confirm(w,final,now)
                self.assertEqual(proof['send_begin_tick64'],BEGIN)
                self.assertEqual(g.audit_physical_receipt(proof,action,IDENTITY),proof)

    def test_send_tick_with_late_hook_all_five_and_dword_wrap(self):
        for action in g.PHYSICAL_RECIPES:
            for begin in (BEGIN,0x1fffffff8):
                with self.subTest(action=action,begin=begin):
                    b,w,final,now=fixture(action,prepared=begin-16,begin=begin,later=begin,hook_lag=16)
                    proof=b.confirm(w,final,now)
                    self.assertEqual((proof['prepare_stamp_tick64'],proof['send_begin_tick64'],
                                      proof['send_end_tick64']),(begin-16,begin,begin))
                    self.assertEqual((proof['native_after_tick'],proof['observed_final_tick']),
                                     (begin&g.MAX_DWORD,begin&g.MAX_DWORD))
                    self.assertTrue(all((e['tick'],e['observed_tick'])==(begin&g.MAX_DWORD,begin+16)
                                        for e in proof['edges']))
                    self.assertEqual(g.audit_physical_receipt(proof,action,IDENTITY),proof)

    def test_delayed_hook_does_not_authorize_other_event_ticks_or_bad_native_after(self):
        # Keep callback, ordering, final tick and raw identity plausible. The
        # terminal event must still match the bounded native SEND clock.
        for begin in (BEGIN,0x1fffffff8):
            for case in ('prepare','before_send','past_end','inside_but_not_begin_or_observation','bad_after'):
                with self.subTest(begin=begin,case=case):
                    b,w,_,now=fixture(3,prepared=begin-16,begin=begin,later=begin,hook_lag=16)
                    offset={'prepare':-16,'before_send':-1,'past_end':1,
                            'inside_but_not_begin_or_observation':1,'bad_after':0}[case]
                    final=(begin+offset)&g.MAX_DWORD
                    b.edges[-1]['tick']=final
                    fields=list(g.SENT.unpack(w))
                    fields[7]=(begin-16)&g.MAX_DWORD if case=='bad_after' else final
                    if case=='inside_but_not_begin_or_observation':
                        fields[12]=begin+2
                    with self.assertRaises(g.Interference):
                        b.confirm(g.SENT.pack(*fields),final,now)

    def test_actual_terminal_input_tick_crosses_inside_send_window_all_five_and_wrap(self):
        for action in g.PHYSICAL_RECIPES:
            for begin in (BEGIN,0x1fffffff8):
                with self.subTest(action=action,begin=begin):
                    b,w,final,now=fixture(action,prepared=begin-16,begin=begin,later=begin+16)
                    b.sample_clock(begin&0xffffffff)
                    proof=b.confirm(w,final,now)
                    self.assertEqual(proof['native_after_tick'],(begin+16)&0xffffffff)
                    self.assertEqual(g.audit_physical_receipt(proof,action,IDENTITY),proof)

    def test_no_migration_of_failed_c18_receipt_via_callback_clock_alone(self):
        with self.assertRaises(g.Interference):
            b,w,final,now=fixture(stale=True)
            b.confirm(w,final,now)

    def test_callback_new_tick_without_event_or_native_confirmation_fails(self):
        for mutation in ('late_observer','after','send_end','prior','missing_raw','raw_start','unknown_transition',
                         'unknown_tag','expires','receipt_qpc','wrong_sequence','bad_focus'):
            with self.subTest(case=mutation),self.assertRaises((g.Interference,RuntimeError)):
                b,w,final,now=fixture(later=BEGIN+16)
                proof=b.confirm(w,final,now)
                if mutation=='late_observer':
                    proof['edges'][-1]['observed_tick']+=1;proof['validated_tick64']+=1
                elif mutation=='after': proof['native_after_tick']-=1
                elif mutation=='send_end': proof['send_end_tick64']-=1
                elif mutation=='prior':
                    proof['native_before_tick']=final;proof['clock_transitions'][0]=final
                elif mutation=='missing_raw': proof['edges'].pop()
                elif mutation=='raw_start': proof['edges'][0]['tick']-=1
                elif mutation=='unknown_transition': proof['clock_transitions'].insert(1,BEGIN+7)
                elif mutation=='unknown_tag': proof['edges'][0]['tag_matched']=False
                elif mutation=='expires': proof['validated_tick64']=proof['expiry_tick64']
                elif mutation=='receipt_qpc': proof['receipt_qpc']=proof['send_begin_qpc']-1
                elif mutation=='wrong_sequence': proof['prepare_sequence']=0
                else: proof['edges'][0]['pid']=499
                g.audit_physical_receipt(proof,3,IDENTITY)

    def test_observer_tick64_order_and_validation_ceiling_are_replayed(self):
        for begin in (BEGIN,0x1fffffff8):
            for problem in ('decrease','after_validation'):
                with self.subTest(begin=begin,problem=problem),self.assertRaises(RuntimeError):
                    b,w,final,now=fixture(3,prepared=begin-16,begin=begin,later=begin+16)
                    proof=b.confirm(w,final,now)
                    # Raw time and QPC still match; the first hook lies about
                    # when it was observed, without changing the terminal event.
                    proof['edges'][0]['observed_tick']=now+1 if problem=='decrease' else now+2
                    if problem=='after_validation':
                        # Terminal key-up can share same input tick as the
                        # final mask while its callback crosses into later tick.
                        # Validation cannot have occurred before that callback.
                        b,w,final,now=fixture(1,prepared=begin-16,begin=begin,later=begin)
                        proof=b.confirm(w,final,now)
                        proof['edges'][-1]['observed_tick']=now+1
                        proof['validated_tick64']=now
                    g.audit_physical_receipt(proof,proof['recipe'],IDENTITY)

    def test_live_new_format_preserves_native_clock_no_wait_or_reinjection(self):
        for action in g.PHYSICAL_RECIPES:
            with self.subTest(action=action):
                b,w,final,now=fixture(action,later=BEGIN+16)
                t=b.ticket
                n,m=len(t.codes),len(t.mask_tags)
                ready=g.READY.pack(0,action,*IDENTITY[:3],n,m,PRIOR,IDENTITY[3],t.sequence,CLOCK_MODE,
                                   t.expiry,t.stamp,*t.codes,*([0]*(8-n)),*t.raw_tags,*([0]*(8-n)),
                                   *t.mask_tags,*([0]*(2-m)))
                guard=g.InputGuard.__new__(g.InputGuard)
                guard.last,guard.error,guard.batch=PRIOR,None,None
                guard.physical_tickets,guard.physical_tags=set(),set()
                guard.run=Mock()
                bridge=Mock(identity=IDENTITY)
                bridge.prepare.return_value=ready
                focus=lambda:(40,10)
                def send(sequence):
                    self.assertEqual(sequence,t.sequence)
                    for e in b.edges:
                        tag=(t.raw_tags if e['kind']=='raw' else t.mask_tags)[e['index']]
                        guard.batch.observe(tag,e['tick'],e['flags'],e['observed_tick'],e['keyboard'],
                                            e['code'],e['qpc'],focus())
                    guard.batch.sample_clock(BEGIN)
                    return w
                bridge.send.side_effect=send
                trace={}
                with (patch.object(g,'checkpoint'),patch.object(g.win,'job_pids',return_value={10,20,30}),
                      patch.object(g.win,'private_input'),patch.object(g,'tick64',side_effect=[PREP,now]),
                      patch.object(g,'last_input',side_effect=[PRIOR,final,final]),patch.object(g.time,'sleep') as sleep):
                    start=guard.send_physical(action,bridge,40,10,focus,trace)
                bridge.send.assert_called_once_with(t.sequence);bridge.cancel.assert_not_called()
                sleep.assert_not_called()
                self.assertEqual((start,guard.last,trace['tick'],trace['after_tick']),(Q0,final,BEGIN,final))
                self.assertIsNone(guard.batch)
                receipt=trace['physical_receipt']
                self.assertEqual(g.audit_physical_receipt(receipt,action,IDENTITY),receipt)

    def test_live_requires_send_clock_format_and_cancels_stale_without_injection(self):
        b,w,final,now=fixture(3)
        t=b.ticket
        codes=t.codes;tags=t.raw_tags;n=len(codes)
        ready=g.READY.pack(0,3,*IDENTITY[:3],n,0,PRIOR,IDENTITY[3],t.sequence,0,t.expiry,t.stamp,
                           *codes,*([0]*(8-n)),*tags,*([0]*(8-n)),0,0)
        guard=g.InputGuard.__new__(g.InputGuard)
        guard.last,guard.error,guard.batch=PRIOR,None,None
        guard.physical_tickets,guard.physical_tags=set(),set()
        guard.run=Mock()
        bridge=Mock(identity=IDENTITY)
        bridge.prepare.return_value=ready
        focus=lambda:(40,10)
        # The stale verifier could otherwise return a valid legacy receipt
        # with the prepared stamp; it must never reach the SEND call.
        def old_send(_):
            for tag,code,qpc in zip(tags,codes,(Q1,Q2)):
                guard.batch.observe(tag,PREP,0x90 if code&0x10000 else 0x10,
                                    BEGIN,True,code,qpc,focus())
            return g.SENT.pack(0,3,n,n,n,0,PRIOR,PREP,t.sequence,Q0,Q3,BEGIN,BEGIN,QR,
                               *([1]*n),*([0]*(8-n)),*bytes(24))
        bridge.send.side_effect=old_send
        with (patch.object(g,'checkpoint'),patch.object(g.win,'job_pids',return_value={10,20,30}),
              patch.object(g.win,'private_input'),patch.object(g,'tick64',side_effect=[PREP,BEGIN]),
              patch.object(g,'last_input',side_effect=[PRIOR,PREP,PREP]),patch.object(g.time,'sleep')):
            with self.assertRaises(g.Interference):
                guard.send_physical(3,bridge,40,10,focus)
        bridge.send.assert_not_called()
        bridge.cancel.assert_called_once_with(t.sequence)
        self.assertEqual(guard.last,PRIOR)
        self.assertIsNone(guard.batch)

    def test_older_mask_cannot_explain_rollback_after_a_later_system_keyup(self):
        b,w,_,now=fixture(1,later=BEGIN+16)
        fields=list(g.SENT.unpack(w))
        fields[7]=BEGIN
        with self.assertRaises(g.Interference):
            b.confirm(g.SENT.pack(*fields),BEGIN,now)

    def test_picker_accepts_only_replayed_native_cross_tick(self):
        sys.path.insert(0,str(Path(__file__).resolve().parent))
        import picker_capture as pc
        b,w,final,now=fixture(4,later=BEGIN+16)
        receipt=b.confirm(w,final,now)
        start=Q0*10**9//pc.pp.HZ
        row=dict(action=[17,18,16,67],binding='color_picker',bound=True,hook_rearmed=True,
                 pid=20,host_pid=20,anchor=40,start_qpc=Q0,binding_qpc=Q0-2,dispatch_start_qpc=Q0-1,
                 matched_qpc=QR+1,observed_qpc=QR+2,frame_ns=(QR+3)*10**9//pc.pp.HZ,
                 gesture=dict(mode='physical-ticket',marker=1,pid=10,hwnd=40,before_tick=PRIOR,tick=BEGIN,
                 after_tick=final,clock_matched=True,mouse=0,keyboard=8,sent=8,observed=8,expected=8,
                 qpc_ns=start,physical_receipt=receipt))
        warm=dict(zip(('bridge_pid','host_pid','shell_pid','anchor_hwnd'),IDENTITY))
        target=dict(anchor_pid=10,pid=8,anchor=40,hwnd=41)
        pc.audit_gesture(row,target,start,warm)
        for mutation in ('no_warm','prior','alias','foreign_clock','wrong_edge','legacy'):
            alt=copy.deepcopy(row);other=dict(target);ids=warm
            gesture=alt['gesture']
            if mutation=='no_warm': ids=None
            elif mutation=='prior': gesture['before_tick']+=1
            elif mutation=='alias': gesture['tick']=gesture['after_tick']
            elif mutation=='foreign_clock': gesture['after_tick']+=1
            elif mutation=='wrong_edge': gesture['physical_receipt']['edges'][-1]['pid']=99
            else:
                ids=None;other['pid']=other['anchor_pid'];del gesture['mode'];del gesture['physical_receipt']
            with self.subTest(mutation=mutation),self.assertRaises(RuntimeError):
                pc.audit_gesture(alt,other,start,ids)


if __name__=='__main__':
    unittest.main()
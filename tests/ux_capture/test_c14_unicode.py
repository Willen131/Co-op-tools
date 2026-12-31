# Purpose: fixed WU02 Unicode fixture, system-timestamp clock attribution
# Entry: python -B -I tests/ux_capture/test_c14_unicode.py
# Thread: synchronous synthetic observer and mock Win32 only
# Ownership: in-memory fixed fixture receipts; no external input
# Scope: synthetic nonce, hook, focus and clock evidence only
# Failure: reject any unverified edge or clock transition before adopting input
import sys
sys.dont_write_bytecode = True

import copy
from pathlib import Path
import struct
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'stability_soak'))
import input_guard as guard

TAGS=tuple(0x100000001+i for i in range(18))
IDENTITY=(30,40)
TEXT='wuxsample'

class UnicodeFixtureTests(unittest.TestCase):
    def make_batch(self):
        batch=guard.Wu02UnicodeBatch(TAGS,900,IDENTITY)
        batch.arm(1000,10000)
        batch.sample_clock(900)
        return batch

    def edge(self,batch,i,**changes):
        stamp=1000 if i<8 else 1016
        fields=dict(tag=TAGS[i],stamp=stamp,flags=0x90 if i%2 else 0x10,now=stamp,
                    keyboard=True,vk=0xe7,scan=ord(TEXT[i//2]),qpc=10001+i,
                    focus=IDENTITY,clock_value=stamp)
        fields.update(changes)
        batch.observe(**fields)

    def fill(self,batch,count=18):
        for i in range(count):
            self.edge(batch,i)

    def test_fixed_payload_and_timestamp_crossing(self):
        b=self.make_batch()
        data=b.payload()
        self.assertEqual(len(data),18*40)
        for i in range(18):
            row=data[i*40:(i+1)*40]
            self.assertEqual(struct.unpack_from('<I4xHHII4xQ8x',row),
                             (1,0,ord(TEXT[i//2]),6 if i%2 else 4,0,TAGS[i]))
        self.fill(b)
        proof=b.confirm(18,1016,1016,10025,10030)
        self.assertEqual(proof['clock_transitions'],[900,1000,1016])
        self.assertEqual(guard.audit_wu02_unicode_receipt(proof,IDENTITY),proof)
        self.assertEqual(proof['final_tick'],1016)

    def test_wrong_nonce_code_order_focus_and_flags_reject(self):
        for changes in (dict(tag=999),dict(tag=TAGS[1]),dict(tag=TAGS[0]&0xffffffff),
                        dict(scan=ord('z')),dict(vk=0xe8),dict(flags=0x90),dict(flags=0x12),
                        dict(flags=0),dict(keyboard=False),dict(focus=(31,40)),
                        dict(focus=(30,41)),dict(now=1300),dict(qpc=9999),
                        dict(stamp=999),dict(stamp=1016)):
            with self.subTest(changes=changes):
                b=self.make_batch()
                with self.assertRaises(guard.Interference):
                    self.edge(b,0,**changes)
                self.assertEqual(b.seen,0)
                with self.assertRaises(guard.Interference):
                    self.edge(b,0)
        b=self.make_batch()
        self.edge(b,0)
        with self.assertRaises(guard.Interference):
            self.edge(b,1,tag=TAGS[0])
        with self.assertRaises(guard.Interference):
            guard.Wu02UnicodeBatch((TAGS[0],)*18,900,IDENTITY)

    def test_clock_mismatch_reversion_or_missing_edges_reject(self):
        for sent,count,final,now,intermediate in ((17,17,1016,1016,()),
                 (18,17,1016,1016,()),(18,18,1017,1017,()),
                 (18,18,1016,1016,(999,)),(18,18,1016,1016,(900,)),
                 (18,18,1016,1300,())):
            with self.subTest(args=(sent,count,final,now,intermediate)):
                b=self.make_batch()
                self.fill(b,count)
                for tick in intermediate: b.sample_clock(tick)
                with self.assertRaises(guard.Interference):
                    b.confirm(sent,final,now,10025,10030)

    def rollover_batch(self):
        b=guard.Wu02UnicodeBatch(TAGS,0xffffff00,IDENTITY)
        b.arm(0xfffffff8,10000)
        b.sample_clock(0xffffff00)
        return b

    def rollover_edge(self,batch,i,**changes):
        stamp=0xfffffff8 if i<8 else 0x8
        now=0xfffffff8 if i<8 else 0x100000008
        self.edge(batch,i,**(dict(stamp=stamp,now=now,clock_value=stamp)|changes))

    def test_rollover_system_timestamp_exactly_attributed(self):
        b=self.rollover_batch()
        for i in range(18):
            self.rollover_edge(b,i)
        proof=b.confirm(18,8,0x100000008,10025,10030)
        self.assertEqual(proof['clock_transitions'],[0xffffff00,0xfffffff8,8])
        self.assertEqual(proof['edges'][7]['stamp64'],0xfffffff8)
        self.assertEqual(proof['edges'][8]['stamp64'],0x100000008)
        self.assertEqual(proof['final_tick'],8)
        self.assertEqual(guard.audit_wu02_unicode_receipt(proof,IDENTITY),proof)

    def test_rollover_unknown_reverted_or_out_of_window_rejects(self):
        for late,final in (((),0xffffff00),((0xffffff00,),8),
                           ((0xfffffff8,),8),((0,),8), ((),9)):
            with self.subTest(late=late,final=final):
                b=self.rollover_batch()
                for i in range(18):
                    self.rollover_edge(b,i)
                for value in late:
                    b.sample_clock(value)
                with self.assertRaises(guard.Interference):
                    b.confirm(18,final,0x100000008,10025,10030)
        for change in (dict(stamp=0xfffffff7),dict(stamp=9),
                       dict(now=0xfffffff8+300,stamp=(0xfffffff8+300)&0xffffffff),
                       dict(now=0xfffffff7,stamp=0xfffffff7)):
            with self.subTest(change=change):
                b=self.rollover_batch()
                for i in range(8):
                    self.rollover_edge(b,i)
                with self.assertRaises(guard.Interference):
                    self.rollover_edge(b,8,**change)
                self.assertEqual(b.seen,8)

    def test_observed_now_is_not_system_event_stamp(self):
        b=self.make_batch()
        self.fill(b,17)
        self.edge(b,17,stamp=1016,now=1032,clock_value=1032)
        with self.assertRaises(guard.Interference):
            b.confirm(18,1032,1032,10025,10030)

    def test_serialized_proof_replay_rejects_tampering(self):
        b=self.make_batch(); self.fill(b)
        proof=b.confirm(18,1016,1016,10025,10030)
        for edit in (lambda p:p['edges'][0].update(tag_matched=False),
                     lambda p:p['edges'][1].update(index=0),
                     lambda p:p['edges'][0].update(scan=33),
                     lambda p:p.update(final_tick=1017),
                     lambda p:p['clock_transitions'].insert(2,900),
                     lambda p:p.update(inserted=17),
                     lambda p:p.update(receipt_qpc=10016),
                     lambda p:p.update(hwnd=31),
                     lambda p:p.update(nonce_distinct=False)):
            changed=copy.deepcopy(proof); edit(changed)
            with self.assertRaises(RuntimeError):
                guard.audit_wu02_unicode_receipt(changed,IDENTITY)

    def test_guard_adopts_only_complete_exact_clock(self):
        for final in (1016,1032):
            with self.subTest(final=final):
                ticks=Mock(return_value=900); wall=Mock(return_value=1000)
                qpc=iter(range(10000,10070)); run=Mock(data={})
                with patch.object(guard,'last_input',ticks),patch.object(guard,'tick64',wall), \
                     patch.object(guard,'physical_qpc',side_effect=lambda:next(qpc)), \
                     patch.object(guard,'checkpoint'),patch.object(guard.time,'sleep'), \
                     patch.object(guard.time,'perf_counter',side_effect=iter((0.,0.,1.,1.))), \
                     patch.multiple(guard.win,private_input=Mock(),job_pids=lambda:{40},
                                    foreground=lambda:30,pidof=lambda _:40,gui_state=lambda _:dict(focus=30),
                                    is_visible=lambda _:True,is_icon=lambda _:False):
                    monitor=guard.InputGuard(run); monitor.thread=Mock()
                    def emit(count,data,size):
                        self.assertEqual((count,size),(18,40))
                        for i in range(count):
                            tag=struct.unpack_from('<Q',data,i*40+24)[0]
                            stamp=1000 if i<8 else 1016
                            monitor.batch.observe(tag,stamp,0x90 if i%2 else 0x10,stamp,
                                  True,0xe7,ord(TEXT[i//2]),next(qpc),IDENTITY,stamp)
                        ticks.return_value=final; wall.return_value=final
                        return count
                    proof={}
                    if final==1016:
                        self.assertEqual(monitor.send_wu02_unicode(emit,*IDENTITY,proof),10000)
                        self.assertEqual(monitor.last,1016)
                        self.assertEqual(proof['unicode_receipt']['final_tick'],1016)
                    else:
                        with self.assertRaises(guard.Interference):
                            monitor.send_wu02_unicode(emit,*IDENTITY,proof)
                        self.assertEqual(monitor.last,900)
                        self.assertNotIn('after_tick',proof)
                    self.assertIsNone(monitor.batch)

if __name__=='__main__':
    unittest.main()

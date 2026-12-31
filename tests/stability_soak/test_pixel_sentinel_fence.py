# Purpose: fail closed on unverified pre-second sentinel reader and busy lock
# Entry: python -B tests/stability_soak/test_pixel_sentinel_fence.py
# Scope: mocked own fixture, process handles, clipboard metadata only; no Win32 input or clipboard
# Thread: single mock controller, no retry
# Ownership: synthetic clipboard sequence/tick and fake HWND/process identities
# Failure: never clear/read clipboard after lost lease or inspect unknown process details
import sys

sys.dont_write_bytecode = True

import os
import struct
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import Mock,patch,call

sys.path.insert(0,str(Path(__file__).resolve().parent))
import faults
from runner.clipboard_receipt import guarded_fixture,FIXTURE
from input_guard import Interference

SENTINEL = 'ST01\0'.encode('utf-16le')
HOST,WINDOW,HANDLE,BIRTH = 43,11,700,10000


class SentinelFenceTests(unittest.TestCase):
    def setUp(self):
        self.controller = os.getpid()
        self.actual_seq,self.tick,self.owner = 10,20,WINDOW
        self.locked,self.opener = False,0
        self.pids = {WINDOW:self.controller,22:HOST,33:99,44:0,55:44}
        self.class_name = 'CoopTools.ClipboardInput.v1'
        self.reader_class = Mock(side_effect=self._class)
        self.open = Mock(side_effect=self._open)
        self.close_clip = Mock(side_effect=self._close_clip)
        self.empty = Mock(side_effect=self._empty)
        self.u = Mock(EmptyClipboard=self.empty,CloseClipboard=self.close_clip)
        self.input = SimpleNamespace(last=20,verify=self._verify_input)
        self.run = SimpleNamespace(root=Path('F:/synthetic-not-a-real-run'),data={'startup':
                    dict(ready=True,pid=HOST,pipe_server_pid=HOST)},record=Mock())
        self.run.exe = {'host':self.run.root/'CoopTools.exe'}
        self.report = Mock()
        self.owned = self.enterContext(patch.object(faults.win,'owned_process',return_value=HANDLE))
        self.birth = self.enterContext(patch.object(faults.win,'verify_child',return_value=BIRTH))
        self.process_status = self.enterContext(patch.object(faults.win,'process_status',return_value={'running':True}))
        self.close_handle = self.enterContext(patch.object(faults.win,'close',return_value=1))
        self.enterContext(patch.object(faults.win,'get_class',self.reader_class))
        self.enterContext(patch.object(faults.win,'job_pids',return_value={self.controller,HOST,44}))
        self.enterContext(patch.multiple(faults,U=self.u,sequence=lambda:self.actual_seq,
                          open_clip=self.open,clip_opener=lambda:WINDOW if self.locked else self.opener,
                          clip_owner=lambda:self.owner,pidof=lambda w:self.pids.get(w,0),
                          private_input=Mock(),clip_format=Mock(return_value=True),
                          fixture_parts=Mock(return_value=()),job_pids=lambda:{self.controller,HOST,44}))
        self.enterContext(patch.object(faults.guard,'active',self.input))
        self.enterContext(patch.object(faults.guard,'last_input',side_effect=lambda:self.tick))
        self.fixture = self.new_fixture()

    def _verify_input(self):
        if self.tick!=self.input.last: raise Interference('input clock changed')

    def _class(self,hwnd,buf,size):
        self.assertEqual(self.pids.get(hwnd),HOST,'queried unverified reader class')
        buf.value = self.class_name
        return len(self.class_name)

    def _open(self,w):
        self.assertEqual(w,WINDOW)
        self.locked=True
        return 1

    def _close_clip(self):
        self.assertTrue(self.locked)
        self.locked=False
        return 1

    def _empty(self):
        self.assertTrue(self.locked)
        self.actual_seq+=1
        return 1

    def new_fixture(self):
        cls = guarded_fixture(faults,10,20,self.report)
        fixture = cls.__new__(cls)
        fixture.window,fixture.seq,fixture.owner,fixture.owner_pid = WINDOW,10,WINDOW,self.controller
        return fixture

    def arm(self):
        self.fixture.arm_sentinel_fence(HOST,self.run)

    def assert_closed_without_write(self):
        self.empty.assert_not_called()
        self.report.assert_not_called()
        self.assertEqual((self.fixture.seq,self.actual_seq,self.owner),(10,10,WINDOW))
        opens = self.open.call_count
        with self.assertRaises(Interference): self.fixture.put(13,SENTINEL)
        self.assertEqual(self.open.call_count,opens)
        self.empty.assert_not_called()

    def test_two_distinct_transitions_and_receipts_under_one_exclusive_open(self):
        def receipt_while_locked(_):
            self.assertTrue(self.locked)
        self.report.side_effect=receipt_while_locked
        self.arm(); self.fixture.put(13,SENTINEL)
        self.owned.assert_called_once_with(HOST,self.run.exe['host'])
        self.close_handle.assert_called_once_with(HANDLE)
        self.open.assert_called_once_with(WINDOW)
        self.close_clip.assert_called_once_with()
        self.assertEqual(self.empty.call_count,2)
        self.reader_class.assert_not_called()
        receipts=[struct.unpack('<IIIIIIQ',args.args[0]) for args in self.report.call_args_list]
        self.assertEqual(receipts,[(FIXTURE,13,10,11,20,self.controller,WINDOW),
                                   (FIXTURE,13,11,12,20,self.controller,WINDOW)])
        self.assertEqual(self.fixture.sentinel_increment,1)
        self.assertEqual((self.fixture.seq,self.actual_seq),(12,12))

    def test_drift_after_first_receipt_never_permits_second_write(self):
        def interfere(_):
            self.tick+=1
        self.report.side_effect=interfere
        self.arm()
        with self.assertRaises(Interference): self.fixture.put(13,SENTINEL)
        self.open.assert_called_once_with(WINDOW)
        self.empty.assert_called_once_with()
        self.assertFalse(self.locked)
        with self.assertRaises(Interference): self.fixture.put(13,SENTINEL)
        self.empty.assert_called_once_with()

    def test_pair_transfers_separate_handles_for_all_formats_before_single_close(self):
        from contextlib import nullcontext
        from runner.test_receipt import ReceiptTests
        station=ReceiptTests('test_complete_text_fixture_has_no_synthesized_close_drift')
        station.setUp(); self.addCleanup(station.doCleanups)
        station.simulate_synthesis=True
        fixture=station.fixture()
        fixture.put(13,'previous\0'.encode('utf-16le'))
        prior,opens=fixture.seq,station.opens
        transferred=set(station.transferred)
        fixture.arm_sentinel_fence(HOST,self.run)
        with patch.object(fixture,'_sentinel_scope',return_value=nullcontext()), \
                patch.object(fixture,'_sentinel_busy_host',None,create=True), \
                patch.object(fixture,'_sentinel_host_live',return_value=True):
            fixture.put(13,SENTINEL)
        self.assertEqual(station.opens-opens,1)
        self.assertEqual(fixture.sentinel_increment,5)
        self.assertEqual(fixture.seq,prior+10)
        self.assertEqual(station.writes[-2:],[(FIXTURE,13,prior,prior+5,9,42,11),
                                             (FIXTURE,13,prior+5,prior+10,9,42,11)])
        self.assertEqual(len(station.transferred-transferred),8)
        self.assertEqual(station.contents.keys(),{13,16,1,7})
        self.assertEqual(station.contents[13],SENTINEL)
        self.assertFalse(station.locked)

    def test_pair_fails_closed_if_receipts_drift_at_final_unlock(self):
        def tamper_at_close():
            result=self._close_clip()
            self.actual_seq+=1
            return result
        self.close_clip.side_effect=tamper_at_close
        self.arm()
        with self.assertRaises(Interference): self.fixture.put(13,SENTINEL)
        self.assertIsNone(self.fixture.sentinel_increment)
        self.assertEqual(self.empty.call_count,2)
        self.assertEqual(self.report.call_count,2)
        with self.assertRaises(Interference): self.fixture.put(13,SENTINEL)
        self.open.assert_called_once_with(WINDOW)

    def test_exact_owned_sink_still_aborts_after_prior_ingestion_stop(self):
        self.opener=22
        self.arm()
        with self.assertRaisesRegex(Interference,'owned-host-clipboard-sink'):
            self.fixture.put(13,SENTINEL)
        self.reader_class.assert_called_once()
        self.open.assert_not_called()
        self.close_handle.assert_called_once_with(HANDLE)
        self.assert_closed_without_write()

    def test_unknown_job_or_foreign_opener_never_queries_class_or_opens(self):
        for holder in (33,44,55,WINDOW):
            with self.subTest(holder=holder):
                self.fixture=self.new_fixture(); self.opener=holder
                self.arm()
                with self.assertRaisesRegex(Interference,'clipboard busy before sentinel'):
                    self.fixture.put(13,SENTINEL)
                self.open.assert_not_called()
                self.reader_class.assert_not_called()
                self.assert_closed_without_write()

    def test_host_birth_process_or_existing_lease_change_blocks_open(self):
        for change in ('birth','stopped','owner','seq','tick','wrong-startup'):
            self.fixture=self.new_fixture(); self.owner,self.actual_seq,self.tick=WINDOW,10,20
            self.birth.side_effect=None; self.birth.return_value=BIRTH
            self.process_status.return_value={'running':True}
            self.run.data['startup']['pipe_server_pid']=HOST
            self.arm()
            if change=='birth': self.birth.side_effect=[BIRTH,BIRTH+1]
            elif change=='stopped': self.process_status.return_value={'running':False}
            elif change=='owner': self.owner=33
            elif change=='seq': self.actual_seq=11
            elif change=='tick': self.tick=21
            else: self.run.data['startup']['pipe_server_pid']=99
            with self.subTest(change=change),self.assertRaises((Interference,RuntimeError)):
                self.fixture.put(13,SENTINEL)
            self.open.assert_not_called()
            self.empty.assert_not_called()
            self.report.assert_not_called()

    def test_actual_busy_open_fails_once_with_error_and_redacted_holder(self):
        for holder,category in ((33,'external-or-unknown'),(22,'owned-host-clipboard-sink'),(0,'unknown-or-released')):
            self.fixture=self.new_fixture(); self.opener=0
            self.open.reset_mock(); self.reader_class.reset_mock()
            def busy(_):
                self.opener=holder
                faults.c.set_last_error(5)
                return 0
            self.open.side_effect=busy
            self.arm()
            with self.subTest(holder=holder),self.assertRaisesRegex(Interference,'clipboard busy.*WinError.*5.*'+category):
                self.fixture.put(13,SENTINEL)
            self.assertEqual(self.open.call_count,1)
            self.assertEqual(self.reader_class.call_count,int(holder==22))
            self.assert_closed_without_write()

    def test_fence_attached_only_to_exact_second_text_sentinel(self):
        self.arm()
        with self.assertRaises(Interference): self.fixture.put(13,'different\0'.encode('utf-16le'))
        self.open.assert_not_called()
        self.assert_closed_without_write()

    def test_real_pixel_driver_requests_an_atomic_double_sentinel(self):
        from test_gate import PixelFixtureGate
        case = PixelFixtureGate('test_pixel_read_verifies_the_passed_clipboard_instance')
        case.setUp(); self.addCleanup(case.doCleanups)
        case.run.record.side_effect = case.SampleReached
        with self.assertRaises(case.SampleReached): case.faults.pixels(9,case.clip,case.run)
        self.assertEqual(case.clip.method_calls[:2],[call.arm_sentinel_fence(9,case.run),
                         call.put_private(13,SENTINEL)])


if __name__=='__main__':
    unittest.main()

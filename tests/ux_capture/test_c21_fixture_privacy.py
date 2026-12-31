# Purpose: verify fixture privacy, strict cross-desktop release and calibration
# Entry: python -B -I tests/ux_capture/test_c21_fixture_privacy.py
# Scope: in-memory station; no real clipboard, HWND, registry or input
# Thread: single controller with synthetic time
# Ownership: synthetic metadata only; no external identities or data
# Failure: no lease adoption, anonymous lock retries or unverified writes
import ast
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'stability_soak'/'runner'))
import test_receipt as receipt


class FixturePrivacy(unittest.TestCase):
    def station(self):
        s=receipt.ReceiptTests()
        s.setUp(); self.addCleanup(s.doCleanups)
        return s

    def test_private_markers_precede_bytes_and_full_receipt_preserves_product_delta(self):
        s=self.station(); f=s.fixture()
        self.assertTrue(hasattr(f,'put_private'),'missing protected synthetic publication')
        delta=f.put_private(13,'ST01\0'.encode('utf-16le'))
        self.assertEqual(list(s.contents),[0xc501,0xc502,13,16,1,7])
        self.assertEqual(s.contents[0xc501],b'\x01\x00\x00\x00')
        self.assertEqual(s.contents[0xc502],bytes(4))
        self.assertEqual((delta,s.seq,s.writes[-1][2:4]),(5,12,(5,12)))
        self.assertEqual(s.opens,3)
        self.assertFalse(s.locked)

    def test_failed_marker_never_exposes_payload_or_accepts_partial_receipt(self):
        for fail in [0xc501,0xc502]:
            with self.subTest(fail=fail):
                s=self.station(); f=s.fixture(); s.fail_format=fail
                self.assertTrue(hasattr(f,'put_private'),'missing protected synthetic publication')
                with self.assertRaises(receipt.Interference):
                    f.put_private(13,'WU02\0'.encode('utf-16le'))
                self.assertNotIn(13,s.contents)
                self.assertEqual(s.writes,[])
                self.assertEqual(len(s.freed)+len(s.transferred),len(s.handles))
                with self.assertRaises(receipt.Interference): f.cleanup()

    def test_measures_marker_changes_rather_than_assuming_two_ticks_across_wrap(self):
        s=self.station()
        s.seq=0xfffffff8
        cls=receipt.guarded_fixture(SimpleNamespace(**s.env),s.seq,9,s.report_receipt)
        f=cls()
        target=s.env['api']
        def api(lib,name,*args):
            fn=target(lib,name,*args)
            if name!='SetClipboardData': return fn
            def publish(fmt,h):
                result=fn(fmt,h)
                if fmt in (0xc501,0xc502): s.seq+=3
                s.seq &= 0xffffffff
                return result
            return publish
        s.env['api']=api
        delta=f.put_private(13,'WU02\0'.encode('utf-16le'))
        self.assertEqual((delta,s.seq,s.writes[-1][2:4]),(5,5,(0xfffffff8,5)))

    def test_privacy_helpers_require_actual_private_desktop_and_winsta0(self):
        path=Path(receipt.__file__).parent.parent/'win.py'
        private=Mock()
        env=dict(private_input=private,require=receipt.require,desktop_name=lambda h:h,
                 api=lambda *args:lambda:env['station_name'],U=None,P=None)
        exec(compile(ast.Module(receipt.definitions(path,'verify_private_clipboard_station'),[]),str(path),'exec'),env)
        for desktop,station,ok in [('Default','WinSta0',False),('CoopSoak-fake','WinSta0',False),
               ('CoopSoak-{11111111-1111-1111-1111-111111111111}','Service-0',False),
               ('CoopSoak-{11111111-1111-1111-1111-111111111111}','WinSta0',True)]:
            with self.subTest(desktop=desktop,station=station):
                env.update(private_desktop=desktop,station_name=station)
                if ok: env['verify_private_clipboard_station']()
                else:
                    with self.assertRaises(RuntimeError): env['verify_private_clipboard_station']()
        self.assertEqual(private.call_count,2)

    def test_st01_waits_only_on_late_1400_with_private_lease_and_fails_while_busy(self):
        for outcome in ('released','persistent','owner','sequence','different','wrong-error','preoccupied'):
            with self.subTest(outcome=outcome):
                s=self.station(); f=s.fixture()
                now=[0.]
                def sleeper(seconds):
                    now[0]+=seconds
                    if now[0]>=.016:
                        if outcome=='released': s.external_opener=None; s.available=True
                        if outcome=='owner': s.owner=88
                        if outcome=='sequence': s.seq=99
                        if outcome=='different': s.external_opener=77
                def late_opener():
                    if s.writes and now[0]==0:
                        s.external_opener=29; s.available=False
                s.on_close=late_opener
                if outcome=='preoccupied': s.external_opener=29; s.available=False
                s.env['time']=SimpleNamespace(monotonic=lambda:now[0],sleep=sleeper)
                s.env['win'].clipboard_reader_identity=lambda hwnd:(0,dict(thread_found=False,pid_found=False,
                        winerror=5 if outcome=='wrong-error' else 1400))
                s.env['win'].clipboard_reader_failure=lambda *args:(None,dict(classification='opener-not-gone',
                        recheck_winerrors=[0,0],window_existed=False))
                w=Path(receipt.__file__).parent.parent/'win.py'
                helper={'verify_private_clipboard_station':s.env['private_input']}
                exec(compile(ast.Module(receipt.definitions(w,'unresolved_fixture_opener'),[]),str(w),'exec'),helper)
                s.env['win'].unresolved_fixture_opener=helper['unresolved_fixture_opener']
                if outcome=='released':
                    self.assertEqual(f.put_private(13,'ST01\0'.encode('utf-16le')),5)
                    self.assertEqual(s.opens,3); self.assertEqual(s.owner,11)
                else:
                    with self.assertRaises((RuntimeError,receipt.Interference)):
                        f.put_private(13,'ST01\0'.encode('utf-16le'))
                    if outcome=='preoccupied': self.assertFalse(s.writes);self.assertEqual(now[0],0)
                    elif outcome=='persistent': self.assertAlmostEqual(now[0],.2)
                    self.assertEqual(s.opens,2)
                self.assertFalse(s.locked)

    def run_1400(self,*,release=.02,interfere=None,expected_error=False,wrong_station=False,
                 private=True,window_changes=False):
        s=self.station()
        d=s.wu02_clipboard_driver(release_at=release,interfere=(lambda:interfere(s)) if interfere else None)
        s.reader_pid=0; s.reader_winerror=1400; s.reader_rechecks=[None,22]
        method=d.settle_clipboard_readback.__func__
        helper=method.__globals__['win'].clipboard_reader_sample.__globals__
        def is_window(hwnd):
            # A subsequent mixed observation may have NULL brackets but an
            # incompatible Identity probe. Simulate actual release thereafter.
            if s.slept and (s.reader_winerror!=1400 or window_changes):
                s.external_opener=None; s.available=True
                return window_changes
            return False
        helper['is_window']=is_window
        def scope():
            if wrong_station: raise RuntimeError('clipboard private station changed')
        helper['verify_private_clipboard_station']=scope
        run=(lambda:d.clip.put_private(13,'WU02\0'.encode('utf-16le'),settle=d.settle_clipboard_readback)) if private else d.run
        if expected_error:
            with self.assertRaises((RuntimeError,receipt.Interference)): run()
            self.assertLessEqual(s.opens,2)
        else:
            run(); self.assertEqual(s.opens,3); self.assertEqual(s.owner,11)
        self.assertEqual(s.reader_class_reads,0)
        self.assertEqual((s.reader_proofs,s.reader_waits),([],[]))
        return s

    def test_real_history_seed_rejects_unknown_1400_even_if_released_after_20ms(self):
        s=self.run_1400(private=False,expected_error=True)
        self.assertEqual(s.settle_clock,0)
        self.assertEqual(s.writes,[(receipt.FIXTURE,13,5,10,9,42,11)])
        self.assertEqual(set(s.contents),{13,16,1,7})

    def test_pending_opener_rejects_mixed_identity_even_after_null_brackets(self):
        for err,window in ((5,False),(1400,True),(5,True)):
            with self.subTest(err=err,window=window):
                def changed(s):
                    s.reader_winerror=err
                    s.reader_rechecks=[22,None,None]
                s=self.run_1400(release=None,interfere=changed,window_changes=window,expected_error=True)
                self.assertAlmostEqual(s.settle_clock,.004)

    def test_disappearing_inaccessible_opener_waits_without_classifying_ownership(self):
        self.run_1400()

    def test_still_busy_owner_sequence_desktop_and_input_change_fail_closed(self):
        for label,kwargs in [('busy',dict(release=None)),('owner',dict(interfere=lambda s:setattr(s,'owner',80))),
                ('sequence',dict(interfere=lambda s:setattr(s,'seq',90))),
                ('input',dict(interfere=lambda s:setattr(s,'tick',80))),('scope',dict(wrong_station=True))]:
            with self.subTest(label=label):
                self.run_1400(expected_error=True,**kwargs)


if __name__=='__main__': unittest.main()

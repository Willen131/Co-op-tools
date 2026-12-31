# Purpose: reject ordinary private input device-tag aliasing and mouse truncation
# Entry: python -B tests/stability_soak/test_input_guard_mouse.py
# Scope: simulated INPUT and low-level hook/clock only; no Win32 desktop or SendInput
# Thread: single mocked sender and input observer
# Ownership: synthetic handles, tokens, payload and timing
# Failure: unknown device, tag, tick or lower-integrity injection cannot pass
import sys

sys.dont_write_bytecode = True

from pathlib import Path
import struct
import unittest
from unittest.mock import Mock,patch

sys.path.insert(0,str(Path(__file__).resolve().parent))
import input_guard as guard

KEY_TAG = 0x6b15c43af4b83f74
MOUSE_TAG = 0x1234abcd
KEY = struct.pack('<I4xHHI24x',1,18,0,0)
MOUSE = struct.pack('<I4xiiII16x',0,1,1,0,0x8001)


class LegacyMouseInputTests(unittest.TestCase):
    def setUp(self):
        self.enterContext(patch.object(guard,'active',None))
        self.last = self.enterContext(patch.object(guard,'last_input',return_value=12))
        self.enterContext(patch.object(guard,'tick',return_value=20))
        self.enterContext(patch.multiple(guard.win,job_pids=lambda:{5},foreground=lambda:11,
                         pidof=lambda _:5,is_visible=lambda _:True,is_icon=lambda _:False,
                         gui_state=lambda _:dict(focus=11)))
        self.rng = self.enterContext(patch.object(guard.secrets,'randbits',side_effect=lambda bits:
                         KEY_TAG if bits==63 else MOUSE_TAG if bits==32 else 0))
        self.run = Mock(data={})
        self.monitor = guard.InputGuard(self.run)
        self.actual = []

    def emit_windows(self,count,data,size):
        # Model the documented MSLLHOOKSTRUCT low-DWORD return, while a key's
        # KBDLLHOOKSTRUCT returns the complete marker. No actual API is invoked.
        for i in range(count):
            device, = struct.unpack_from('<I',data,i*size)
            stamp,token = struct.unpack_from('<I4xQ',data,i*size+(16 if device else 24))
            self.actual.append((device,stamp,token))
            hook_token = token if device else token&0xffffffff
            self.monitor.batch.observe(hook_token,stamp,True,22,bool(device))
        self.last.return_value = 20
        return count

    def send(self,data):
        trace = {}
        self.monitor.send(self.emit_windows,len(data)//40,data,40,11,5,trace)
        self.assertEqual(trace['expected'],trace['observed'])
        self.assertEqual(trace['expected'],trace['sent'])
        self.assertEqual(trace['input_timing']['phase'],'matched')
        self.assertEqual((trace['before_tick'],trace['tick'],trace['after_tick']),(12,20,20))
        self.assertTrue(trace['clock_matched'])
        self.assertEqual(self.run.record.call_args.kwargs['marker'],trace['marker'])
        self.assertNotIn('mouse_token',trace); self.assertNotIn('mouse_tag',trace)
        return trace

    def test_mouse_only_uses_exact_nonzero_dword_without_truncation_fallback(self):
        trace = self.send(MOUSE)
        self.assertEqual(self.actual,[(0,20,MOUSE_TAG)])
        self.assertEqual((trace['marker'],trace['mouse'],trace['keyboard']),(MOUSE_TAG,1,0))
        self.rng.assert_called_once_with(32)

    def test_mixed_uses_distinct_mouse_dword_and_original_63_bit_keyboard_tag(self):
        trace = self.send(KEY+MOUSE+KEY)
        self.assertEqual(self.actual,[(1,20,KEY_TAG),(0,20,MOUSE_TAG),(1,20,KEY_TAG)])
        self.assertEqual((trace['marker'],trace['keyboard'],trace['mouse']),(KEY_TAG,2,1))
        self.assertNotEqual(KEY_TAG&0xffffffff,MOUSE_TAG)

    def test_keyboard_only_marker_and_timing_remain_original(self):
        trace = self.send(KEY)
        self.assertEqual(self.actual,[(1,20,KEY_TAG)])
        self.assertEqual((trace['marker'],trace['keyboard'],trace['mouse']),(KEY_TAG,1,0))
        self.rng.assert_called_once_with(63)

    def test_mixed_never_accepts_untruncated_keyboard_marker_for_mouse(self):
        def emit(count,data,size):
            stamp,key = struct.unpack_from('<I4xQ',data,16)
            self.monitor.batch.observe(key,stamp,True,22,True)
            # Previously this same full keyboard marker was accepted for mouse.
            with self.assertRaises(guard.Interference):
                self.monitor.batch.observe(key,stamp,True,22,False)
            stamp,mouse = struct.unpack_from('<I4xQ',data,size+24)
            self.monitor.batch.observe(mouse,stamp,True,22,False)
            self.last.return_value = 20
            return count
        self.monitor.send(emit,2,KEY+MOUSE,40,11,5)

    def test_exact_device_clock_and_lower_integrity_reject_aliases_and_extra_edges(self):
        b = guard.Batch(KEY_TAG,20,2,[1,0],mouse_token=MOUSE_TAG)
        for token,stamp,injected,device,lower in ((KEY_TAG&0xffffffff,20,True,True,False),
                (MOUSE_TAG,20,True,True,False),(KEY_TAG,20,True,False,False),
                (KEY_TAG,20,False,True,False),(KEY_TAG,20,True,True,True),
                (KEY_TAG,19,True,True,False)):
            with self.subTest(token=token,device=device,lower=lower),self.assertRaises(guard.Interference):
                b.observe(token,stamp,injected,22,device,lower=lower)
        b.observe(KEY_TAG,20,True,22,True)
        for token,stamp,injected,device,lower in ((KEY_TAG,20,True,False,False),
                (KEY_TAG&0xffffffff,20,True,False,False),(MOUSE_TAG|1<<32,20,True,False,False),
                (MOUSE_TAG-(1<<32),20,True,False,False),(MOUSE_TAG,20,True,True,False),
                (MOUSE_TAG,20,False,False,False),(MOUSE_TAG,20,True,False,True),
                (MOUSE_TAG,19,True,False,False),(0,20,True,False,False)):
            with self.subTest(token=token,device=device,lower=lower),self.assertRaises(guard.Interference):
                b.observe(token,stamp,injected,22,device,lower=lower)
        b.observe(MOUSE_TAG,20,True,22,False)
        with self.assertRaises(guard.Interference): b.observe(MOUSE_TAG,20,True,22,False)

    def test_token_generation_retries_zero_reserved_and_prior_aliases(self):
        # Never reuse a concrete mouse tag or a keyboard low-DWORD alias, even
        # when successive fixture batches use identical system input timestamps.
        key2 = 0x6123456776543210
        mouse2 = 0x2468ace1
        choices = {32:iter((0,0x53454c46,MOUSE_TAG,MOUSE_TAG,key2&0xffffffff,mouse2)),
                   63:iter((0x6123456700000000|MOUSE_TAG,key2))}
        self.rng.side_effect = lambda bits:next(choices[bits])
        first = self.send(MOUSE)
        self.actual.clear()
        # send() asserts the old 12 baseline; run the second directly since it
        # now has an independently verified baseline of 20.
        second = {}
        self.monitor.send(self.emit_windows,2,KEY+MOUSE,40,11,5,second)
        self.assertEqual(self.actual,[(1,20,key2),(0,20,mouse2)])
        self.assertEqual((first['marker'],second['marker'],second['before_tick'],second['after_tick']),
                         (MOUSE_TAG,key2,20,20))
        self.assertNotIn('mouse_token',second); self.assertNotIn('mouse_tag',second)


class TickEdgeAlignmentTests(unittest.TestCase):
    def setUp(self):
        self.enterContext(patch.object(guard,'active',None))
        self.last = self.enterContext(patch.object(guard,'last_input',return_value=12))
        self.fg = 11
        self.enterContext(patch.multiple(guard.win,private_input=Mock(),job_pids=lambda:{5},
                         foreground=lambda:self.fg,pidof=lambda _:5,is_visible=lambda _:True,
                         is_icon=lambda _:False,gui_state=lambda _:dict(focus=self.fg)))
        self.monitor = guard.InputGuard(Mock(data={}))
        self.monitor.thread = Mock(is_alive=Mock(return_value=True))

    def _emit_all(self,after_tick=None):
        stamps = []
        def emit(count,data,size):
            for i in range(count):
                device, = struct.unpack_from('<I',data,i*size)
                stamp,token = struct.unpack_from('<I4xQ',data,i*size+(16 if device else 24))
                stamps.append(stamp)
                self.monitor.batch.observe(token,stamp,True,stamp+1,bool(device))
            self.last.return_value = stamps[-1] if after_tick is None else after_tick
            return count
        return emit,stamps

    def test_send_aligns_to_fresh_tick_edge_for_eight_key_navigation(self):
        ticks = iter((73788953,73788953,73788968))
        emit,stamps = self._emit_all()
        trace = {}
        with patch.object(guard,'tick',side_effect=lambda:next(ticks)), \
             patch.object(guard.time,'sleep') as sleep:
            sent = self.monitor.send(emit,8,KEY*8,40,11,5,trace)
        self.assertEqual(sent,8)
        self.assertEqual(stamps,[73788968]*8)
        self.assertEqual((trace['before_tick'],trace['tick'],trace['after_tick']),(12,73788968,73788968))
        self.assertEqual(trace['input_timing']['phase'],'matched')
        self.assertEqual(sleep.call_count,2)

    def test_send_waits_past_zero_tick_and_rejects_persistent_zero(self):
        ticks = iter((0,0,16))
        emit,stamps = self._emit_all()
        trace = {}
        with patch.object(guard,'tick',side_effect=lambda:next(ticks)), \
             patch.object(guard.time,'sleep'):
            self.monitor.send(emit,1,KEY,40,11,5,trace)
        self.assertEqual((stamps,trace['tick'],trace['after_tick']),([16],16,16))
        fn = Mock()
        now = [0.0]
        with patch.object(guard,'tick',return_value=0), \
             patch.object(guard.time,'perf_counter',side_effect=lambda:now[0]), \
             patch.object(guard.time,'sleep',side_effect=lambda _:now.__setitem__(0,now[0]+.005)):
            with self.assertRaisesRegex(guard.Interference,'zero input stamp'):
                self.monitor.send(fn,1,KEY,40,11,5)
        fn.assert_not_called()
        self.assertEqual(self.monitor.last,16)

    def test_send_alignment_bounds_constant_mock_tick(self):
        now = [0.0]
        emit,stamps = self._emit_all()
        with patch.object(guard,'tick',return_value=20), \
             patch.object(guard.time,'perf_counter',side_effect=lambda:now[0]), \
             patch.object(guard.time,'sleep',side_effect=lambda _:now.__setitem__(0,now[0]+.001)) as sleep:
            self.monitor.send(emit,1,KEY,40,11,5)
        self.assertEqual((stamps,sleep.call_count),([20],20))

    def test_send_alignment_aborts_on_hook_error_focus_loss_or_clock_drift(self):
        for case in ('hook_error','focus_lost','clock_drift_active','clock_drift_preflight'):
            with self.subTest(case=case):
                self.fg = 11; self.last.return_value = 12
                self.monitor.last = 12; self.monitor.error = None
                fn = Mock()
                def disturb(_):
                    if case=='hook_error': self.monitor.error = 'external hardware input'
                    elif case=='focus_lost': self.fg = 99
                    else: self.last.return_value = 15
                ticks = iter((100,100,116))
                active_val = self.monitor if case=='clock_drift_active' else None
                with patch.object(guard,'active',active_val), \
                     patch.object(guard,'tick',side_effect=lambda:next(ticks,116)), \
                     patch.object(guard.time,'sleep',side_effect=disturb):
                    with self.assertRaises(guard.Interference):
                        self.monitor.send(fn,1,KEY,40,11,5)
                fn.assert_not_called()
                self.assertEqual(self.monitor.last,12)

    def test_post_send_unexpected_tick_still_rejected(self):
        ticks = iter((73788953,73788968))
        emit,_ = self._emit_all(after_tick=73788984)
        trace = {}
        with patch.object(guard,'tick',side_effect=lambda:next(ticks)), \
             patch.object(guard.time,'sleep'):
            with self.assertRaisesRegex(guard.Interference,'last input not attributable'):
                self.monitor.send(emit,8,KEY*8,40,11,5,trace)
        self.assertEqual(trace['input_timing']['phase'],'unexpected_tick')
        self.assertEqual(self.monitor.last,12)

    def test_retired_destroyed_anchor_ghost_handle_policy(self):
        def ghost_pid(hwnd,pid_ptr):
            guard.c.set_last_error(1400)
            return 0
        self.fg = 15010352
        with patch.object(guard.win,'pidof',return_value=0), \
             patch.object(guard.win,'is_window',return_value=0), \
             patch.object(guard.win,'window_pid',side_effect=ghost_pid):
            # Unretired destroyed handle is still rejected.
            self.assertEqual(self.monitor.issues().get('focus'),'foreign foreground window')
            # Retired destroyed handle with IsWindow==0, tid==0, pid==0, err==1400 is tolerated.
            self.monitor.retire_anchor(15010352)
            self.assertEqual(self.monitor.issues(),{})
            # Clearing retired anchors immediately re-enforces rejection.
            self.monitor.clear_retired_anchors()
            self.assertEqual(self.monitor.issues().get('focus'),'foreign foreground window')
        # Live reused handle or non-1400 lookup MUST be rejected even when retired.
        self.monitor.retire_anchor(15010352)
        with patch.object(guard.win,'pidof',return_value=0), \
             patch.object(guard.win,'is_window',return_value=1), \
             patch.object(guard.win,'window_pid',side_effect=ghost_pid):
            self.assertEqual(self.monitor.issues().get('focus'),'foreign foreground window')
        def non_1400(hwnd,pid_ptr):
            guard.c.set_last_error(5)
            return 0
        with patch.object(guard.win,'pidof',return_value=0), \
             patch.object(guard.win,'is_window',return_value=0), \
             patch.object(guard.win,'window_pid',side_effect=non_1400):
            self.assertEqual(self.monitor.issues().get('focus'),'foreign foreground window')


if __name__=='__main__':
    unittest.main()

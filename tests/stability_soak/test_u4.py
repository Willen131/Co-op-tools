# Purpose: offline U4 ownership, input and evidence regressions
# Entry: unittest discover
# Scope: synthetic traces and owned scratch directories only
# Thread: single test runner
# Ownership: no desktop, hook, clipboard, injection or product launch
# Failure: any unverifiable observation must fail the gate
import sys

sys.dont_write_bytecode = True

import json
from pathlib import Path
import struct
import unittest
from unittest.mock import patch,Mock

import numpy as np
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))
import run_chaos_soak as runner
import desktop
import input_guard as guard
import frames


class InputTests(unittest.TestCase):
    def test_layout(self):
        token = 0x123456789abcdef
        raw = bytearray(80)
        raw[0] = 1
        tagged = guard.tagged(raw,token,101)
        for offset,fmt,value in [(16,'I',101),(24,'Q',token),(64,'I',101),(72,'Q',token)]:
            self.assertEqual(struct.unpack_from('<'+fmt,tagged,offset)[0],value)

    def test_input_attribution(self):
        b = guard.Batch(11,0xfffffffc,2)
        b.observe(11,b.stamp,True,1)
        for args in [(11,b.stamp,False,1),(12,b.stamp,True,1),(11,b.stamp-1,True,1),
                     (11,b.stamp,True,305)]:
            with self.assertRaises(guard.Interference):
                b.observe(*args)
        b.observe(11,b.stamp,True,1)
        with self.assertRaises(guard.Interference):
            b.observe(11,b.stamp,True,1)

    def test_clock_and_foreground(self):
        with patch.object(guard,'last_input',return_value=50) as stamp, \
             patch.object(guard.win,'private_input'),patch.object(guard.win,'foreground',return_value=101), \
             patch.object(guard.win,'pidof',return_value=5) as owner, \
             patch.object(guard.win,'job_pids',return_value={5}):
            monitor = guard.InputGuard(Mock())
            monitor.thread = Mock()
            monitor.verify()
            stamp.return_value = 51
            with self.assertRaises(guard.Interference):
                monitor.verify()
            stamp.return_value = 50
            owner.return_value = 6
            with self.assertRaises(guard.Interference):
                monitor.verify()

    def test_fail_closed(self):
        run = runner.Run('guard-test')
        with self.assertRaises(guard.Interference):
            run.phase('storm',lambda:guard.safe(False,'unsafe target'))
        self.assertEqual(run.data['phases']['storm'],'failed')

    def test_send_batch(self):
        run = Mock(data={})
        tick = Mock(return_value=123)
        with patch.object(guard,'last_input',tick),patch.object(guard,'tick',return_value=130), \
             patch.object(guard.win,'job_pids',return_value={5}),patch.object(guard.win,'foreground',return_value=20), \
             patch.object(guard.win,'pidof',return_value=5),patch.object(guard.win,'is_visible',return_value=True), \
             patch.object(guard.win,'is_icon',return_value=False),patch.object(guard.win,'gui_state',return_value={'focus':20}):
            monitor = guard.InputGuard(run)
            def emit(count,data,size):
                token = struct.unpack_from('<Q',data,32)[0]
                monitor.batch.observe(token,130,True,131)
                tick.return_value = 130
                return 1
            trace = {}
            monitor.send(emit,1,bytes(40),40,20,5,trace)
            self.assertEqual((trace['before_tick'],trace['after_tick'],trace['observed']),(123,130,1))
            with self.assertRaises(guard.Interference):
                monitor.send(emit,1,bytes(40),40,21,5)

    def test_batch_clock_evidence(self):
        # Only mocked input clocks and synthetic, zero-filled records. Neither
        # a real hook nor SendInput is installed for these cases.
        def exercise(ticks, expected, seen=2, sent=2, timeout=False):
            run = Mock(data={})
            trace = {}
            now = [0.0]
            def sleep(_):
                now[0] += .31 if timeout else .001
            with patch.object(guard,'last_input',side_effect=[123,123,*ticks]), \
                 patch.object(guard,'tick',return_value=130),patch.object(guard,'checkpoint'), \
                 patch.object(guard.time,'sleep',side_effect=sleep), \
                 patch.object(guard.time,'perf_counter',side_effect=lambda:now[0]), \
                 patch.object(guard.win,'job_pids',return_value={5}), \
                 patch.object(guard.win,'foreground',return_value=20), \
                 patch.object(guard.win,'pidof',return_value=5), \
                 patch.object(guard.win,'is_visible',return_value=True), \
                 patch.object(guard.win,'is_icon',return_value=False), \
                 patch.object(guard.win,'gui_state',return_value={'focus':20}):
                monitor = guard.InputGuard(run)
                def emit(*_):
                    for i in range(seen):
                        monitor.batch.observe(monitor.batch.token,130,True,131+i)
                    return sent
                if expected == 'matched':
                    self.assertEqual(monitor.send(emit,2,bytes(80),40,20,5,trace),2)
                    self.assertEqual(trace['after_tick'],130)
                else:
                    with self.assertRaises(guard.Interference):
                        monitor.send(emit,2,bytes(80),40,20,5,trace)
                    self.assertNotIn('after_tick',trace)
                    self.assertEqual(monitor.last,123)
                stamp = trace['input_timing']
                self.assertEqual(stamp['phase'],expected)
                self.assertEqual(stamp['transitions'][-1][0],ticks[-1])
                self.assertEqual(stamp['first_hook'][0],131)
                self.assertEqual(stamp['last_hook'][0],130+seen)
                self.assertEqual(run.record.call_args.kwargs['input_timing'],stamp)
                self.assertLessEqual(trace['send_return_ns'],stamp['exit_ns'])
                self.assertIsNone(monitor.batch)
        exercise([123,130],'matched')
        exercise([142],'unexpected_tick')
        exercise([123,142],'unexpected_tick')
        exercise([130,123],'tick_reverted',seen=1)
        exercise([123,123],'previous_tick_timeout',timeout=True)
        exercise([130,130],'hook_incomplete',seen=1,timeout=True)
        exercise([130],'partial_send',seen=1,sent=1)

    def test_pool(self):
        windows = [(idx,9,'gpui',name) for idx,name in enumerate(desktop.POOL.values(),10)]
        self.assertEqual(desktop.pool_windows(windows)['home'],(10,9))
        self.assertIsNone(desktop.pool_windows(windows[:-1]))
        with self.assertRaises(guard.Interference):
            desktop.pool_windows(windows+windows[:1])
        windows[-1] = (13,10,'gpui',windows[-1][-1])
        with self.assertRaises(guard.Interference):
            desktop.pool_windows(windows)

    def test_effective(self):
        data = runner.Run('fixture-test').root/'data'
        self.assertTrue((data/'pure_offline.flag').is_file() and (data/'search-fixture.flag').is_file())
        self.assertTrue((data/'search-fixtures/u4needle-846271.txt').is_file())
        caps = {key:name.split('+') for name,key in desktop.BINDINGS.items() if key}
        path = data/'hotkeys.effective.json'
        path.write_text(json.dumps(caps))
        self.assertEqual(desktop.effective(data),{k:v[0] for k,v in desktop.HOT.items()})
        for invalid in ([],['Win','C'],['Alt','F4']):
            caps['color_picker'] = invalid
            path.write_text(json.dumps(caps))
            with self.assertRaises(guard.Interference):
                desktop.effective(data)


class EvidenceTests(unittest.TestCase):
    def test_manifest(self):
        root = runner.Run('manifest-test').root
        base = root/'.build/verification build 1'
        manifest = root/'.build/integrated/baseline-1.json'
        base.mkdir(parents=True)
        manifest.parent.mkdir()
        rows = []
        for name in runner.PRODUCTS.values():
            (base/name).write_bytes(b'MZtest')
            rows.append(runner.file_id(base/name))
        with patch.object(runner,'ROOT',root):
            manifest.write_text(json.dumps(rows))
            self.assertEqual(len(runner.candidate_files(base,manifest)[1]),6)
            for bad in [rows[:-1],rows[:-1]+rows[:1],rows[:-1]+[dict(rows[-1],size=5)],
                        rows[:-1]+[dict(rows[-1],sha256='0'*64)]]:
                manifest.write_text(json.dumps(bad))
                with self.assertRaises(RuntimeError):
                    runner.candidate_files(base,manifest)

    def test_exact_timing(self):
        start = 1000
        frame = dict(frame_ns=start+35000000,source='composed-client',hwnd=8,pid=9,
                     visible=True,sha256='01'*32)
        good = frames.timing(1,'F1',start,frame)
        frames.audit_frame(good,start,9,8)
        records = [good]
        for f in (dict(frame,source='ACK'),dict(frame,frame_ns=start+35000001),
                  dict(frame,frame_ns=None,source='protected'),dict(frame,pid=10)):
            row = frames.timing(1,'F1',start,f)
            records.append(row)
            with self.assertRaises(RuntimeError):
                frames.audit_frame(row,start,9,8)
        summary = frames.summarize(records)['total']
        self.assertEqual((summary['requests'],summary['late'],summary['missing']),(5,1,1))

    def test_jsonl_audit(self):
        run = runner.Run('frame-roundtrip')
        sample = dict(frame_ns=21000000,source='composed-client',hwnd=8,pid=9,
                      visible=True,foreground=8,sha256='4f'*32)
        run.record('hot',**frames.timing(1,'F1',1000000,sample))
        stored, = runner.rows(run.root,'hot')
        frames.audit_frame(stored,1000000,9,8)
        stored['ms'] = 5
        with self.assertRaises(RuntimeError):
            frames.audit_frame(stored,1000000,9,8)

    def test_content(self):
        blank = np.zeros((60,120),dtype=np.uint32)
        striped = blank.copy()
        striped[:,::3] = 0xffffff
        self.assertFalse(frames.content('search',blank))
        self.assertFalse(frames.content('search',striped,striped))
        self.assertTrue(frames.content('search',striped,blank))
        self.assertTrue(frames.content('F3',blank+0x2385c1))
        self.assertFalse(frames.content('F1',blank,blank))
        dimmed = np.where(striped,0x919191,0x080808)
        self.assertTrue(frames.content('F1',dimmed,striped))
        lens = np.full((192,212),0x232220,dtype=np.uint32)
        self.assertFalse(frames.content('F1',lens))
        self.assertFalse(frames.content('F1',np.zeros((192,212),dtype=np.uint32)))
        lens[130:182:4,20:190:6] = 0xf2f0ea
        self.assertTrue(frames.content('F1',lens))
        self.assertFalse(frames.content('F1',lens,lens))
        self.assertTrue(frames.content('F1',lens,np.full((192,212),0xf4f2f0,dtype=np.uint32)))

    def test_tray_boundary(self):
        samples = [dict(pid=7,elapsed_s=i/2,private_ws_bytes=15*1024**2,
                        shell=dict(running=False,exit_code=0)) for i in range(21)]
        self.assertEqual(runner.tray_peak(samples,7),15*1024**2)
        for extra in [dict(private_ws_bytes=15*1024**2+1),dict(pid=8),dict(shell=dict(running=True))]:
            with self.assertRaises(RuntimeError):
                runner.tray_peak([dict(samples[0],**extra)]+samples[1:],7)

    def test_warm_boundary(self):
        for extra in (0,1):
            run = runner.Run('warm-test')
            peaks = {k:dict.fromkeys(runner.COUNTERS,1) for k in ('host','shell')}
            peaks['shell']['private_ws_bytes'] = 70*1024**2+extra
            pids = dict(host=5,shell=6)
            run.record('resources_curve',**{k:dict(pid=pids[k],**v) for k,v in peaks.items()})
            run.record('child_endpoints',pid=5,exe='host',queried=[5],tcp_udp_v4_v6=[])
            monitor = dict(pids=pids,sampled_peaks=peaks)
            if extra:
                with self.assertRaises(RuntimeError):
                    runner.audit_samples(run.root,monitor)
            else:
                self.assertEqual(runner.audit_samples(run.root,monitor),{'host'})

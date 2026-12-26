# Purpose: reject missing or contradictory ST-01 evidence without desktop activity
# Entry: CTest st01_gate
# Scope: pure calculations and empty directories under .build/u4soak
# Thread: test runner
# Ownership: local synthetic counter series only
# Failure: no fixtures qualify as live results
import sys

sys.dont_write_bytecode = True

import subprocess
import time
from pathlib import Path
import unittest
from unittest.mock import Mock,patch

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))
import run_chaos_soak as runner
import win
import desktop
import visual

if (Path.cwd()/'portable.flag').is_file() and runner.OUT in Path.cwd().parents:
    runner.OUT = Path.cwd()


class DesktopGate(unittest.TestCase):
    def setUp(self):
        self.run_log = Mock(action={},data={'phases':{'storm':'failed','pages':'failed'}})
        self.session = desktop.Session(self.run_log,None)
        self.session.pids = dict(host=1,shell=2)
        self.session.hwnd = dict(host=10,shell=20)
        self.session.procs = dict(host=100,shell=200)
        self.good = dict(foreground=20,foreground_pid=2,shell_pid=2,visible=True,iconic=False,
                         held=[],overlays=[],gui=dict(active=20,focus=20,flags=0,capture=None,
                                                     menu=None,move_size=None))

    def test_shutdown_sampling(self):
        self.session.closing.set()
        for code in (0,37):
            with self.subTest(code=code), subprocess.Popen(
                    [sys.executable,'-I','-B','-c',
                     f'import sys;print("ready",flush=True);sys.stdin.read();sys.exit({code})'],
                    stdin=subprocess.PIPE,stdout=subprocess.PIPE,creationflags=subprocess.CREATE_NO_WINDOW) as child:
                self.assertEqual(child.stdout.readline().strip(),b'ready')
                def teardown(h):
                    child.stdin.close()
                    raise win.c.WinError(87)
                self.session.pids['host'] = child.pid
                with patch.object(desktop,'sample',side_effect=teardown):
                    h = int(child._handle)
                    if code:
                        with self.assertRaisesRegex(RuntimeError,'0x00000025'):
                            self.session.reading('host',h)
                    else:
                        self.assertIsNone(self.session.reading('host',h))
                    self.assertEqual(self.run_log.record.call_args.kwargs['status']['exit_code'],code)
                    self.session.closing.clear()
                    with self.assertRaisesRegex(RuntimeError,'unexpected exit'):
                        self.session.reading('host',h)
                    self.session.closing.set()

    def test_live_failure_never_discarded(self):
        for closing,code in ((False,87),(True,87),(True,5)):
            if closing:
                self.session.closing.set()
            with patch.object(desktop,'sample',side_effect=win.c.WinError(code)), \
                 patch.object(desktop,'wait',return_value=258) as wait, self.assertRaises(OSError):
                try:
                    self.session.reading('host',-1)
                finally:
                    self.assertEqual(wait.called,closing and code==87)

    def test_settle_restarts_on_focus_loss(self):
        good = self.good
        for invalid in (dict(foreground=30),dict(held=[18]),dict(overlays=[dict(visible=True)]),
                        dict(gui=dict(good['gui'],focus=None)),dict(gui=dict(good['gui'],flags=4)),
                        dict(gui=dict(good['gui'],capture=30)),dict(shell_pid=3)):
            self.assertFalse(self.session.ready(dict(good,**invalid)))
        self.session.check_processes = Mock()
        self.session.input_state = Mock(side_effect=[good,dict(good,foreground=None),good,good])
        self.assertEqual(self.session.settle(win.clock()),good)
        self.assertEqual(self.session.input_state.call_count,4)
        with self.assertRaises(TimeoutError):
            self.session.settle(win.clock()-1.51)

    def test_search_activation(self):
        self.session.check_processes = Mock()
        self.session.targets = Mock(return_value=[(30,True)])
        def rect(w,out):
            out._obj.right = out._obj.bottom = 100
            return True
        with patch.object(desktop,'foreground',return_value=30), \
             patch.object(desktop,'gui_state',side_effect=[dict(focus=20),dict(focus=30)]) as gui, \
             patch.object(desktop,'get_rect',side_effect=rect),patch.object(desktop,'send'):
            self.assertEqual(self.session.open_window('Alt+Space'),30)
            self.assertEqual(gui.call_count,2)

    def test_partial_input(self):
        trace = []
        with patch.object(visual.guard,'checkpoint'),patch.object(visual,'foreground',return_value=20), \
             patch.object(visual,'modifiers',return_value=[]),patch.object(visual,'inject',return_value=1):
            with self.assertRaisesRegex(RuntimeError,'partial SendInput 1/2'):
                visual.keys(20,[112],trace,pid=2)
        self.assertEqual(trace[0]['sent'],1)
        self.assertEqual(trace[0]['expected'],2)

    def test_idle_failure_keeps_raw_samples(self):
        self.session.live = Mock()
        self.session.input_state = Mock(return_value=self.good)
        raw = [dict(kernel=100,user=20),dict(kernel=10,user=1),
               dict(kernel=50100,user=20),dict(kernel=10,user=1)]
        with patch.object(desktop,'cpu_times',side_effect=raw),patch.object(desktop.time,'sleep'), \
             patch.object(desktop,'clock',side_effect=[1,11]),self.assertRaisesRegex(RuntimeError,'combined CPU'):
            self.session.idle(runner.cpu_percent)
        idle = self.run_log.data['idle']
        self.assertEqual(idle['after']['raw_100ns']['host'],raw[2])
        self.assertEqual(idle['before']['raw_100ns']['shell'],raw[1])
        self.assertEqual(idle['delta_100ns'],{'host':50000,'shell':0})
        self.assertEqual(idle['preceding']['pages'],'failed')
        self.assertEqual(idle['combined_percent'],.05)
        self.assertEqual(self.run_log.record.call_count,2)

    def test_first_failure_preserves_input(self):
        run = runner.Run('negative-test')
        session = desktop.Session(run,None)
        session.hwnd = self.session.hwnd
        session.pids = self.session.pids
        session.procs = self.session.procs
        session.input_state = Mock(return_value=dict(self.good,foreground=30))
        def fail():
            run.mark('storm',i=181,name='F1')
            run.action['inputs'] = [dict(sent=2,expected=2)]
            raise TimeoutError('missing F1')
        with patch.object(desktop,'process_status',return_value=dict(running=True)):
            run.phase('storm',fail)
            run.phase('pages',lambda:None)
        first = runner.json.loads(run.path.read_text(encoding='utf8'))['first_failure']
        self.assertEqual(first['phase'],'storm')
        self.assertEqual(first['action']['inputs'][0]['sent'],2)
        self.assertEqual(first['action']['failure_state']['foreground'],30)
        self.assertTrue(first['processes']['shell']['running'])
        self.assertEqual(len(list(runner.rows(run.root,'failures'))),2)


class Gate(unittest.TestCase):
    def setUp(self):
        self.curve = [dict(round=i,**{n:dict(pid=p,**dict.fromkeys(runner.COUNTERS,500))
                                      for n,p in [('host',9),('shell',10)]}) for i in range(1,101)]

    def test_all_slopes(self):
        for target in ('host','shell'):
            for key in runner.COUNTERS:
                for i,row in enumerate(self.curve):
                    row[target][key] = 9999 if i<20 else 2*i+1
                rates = runner.slopes(self.curve)
                self.assertEqual(rates[target][key],2)
                self.assertEqual(runner.steady(rates),key=='private_ws_bytes')
                for row in self.curve:
                    row[target][key] = 500
        self.assertTrue(runner.steady(runner.slopes(self.curve)))

    def test_growth_boundary(self):
        for target in ('host','shell'):
            for slope in (16383,16384,16385):
                for i,row in enumerate(self.curve):
                    row[target]['private_ws_bytes'] = 1024 + i*slope
                self.assertEqual(runner.steady(runner.slopes(self.curve)),slope < 16384)
            for row in self.curve:
                row[target]['private_ws_bytes'] = 1024
            for counter in ('gdi','user','handles'):
                self.curve[-1][target][counter] += 1
                self.assertFalse(runner.steady(runner.slopes(self.curve)))
                self.curve[-1][target][counter] -= 1

    def test_continuity(self):
        for field,value in [('pid',11),('handles',None),('user',-1)]:
            self.curve[50]['shell'][field] = value
            with self.assertRaises(RuntimeError):
                runner.slopes(self.curve)
            self.curve[50]['shell'][field] = self.curve[49]['shell'][field]

    def test_idle(self):
        for delta,window in [(1,9.999),(-1,10)]:
            with self.assertRaises(RuntimeError):
                runner.cpu_percent(delta,window)
        self.assertEqual(runner.cpu_percent(50000,10),.05)

    def test_absent_evidence(self):
        run = runner.Run('negative-test')
        with self.assertRaises(FileNotFoundError):
            runner.audit(run)
        (run.root/'storm.jsonl').touch()
        with self.assertRaises(RuntimeError):
            runner.audit(run)
        self.assertFalse(run.data['release_pass'])

    def test_failed_tray(self):
        for name in ('tray','monitor','shutdown'):
            checks = dict(tray={},monitor={},shutdown={})
            checks[name] = 'failed'
            with self.assertRaisesRegex(RuntimeError,'missing or failed'):
                runner.audit_tray(Path.cwd(),dict(checks=checks))

    def test_child_exit(self):
        start = time.time_ns()
        with subprocess.Popen([sys.executable,'-I','-B','-c','raise SystemExit(37)'],
                              creationflags=subprocess.CREATE_NO_WINDOW) as child:
            self.assertEqual(child.wait(5),37)
            status = win.process_status(int(child._handle))
        self.assertFalse(status['running'])
        self.assertEqual(status['exit_code'],37)
        self.assertEqual(status['exit_hex'],'0x00000025')
        self.assertGreaterEqual(status['exit_time_ns'],start-20_000_000)
        self.assertLessEqual(status['exit_time_ns'],time.time_ns()+20_000_000)

    def test_desktop_boundary(self):
        with self.assertRaises(RuntimeError):
            win.private_input()
        name = 'CoopSoak-{28C62CAD-B3BD-4DC5-A65C-7A2E348E72A0}'
        self.assertEqual(runner.session_name(name),name)
        for invalid in ('Default','..',name+'-tray',name+'/../other'):
            with self.assertRaises((RuntimeError,ValueError)):
                runner.session_name(invalid)

    def test_revision_frames(self):
        from PIL import Image
        import numpy as np
        from visual import THEMES,navigation,settings_markers
        root = runner.ROOT/'.build/revision 2 portable'
        if not root.is_dir():
            self.skipTest('optional real 125% DPI captures unavailable')
        for theme in THEMES:
            for lang in ('zh','en'):
                for index,page in enumerate(('home','capture','search','translate','input','window','settings')):
                    path = root/f'{theme}-{lang}-{page}.png'
                    with self.subTest(path=path), Image.open(path) as original:
                        self.assertEqual(original.size,(1418,934))
                        client = original.convert('RGB').crop((9,0,1409,925))
                        pixels = np.asarray(client.resize((1120,740),0),dtype=np.uint32)
                        frame = (pixels[:,:,0]<<16)|(pixels[:,:,1]<<8)|pixels[:,:,2]
                        self.assertEqual(navigation(frame,theme)[0],index)
                        for other in THEMES:
                            if other!=theme:
                                self.assertIsNone(navigation(frame,other))
                        if index==6:
                            self.assertEqual(len(settings_markers(frame,theme,lang)),3)
                            wrong = 'zh' if lang=='en' else 'en'
                            self.assertIsNone(settings_markers(frame,theme,wrong))
                        frame[:,12:15] = 0
                        self.assertIsNone(navigation(frame,theme))


if __name__=='__main__':
    unittest.main()

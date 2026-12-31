# Purpose: reject missing or contradictory ST-01 evidence without desktop activity
# Entry: CTest st01_gate
# Scope: pure calculations and empty directories under .build/u4soak
# Thread: test runner
# Ownership: local synthetic counter series only
# Failure: no fixtures qualify as live results
import sys

sys.dont_write_bytecode = True

import copy
import hashlib
import json
import tempfile
import os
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

from gates import measure_idle

if (Path.cwd()/'portable.flag').is_file() and runner.OUT in Path.cwd().parents:
    runner.OUT = Path.cwd()


def idle_fixture(root):
    # Pure counter/receipt fixture for replay tests, never live measurement.
    pid,shell,controller = 9,10,8
    image = str((root/'CoopTools.exe').relative_to(measure_idle.ROOT))
    samples = [dict(monotonic_ns=(i+1)*10**9,kernel_100ns=100+i*10,user_100ns=200+i*10,
                    private_ws_bytes=1024,gpu={'pid_9_eng_0':[i*10,(i+1)*10**7]}) for i in range(11)]
    row = dict(pid=pid,image=image,samples=samples)
    row.update(next(measure_idle.evaluate([row])))
    state = dict(desktop='Default',input_tick=12,clipboard_sequence=34,controller_pid=controller,
                 job_pids=[controller,pid],host_pid=pid,host_hwnd=90,host_creation_100ns=111,
                 shell_pid=shell,shell_exit_code=0)
    return dict(available=dict(cpu=True,gpu=True,private_ws=True),gpu_state='sampled',warmup_s=2,
                minimum_window_s=10,interval_s=1,
                normalization=dict(cpu='sum of kernel + user / wall time, one core = 100%',
                    gpu='sum of PDH GPU Engine Utilization Percentage across PIDs and engines',
                    gpu_raw='[busy_100ns, clock_100ns]; 100 * delta busy / delta clock',
                    empty='provider live, no matching engine observed; passes without numeric reading',
                    tray='peak sampled sum of PROCESS_MEMORY_COUNTERS_EX2.PrivateWorkingSetSize'),
                percent_exclusive_limit=.05,tray_max_bytes=15*1024**2,targets=[row],
                combined_cpu_percent=row['cpu_percent'],combined_gpu_percent=row['gpu_percent'],
                combined_peak_private_ws_bytes=1024,checks=dict(cpu=True,gpu=True,tray=True),passed=True,exit_code=0,
                binding=dict(session=root.name,pid=pid,image=image,creation_100ns=111,
                             host_sha256=hashlib.sha256(b'MZ fixture').hexdigest(),baseline_sha256='b'*64),
                guard=dict(before=state,after=dict(state),checkpoints=13))


class IdleMeasureGate(unittest.TestCase):
    def setUp(self):
        runner.OUT.mkdir(parents=True,exist_ok=True)
        tmp = tempfile.TemporaryDirectory(dir=runner.OUT)
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_same_measurement_checks_each_real_counter_point(self):
        # Test the actual sampler's control flow with mocked kernel/PDH only.
        for abort in (False,True):
            report = dict(available=dict(cpu=False,gpu=False,private_ws=False))
            calls = []
            values = idle_fixture(self.root)['targets'][0]['samples']
            engines = Mock()
            engines.sample.side_effect = [{9:p['gpu']} for p in values]
            def checkpoint():
                count = len(report.get('targets',[{'samples':[]}])[0]['samples']) if report.get('targets') else 0
                calls.append(count)
                if abort and count==4:
                    raise desktop.guard.Interference('foreign input fixture')
            with self.subTest(abort=abort),patch.multiple(measure_idle,kernel=Mock(),
                    open_target=Mock(return_value=(100,'fixture.exe')),alive=Mock(),GPU=Mock(return_value=engines),
                    process_sample=Mock(side_effect=[{k:v for k,v in p.items() if k!='gpu'} for p in values]),
                    validate_image=Mock()),patch.object(measure_idle.time,'sleep') as sleep:
                if abort:
                    with self.assertRaises(desktop.guard.Interference):
                        measure_idle.measure([9],report,checkpoint=checkpoint)
                    self.assertEqual(engines.sample.call_count,4)
                    self.assertEqual(len(report['targets'][0]['samples']),4)
                else:
                    self.assertEqual(measure_idle.measure([9],report,checkpoint=checkpoint),0)
                    self.assertEqual(engines.sample.call_count,11)
                    self.assertEqual([c.args[0] for c in sleep.call_args_list],[2]+[1]*10)
                    self.assertTrue(set(range(12))<=set(calls))

    def test_tray_measurement_writes_raw_failure_and_success(self):
        for case in ('passed','limit','guard'):
            root = self.root/case
            root.mkdir()
            (root/'CoopTools.exe').write_bytes(b'MZ fixture')
            fixture = idle_fixture(root)
            run = Mock(root=root,exe={'host':root/'CoopTools.exe'},data=dict(mode='tray',
                baseline={'sha256':'b'*64},files={'host':{'sha256':fixture['binding']['host_sha256']}}))
            session = desktop.Session(run,None)
            session.pids = dict(host=9,shell=10)
            session.procs = dict(host=100,shell=200)
            session.hwnd = dict(host=90,shell=91)
            session.born = dict(host=111,shell=222)
            session.closing.set()
            state = fixture['guard']['before']
            session.tray_idle_state = Mock(return_value=state)
            witness = Mock(name='same_host_thread_observer')
            def simulate(pids,report,checkpoint,observe=None):
                self.assertIs(observe,witness)
                self.assertEqual(pids,[9])
                report['targets'] = copy.deepcopy(fixture['targets'])
                for i in range(13):
                    if case=='guard' and i==3:
                        session.tray_idle_state.return_value = dict(state,input_tick=99)
                    checkpoint()
                for k,v in fixture.items():
                    if k not in ('binding','guard','passed','exit_code'):
                        report[k] = copy.deepcopy(v)
                if case=='limit':
                    report['checks']['cpu'] = False
                    return 1
                return 0
            with self.subTest(case=case),patch.object(desktop.idle_threads,'tray_observer',
                    create=True,return_value=witness) as make_observer,patch.object(
                    measure_idle,'measure',side_effect=simulate) as measure:
                if case=='passed':
                    proof = session.measure_tray_idle()
                    self.assertEqual(proof,runner.file_id(root/'idle-measure.json'))
                else:
                    with self.assertRaises((RuntimeError,desktop.guard.Interference)):
                        session.measure_tray_idle()
                measure.assert_called_once()
                make_observer.assert_called_once_with(session,measure.call_args.args[1])
            report = json.loads((root/'idle-measure.json').read_text(encoding='utf8'))
            self.assertEqual(report['passed'],case=='passed')
            self.assertEqual(report['binding'],fixture['binding'])
            self.assertEqual(report['guard']['before'],state)
            self.assertEqual(report['exit_code'],{'passed':0,'limit':1,'guard':2}[case])

    def test_audit_tray_requires_same_host_raw_measurement(self):
        root = self.root
        (root/'CoopTools.exe').write_bytes(b'MZ fixture')
        report = idle_fixture(root)
        pids,hwnd = dict(host=9,shell=10),dict(host=90,shell=91)
        peak = {name:dict.fromkeys(runner.COUNTERS,1024) for name in pids}
        tray = dict(cycles=20,hwnd=hwnd,ui_exit=True)
        data = dict(checks=dict(tray=tray,shutdown=dict(host=0,shell=0),
                            monitor=dict(pids=pids,created_100ns=dict(host=111,shell=222),sampled_peaks=peak,endpoint_samples=1)),
                    files=dict(host=dict(name='CoopTools.exe',size=len(b'MZ fixture'),sha256=report['binding']['host_sha256'])),
                    baseline=dict(sha256='b'*64),startup=dict(ready=True,pipe_server_pid=9,hwnd=90),
                    cold=dict(start_ns=100,ms=.0001,frame=dict(source='composed-client',pid=10,hwnd=91,visible=True,frame_ns=200)))
        logs = dict(resources_curve=[{n:dict(pid=p,**peak[n]) for n,p in pids.items()}],
                    child_endpoints=[dict(exe='host',pid=9,queried=[9],tcp_udp_v4_v6=[])],
                    tray=[dict(i=i*50,tray_callback_restore_ms=12.,rect=[1,2,20,30],pids=pids,hwnd=hwnd,foreground=91)
                          for i in range(1,21)],
                    endpoints=[dict(pids=pids,job=[9,10],queried=[9,10],excluded_target=None,tcp_udp_v4_v6=[])],
                    tray_idle=[dict(pid=9,elapsed_s=i/5,shell=dict(running=False,exit_code=0),private_ws_bytes=1024)
                               for i in range(51)])
        for name,rows in logs.items():
            (root/(name+'.jsonl')).write_text(''.join(json.dumps(row)+'\n' for row in rows),encoding='utf8')
        # Independent raw application entry plus retained monitor identity. The
        # original fresh path is intentionally slow; only main→screen is gated.
        raw = root/'gpui-entry-10.txt'
        raw.write_bytes(b'pid=10\ncreation_100ns=222\nentry_qpc=9000001\nqpc_frequency=10000000\n')
        cold = data['cold']
        cold['start_ns'], cold['frame']['frame_ns'], cold['ms'] = 100, 1_000_000_100, 1000.
        cold['fresh_copy_total_ms'] = cold['ms']
        cold['cold_start'] = dict(protocol='gpui-main-to-composed-v1', shell_pid=10,
                shell_creation_100ns=222, launch_qpc=1, entry_qpc=9_000_001, first_frame_qpc=10_000_001,
                qpc_frequency=10_000_000, fresh_copy_total_ms=1000.,app_cold_first_frame_ms=100.,
                entry_file=raw.name, entry_sha256=hashlib.sha256(raw.read_bytes()).hexdigest())
        cold['prelaunch_job_pids'] = [8,9]
        cold['controller_pid'] = 8
        # Exact crop bytes matching the production frames.content oracle.
        import numpy as np
        crop = np.tile(np.arange(100,dtype=np.uint32)%2*0xffffff,(80,1))
        pixels = root/'cold-home-pixels.bin'
        # Exercise the actual in-memory observation -> audit path too;
        # JSON round-tripping used to hide a tuple/list mismatch in box.
        frames = desktop.frames
        with patch.multiple(frames,foreground=Mock(return_value=91),
                            display_policy=Mock(return_value=0),region=Mock(return_value=(10,20,110,100)),
                            capture=Mock(return_value=(crop,1_000_000_100)),dpi=Mock(return_value=96)),                 patch.object(frames.guard,'checkpoint'):
            cold['frame'] = frames.observe('home',91,10,evidence=pixels)
        data['initial_icon'] = [10,20,30,40]
        cold['timing'] = dict(prepare_start_ns=100,callback=dict(call_begin_ns=200,api_ready_ns=300,
            icon_query_begin_ns=300,icon_query_end_ns=400,validation_done_ns=500,post_begin_ns=600,
            post_return_ns=700,hwnd=90,pid=9,rect=data['initial_icon'],message=0x800a,
            wparam=20|(30<<16),lparam=0x10203),locate_done_ns=920000100,bind_done_ns=930000100,
            capture_begin_ns=940000100,frame_ns=1000000100,capture_return_ns=1010000100,
            host_creation_100ns=111,shell=dict(hwnd=91,pid=10,creation_100ns=222))
        path = root/'idle-measure.json'
        def write(value):
            path.write_text(json.dumps(value),encoding='utf8')
            tray['idle_measure'] = runner.file_id(path)
        with self.subTest(case='missing'),self.assertRaises((RuntimeError,ValueError,OSError)):
            runner.audit_tray(root,data)
        write(report)
        self.assertEqual(runner.audit_tray(root,data)['idle_measure'],tray['idle_measure'])
        for case, mutate in (
                ('missing_total', lambda c: c.pop('fresh_copy_total_ms')),
                ('missing_pixels_hash', lambda c: c['frame'].pop('sha256')),
                ('bad_pixels_hash', lambda c: c['frame'].update(sha256='0'*64)),
                ('bad_crop', lambda c: c['frame'].update(box=[10,20,109,100])),
                ('foreground', lambda c: c['frame'].update(foreground=999)),
                ('protected', lambda c: c['frame'].update(affinity=17)),
                ('no_timing', lambda c: c.pop('timing')),
                ('capture_after_frame', lambda c: c['timing'].update(capture_begin_ns=1000000200)),
                ('wrong_bound_shell', lambda c: c['timing']['shell'].update(creation_100ns=223)),
                ('callback_after_entry', lambda c: c['timing']['callback'].update(post_begin_ns=900000200)),
                ('stale_shell', lambda c: c['prelaunch_job_pids'].append(10)),
                ('mismatched_pid', lambda c: c['cold_start'].update(shell_pid=11)),
                ('wrong_creation', lambda c: c['cold_start'].update(shell_creation_100ns=223)),
                ('edited_entry', lambda c: c['cold_start'].update(entry_qpc=8_999_999)),
                ('inverted_clock', lambda c: c['cold_start'].update(first_frame_qpc=1)),
                ('forged_app_latency', lambda c: c['cold_start'].update(app_cold_first_frame_ms=1.))):
            broken = copy.deepcopy(data); mutate(broken['cold'])
            with self.subTest(case=case),self.assertRaises((RuntimeError,ValueError,KeyError)):
                runner.audit_tray(root,broken)
        # A maliciously revised hash cannot turn flat pixels into a real frame.
        original = pixels.read_bytes()
        bad_flat = copy.deepcopy(data)
        pixels.write_bytes(bytes(len(original)))
        bad_flat['cold']['frame']['sha256'] = hashlib.sha256(pixels.read_bytes()).hexdigest()
        with self.assertRaisesRegex(RuntimeError,'original oracle'):
            runner.audit_tray(root,bad_flat)
        pixels.write_bytes(original)
        bad = copy.deepcopy(data)
        from gates import cold_start
        raw.write_bytes(raw.read_bytes().replace(b'9000001',b'3000001'))
        bad['cold']['cold_start'] = cold_start.build(root,10,222,1,10_000_001,10_000_000)
        with self.assertRaisesRegex(RuntimeError,'600'):
            runner.audit_tray(root,bad)
        raw.write_bytes(raw.read_bytes().replace(b'3000001',b'9000001'))
        for case,section,field,value in (
                ('failed',None,'passed',False),('exit',None,'exit_code',1),('false_metric',None,'combined_cpu_percent',0),
                ('wrong_pid','binding','pid',10),('wrong_image','binding','image','other.exe'),
                ('wrong_creation','binding','creation_100ns',112),('wrong_binary','binding','host_sha256','a'*64),
                ('wrong_build','binding','baseline_sha256','a'*64),('wrong_session','binding','session','different'),
                ('no_guard','guard','checkpoints',1),('changed_input','guard','after',dict(report['guard']['after'],input_tick=99)),
                ('unavailable','available','gpu',False),('wrong_target','target','pid',10),
                ('missing_samples','target','samples',report['targets'][0]['samples'][:-1])):
            bad = copy.deepcopy(report)
            row = bad if section is None else bad['targets'][0] if section=='target' else bad[section]
            row[field] = value
            write(bad)
            with self.subTest(case=case),self.assertRaises((RuntimeError,ValueError,OSError)):
                runner.audit_tray(root,data)
        hot = copy.deepcopy(report)
        hot['targets'][0]['samples'][-1]['kernel_100ns'] += 10**7
        write(hot)  # Claims stale passing metrics despite real raw failure.
        with self.assertRaises((RuntimeError,ValueError)):
            runner.audit_tray(root,data)
        write(report)
        tray['idle_measure']['sha256'] = 'a'*64
        with self.assertRaises((RuntimeError,ValueError)):
            runner.audit_tray(root,data)


class NativeTrayFocusGate(unittest.TestCase):
    """The actual tray startup path may only use native, owned-window activation."""
    def setUp(self):
        self.image = Path(r'F:\fixture\CoopTools_GpuiShell.exe')
        self.run = Mock(data={},exe={'shell':self.image},root=Path(r'F:\fixture'))
        self.session = desktop.Session(self.run,None)
        self.session.pids = {'host':9}
        self.session.hwnd = {'host':90}
        self.session.procs = {'host':111}
        self.session.born = {'host':110}
        self.session.shell_sampled.set()
        self.session.live = Mock()
        self.defaults = dict(fg=77,pid=10,born=220,alive=True,visible=True,
                             in_job=True,direct=True,direct_focus=True,
                             grant=False,grant_focus=True,tick=42,
                             input_on_direct=False,input_on_grant=False)
        self.state = dict(self.defaults)

        def old_uia(*args,**kwargs):
            # Model the historical automation fallback succeeding; the new
            # contract still forbids it. This makes the old path genuinely RED.
            self.state['fg'] = 91
            return b''
        self.run.call.side_effect = old_uia

        def direct(hwnd):
            self.assertEqual(hwnd,91)
            if self.state['input_on_direct']:
                self.state['tick'] += 1
            if self.state['direct'] and self.state['direct_focus']:
                self.state['fg'] = 91
            return self.state['direct']
        def grant(pid):
            self.assertEqual(pid,10)
            if self.state['input_on_grant']:
                self.state['tick'] += 1
            return self.state['grant']
        self.direct = Mock(side_effect=direct)
        self.grant = Mock(side_effect=grant)

        def native_api(lib,name,*args):
            self.assertIs(lib,desktop.U)
            self.assertIn(name,('SetForegroundWindow','AllowSetForegroundWindow'))
            return self.direct if name=='SetForegroundWindow' else self.grant
        def genuine_tray(hwnd,pid):
            self.assertEqual((hwnd,pid),(90,9))
            if self.tray.call_count > 1 and self.state['grant_focus']:
                self.state['fg'] = 91
            return [1,2,20,30]
        self.tray = Mock(side_effect=genuine_tray)

        def verify_child(handle,pid):
            self.assertEqual((handle,pid),(222,10))
            if not self.state['in_job']:
                raise RuntimeError('foreign process')
            return self.state['born']
        def instant_until(predicate,reason,*args,**kwargs):
            result = predicate()
            if not result:
                raise TimeoutError(reason)
            return result

        def install(target,name,replacement):
            change = patch.object(target,name,replacement)
            change.start()
            self.addCleanup(change.stop)

        install(desktop.cold_start,'frequency_for_ns',Mock(return_value=10_000_000))
        install(desktop.cold_start,'build',Mock(return_value={'fixture':'native focus only'}))
        self.owned = Mock(return_value=222)
        for name,replacement in dict(
                owned_process=self.owned, tray=self.tray, foreground=Mock(side_effect=lambda:self.state['fg']),
                is_icon=Mock(return_value=False), is_visible=Mock(side_effect=lambda w:self.state['visible']),
                pidof=Mock(side_effect=lambda w:self.state['pid'] if w==91 else 9),
                job_pids=Mock(side_effect=lambda:{os.getpid(),9,10} if self.tray.called and self.state['in_job'] else {os.getpid(),9}),
                windows=Mock(return_value=[(91,10,'gpui','Co-op Tools')]), until=instant_until,
                confirm_desktop=Mock(), wait=Mock(side_effect=lambda h,ms:258 if self.state['alive'] else 0),
                api=Mock(side_effect=native_api)).items():
            install(desktop,name,replacement)
        install(desktop.win,'creation',Mock(return_value=220))
        install(desktop.win,'verify_child',Mock(side_effect=verify_child))
        install(desktop.guard,'last_input',Mock(side_effect=lambda:self.state['tick']))
        install(desktop.frames,'qpc',Mock(return_value=100))
        install(desktop.frames,'first',Mock(return_value=dict(frame_ns=200)))
        install(desktop.time,'sleep',Mock())

    def start(self):
        return self.session.start_shell(via_tray=True)

    def test_tray_focus_uses_native_not_uia(self):
        self.assertEqual(self.start(),dict(hwnd=91,pid=10,hidden_reuse=False))
        self.owned.assert_called_once_with(10,self.image)
        self.run.call.assert_not_called()
        self.direct.assert_called_once_with(91)
        self.grant.assert_not_called()
        self.assertEqual(self.tray.call_count,1)

    def test_already_foreground_requires_no_activation(self):
        self.state['fg'] = 91
        self.start()
        self.direct.assert_not_called()
        self.grant.assert_not_called()
        self.run.call.assert_not_called()
        self.assertEqual(self.tray.call_count,1)

    def test_owned_process_checks_precede_activation(self):
        for field,value in (('pid',999),('born',221),('alive',False),
                            ('in_job',False),('visible',False)):
            with self.subTest(field=field):
                self.state = dict(self.defaults,**{field:value})
                with self.assertRaises((RuntimeError,TimeoutError,desktop.guard.Interference)):
                    self.start()
                self.direct.assert_not_called()
                self.grant.assert_not_called()
                self.run.call.assert_not_called()

    def test_return_code_is_not_foreground_evidence(self):
        self.state['direct_focus'] = False
        with self.assertRaises((RuntimeError,TimeoutError,desktop.guard.Interference)):
            self.start()
        self.direct.assert_called_once_with(91)
        self.grant.assert_not_called()
        self.run.call.assert_not_called()

    def test_denied_activation_cannot_use_automation_fallback(self):
        self.state.update(direct=False,grant=False)
        with self.assertRaises((RuntimeError,TimeoutError,desktop.guard.Interference)):
            self.start()
        self.direct.assert_called_once_with(91)
        self.grant.assert_called_once_with(10)
        self.run.call.assert_not_called()
        self.assertEqual(self.tray.call_count,1)

    def test_exact_grant_retries_one_owned_tray_request(self):
        self.state.update(direct=False,grant=True)
        self.start()
        self.direct.assert_called_once_with(91)
        self.grant.assert_called_once_with(10)
        self.run.call.assert_not_called()
        self.assertEqual(self.tray.call_count,2)
        self.assertEqual([call.args for call in self.tray.call_args_list],[(90,9),(90,9)])

    def test_grant_does_not_prove_activation(self):
        self.state.update(direct=False,grant=True,grant_focus=False)
        with self.assertRaises((RuntimeError,TimeoutError,desktop.guard.Interference)):
            self.start()
        self.grant.assert_called_once_with(10)
        self.run.call.assert_not_called()
        self.assertEqual(self.tray.call_count,2)

    def test_input_tick_change_aborts_direct_activation(self):
        self.state['input_on_direct'] = True
        with self.assertRaises(desktop.guard.Interference):
            self.start()
        self.direct.assert_called_once_with(91)
        self.grant.assert_not_called()
        self.run.call.assert_not_called()

    def test_input_tick_change_aborts_before_granted_tray_retry(self):
        self.state.update(direct=False,grant=True,input_on_grant=True)
        with self.assertRaises(desktop.guard.Interference):
            self.start()
        self.grant.assert_called_once_with(10)
        self.run.call.assert_not_called()
        self.assertEqual(self.tray.call_count,1)


class PortOracleGate(unittest.TestCase):
    """Exercise port_test's real control flow against the self-drawn HWND contract."""
    def setUp(self):
        import ctypes as c
        import numpy as np
        from unittest.mock import MagicMock
        from contextlib import nullcontext
        import faults
        self.faults = faults
        self.host,self.panel,self.confirm,self.pid,self.port = 9,901,902,4412,59376
        self.born = 111
        self.row = f'  {Path(sys.executable).name}    PID {self.pid}    PPID {os.getpid()}    :{self.port}'
        self.state = dict(panel=False,modal=False,selected=False,focus=0,confirmed_focus=False,
                          exited=None,selection_changes=True,button_changes=True,row_pixels=True,
                          modal_owner=self.panel,exit_code=1,foreign_panel=False)
        self.inputs,self.captures,self.reads = [],[],[]
        self.expected = [['Tcp',2,self.port,self.pid]]
        self.child = Mock(pid=self.pid,_handle=71)
        self.child.poll.side_effect = lambda:self.state['exited']
        def wait(seconds):
            self.assertIn(seconds,(1.5,2))
            self.assertIsNotNone(self.state['exited'],'wait cannot replace real target termination')
            return self.state['exited']
        self.child.wait.side_effect = wait
        self.child.kill.side_effect = lambda:self.state.update(exited=-1)
        self.run = Mock(root=MagicMock(),target_lock=nullcontext())
        ready = Mock(exists=Mock(return_value=True),read_text=Mock(return_value=str(self.port)))
        hud = {'process.title':'selector fixture','confirm.process.title':'confirm fixture'}
        config = Mock(read_text=Mock(return_value=json.dumps(hud)))
        self.run.root.__truediv__.side_effect = lambda name:ready if name=='ready.port' else config

        def install(target,name,replacement,**kwargs):
            change = patch.object(target,name,replacement,**kwargs)
            change.start()
            self.addCleanup(change.stop)

        def instant_until(predicate,reason,seconds=1.5,interval=.008):
            self.assertGreater(seconds,0)
            self.assertLessEqual(seconds,5)
            result = predicate()
            if not result:
                raise TimeoutError(reason)
            return result

        def windows(pids,*args):
            self.assertEqual(pids,{self.host})
            result = [(self.panel,self.host,faults.DEV,hud['process.title'])] if self.state['panel'] else []
            if self.state['modal']:
                result.append((self.confirm,self.host,faults.CONFIRM,hud['confirm.process.title']))
            return result

        def front():
            return self.confirm if self.state['modal'] else self.panel

        def send(w,msg,wp=0,lp=0,ms=1000):
            self.assertEqual(w,self.panel,'no native listbox/control message may select a target')
            self.assertIn(msg,(13,14),'only the production screen-reader text contract is readable')
            self.reads.append(msg)
            if msg==14:
                return len(self.row)
            self.assertGreater(wp,len(self.row))
            source = c.create_unicode_buffer(self.row)
            c.memmove(lp,source,c.sizeof(source))
            return len(self.row)

        def get_api(lib,name,*args):
            table = {'IsWindowEnabled':lambda w:not (w==self.panel and self.state['modal']),
                     'GetWindow':lambda w,kind:self.state['modal_owner'],
                     'IsWindow':lambda w:w in (self.panel,self.confirm)}
            self.assertIn(name,table)
            return table[name]

        def capture(w,pid,box,transparent=False):
            self.assertEqual(pid,self.host)
            self.assertEqual(w,front(),'never capture a foreign or covered window')
            self.captures.append((w,box))
            if w==self.panel:
                im = np.full((228,780),0xeeeeee,dtype=np.uint32)
                if self.state['selected'] and self.state['selection_changes']:
                    im[48:84,18:762]=0xcccccc
                if self.state['row_pixels']:
                    im[56:73,24:390:3]=0x222222
                if self.state['focus']==4 and self.state['button_changes']:
                    im[174:177,482:618]=0x222222
            else:
                im = np.full((220,440),0xeeeeee,dtype=np.uint32)
                im[58:115,22:360:3]=0x222222
                if self.state['confirmed_focus']:
                    im[177:180,310:418]=0x222222
            x,y,r,b = box
            self.assertTrue(0<=x<r<=im.shape[1] and 0<=y<b<=im.shape[0])
            return im[y:b,x:r].copy(),time.perf_counter_ns()

        def keys(w,chord,trace=None,*,pid):
            self.assertEqual(pid,self.host)
            self.assertEqual(w,front())
            chords = [chord] if isinstance(chord[0],int) else chord
            for combo in chords:
                self.inputs.append((w,tuple(combo)))
                if w==self.panel:
                    if combo==[40]:
                        self.state.update(selected=True,focus=0)
                    elif combo==[9]:
                        self.assertTrue(self.state['selected'])
                        self.state['focus'] += 1
                    elif combo==[13]:
                        self.assertEqual(self.state['focus'],4,'must choose End selected, not tree')
                        self.state['modal'] = True
                    elif combo==[27]:
                        self.state['panel'] = False
                    else:
                        self.fail(f'unexpected selector key: {combo}')
                else:
                    if combo==[9]:
                        self.state['confirmed_focus'] = True
                    elif combo==[13]:
                        self.assertTrue(self.state['confirmed_focus'],'default Cancel must be switched')
                        self.assertTrue(self.ocr.recognize.called,'must read actual modal body')
                        self.state.update(exited=self.state['exit_code'],modal=False)
                    elif combo==[27]:
                        self.state['modal'] = False
                    else:
                        self.fail(f'unexpected modal key: {combo}')
            if trace is not None:
                trace.append({'fixture_chords':chords,'foreground':w})

        def post(w,msg,*args):
            self.assertIn(w,(self.confirm,self.panel))
            self.assertEqual(msg,16,'only a verified owned HWND may be closed')
            if w==self.confirm:
                self.state['modal'] = False
            else:
                self.state['panel'] = False
            return 1

        self.ocr = Mock()
        self.ocr.recognize.return_value = [f'PID {self.pid}',f':{self.port}']
        worker = MagicMock()
        worker.__enter__.return_value = self.ocr
        install(faults,'PortOcr',Mock(return_value=worker),create=True)
        self.capture = Mock(side_effect=capture)
        self.keys = Mock(side_effect=keys)
        self.post = Mock(side_effect=post)
        self.native_child = Mock(return_value=None)
        for name,value in dict(until=instant_until,windows=windows,send=send,api=get_api,
                get_child=self.native_child,foreground=front,
                pidof=lambda w:99 if w==self.panel and self.state['foreign_panel'] else self.host,
                job_pids=lambda:{self.host,self.pid},summon=Mock(side_effect=lambda *a:self.state.update(panel=True)),
                endpoints=lambda **_:self.expected if self.state['exited'] is None else [],
                keys=self.keys,post=self.post).items():
            install(faults,name,value)
        for name,value in dict(verify_child=Mock(return_value=self.born),
                owned_process=Mock(return_value=72),creation=Mock(return_value=self.born),
                close=Mock(),gui_state=lambda w:{'focus':front()},
                is_visible=Mock(return_value=True),is_icon=Mock(return_value=False)).items():
            install(faults.win,name,value)
        install(faults.subprocess,'Popen',Mock(return_value=self.child))
        install(faults.guard,'checkpoint',Mock())
        install(faults.frames,'bounds',lambda w:(0,0,780,228) if w==self.panel else (0,0,440,220))
        install(faults.frames,'dpi',lambda w:96)
        install(faults.frames,'capture',self.capture)
        install(faults.frames,'first',Mock(return_value={'frame_ns':100,'source':'composed-client'}))

    def exercise(self):
        return self.faults.port_test(self.run,self.host)

    def assert_not_confirmed(self):
        self.assertNotIn((self.confirm,(13,)),self.inputs)
        self.assertNotEqual(self.state['exited'],1)

    def test_accessible_painted_single_row_and_guarded_actual_exit(self):
        result = self.exercise()
        self.assertEqual(result['selection'],self.row)
        self.assertEqual(result['observed'],self.expected)
        self.assertEqual(result['created_100ns'],self.born)
        self.assertEqual(result['exit'],1)
        self.assertEqual(result['after'],[])
        self.assertIn(13,self.reads)
        self.native_child.assert_not_called()
        self.assertIn((self.panel,(40,)),self.inputs)
        self.assertEqual(self.inputs.count((self.panel,(9,))),4)
        self.assertIn((self.panel,(13,)),self.inputs)
        self.assertIn((self.confirm,(9,)),self.inputs)
        self.assertIn((self.confirm,(13,)),self.inputs)
        self.assertGreaterEqual(sum(w==self.panel for w,_ in self.captures),3)
        self.assertTrue(any(w==self.confirm for w,_ in self.captures))
        self.ocr.recognize.assert_called()
        self.child.kill.assert_not_called()

    def test_wrong_or_additional_accessible_row_is_never_selected(self):
        original=self.row
        for row in (original.replace(f'PID {self.pid} ',f'PID {self.pid+1} '),
                    original.replace(f'PPID {os.getpid()} ',f'PPID {os.getpid()+1} '),
                    original+' :60000',original+' [protected]',original+'\n'+original):
            with self.subTest(row=row):
                self.row=row
                self.state.update(exited=None,panel=False)
                with self.assertRaises((TimeoutError,RuntimeError,self.faults.guard.Interference)):
                    self.exercise()
                self.assertNotIn((self.panel,(40,)),self.inputs)
                self.assert_not_confirmed()

    def test_blank_row_never_sends_selection(self):
        self.state['row_pixels']=False
        with self.assertRaises((TimeoutError,RuntimeError,self.faults.guard.Interference)):
            self.exercise()
        self.assertTrue(self.captures)
        self.assertNotIn((self.panel,(40,)),self.inputs)
        self.assert_not_confirmed()

    def test_unchanged_selection_never_activates_action(self):
        self.state['selection_changes']=False
        with self.assertRaises((TimeoutError,RuntimeError,self.faults.guard.Interference)):
            self.exercise()
        self.assertIn((self.panel,(40,)),self.inputs)
        self.assertNotIn((self.panel,(13,)),self.inputs)
        self.assert_not_confirmed()

    def test_unchanged_end_selected_focus_never_activates_action(self):
        self.state['button_changes']=False
        with self.assertRaises((TimeoutError,RuntimeError,self.faults.guard.Interference)):
            self.exercise()
        self.assertIn((self.panel,(40,)),self.inputs)
        self.assertIn((self.panel,(9,)),self.inputs)
        self.assertNotIn((self.panel,(13,)),self.inputs)
        self.assert_not_confirmed()

    def test_unverified_modal_pid_port_or_duplicate_never_confirms(self):
        first = self.ocr.recognize.return_value
        for lines in ([f'PID {self.pid+1}',first[1]],[first[0],f':{self.port+1}'],
                      first+[f'PID {self.pid+2}'],first+[first[1]],['PID unreadable',first[1]]):
            with self.subTest(lines=lines):
                self.state.update(exited=None,panel=False,modal=False,selected=False,focus=0,
                                  confirmed_focus=False)
                self.inputs.clear()
                self.ocr.recognize.reset_mock()
                self.ocr.recognize.return_value = lines
                with self.assertRaises((TimeoutError,RuntimeError,self.faults.guard.Interference)):
                    self.exercise()
                self.assertIn((self.panel,(13,)),self.inputs)
                self.ocr.recognize.assert_called()
                self.assert_not_confirmed()

    def test_wrong_modal_owner_never_confirms(self):
        self.state['modal_owner']=777
        with self.assertRaises((TimeoutError,RuntimeError,self.faults.guard.Interference)):
            self.exercise()
        self.assertIn((self.panel,(13,)),self.inputs)
        self.assert_not_confirmed()

    def test_foreign_selector_cannot_receive_capture_or_keys(self):
        self.state['foreign_panel']=True
        with self.assertRaises((TimeoutError,RuntimeError,self.faults.guard.Interference)):
            self.exercise()
        self.assertFalse(self.captures)
        self.assertFalse(self.inputs)
        self.post.assert_not_called()

    def test_exit_code_is_real_and_required(self):
        self.state['exit_code']=0
        with self.assertRaises((TimeoutError,RuntimeError,self.faults.guard.Interference)):
            self.exercise()
        self.assertIn((self.confirm,(13,)),self.inputs)
        self.assertEqual(self.state['exited'],0)


class PixelFixtureGate(unittest.TestCase):
    """Drive the production fixture/read path using verified synthetic Win32 boundaries."""
    class PointerReached(Exception):
        pass

    class SampleReached(Exception):
        pass

    def setUp(self):
        import faults
        self.faults = faults
        self.fixture_style = None
        self.run = Mock(data={})
        self.clip = Mock(window=91,seq=10)

        def put(fmt,data):
            self.clip.seq += 1
        self.clip.put.side_effect = put

        def create(exstyle,cls,title,style,*args):
            self.assertEqual(cls,'STATIC')
            self.fixture_style = style
            return 91
        self.create = Mock(side_effect=create)
        self.api_calls = {
            'CreateWindowExW':self.create, 'CreateBitmap':Mock(return_value=101),
            'GetDC':Mock(return_value=102), 'ReleaseDC':Mock(return_value=1),
            'SetWindowPos':Mock(return_value=1), 'SetFocus':Mock(return_value=91),
            'SelectObject':Mock(return_value=103), 'CreateCompatibleDC':Mock(return_value=104),
            'CreateCompatibleBitmap':Mock(return_value=105), 'BitBlt':Mock(return_value=1),
            'GetPixel':Mock(return_value=0xC18523), 'DeleteObject':Mock(return_value=1),
            'DeleteDC':Mock(return_value=1),}
        def api_only(lib,name,*args):
            self.assertIn(name,self.api_calls)
            return self.api_calls[name]
        def instant_until(predicate,reason,*args,**kwargs):
            result = predicate()
            if not result:
                raise TimeoutError(reason)
            return result
        def install(target,name,replacement):
            change = patch.object(target,name,replacement)
            change.start()
            self.addCleanup(change.stop)

        self.move = Mock()
        self.hit = Mock(return_value=91)
        self.u = Mock()
        self.u.GetSystemMetrics.return_value = 200
        self.u.UpdateWindow.return_value = 1
        for name,replacement in dict(api=api_only,U=self.u,G=Mock(),send=Mock(return_value=101),
                private_input=Mock(),foreground=Mock(return_value=91),until=instant_until,
                move=self.move,windows=Mock(return_value=[]),pidof=Mock(return_value=os.getpid()),
                clip_owner=Mock(return_value=91),sequence=Mock(return_value=10),
                empty_clipboard=Mock(),cleanup_pixels=Mock(),summon=Mock()).items():
            install(faults,name,replacement)
        install(faults.frames,'hit',self.hit)
        install(faults.win,'set_front',Mock(return_value=True))
        install(faults.win,'gui_state',Mock(return_value={'focus':91}))
        install(faults.guard,'checkpoint',Mock())
        install(faults.c,'WinDLL',Mock(return_value=Mock(DwmFlush=Mock(return_value=0))))

    def test_bitmap_fixture_receives_pointer_before_guarded_move(self):
        from contextlib import nullcontext
        faults = self.faults
        # WU02 screen.py's working STATIC bitmap fixture uses the same
        # SS_NOTIFY Win32 input contract (static controls otherwise normally
        # ignore mouse input). Model that hit-test boundary, without creating
        # windows or reading the actual desktop in this offline test.
        with patch.object(faults.Clipboard,'receipt_channel',True), \
             patch.object(faults.Clipboard,'open',return_value=nullcontext()):
            fixture = faults.Clipboard()
        def synthetic_hit(point):
            return fixture.window if self.fixture_style & 0x100 else 77
        self.hit.side_effect = synthetic_hit
        self.move.side_effect = self.PointerReached
        with self.assertRaises(self.PointerReached):
            faults.pixels(9,fixture,self.run)
        self.move.assert_called_once()

    def test_pixel_read_verifies_the_passed_clipboard_instance(self):
        def after_read(name,**evidence):
            self.assertEqual(name,'pixel_samples')
            self.assertEqual(evidence['before'],'#2385C1')
            raise self.SampleReached
        self.run.record.side_effect = after_read
        with self.assertRaises(self.SampleReached):
            self.faults.pixels(9,self.clip,self.run)
        self.api_calls['GetPixel'].assert_called_once()
        self.clip.verify.assert_called_once_with()
        self.faults.summon.assert_not_called()

    def test_clipboard_drift_blocks_pixel_evidence_and_picker(self):
        self.clip.verify.side_effect = self.faults.guard.Interference('clipboard drift fixture')
        with self.assertRaisesRegex(self.faults.guard.Interference,'clipboard drift fixture'):
            self.faults.pixels(9,self.clip,self.run)
        self.api_calls['GetPixel'].assert_called_once()
        self.run.record.assert_not_called()
        self.faults.summon.assert_not_called()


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

    def test_full_idle_replay_uses_original_measurement_and_rejects_conflicts(self):
        # Exercise Session.idle's actual writer with fabricated counters, a
        # synthetic clock and retained-handle mocks. Never touch the desktop.
        session=self.session
        session.live=Mock()
        session.born=dict(host=101,shell=102)
        self.good.update(shell=20)
        session.input_state=Mock(return_value=self.good)
        self.run_log.data['phases'].update(storm='passed',pages='passed',idle='passed')
        session.samples=2
        def elapsed(_):
            session.samples=52
        raw=[dict(kernel=100,user=20),dict(kernel=10,user=1),
             dict(kernel=40100,user=20),dict(kernel=10,user=1)]
        with patch.object(desktop.win,'verify_child',side_effect=lambda h,p:100+p), \
             patch.object(desktop,'wait',return_value=258), \
             patch.object(desktop,'cpu_times',side_effect=raw),patch.object(desktop.time,'sleep'), \
             patch.object(desktop.guard,'sleep',side_effect=elapsed), \
             patch.object(desktop.time,'time_ns',side_effect=[100*10**9,110*10**9]), \
             patch.object(desktop.time,'perf_counter_ns',side_effect=[1*10**9,11*10**9]), \
             patch.object(desktop,'clock',side_effect=[1.,11.]):
            measured=session.idle(runner.cpu_percent)
        monitor=dict(pids=dict(session.pids),created_100ns=dict(session.born),endpoint_samples=53)
        data=copy.deepcopy(self.run_log.data)
        data['checks']=dict(idle=measured)
        logs=copy.deepcopy([dict(time_ns=(112+i)*10**9,**call.kwargs)
                           for i,call in enumerate(self.run_log.record.call_args_list)])
        def audit(d,records,mon=monitor):
            with patch.object(runner,'rows',return_value=iter(records)) as rows:
                result=runner.audit_full_idle(None,d,mon)
                rows.assert_called_once_with(None,'idle')
                return result
        self.assertEqual(audit(data,logs),measured)
        for case in ('missing row','duplicate row','wrong PID','wrong birth','short interval','wrong count',
                     'omitted raw','changed delta','fake summary','wrong desktop','unsuccessful preceding',
                     'unverified monitor','claimed seconds','reordered rows'):
            d,records,mon=copy.deepcopy((data,logs,monitor))
            e=d['idle']
            if case=='missing row': records.pop()
            elif case=='duplicate row': records.append(copy.deepcopy(records[-1]))
            elif case=='wrong PID': e['after']['identity']['host']['pid']=9
            elif case=='wrong birth': records[1]['reading']['identity']['shell']['created_100ns']+=1
            elif case=='short interval': e['interval']['end_s']=10.
            elif case=='wrong count': e['after']['samples']=54
            elif case=='omitted raw': records[0]['reading']['raw_100ns'].pop('host')
            elif case=='changed delta': e['delta_100ns']['host']=0
            elif case=='fake summary': d['checks']['idle']['host']=0.0
            elif case=='wrong desktop': records[0]['desktop']['shell_pid']=9
            elif case=='unsuccessful preceding': d['phases']['pages']='failed'
            elif case=='unverified monitor': mon['created_100ns']['host']=999
            elif case=='claimed seconds': e['seconds']=100.0
            else: records.reverse()
            with self.subTest(case=case),self.assertRaises(RuntimeError): audit(d,records,mon)

        # Internally consistent evidence exactly on the exclusive 0.05% bound
        # is still a failure. Updating summaries cannot turn it into a pass.
        d,records=copy.deepcopy((data,logs))
        e=d['idle']
        for point in (e['after'],records[1]['reading']):
            point['raw_100ns']['host']['kernel']=50100
        e['after_100ns']['host']=50120
        e['delta_100ns']['host']=50000
        e['percent']['host']=d['checks']['idle']['host']=.05
        e['combined_percent']=.05
        e['display']='0.1%'
        with self.assertRaises(RuntimeError): audit(d,records)

    def test_idle_failure_keeps_raw_samples(self):
        self.session.live = Mock()
        self.session.input_state = Mock(return_value=self.good)
        self.session.born=dict(host=101,shell=102)
        raw = [dict(kernel=100,user=20),dict(kernel=10,user=1),
               dict(kernel=50100,user=20),dict(kernel=10,user=1)]
        with patch.object(desktop.win,'verify_child',side_effect=lambda h,p:100+p), \
             patch.object(desktop,'wait',return_value=258), \
             patch.object(desktop,'cpu_times',side_effect=raw),patch.object(desktop.time,'sleep'), \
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


class RevisionFrameSource(unittest.TestCase):
    def test_frame_source_policy(self):
        # Stop at the first image read: this checks routing, not capture evidence.
        from PIL import Image
        import numpy  # load dependencies before mocking filesystem probes
        legacy = runner.ROOT/'.build/revision 2 portable'
        explicit = legacy.parent/'explicit-frame-fixture'
        key = 'COOP_REVISION_FRAMES_DIR'
        class FrameRead(Exception):
            pass
        for value,available,selected in (
                (None, {legacy}, legacy), (str(explicit), {legacy,explicit}, explicit),
                (str(explicit), {legacy}, AssertionError), ('', {legacy}, AssertionError),
                (None, set(), unittest.SkipTest)):
            with self.subTest(value=value, available=available), patch.dict(os.environ), \
                    patch.object(Path,'is_dir',autospec=True,side_effect=available.__contains__), \
                    patch.object(Image,'open',side_effect=FrameRead) as image_open:
                os.environ.pop(key,None)
                if value is not None:
                    os.environ[key] = value
                probe = Gate('test_revision_frames')
                try:
                    probe.test_revision_frames()
                except (FrameRead, AssertionError, unittest.SkipTest) as outcome:
                    actual = type(outcome)
                else:
                    self.fail('frame gate returned without rejecting input or reading a frame')
                # Unexpected SkipTest must fail this contract, not skip the subtest.
                if isinstance(selected,Path):
                    self.assertIs(actual,FrameRead)
                    image_open.assert_called_once()
                    self.assertEqual(image_open.call_args.args[0].parent,selected)
                else:
                    self.assertIs(actual,selected)
                    image_open.assert_not_called()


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
        key = 'COOP_REVISION_FRAMES_DIR'
        if key in os.environ:
            value = os.environ[key]
            if not value.strip() or not Path(value).is_dir():
                self.fail(f'{key} must name an existing capture directory: {value!r}')
            root = Path(value)
        else:
            # Historical fixtures exercise the analyser, not the current binary.
            root = runner.ROOT/'.build/revision 2 portable'
            if not root.is_dir():
                self.skipTest(f'no 125% DPI revision fixtures; set {key} to supply them')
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

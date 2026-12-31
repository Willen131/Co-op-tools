# Purpose: verify read-only tray thread attribution and fail-closed reconciliation.
# Entry: unittest discover test_idle_tray_threads.py.
# Scope: synthetic host/window identities and CPU counters only.
# Thread: synchronous observer only; no hooks or input.
# Ownership: fixture handles only; no product or clipboard access.
# Failure: a missing or ambiguous endpoint never identifies the CPU source.
import sys
sys.dont_write_bytecode = True

from pathlib import Path
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))
import idle_threads as it
from gates import measure_idle as gate


def point(k,u):
    return dict(kernel_100ns=k,user_100ns=u,alive=True)


def shot(ts,k,u,threads):
    return dict(pid=31,creation_100ns=16,hwnd_tid=8,start_ns=ts,end_ns=ts+1,
                outer_cpu=dict(kernel=k,user=u),threads=threads)


class Attribution(unittest.TestCase):
    def setUp(self):
        self.a=shot(1,100,10,{(7,17):point(50,3),(8,18):point(50,7)})
        self.b=shot(14,312600,10,{(7,17):point(312550,3),(8,18):point(50,7)})
        self.samples=[dict(monotonic_ns=3+i,kernel_100ns=100+(312500 if i>=5 else 0),
                           user_100ns=10) for i in range(11)]

    def result(self):
        return it.tray_attribution(self.a,self.b,self.samples)

    def test_match_exact_tid_and_counters_not_main_thread_guess(self):
        result=self.result()
        self.assertEqual(result['status'],'accounted')
        self.assertEqual(result['active_tids'],[7])
        self.assertEqual(result['process_delta_100ns'],dict(kernel=312500,user=0))
        self.assertIs(result['threads'][1]['host_window_thread'],True)
        self.assertIs(result['threads'][0]['host_window_thread'],False)

    def test_no_activity_is_not_root_cause(self):
        self.b['threads'] = self.a['threads']
        self.b['outer_cpu']['kernel']=100
        for p in self.samples: p['kernel_100ns']=100
        self.assertEqual(self.result()['status'],'no_cpu_delta')
        self.assertEqual(self.result()['active_tids'],[])

    def test_guard_against_padding_cpu_and_noncoincident_snapshots(self):
        self.a['outer_cpu']['kernel']-=1
        self.assertNotEqual(self.result()['status'],'accounted')
        self.a['outer_cpu']['kernel']+=1
        self.a['end_ns']=4
        self.assertNotEqual(self.result()['status'],'accounted')

    def test_missing_reused_tid_and_unattributed_process_ticks(self):
        self.b['threads'][7,99]=self.b['threads'].pop((7,17))
        self.assertNotEqual(self.result()['status'],'accounted')
        self.b['threads'][7,17]=self.b['threads'].pop((7,99))
        self.b['threads'][7,17]['kernel_100ns']-=1
        self.assertNotEqual(self.result()['status'],'accounted')

    def test_handle_scope_failure_skips_all_threads(self):
        session=Mock()
        with patch.object(it,'_tray_scope',side_effect=RuntimeError('bad identity')),patch.object(it,'_threads') as enum:
            report={}
            observer=it.tray_observer(session,report)
            observer('before')
            observer('after')
        enum.assert_not_called()
        self.assertEqual(report['tray_thread_diagnostic']['status'],'unavailable')

    def test_observer_emits_two_query_points_on_borrowed_handle(self):
        session=Mock()
        session.born={'host':16}
        report={'targets':[dict(pid=31,samples=self.samples)]}
        with patch.object(it,'_tray_scope',return_value=(90,31,8)) as scope,                 patch.object(it.win,'cpu_times',side_effect=[self.a['outer_cpu'],self.b['outer_cpu']]),                 patch.object(it,'_threads',side_effect=[self.a['threads'],self.b['threads']]) as enum,                 patch.object(it.time,'perf_counter_ns',side_effect=[1,2,14,15]):
            f=it.tray_observer(session,report)
            f('before')
            self.assertEqual(report['tray_thread_diagnostic']['status'],'incomplete')
            f('after')
        self.assertEqual(scope.call_count,2)
        self.assertEqual([x.args for x in enum.call_args_list],[(90,31),(90,31)])
        self.assertEqual(report['tray_thread_diagnostic']['active_tids'],[7])
        self.assertEqual(report['tray_thread_diagnostic']['status'],'accounted')

    def test_tray_scope_checks_exact_image_job_birth_and_window_owner(self):
        from types import SimpleNamespace
        from contextlib import ExitStack
        import os
        name='CoopSoak-{00112233-4455-6677-8899-AABBCCDDEEFF}-tray'
        root=it._OUT/name
        image=root/'CoopTools.exe'
        s=SimpleNamespace(run=SimpleNamespace(data={'mode':'tray'},root=root,exe={'host':image}),
                          procs={'host':90,'shell':91},pids={'host':31,'shell':32},
                          hwnd={'host':100},closing=Mock(),born={'host':16})
        s.closing.is_set.return_value=True
        state=dict(desktop='Default',host_pid=31,host_hwnd=100,host_creation_100ns=16,shell_exit_code=0)
        r=dict(guard={'before':state},binding=dict(creation_100ns=16,pid=31,session=name))
        def query(h,flag,buf,n):
            buf.value=str(image); return True
        def window(hwnd,pointer):
            pointer._obj.value=31; return 8
        with ExitStack() as stack:
            mock=lambda *args,**kw:stack.enter_context(patch.object(*args,**kw))
            mock(Path,'resolve',lambda p,strict=False:p); mock(Path,'is_file',return_value=True)
            mock(it.win,'job',1)
            members=mock(it.win,'job_pids',return_value={os.getpid(),31})
            verify=mock(it.win,'verify_child',return_value=16)
            mock(it,'wait',side_effect=lambda h,ms:{90:258,91:0}[h])
            mock(it,'api',return_value=query)
            owner=mock(it.win,'window_pid',side_effect=window)
            self.assertEqual(it._tray_scope(s,r),(90,31,8))
            members.return_value.add(123)
            with self.assertRaises(RuntimeError): it._tray_scope(s,r)
            members.return_value.remove(123)
            verify.return_value=99
            with self.assertRaises(RuntimeError): it._tray_scope(s,r)
            verify.return_value=16
            owner.side_effect=lambda h,p:8
            with self.assertRaises(RuntimeError): it._tray_scope(s,r)
            s.run.root=root.with_name('outside-tray')
            with self.assertRaises(RuntimeError): it._tray_scope(s,r)

    def test_window_order_sleep_guard_and_strict_cpu_limit_unchanged(self):
        report=gate.new_report()
        events=[]
        n=iter(range(11))
        def sample(k,h):
            i=next(n); events.append('cpu')
            return dict(monotonic_ns=(i+1)*10**9,kernel_100ns=312500 if i>=5 else 0,
                        user_100ns=0,private_ws_bytes=868352)
        engines=Mock()
        engines.sample.return_value={31:{}}
        with patch.multiple(gate,kernel=Mock(),open_target=Mock(return_value=(1,'fixture.exe')),
                            GPU=Mock(return_value=engines),alive=Mock(),validate_image=Mock(),
                            process_sample=Mock(side_effect=sample)),patch.object(gate.time,'sleep',side_effect=lambda x:events.append(x)):
            code=gate.measure([31],report,checkpoint=lambda:events.append('guard'),observe=events.append)
        self.assertEqual(code,1)
        self.assertFalse(report['checks']['cpu'])
        self.assertEqual([x for x in events if isinstance(x,int)],[2]+[1]*10)
        self.assertEqual(events.count('guard'),23)
        self.assertEqual(events.count('cpu'),11)
        self.assertEqual([x for x in events if x in ('before','cpu','after')],['before']+['cpu']*11+['after'])
        self.assertLess(events.index(2),events.index('before'))


if __name__=='__main__':
    unittest.main()

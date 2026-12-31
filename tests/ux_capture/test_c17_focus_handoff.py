# Purpose: bound post-confirm search focus recovery to the original native receipt.
# Entry: python -B -I tests/ux_capture/test_c17_focus_handoff.py.
# Scope: synchronous synthetic proof and mocked HWND state only.
# Thread: no real input, thread hooks or desktop changes.
# Ownership: private in-memory fixtures and fabricated retained identities.
# Failure: reject foreign, unavailable, stale, late or unverifiable focus.
import copy
import sys
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

sys.dont_write_bytecode=True
sys.path[:0]=[str(Path(__file__).resolve().parent),str(Path(__file__).resolve().parents[1]/'stability_soak')]
import capture as cap
import input_guard as guard
import screen

IDENT=(10,20,30,40)
FOCUSED=dict(kind='search-focused',hwnd=55,pid=30,birth=710,thread=67)
PENDING=dict(FOCUSED,kind='search-null-focus')


class Recovery(unittest.TestCase):
    def setUp(self):
        self.g=SimpleNamespace(error=None,thread=Mock(is_alive=Mock(return_value=True)),last=9)
        self.batch=SimpleNamespace(sealed=True,failed=False,ticket=SimpleNamespace(action=1,expiry=500))
        self.g.batch=self.batch
        self.proof=dict(recipe=1,send_begin_qpc=1000,receipt_qpc=1002,observed_final_tick=11,expiry_tick64=500,validated_tick64=498)
        self.evidence={};self.clock=Mock(side_effect=[1003,1004,1014,1015]);self.tick=Mock(return_value=499)
        self.sample=Mock(side_effect=[dict(kind='no-foreground'),FOCUSED])
        self.patches=[patch.object(guard,'physical_qpc',self.clock),patch.object(guard,'physical_qpc_hz',return_value=1000),
                      patch.object(guard,'last_input',return_value=11),patch.object(guard,'tick64',self.tick),
                      patch.object(guard.win,'private_input'),patch.object(guard.time,'sleep')]
    def resolve(self):
        from contextlib import ExitStack
        with ExitStack() as stack:
            for p in self.patches: stack.enter_context(p)
            return guard.await_search_focus(self.g,self.batch,self.proof,self.sample,self.evidence)
    def test_exact_15ms_inclusive_and_original_clock(self):
        self.resolve()
        self.assertEqual((self.g.last,self.proof['send_begin_qpc']),(9,1000))
        self.assertEqual(self.sample.call_args_list[0].args,(False,))
        self.assertEqual(self.sample.call_args_list[1].args,(True,))
        r=self.evidence['post_confirm_focus']
        self.assertEqual([s['kind'] for s in r['samples']],['no-foreground','search-focused'])
        self.assertEqual(r['samples'][-1]['end_qpc'],1015)
        warm=dict(shell_pid=30,shell_birth=710,shell_gui=dict(tid=67))
        cap.audit_post_confirm_focus(r,self.proof,warm,55,1016,1000)
        for key,v in [('end_qpc',1016),('birth',999),('hwnd',999),('tick64',500)]:
            forged=copy.deepcopy(r);forged['samples'][-1][key]=v
            with self.subTest(key=key),self.assertRaises(RuntimeError):
                cap.audit_post_confirm_focus(forged,self.proof,warm,55,1017,1000)
    def test_normal_immediate_branch_no_wait_or_extra_receipt(self):
        self.sample.side_effect=[dict(kind='strict')]
        self.clock.side_effect=[1050,1051]
        self.resolve(); self.assertEqual(self.evidence,{})
    def test_late_or_expired_recovery(self):
        for kind in ('late','expired','clock','hook','desktop'):
            with self.subTest(kind=kind):
                self.setUp()
                if kind=='late': self.clock.side_effect=[1003,1004,1014,1016]
                if kind=='expired': self.tick.return_value=500
                if kind=='clock': self.patches[2]=patch.object(guard,'last_input',return_value=12)
                if kind=='hook': self.g.error='unexpected hook edge'
                if kind=='desktop': self.patches[4]=patch.object(guard.win,'private_input',side_effect=RuntimeError('desktop changed'))
                with self.assertRaises((guard.Interference,RuntimeError)): self.resolve()
                self.assertEqual(self.g.last,9)
                self.assertNotIn('post_confirm_focus',self.evidence)
    def test_pending_never_changes_seen_target(self):
        self.sample.side_effect=[PENDING,dict(FOCUSED,hwnd=56)]
        with self.assertRaises(guard.Interference): self.resolve()


class ActualDispatch(unittest.TestCase):
    def test_callback_runs_only_once_sealed_after_native_exact_six_edges(self):
        from test_wu02_physical_input import ExactInputTests,ready,receipt
        for invalid in (False,True):
            g=guard.InputGuard.__new__(guard.InputGuard)
            g.last,g.error,g.batch=900,None,None
            g.physical_tickets,g.physical_tags=set(),set()
            g.run=Mock();g.thread=Mock(is_alive=Mock(return_value=True))
            focus=Mock(return_value=(40,10))
            def send(seq):
                self.assertEqual(seq,19)
                self.assertFalse(g.batch.sealed)
                # The live verifier uses the C19 system-stamped terminal
                # key-up; all six authenticated events share one input tick.
                # Other tests retain actual legacy mask carry replay.
                for edge in ExactInputTests.sequence:
                    edge=list(edge);edge[1]=1002;edge[3]=1002
                    g.batch.observe(*edge)
                for tick in (900,1002):g.batch.sample_clock(tick)
                return receipt(status=1 if invalid else 0)
            def sample(recovering):
                self.assertTrue(g.batch.sealed)
                self.assertEqual(g.last,900)
                return FOCUSED if recovering else dict(kind='no-foreground')
            bridge=Mock(identity=IDENT);bridge.prepare.return_value=ready(generation=guard.SEND_CLOCK_FORMAT);bridge.send.side_effect=send
            trace={};post=Mock(side_effect=sample)
            with patch.object(guard,'checkpoint'),patch.object(guard.win,'job_pids',return_value={10,20,30}), \
                 patch.object(guard.win,'private_input'),patch.object(guard,'tick64',side_effect=[1002,1010,1500] if invalid else [1002]+[1010]*8), \
                 patch.object(guard,'last_input',side_effect=[900,1002]+[1002]*15), \
                 patch.object(guard,'physical_qpc_hz',return_value=1000), \
                 patch.object(guard,'physical_qpc',side_effect=[110,111,112,114]),patch.object(guard.time,'sleep'):
                if invalid:
                    with self.assertRaises(guard.Interference):
                        g.send_physical(1,bridge,40,10,focus,trace,post_confirm=post)
                    post.assert_not_called()
                    self.assertEqual(g.last,900)
                else:
                    self.assertEqual(g.send_physical(1,bridge,40,10,focus,trace,post_confirm=post),99)
                    self.assertEqual(g.last,1002)
                    self.assertEqual(post.call_count,2)
                    self.assertEqual(guard.audit_physical_receipt(trace['physical_receipt'],1,IDENT),trace['physical_receipt'])
            self.assertIsNone(g.batch)
            bridge.send.assert_called_once_with(19)

    def test_pre_hook_cannot_use_post_confirm_null_exception(self):
        def opportunity(front,visible=True,iconic=False,pid=30,state=None):
            guard_mock=Mock()
            app=SimpleNamespace(borrowed_anchor=True,anchor=40,anchor_pid=10,target=19,
                                guard=guard_mock,c17_focus_diagnostic=False,inspect=lambda ps:40,check_anchor=lambda:None)
            samples=[]
            def call(*args,post_confirm):
                original=args[-2]
                if front is None:
                    with self.assertRaises(RuntimeError):
                        original()
                samples.append(post_confirm(False))
                return 99
            guard_mock.send_physical.side_effect=call
            with patch.multiple(screen,foreground=Mock(return_value=front),is_visible=Mock(return_value=visible),
                                modifiers=Mock(return_value=False),pidof=Mock(return_value=pid),
                                gui_state=Mock(return_value=state or dict(thread=67,active=55,focus=55))), \
                 patch.object(screen.win,'is_icon',return_value=iconic),patch.object(screen.win,'job_pids',return_value={10,20,30}):
                screen.Desktop.inject_physical(app,1,40,{10,20,30},SimpleNamespace(identity=IDENT,births=(500,600,710)),
                                               search_context=(30,100,710,67,'fixed-search'))
            return samples
        self.assertEqual(opportunity(None),[dict(kind='no-foreground')])
        for kwargs in (dict(front=19),dict(front=55,visible=False),dict(front=55,iconic=True),dict(front=55,pid=999),
                       dict(front=55,state=dict(error=5))):
            with self.subTest(kwargs=kwargs),self.assertRaises((guard.Interference,RuntimeError)):opportunity(**kwargs)


class ExactTarget(unittest.TestCase):
    def test_search_identity_and_null_snapshot(self):
        def sample(pid=30,hwnd=55,birth=710,thread=67,active=55,focus=None,front=55,state_error=False,
                   klass='Zed::Window',title='fixed-search',wait=258,visible=True,iconic=False):
            s=dict(thread=thread,active=active,focus=focus)
            if state_error:s['error']=1
            def fill(value):
                def get(_,buf,n):buf.value=value;return len(value)
                return get
            with patch.object(screen.win,'verify_child',return_value=birth),patch.object(screen.win,'wait',return_value=wait), \
                 patch.object(screen,'foreground',return_value=front),patch.object(screen,'pidof',return_value=pid), \
                 patch.object(screen.win,'window_pid',return_value=thread),patch.object(screen.win,'gui_state',return_value=s), \
                 patch.object(screen,'is_visible',return_value=visible),patch.object(screen.win,'is_icon',return_value=iconic), \
                 patch.object(screen.win,'get_class',side_effect=fill(klass)),patch.object(screen.win,'get_title',side_effect=fill(title)):
                return screen.exact_search_snapshot(hwnd,pid,IDENT,(30,100,710,67,'fixed-search'))
        self.assertEqual(sample(),PENDING)
        self.assertEqual(sample(focus=55),FOCUSED)
        for case in (dict(pid=20),dict(hw=56),dict(birth=711),dict(thread=68),dict(active=56),dict(focus=56),
                     dict(front=56),dict(state_error=True),dict(klass='other'),dict(title='other'),dict(wait=0),
                     dict(visible=False),dict(iconic=True)):
            if 'hw' in case:case={'hwnd':case['hw']}
            with self.subTest(case=case),self.assertRaises((guard.Interference,RuntimeError)): sample(**case)


if __name__=='__main__':
    unittest.main()

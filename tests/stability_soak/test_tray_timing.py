# Purpose: isolate ST-01 tray oracle overhead from the actual callback in diagnostics.
# Scope: pure mocks of same-callback timing and verified cold-frame fence.
# Failure: preserve original cold start, reject lost identity or invalid icon.
# Thread: single mocked tray callback and cold-frame controller.
# Ownership: synthetic timestamps and owned window identifiers.
# Entry: unittest discover; no desktop, product launch, hooks or input.
# The formal cold measurement must retain the original pre-oracle start.
import sys

sys.dont_write_bytecode = True

from contextlib import ExitStack
import os
from pathlib import Path
import struct
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))
import desktop


MS = 1_000_000


class TrayTiming(unittest.TestCase):
    def setUp(self):
        self.stack = ExitStack()
        self.addCleanup(self.stack.close)
        self.now = 1000 * MS
        self.host, self.host_pid = 90, 9
        self.shell, self.shell_pid = 91, 10
        self.rect = [10, 20, 30, 40]
        self.wp = 20 | (30 << 16)
        self.posted = False
        self.event = {}
        self.owner = self.host_pid
        self.query_rc = 0
        self.install(desktop.frames, 'qpc', lambda: self.now)
        self.install(desktop.c, 'WinDLL', self.load)
        self.install(desktop, 'api', self.api)
        self.install(desktop, 'confirm_desktop', self.desktop)
        self.install(desktop, 'pidof', self.pidof)
        self.install(desktop, 'job_pids', self.job)
        self.install(desktop, 'post', self.post)

    def install(self, obj, key, fn):
        self.stack.enter_context(patch.object(obj, key, fn))

    def advance(self, name, ms):
        self.event[name + '_begin_ns'] = self.now
        self.now += ms * MS
        self.event[name + '_end_ns'] = self.now

    def load(self, name):
        self.assertEqual(name, 'shell32')
        self.advance('dll', 10)
        return self

    def api(self, lib, name, *args):
        self.assertIs(lib, self)
        self.assertEqual(name, 'Shell_NotifyIconGetRect')
        self.advance('resolve', 5)
        return self.query

    def query(self, buf, rect):
        self.assertEqual(struct.unpack_from('<I4xQI', buf), (40, self.host, 1))
        self.advance('query', 600)
        rect._obj.left, rect._obj.top, rect._obj.right, rect._obj.bottom = self.rect
        return self.query_rc

    def desktop(self, name):
        self.assertEqual(name, 'Default')
        self.advance('desktop', 5)

    def pidof(self, hwnd):
        self.assertEqual(hwnd, self.host)
        self.advance('pid', 1)
        return self.owner

    def job(self):
        self.advance('job', 1)
        return {os.getpid(), self.host_pid, self.shell_pid} if self.posted else {
            os.getpid(), self.host_pid
        }

    def post(self, hwnd, msg, wp, lp):
        self.assertEqual((hwnd, msg, wp, lp), (self.host, 0x800a, self.wp, 0x10203))
        self.assertFalse(self.posted, 'one exact callback only')
        self.advance('post', 2)
        self.posted = True
        return 1

    def callback_timing(self, icon):
        timing = getattr(icon, 'timing', None)
        self.assertIsInstance(timing, dict, 'missing same-callback QPC tray timing')
        self.assertEqual(timing, dict(
            call_begin_ns=self.event['dll_begin_ns'],
            api_ready_ns=self.event['resolve_end_ns'],
            icon_query_begin_ns=self.event['query_begin_ns'],
            icon_query_end_ns=self.event['query_end_ns'],
            validation_done_ns=self.event['job_end_ns'],
            post_begin_ns=self.event['post_begin_ns'],
            post_return_ns=self.event['post_end_ns'],
            hwnd=self.host, pid=self.host_pid, rect=self.rect,
            message=0x800a, wparam=self.wp, lparam=0x10203,
        ))

    def test_callback_timing_includes_actual_rect_oracle_and_post(self):
        icon = desktop.tray(self.host, self.host_pid)
        self.assertEqual(icon, self.rect)
        self.assertTrue(self.posted)
        self.callback_timing(icon)

    def test_bad_icon_or_lost_owner_never_posts(self):
        self.query_rc = 1
        with self.assertRaises(RuntimeError):
            desktop.tray(self.host, self.host_pid)
        self.assertFalse(self.posted)
        self.query_rc = 0
        self.owner = 99
        with self.assertRaises(RuntimeError):
            desktop.tray(self.host, self.host_pid)
        self.assertFalse(self.posted)

    def test_cold_diagnostic_does_not_rebase_formal_start(self):
        run = Mock(data={},root=Path(r'F:\fixture'))
        session = desktop.Session(run, None)
        session.pids['host'], session.hwnd['host'] = self.host_pid, self.host
        session.born['host'] = 111
        session.live = Mock()
        session.mark = Mock()
        session.shell_sampled.set()
        session.establish_tray_foreground = Mock()

        def windows(pids):
            self.assertTrue(self.posted, 'no product prewarm')
            self.assertEqual(pids, {self.shell_pid})
            self.advance('locate', 20)
            return [(self.shell, self.shell_pid, 'gpui', 'Co-op Tools')]

        def bind(w, pid):
            self.assertEqual((w, pid), (self.shell, self.shell_pid))
            self.advance('bind', 1)
            session.hwnd['shell'], session.pids['shell'] = w, pid
            session.born['shell'] = 222

        def first(name, w, pid, *, evidence):
            self.assertEqual((name, w, pid), ('home', self.shell, self.shell_pid))
            self.advance('capture', 280)
            frame_ns = self.now
            self.advance('capture_return', 1)
            return dict(source='composed-client', frame_ns=frame_ns,
                        hwnd=w, pid=pid, foreground=w, visible=True)

        self.install(desktop, 'windows', windows)
        self.install(desktop, 'until', lambda fn, *args, **kwargs: fn())
        self.install(session, 'bind_shell', bind)
        self.install(desktop.frames, 'first', first)
        self.install(desktop.time, 'sleep', lambda _: None)
        self.install(desktop.cold_start, 'frequency_for_ns', lambda: 10_000_000)
        def entry(path, pid, born, launch, first, freq):
            self.assertEqual((pid,born,launch,first,freq),
                             (self.shell_pid,222,start_ns//100,(self.event['capture_end_ns'])//100,10_000_000))
            return dict(fresh_copy_total_ms=(first-launch)*1000/freq,app_cold_first_frame_ms=280)
        self.install(desktop.cold_start,'build',entry)
        start_ns = self.now
        self.assertEqual(session.start_shell(via_tray=True),
                         dict(hwnd=self.shell, pid=self.shell_pid, hidden_reuse=False))
        cold = run.data['cold']
        self.assertEqual(run.data['initial_icon'], self.rect)
        self.assertEqual(cold['start_ns'], start_ns)
        self.assertEqual(cold['ms'], (cold['frame']['frame_ns'] - start_ns) / MS)
        self.assertGreater(cold['ms'], 600, 'old formal metric cannot silently drop oracle overhead')
        self.assertEqual(cold['prelaunch_job_pids'],sorted([os.getpid(),self.host_pid]))
        self.assertEqual(cold['fresh_copy_total_ms'],cold['ms'])
        self.assertEqual(cold['cold_start']['app_cold_first_frame_ms'],280)
        timing = cold.get('timing')
        self.assertIsInstance(timing, dict, 'missing end-to-end cold diagnostic timing')
        self.assertEqual(timing['prepare_start_ns'], start_ns)
        self.assertEqual(timing['callback']['post_begin_ns'], self.event['post_begin_ns'])
        self.assertEqual(timing['callback']['post_return_ns'], self.event['post_end_ns'])
        self.assertEqual(timing['locate_done_ns'], self.event['locate_end_ns'])
        self.assertEqual(timing['bind_done_ns'], self.event['bind_end_ns'])
        self.assertEqual(timing['capture_begin_ns'], self.event['capture_begin_ns'])
        self.assertEqual(timing['frame_ns'], cold['frame']['frame_ns'])
        self.assertEqual(timing['capture_return_ns'], self.event['capture_return_end_ns'])
        self.assertEqual(timing['host_creation_100ns'], 111)
        self.assertEqual(timing['shell'], dict(hwnd=self.shell, pid=self.shell_pid,
                                              creation_100ns=222))
        self.assertLess((timing['frame_ns'] - timing['callback']['post_begin_ns']) / MS, 600)


if __name__ == '__main__':
    unittest.main()

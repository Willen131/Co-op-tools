# Purpose: failure-only tray Job member identity diagnostics.
# Entry: unittest discover test_tray_descendants.py.
# Thread: single simulated tray controller and exact Job lookup.
# Ownership: synthetic process metadata; failure stays rejected.
# Scope: synthetic Win32 boundaries and the production tray_cycles control flow.
# No real process, window, desktop, clipboard, or timing measurement is used.
import sys
sys.dont_write_bytecode = True

import os
from pathlib import Path
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))
import desktop


class TrayMemberIdentityTests(unittest.TestCase):
    def setUp(self):
        self.pid=12345
        self.born=134428462030000000
        self.sample_ns=(self.born-116444736000000000)*100+1000
        self.handle=709
        self.open=Mock(return_value=self.handle)
        self.verify=Mock(return_value=self.born)
        self.close=Mock()
        self.image=Mock(side_effect=self.fill_image)
        self.parent=Mock(side_effect=self.fill_parent)
        self.state=Mock(return_value={'running':True})
        for target,name,value in (
                (desktop,'api',self.fake_api),
                (desktop.win,'verify_child',self.verify),
                (desktop.win,'close',self.close),
                (desktop,'process_status',self.state)):
            change=patch.object(target,name,value)
            change.start()
            self.addCleanup(change.stop)

    def fake_api(self,lib,name,*args):
        functions={'OpenProcess':self.open,'QueryFullProcessImageNameW':self.image,
                   'NtQueryInformationProcess':self.parent}
        self.assertIn(name,functions)
        return functions[name]

    def fill_image(self,h,flags,name,length):
        self.assertEqual(h,self.handle)
        name.value=r'F:\synthetic\CoopTools_KeyGuard.exe'
        length._obj.value=len(name.value)
        return 1

    def fill_parent(self,h,kind,dest,size,returned):
        self.assertEqual(h,self.handle)
        self.assertEqual(kind,0)
        info=dest._obj
        info.UniqueProcessId=self.pid
        info.InheritedFromUniqueProcessId=321
        return 0

    def inspect(self):
        return desktop.tray_extra_identity(self.pid,self.sample_ns)

    def verify_not_read(self):
        self.image.assert_not_called()
        self.parent.assert_not_called()
        self.state.assert_not_called()

    def test_identity_is_bound_to_exact_job_handle_and_birth(self):
        row=self.inspect()
        self.assertEqual(row['pid'],self.pid)
        self.assertEqual(row['status'],'verified')
        self.assertEqual(row['created_100ns'],self.born)
        self.assertEqual(row['image'],r'F:\synthetic\CoopTools_KeyGuard.exe')
        self.assertEqual(row['parent_pid'],321)
        self.verify.assert_called_once_with(self.handle,self.pid)
        self.close.assert_called_once_with(self.handle)

    def test_access_denied_does_not_query_external_metadata(self):
        self.open.return_value=0
        row=self.inspect()
        self.assertEqual(row['pid'],self.pid)
        self.assertEqual(row['status'],'unavailable')
        self.verify.assert_not_called()
        self.close.assert_not_called()
        self.verify_not_read()

    def test_wrong_pid_or_not_in_our_job_refuses_metadata(self):
        for why in ('wrong identity','not in exact Job'):
            with self.subTest(why=why):
                self.verify.side_effect=RuntimeError(why)
                row=self.inspect()
                self.assertEqual(row['status'],'unavailable')
                self.verify_not_read()
        self.assertEqual(self.close.call_count,2)

    def test_pid_reused_after_membership_sample_refuses_metadata(self):
        self.verify.return_value=self.born+100
        row=self.inspect()
        self.assertEqual(row['status'],'unavailable')
        self.verify_not_read()
        self.close.assert_called_once_with(self.handle)

    def test_inconsistent_parent_query_cannot_supply_lineage(self):
        def wrong(h,kind,dest,size,returned):
            self.fill_parent(h,kind,dest,size,returned)
            dest._obj.UniqueProcessId=self.pid+1
            return 0
        self.parent.side_effect=wrong
        row=self.inspect()
        self.assertNotEqual(row['status'],'verified')
        self.assertNotIn('parent_pid',row)
        self.close.assert_called_once_with(self.handle)


class TrayDescendantGateTests(unittest.TestCase):
    def setUp(self):
        self.session=desktop.Session.__new__(desktop.Session)
        self.host,self.shell,self.extra=991,992,993
        self.session.pids={'host':self.host,'shell':self.shell}
        self.session.hwnd={'host':1991,'shell':1992}
        self.session.procs={'host':2991,'shell':2992}
        self.session.start_shell=Mock()
        self.session.live=Mock()
        self.session.mark=Mock()
        self.session.closing=Mock()
        self.session.run=Mock()
        self.session.measure_tray_idle=Mock(return_value={'sha256':'fixture'})
        self.members={os.getpid(),self.host}
        self.now=0.0
        def clock():
            self.now+=.01
            return self.now
        def log(name,**values):
            if name=='tray_idle':
                self.now+=10
        self.session.run.record.side_effect=log
        self.inspect=Mock(return_value=dict(pid=self.extra,status='verified',image='fixture'))
        self.sleep=Mock()
        for target,name,value,create in (
                (desktop,'clock',clock,False),(desktop,'confirm_desktop',Mock(),False),
                (desktop,'foreground',lambda:1992,False),(desktop,'is_icon',lambda w:False,False),
                (desktop,'pidof',lambda w:self.shell,False),(desktop,'post',Mock(return_value=1),False),
                (desktop,'tray',Mock(return_value=[0,0,1,1]),False),
                (desktop,'until',Mock(return_value=True),False),
                (desktop,'wait',Mock(return_value=0),False),
                (desktop,'process_status',Mock(return_value=dict(running=False,exit_code=0,exit_time_ns=100)),False),
                (desktop,'sample',Mock(return_value=dict(private_ws_bytes=1024)),False),
                (desktop,'job_pids',lambda:set(self.members),False),
                (desktop,'tray_extra_identity',self.inspect,True),(desktop.time,'sleep',self.sleep,False)):
            change=patch.object(target,name,value,create=create)
            change.start()
            self.addCleanup(change.stop)

    def diagnostics(self):
        return [item.kwargs for item in self.session.run.record.call_args_list
                if item.args==('tray_descendants',)]

    def test_unexpected_current_job_member_is_diagnosed_and_still_fails(self):
        self.members.add(self.extra)
        with self.assertRaisesRegex(RuntimeError,'unexpected post-exit descendants'):
            self.session.tray_cycles()
        self.sleep.assert_any_call(2)
        self.session.measure_tray_idle.assert_not_called()
        self.inspect.assert_called_once()
        self.assertEqual(self.inspect.call_args.args[0],self.extra)
        rows=self.diagnostics()
        self.assertEqual(len(rows),1)
        self.assertEqual(rows[0]['expected'],sorted({os.getpid(),self.host}))
        self.assertEqual(rows[0]['observed'],sorted(self.members))
        self.assertEqual(rows[0]['extra'],[self.inspect.return_value])

    def test_missing_host_is_still_failure_and_never_opens_other_process(self):
        self.members.remove(self.host)
        with self.assertRaisesRegex(RuntimeError,'unexpected post-exit descendants'):
            self.session.tray_cycles()
        self.inspect.assert_not_called()
        rows=self.diagnostics()
        self.assertEqual(len(rows),1)
        self.assertEqual(rows[0]['observed'],[os.getpid()])
        self.assertEqual(rows[0]['extra'],[])

    def test_successful_path_has_no_identity_queries_or_diagnostic_records(self):
        result=self.session.tray_cycles()
        self.assertTrue(result['ui_exit'])
        self.assertEqual(result['cycles'],20)
        self.sleep.assert_any_call(2)
        self.session.measure_tray_idle.assert_called_once()
        self.inspect.assert_not_called()
        self.assertEqual(self.diagnostics(),[])


if __name__=='__main__':
    unittest.main()

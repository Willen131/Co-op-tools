# Purpose: a read-only tray diagnosis can never satisfy an ST-01 release receipt.
# Entry: unittest discover test_tray_diagnostic.py.
# Scope: mocked release replay; no desktop, clipboard, product, or process.
# Thread: one synthetic reader.
# Ownership: generated metadata only.
# Failure: even an otherwise-passing tray marked diagnostic must be rejected.
import sys
sys.dont_write_bytecode = True

import json
from pathlib import Path
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))
import run_chaos_soak as runner


class ReadOnlyTray(unittest.TestCase):
    def test_formal_replay_rejects_an_otherwise_complete_diagnostic(self):
        name='CoopSoak-{AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE}'
        files={k:{} for k in runner.TRAY_FILES}
        data=dict(mode='tray',status='passed',release_pass=False,diagnostic_only=True,
                  files=files,baseline={},resources={})
        run=Mock(root=runner.OUT/name,data=data)
        with patch.object(Path,'read_text',return_value=json.dumps(data)),                 patch.object(Path,'rglob',return_value=()),patch.object(runner,'complete',return_value=True),                 patch.object(runner,'audit_tray',return_value={}) as audit:
            with self.assertRaisesRegex(RuntimeError,'diagnostic'):
                runner.verify_tray(run)
        audit.assert_not_called()

    def test_direct_launch_without_real_runner_parent_is_rejected(self):
        with self.assertRaisesRegex(RuntimeError,'missing diagnostic supervisor'):
            runner.diagnostic_parent(0)
        with patch.object(runner.os,'set_handle_inheritable') as inheritable,                 patch.object(runner.os,'getppid',return_value=20),                 patch.object(runner.win,'api',return_value=lambda h:99),patch.object(runner.win,'close') as close:
            with self.assertRaisesRegex(RuntimeError,'not the supervised'):
                runner.diagnostic_parent(64)
        inheritable.assert_called_once_with(64,False)
        close.assert_called_once_with(64)

    def test_parent_pid_alone_is_not_authorization(self):
        image=runner.OUT/'runner/desktop_runner.exe'
        for name,alive,valid in ((image,258,True),(image,0,False),(image.with_name('other.exe'),258,False)):
            def query(h,flags,buf,length):
                buf.value=str(name); return True
            def bind(dll,label,*args):
                return {'GetProcessId':lambda h:20,'QueryFullProcessImageNameW':query}[label]
            with self.subTest(name=name,alive=alive),patch.object(runner.os,'set_handle_inheritable'),                     patch.object(runner.os,'getppid',return_value=20),patch.object(runner.win,'api',side_effect=bind),                     patch.object(runner.win,'wait',return_value=alive),patch.object(Path,'resolve',lambda p,strict=False:p),                     patch.object(runner.win,'close'):
                if valid:
                    runner.diagnostic_parent(64)
                else:
                    with self.assertRaisesRegex(RuntimeError,'not the supervised'):
                        runner.diagnostic_parent(64)

    def test_no_native_diagnostic_clipboard_ownership_or_desktop_switch(self):
        import re
        src=(Path(__file__).parent/'runner/tray_diagnostic.h').read_text(encoding='utf8')
        code=re.sub(r'//[^\n]*','',src)
        self.assertIsNone(re.search(r'\b(?:OpenClipboard|CloseClipboard|GetClipboardData|SetClipboardData|'
                                    r'EmptyClipboard|EnumClipboardFormats|SwitchDesktop|CreateDesktopW)\s*\('
                                    r'|station::(?:preflight|Lock|Clipboard)\b',code))
        for read in ('GetClipboardSequenceNumber','CountClipboardFormats','GetClipboardOwner',
                     'GetOpenClipboardWindow','GetLastInputInfo','WTSGetActiveConsoleSessionId'):
            self.assertIn(read+'(',code)

    def test_only_diagnostic_tray_gets_a_fresh_pinned_runtime_setting(self):
        from hashlib import sha256
        import tempfile
        from types import SimpleNamespace
        name='CoopSoak-{AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE}-tray'
        with tempfile.TemporaryDirectory(dir=runner.OUT) as tmp,patch.object(runner,'OUT',Path(tmp)):
            root=Path(tmp)/name
            (root/'data').mkdir(parents=True)
            (root/'portable.flag').touch()
            cfg=root/'data/runtime_settings.json'
            r=SimpleNamespace(root=root,data={'mode':'tray'},flush=Mock())
            for state in ({'mode':'tray'},{'mode':'full','diagnostic_only':True}):
                r.data=state
                with self.assertRaisesRegex(RuntimeError,'diagnostic'):
                    with runner.diagnostic_settings(r): pass
                self.assertFalse(cfg.exists())
            r.data={'mode':'tray','diagnostic_only':True}
            with runner.diagnostic_settings(r):
                self.assertEqual(json.loads(cfg.read_bytes()),{'enabled_tools':{'clipboard':False}})
                self.assertEqual(r.data['diagnostic_config']['sha256'],sha256(cfg.read_bytes()).hexdigest())
                self.assertIs(r.data['diagnostic_config']['release_equivalent'],False)
                with self.assertRaises(PermissionError): cfg.write_bytes(b'{}')
                with self.assertRaises(PermissionError): cfg.unlink()
            old=cfg.read_bytes()
            with self.assertRaises(FileExistsError):
                with runner.diagnostic_settings(r): pass
            self.assertEqual(cfg.read_bytes(),old)

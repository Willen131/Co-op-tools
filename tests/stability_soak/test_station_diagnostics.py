# Purpose: ST01 rejection diagnostics privacy and data-shape regressions
# Entry: unittest discovery, plus --station-metadata-offline on the built runner
# Scope: static fail-closed wiring; no host input, clipboard or desktop access
# Thread: one offline process
# Ownership: test source only
# Failure: missing metadata or extra authority fails the test
from pathlib import Path
import re
import unittest

HERE = Path(__file__).resolve().parent
RUNNER = HERE / 'runner' / 'runner.cpp'
DIAG = HERE / 'runner' / 'public' / 'station_diagnostics.h'


class StationDiagnostics(unittest.TestCase):
    def test_metadata_reader_has_no_payload_or_control_api(self):
        self.assertTrue(DIAG.exists(), 'missing station rejection metadata sampler')
        source = DIAG.read_text(encoding='utf-8')
        for api in ('GetLastInputInfo', 'GetForegroundWindow', 'GetWindowThreadProcessId',
                    'GetClipboardSequenceNumber', 'CountClipboardFormats', 'GetClipboardOwner',
                    'GetOpenClipboardWindow', 'Process32FirstW', 'Process32NextW'):
            self.assertRegex(source, rf'\b{api}\s*\(')
        for api in ('OpenClipboard', 'GetClipboardData', 'GetClipboardFormatNameW',
                    'EnumClipboardFormats', 'SetClipboardData', 'EmptyClipboard', 'GetWindowTextW',
                    'GetCommandLineW', 'GetCursorPos', 'GetAsyncKeyState', 'SendInput',
                    'SetThreadDesktop', 'SwitchDesktop', 'SetForegroundWindow'):
            self.assertIsNone(re.search(rf'\b{api}\s*\(', source), api)

    def test_fail_closed_and_diagnostics_are_separate(self):
        runner = RUNNER.read_text(encoding='utf-8')
        for reason in ('external input during tray', 'tray desktop or clipboard changed',
                       'nonempty or unverifiable clipboard refused even with --run-with-clipboard'):
            self.assertRegex(runner, rf'(?s)checkStation\([^;]*?"{re.escape(reason)}"')
        self.assertIn('station::quiet(tick)', runner)
        self.assertIn('recovery', runner)
        self.assertIn('--station-metadata-offline', runner)
        self.assertIn('--station-metadata', runner)
        self.assertRegex(runner, r'(?s)void checkStation\(.+?if \(!ok\) \{.+?logMetadata.+?fail\(where,error\)')
        self.assertIn('station::offlineMetadata()', runner)


    def test_restore_precedes_name_lookup_or_log_io(self):
        text = RUNNER.read_text(encoding='utf-8')
        recover = text.split('bool recover(', 1)[1].split('int probe(', 1)[0]
        self.assertLess(recover.index('restore(original,name)'), recover.index('pending->flush('))
        self.assertLess(recover.index('restore(original,name)'), recover.index('logMetadata('))
        meta = DIAG.read_text(encoding='utf-8')
        capture = meta.split('void capture(', 1)[1].split('void flush(', 1)[0]
        for call in ('resolvePeers(', 'fprintf(', 'WriteFile(', 'fflush('):
            self.assertNotIn(call, capture)
        self.assertIn('m.formats==0 ? GetLastError() : ERROR_SUCCESS', meta)

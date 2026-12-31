# Purpose: verify automatic picker presentation witness scope in WU02
# Entry: python -B -I tests/ux_capture/test_picker_env_scope.py
# Scope: offline source contract only, no desktop launch
# Thread: synchronous
# Ownership: inspect the actual PowerShell entry point
# Failure: reject leakage or omitted live witness enablement
import re
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[2] / 'scripts/run_ux_capture.ps1'


class PickerEnvironmentScope(unittest.TestCase):
    def test_live_enablement_precedes_preparation_and_is_conditional(self):
        source = SCRIPT.read_text(encoding='utf-8-sig')
        snapshot = re.search(r'(?m)^\$oldPickerDiag\s*=\s*\$env:COOP_PICKER_DIAG\s*$', source)
        self.assertIsNotNone(snapshot, 'missing prior process environment snapshot')
        start = source.index('try {', snapshot.end())
        enable = re.search(r"if \(\$Run\)\s*\{\s*\$env:COOP_PICKER_DIAG\s*=\s*'1'\s*\}", source)
        self.assertIsNotNone(enable, 'live WU02 must enable presentation evidence')
        self.assertLess(start, enable.start())
        self.assertLess(enable.end(), source.index('& $python -B -I $entry'))
        restore = re.search(r'(?m)^\s*\$env:COOP_PICKER_DIAG\s*=\s*\$oldPickerDiag\s*$', source)
        self.assertIsNotNone(restore, 'missing exact restoration')
        self.assertGreater(restore.start(), source.index('} finally {'))
        self.assertLess(restore.end(), source.index('Pop-Location', restore.start()))
        writes = re.findall(r'\$env:COOP_PICKER_DIAG\s*=', source)
        self.assertEqual(len(writes), 2, 'unexpected process environment mutation')


if __name__ == '__main__':
    unittest.main()

# Purpose: prove the owned Pin fixture stages a device-compatible bitmap.
# Entry: python -I -B tests/stability_soak/test_pin_ddb_fixture.py
# Scope: synthetic bytes, recording Win32 calls; no desktop or clipboard access.
# Thread: unittest only.
# Ownership: handles are transferred to staging or released on failure.
# Failure: any unbalanced DC or handle ownership fails the case.
import ctypes as c
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT/'scripts'), str(ROOT/'tests/stability_soak')]
import faults


class DdbFixture(unittest.TestCase):
    def call(self, create=22, release=1):
        pixels = b'\x01\x02\x03\0' * 2
        hdr = struct.pack('<IiiHHIIiiII', 40, 1, -2, 1, 24, 0, 8, 0, 0, 0, 0)
        parts = faults.fixture_parts(8, hdr + pixels)
        self.assertEqual([p[0] for p in parts], [8, 17, 2])
        calls = self.calls = []
        def api(_dll, name, *_signature):
            def record(*args):
                calls.append(name)
                if name == 'GetDC':
                    self.assertEqual(args, (None,))
                    return 11
                if name == 'CreateDIBitmap':
                    dc, header, init, bits, info, colour = args
                    self.assertEqual((dc, init, colour), (11, 4, 0))
                    self.assertEqual(c.string_at(header, 40), hdr)
                    self.assertEqual(c.string_at(info, 40), hdr)
                    self.assertEqual(c.string_at(bits, len(pixels)), pixels)
                    return create
                if name == 'ReleaseDC':
                    self.assertEqual(args, (None, 11))
                    return release
                if name == 'DeleteObject':
                    self.assertEqual(args, (22,))
                    return 1
                self.fail('unexpected Win32 call: ' + name)
            return record
        with patch.object(faults, 'api', api):
            self.assertTrue(hasattr(faults, 'fixture_ddb'), 'DDB fixture unavailable')
            return faults.fixture_ddb(*parts[2][1])

    def test_ddb_staged_after_dc_release(self):
        self.assertEqual(self.call(), 22)
        self.assertEqual(self.calls, ['GetDC', 'CreateDIBitmap', 'ReleaseDC'])

    def test_failed_create_releases_dc(self):
        with self.assertRaises(OSError):
            self.call(create=0)
        self.assertEqual(self.calls, ['GetDC', 'CreateDIBitmap', 'ReleaseDC'])

    def test_failed_release_does_not_leak_unstaged_bitmap(self):
        with self.assertRaises(OSError):
            self.call(release=0)
        self.assertEqual(self.calls, ['GetDC', 'CreateDIBitmap', 'ReleaseDC', 'DeleteObject'])


if __name__ == '__main__':
    unittest.main()

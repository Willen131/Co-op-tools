# Purpose: Negative input and isolation tests without launching product code.
# Entry: py -3 -B tests/portable_startup/test_verify.py
# Scope: Tiny inert files created only under .build/g22.
# Ownership: Fresh test directories retained for inspection.
# Thread: Standalone serial unittest process.
# Failure: A rejected condition accepted by the gate fails the suite.
import sys

sys.dont_write_bytecode = True

import hashlib
import json
import unittest
import uuid

from isolation import exclusive
from verify import CLI, OUTPUT, PROGRAMS, baseline, inspect, inventory, validate


class InputTests(unittest.TestCase):
    def setUp(self):
        inspect(OUTPUT.parent, True)
        OUTPUT.mkdir(exist_ok=True)
        inspect(OUTPUT, True)
        self.folder = OUTPUT / ("Input test " + uuid.uuid4().hex)
        self.folder.mkdir()
        entries = []
        for name in sorted(PROGRAMS):
            data = b"MZ" + name.encode("ascii")
            (self.folder / name).write_bytes(data)
            entries.append(dict(name=name, size=len(data), sha256=hashlib.sha256(data).hexdigest()))
        (self.folder / "portable.flag").touch()
        self.entries = entries
        self.expected = baseline(json.dumps(entries).encode())

    def check_inventory(self):
        return inventory(self.folder, self.expected, "extracted")[0]

    def test_duplicate(self):
        self.entries[-1] = self.entries[0]
        with self.assertRaises(RuntimeError):
            baseline(json.dumps(self.entries).encode())

    def test_inventory(self):
        self.assertEqual(self.expected, self.check_inventory())
        (self.folder / "data").mkdir()
        with self.assertRaises(RuntimeError):
            self.check_inventory()

    def test_size(self):
        (self.folder / CLI).write_bytes(b"MZ")
        with self.assertRaisesRegex(RuntimeError, "size"):
            self.check_inventory()

    def test_sha256(self):
        (self.folder / CLI).write_bytes(b"MZ" + b"x" * len(CLI))
        with self.assertRaisesRegex(RuntimeError, "hash mismatch"):
            self.check_inventory()

    def test_renamed(self):
        (self.folder / CLI).rename(self.folder / "renamed.exe")
        with self.assertRaises(FileNotFoundError):
            self.check_inventory()

    def test_extra_pe(self):
        asset = self.folder / "assets" / "icons" / "test.svg"
        asset.parent.mkdir(parents=True)
        asset.write_bytes(b"MZ" + bytes(128))
        with self.assertRaisesRegex(RuntimeError, "additional PE"):
            self.check_inventory()

    def test_no_flag(self):
        (self.folder / "portable.flag").rename(self.folder / "absent")
        with self.assertRaises(FileNotFoundError):
            self.check_inventory()

    def test_mutual_exclusion(self):
        with exclusive(PROGRAMS), self.assertRaisesRegex(RuntimeError, "already running"):
            with exclusive(PROGRAMS):
                self.fail("second controller allowed")

    def test_wrong_image(self):
        result = dict(ok=True, width=67, height=113, format="PNG", decoder="wic", fallback=False,
                      errorCode=0, exit=0)
        (self.folder / "smoke.json").write_text(json.dumps(result), encoding="utf-8")
        with self.assertRaisesRegex(RuntimeError, "viewer"):
            validate(self.folder, dict(case="smoke", program="viewer", suspended_only=False))


if __name__ == "__main__":
    unittest.main()

# Purpose: test source provenance and in-place release upgrades on tiny fixtures.
# Entry: python -B scripts/gates/test_release_build.py
# Scope: synthetic PE headers and project resources, no product execution.
# Thread: serial unittest runner.
# Ownership: all fixture paths reside in project-local temporary storage.
# Failure: refuse mixed, stale, extra or partial outputs.
import sys

sys.dont_write_bytecode = True

import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).absolute().parents[1]))
import package_release as pkg
import release_build as build


@unittest.skipUnless(os.name == "nt", "Windows release entry point")
class BuildInterpreterTests(unittest.TestCase):
    def probe(self, mode):
        # Run only the interpreter-selection assignments from the real entry point.
        # Never load the MSVC environment, run CMake or execute a product.
        command = r"""
$ErrorActionPreference = 'Stop'
$tokens = $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile(
    $env:COOP_TEST_ENTRY, [ref]$tokens, [ref]$errors)
if ($errors) { throw $errors[0] }
$real = $env:COOP_TEST_REAL
$aliasPath = Join-Path $env:LOCALAPPDATA 'Microsoft\WindowsApps\coop-test-no-launch.exe'
function Get-Command {
    param([string]$Name, [string]$CommandType, [switch]$All)
    if ($Name -eq 'coop-test-python.exe') {
        [pscustomobject]@{Source=$aliasPath; Path=$aliasPath}
        if ($env:COOP_TEST_MODE -ne 'alias-only') {
            [pscustomobject]@{Source=$real; Path=$real}
        }
    } else {
        Microsoft.PowerShell.Core\Get-Command @PSBoundParameters
    }
}
$PythonExe = if ($env:COOP_TEST_MODE -eq 'absolute') { $real } else { 'coop-test-python.exe' }
foreach ($statement in $ast.EndBlock.Statements) {
    if ($statement -is [Management.Automation.Language.AssignmentStatementAst] -and
        $statement.Left.Extent.Text -in '$env:COOP_PYTHON','$PythonExe') {
        . ([ScriptBlock]::Create($statement.Extent.Text))
    }
}
foreach ($value in $env:COOP_PYTHON, $PythonExe) {
    [BitConverter]::ToString([Text.Encoding]::UTF8.GetBytes($value)).Replace('-', '')
}
"""
        return subprocess.run(
            ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", command],
            env={**os.environ, "COOP_TEST_REAL": sys.executable, "COOP_TEST_MODE": mode,
                 "COOP_TEST_ENTRY": str(pkg.ROOT / "scripts/build_release.ps1")},
            capture_output=True, timeout=30,
        )

    def test_selects_one_python_for_environment_and_commands(self):
        for mode in ("path", "absolute"):
            with self.subTest(mode=mode):
                result = self.probe(mode)
                self.assertEqual(result.returncode, 0, result.stderr)
                expected = os.path.normcase(sys.executable)
                paths = [bytes.fromhex(line.decode("ascii")).decode("utf-8")
                         for line in result.stdout.splitlines()]
                self.assertEqual([os.path.normcase(p) for p in paths], [expected, expected])

    def test_store_alias_alone_is_rejected(self):
        result = self.probe("alias-only")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"Python", result.stderr)


class BuildTests(unittest.TestCase):
    def put(self, name, raw=b"fixture"):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(raw)
        return path

    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=pkg.ROOT / ".build/tmp")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.source = self.put("apps/main.cpp")
        self.enterContext(patch.object(pkg, "source_files", side_effect=lambda root: {
            "apps/main.cpp": pkg.Entry.read(self.source)}))
        self.enterContext(patch.object(build.verify_pe_imports, "audit", return_value=0))
        self.put("assets/brand/coop.ico", b"\0\0\1\0")
        for size in (64, 128):
            self.put(f"assets/brand/coop_brand_{size}.png",
                     b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR" + struct.pack(">IIBB", size, size, 8, 6))
        for name in ("tool-map", "manifest"):
            self.put(f"assets/icons/{name}.json", b"{}")
        self.put("resources/i18n/languages.manifest.json", b"{}")
        for locale in ("en", "zh", *"abcdefghijklmn"):
            for sub in ("hud", "locales"):
                self.put(f"resources/i18n/{sub}/{locale}.json", b"{}")
        self.data = self.put("bin/release/data/config.ini")
        self.start = int(time.time())
        self.build_id = build.source_hash(self.root) + "-" + "1" * 32
        for role, path in build.ORIGINS.items():
            self.put(path, self.image(role))

    def image(self, role):
        header = bytearray(512)
        header[:2] = b"MZ"
        struct.pack_into("<I", header, 60, 128)
        struct.pack_into("<4sHHI", header, 128, b"PE\0\0", 0x8664, 1,
                         0x12345678 if role == "shell" else self.start)
        payload = role.encode() + build.marker(self.build_id)
        struct.pack_into("<HH", header, 148, 240, 2)
        struct.pack_into("<H106xI", header, 152, 0x20b, 16)
        struct.pack_into("<II", header, 280, 0x1000, len(payload))
        struct.pack_into("<III", header, 404, 0x1000, len(payload), len(header))
        return header + payload

    def test_upgrade_and_check(self):
        for _ in range(2):
            build.assemble(self.root, self.build_id, self.start)
            build.verify(self.root)
        self.assertEqual(self.data.read_bytes(), b"fixture")
        self.assertEqual(len(list((self.root / "bin/release").glob("*.exe"))), 6)
        self.assertEqual((self.root / "bin/release/portable.flag").read_bytes(), b"")
        manifest = json.loads((self.root / build.FINGERPRINT).read_bytes())
        self.assertEqual(manifest["source_sha256"], self.build_id[:64])
        self.assertEqual(manifest["images"]["shell"]["pe_timestamp"], 0x12345678)
        self.assertEqual(len(json.loads((self.root / build.BASELINE).read_bytes())), 6)
        self.source.write_bytes(b"new source")
        with self.assertRaisesRegex(ValueError, "source"):
            build.verify(self.root)

    def test_reject_mixed_or_old_before_copy(self):
        host = self.root / build.ORIGINS["host"]
        host.write_bytes(self.image("host").replace(self.build_id.encode(), b"x" * len(self.build_id)))
        with self.assertRaisesRegex(ValueError, "identity"):
            build.assemble(self.root, self.build_id, self.start)
        old = self.image("host")
        struct.pack_into("<I", old, 136, self.start - 60)
        host.write_bytes(old)
        with self.assertRaisesRegex(ValueError, "timestamp"):
            build.assemble(self.root, self.build_id, self.start)
        self.assertFalse((self.root / build.BASELINE).exists())
        self.assertEqual(self.data.read_bytes(), b"fixture")

    def test_reject_post_build_changes(self):
        build.assemble(self.root, self.build_id, self.start)
        for name in ("bin/release/CoopTools.exe", build.ORIGINS["shell"], "bin/release/portable.flag",
                     "bin/release/resources/i18n/hud/zh.json", build.BASELINE, build.FINGERPRINT):
            path = self.root / name
            raw = path.read_bytes()
            path.write_bytes(raw + b"X")
            with self.subTest(name=name), self.assertRaises(ValueError):
                build.verify(self.root)
            path.write_bytes(raw)
        self.put("bin/release/extra.exe")
        with self.assertRaises(ValueError):
            build.verify(self.root)

    def test_changed_during_build(self):
        self.source.write_bytes(b"edited")
        with self.assertRaisesRegex(ValueError, "source"):
            build.assemble(self.root, self.build_id, self.start)
        self.assertFalse((self.root / "bin/release/CoopTools.exe").exists())

    def test_release_pair_and_public_model_index(self):
        build.assemble(self.root, self.build_id, self.start)
        src, base = self.root / build.CANDIDATE, self.root / build.BASELINE
        self.assertEqual(build.verify_pair(self.root, src, base), json.loads(base.read_bytes()))
        for a, b in ((src, self.root / "other.json"), (self.root / "legacy", base)):
            with self.assertRaises(ValueError):
                build.verify_pair(self.root, a, b)
        index = self.put("ocr-models.sha256")
        self.assertEqual(pkg.model_index(self.root), index)
        self.put(".agent_bus/ocr-models.sha256")
        self.assertEqual(pkg.model_index(self.root), index)

    def test_rollback_on_verification_failure(self):
        build.assemble(self.root, self.build_id, self.start)
        host = self.root / "bin/release/CoopTools.exe"
        old = host.read_bytes()
        previous = (self.root / build.BASELINE).read_bytes()
        self.put(build.ORIGINS["host"], self.image("host") + b"relinked")
        with patch.object(build, "verify", side_effect=ValueError("interrupted")), self.assertRaises(ValueError):
            build.assemble(self.root, self.build_id, self.start)
        self.assertEqual(host.read_bytes(), old)
        self.assertEqual((self.root / build.BASELINE).read_bytes(), previous)
        self.assertEqual(self.data.read_bytes(), b"fixture")

    def test_plan_and_preview_round_trip(self):
        for name in pkg.DOCS:
            self.put(name)
        ref = "third_party/notices/" + pkg.digest(b"license") + ".txt"
        self.put(ref, b"license")
        self.put("THIRD_PARTY_NOTICES.txt", ref.encode())
        rows, doc = [], [ref]
        for i in range(8):
            name = f"fixture{i}.onnx"
            sha = pkg.Entry.read(self.put(".build/ocr-models/" + name, bytes([i]))).sha256
            rows.append(f"{sha}  {name}")
            doc.append(f"[{name}] {sha}")
        self.put("OCR_MODELS.md", "\n".join(doc).encode())
        index = self.put("ocr-models.sha256", "\n".join(rows).encode())
        source = {"apps/main.cpp": pkg.Entry.read(self.source), pkg.MODEL_INDEX: pkg.Entry.read(index)}
        with patch.object(pkg, "source_files", return_value=source):
            build.assemble(self.root, self.build_id, self.start)
            release = pkg.plan(self.root)
        self.assertFalse((self.root / "dist").exists())
        self.assertEqual(len(release.packages[pkg.ADDON]), 10)
        self.assertTrue(set(pkg.DOCS) <= release.packages[pkg.PORTABLE].keys())
        self.assertFalse(any(".agent_bus" in name or name.startswith("data/")
                             for package in release.packages.values() for name in package))
        folder = self.root / "preview"
        folder.mkdir()
        pkg.stage(folder, pkg.preview_packages(release))
        with self.assertRaisesRegex(ValueError, "unexpected release files"):
            pkg.verify(folder, release.packages)


if __name__ == "__main__":
    unittest.main()

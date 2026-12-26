# Purpose: fail-closed tests using tiny locally generated inputs only.
# Entry: py -3 -B scripts/gates/test_package_release.py
# Scope: input selection, evidence, ZIP readback and checksum failures.
# Thread: sequential unittest runner.
# Ownership: temporary fixture trees under .build/relux only.
# Failure: no release command, no product execution, no live inputs.
import json
import stat
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).absolute().parents[1]))
import package_release as pkg


class ReleaseTests(unittest.TestCase):
    def setUp(self):
        base = pkg.checked(pkg.ROOT, ".build", True) / "relux"
        base.mkdir(exist_ok=True)
        pkg.inspect(base, True)
        temp = tempfile.TemporaryDirectory(dir=base)
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def put(self, name, raw=b"tiny fixture"):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(raw)
        return pkg.Entry.read(path)

    def test_unsafe_names(self):
        for bad in ("../x", "/x", "a//b", "a/./b", "a/../b", "x.", "x ", "CON.txt", "NUL", "x:ads",
                    "C:/a", "C:a", r"\\server\path", r"a\b", "x\0z", "a\nb", "bad*"):
            with self.subTest(name=bad), self.assertRaises(ValueError):
                pkg.name_ok(bad)

    def test_case_and_prefix_conflicts(self):
        for names in (("A", "a"), ("a/b", "A/c"), ("a/b", "a"), ("a/b", "A")):
            with self.assertRaises(ValueError):
                pkg.inventory(dict.fromkeys(names))

    def test_links(self):
        item = self.put("x")
        other = self.root / "y"
        other.hardlink_to(item.path)
        with self.assertRaises(ValueError):
            pkg.checked(self.root, "x")
        redirected = SimpleNamespace(st_file_attributes=stat.FILE_ATTRIBUTE_REPARSE_POINT, st_mode=stat.S_IFDIR)
        with patch.object(Path, "lstat", return_value=redirected), self.assertRaises(ValueError):
            pkg.inspect(self.root, True)

    def test_strict_json(self):
        for raw in (b'{"a":true,"a":false}', b'{"v":NaN}'):
            with self.assertRaises(ValueError):
                pkg.parse(raw)

    def test_model_inventory(self):
        rows = []
        for i in range(8):
            item = self.put(f".build/ocr-models/x{i}.onnx", bytes([i]))
            rows.append(f"{item.sha256.upper()}  x{i}.onnx")
        index = self.put("index", "\n".join(rows).encode())
        self.put(".build/ocr-models/x1.onnx.err")
        self.assertEqual(len(pkg.models(self.root, self.root, index)), 8)
        self.put(".build/ocr-models/x1.onnx", b"changed")
        with self.assertRaises(ValueError):
            pkg.models(self.root, self.root, index)
        with self.assertRaises(ValueError):
            pkg.models(self.root, self.root, self.put("bad", index.content() + b"\n" + rows[0].encode()))

    def test_notices(self):
        for name in pkg.DOCS:
            self.put(name)
        ref = "third_party/notices/" + pkg.digest(b"license") + ".txt"
        self.put(ref, b"license")
        self.put("OCR_MODELS.md", ("[license](" + ref + ")").encode())
        self.put("THIRD_PARTY_NOTICES.txt", ref.encode())
        self.assertEqual(set(pkg.licenses(self.root)[1]), {ref, "OCR_MODELS.md"})
        self.put(ref, b"corrupted")
        with self.assertRaises(ValueError):
            pkg.licenses(self.root)

    def candidate(self):
        files = {name: self.put("candidate/" + name, b"MZ" + role.encode()) for role, name in pkg.PRODUCTS.items()}
        rows = [entry.identity() for entry in files.values()]
        base = self.put("baseline.json", json.dumps(rows).encode())
        folder = self.root / "candidate"
        return SimpleNamespace(root=self.root, candidate=folder, baseline=base, packages={pkg.PORTABLE: files})

    def test_candidate(self):
        release = self.candidate()
        self.assertEqual(pkg.products(release.candidate, release.baseline), release.packages[pkg.PORTABLE])
        self.put("candidate/CoopTools.exe", b"MZxxxx")
        with self.assertRaisesRegex(ValueError, "baseline mismatch"):
            pkg.products(release.candidate, release.baseline)
        self.put("candidate/probe.exe")
        with self.assertRaisesRegex(ValueError, "unexpected candidate"):
            pkg.products(release.candidate, release.baseline)

    def test_reject_partial_soak(self):
        release = self.candidate()
        for value in (False, 1, "true", None):
            record = dict(mode="full", status="passed", release_pass=value)
            with self.assertRaises(ValueError):
                pkg.check_soak_record(release, record, "full")
        with self.assertRaises(ValueError):
            pkg.check_soak_record(release, dict(mode="self-test"), "full")

    def test_mismatched_soak(self):
        release = self.candidate()
        record = dict(candidate=str(release.candidate), baseline=release.baseline.identity(),
                      mode="full", status="passed", release_pass=True, errors=[], dumps=[], files={"probe": {}})
        for role, name in pkg.PRODUCTS.items():
            item = release.packages[pkg.PORTABLE][name]
            record["files"][role] = dict(source=str(item.path), **item.identity())
        record["files"]["shell"]["sha256"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "soak PE mismatch"):
            pkg.check_soak_record(release, record, "full")

    def test_missing_or_bad_gate(self):
        release = self.candidate()
        release.hashes = {"fixture": "tiny"}
        receipt = dict(packages=release.hashes, baseline_sha256=release.baseline.sha256, gates={})
        with self.assertRaisesRegex(ValueError, "missing gates"):
            pkg.check_gates(release, receipt, [])
        receipt["gates"] = dict.fromkeys(pkg.GATES, dict(status="passed", exit_code=False))
        with self.assertRaisesRegex(ValueError, "missing gates"):
            pkg.check_gates(release, receipt, ["extra"])
        with self.assertRaisesRegex(ValueError, "failed gate"):
            pkg.check_gates(release, receipt, [])
        with self.assertRaises(ValueError):
            pkg.evidence_file(self.root, ".build/../secret.json")

    @unittest.skipUnless(sys.platform == "win32", "Windows presentation witness")
    def test_picker_capture_requires_canvas_and_visible_fence(self):
        sys.path.insert(0, str(pkg.ROOT / "tests/stability_soak"))
        self.addCleanup(sys.path.pop, 0)
        from test_picker_present import Presentation
        import picker_present as pp
        fixture = Presentation()
        fixture.setUp()
        header = fixture.header.copy()
        header[5] = 1
        for index, theme in enumerate(pp.THEMES[1:], 1):
            header[-1] = index
            frame = fixture.canvas(theme)
            png = fixture.png(frame)
            proof, _ = pp.parse(pp.HEADER.pack(*header) + frame.tobytes(), fixture.witness,
                                12, 12, 44, 55, 66, 1, fixture.start, fixture.end,
                                theme, (96, 284, 348))
            row = dict(pid=12, hwnd=55, wda=17, visible=True, foreground=55, dpi=96,
                       source=pp.SOURCE, canvas_source=pp.CANVAS_SOURCE, start_qpc=pp.HZ,
                       submission=proof, ms=35, point=[96, 96], copied="#2385C1")
            host = dict(image="CoopTools.exe", pid=12, creation=44, exit_code=0, running=False)
            group = dict(scenes={"picker": row}, processes=[host],
                         target=dict(hwnd=66, rgb="#2385C1", point=[96, 96]))
            report = dict(qpc_hz=pp.HZ, themes={theme: group})
            pkg.check_picker_capture(report, theme, png)
            for field, bad in dict(wda=0, dpi=144, ms=1, visible=False, foreground=0,
                                   copied="#FFFFFF", source="EndDraw", start_qpc=pp.HZ + 1,
                                   canvas_source="desktop", pid=13, hwnd=56,
                                   submission=dict(proof, generation=2)).items():
                with self.subTest(theme=theme, field=field), patch.dict(row, {field: bad}):
                    with self.assertRaises((RuntimeError, ValueError)):
                        pkg.check_picker_capture(report, theme, png)
            with self.assertRaises((RuntimeError, ValueError)):
                pkg.check_picker_capture(report, theme, png[:-1])
            late, _ = pp.parse(pp.HEADER.pack(*header) + frame.tobytes(), fixture.witness,
                               12, 12, 44, 55, 66, 1, fixture.start, fixture.end + 1,
                               theme, (96, 284, 348))
            with patch.dict(row, submission=late, ms=35.000001):
                with self.assertRaisesRegex(ValueError, "late or inconsistent"):
                    pkg.check_picker_capture(report, theme, png)

    def test_tiny_stage(self):
        packages = {"sample.zip": {"说明.txt": self.put("text"), "folder/zero": pkg.Entry(None, 0, pkg.digest(b""))}}
        folder = self.root / "scratch"
        folder.mkdir()
        pkg.stage(folder, packages)
        pkg.verify(folder, packages)
        with self.assertRaises(ValueError):
            pkg.stage(folder, packages)
        (folder / pkg.SUMS).write_bytes(b"incorrect")
        with self.assertRaisesRegex(ValueError, "SHA256SUMS"):
            pkg.verify(folder, packages)

    def test_zip_corruption(self):
        entries = {"a": self.put("fixture")}
        path = self.root / "test.zip"
        pkg.write_zip(path, entries)
        with self.assertRaises(FileExistsError):
            pkg.write_zip(path, entries)
        with self.assertRaisesRegex(ValueError, "integrity mismatch"):
            pkg.check_zip(path, {"a": self.put("other", b"same length!")})
        with zipfile.ZipFile(path, "a") as archive:
            archive.writestr("../unexpected", b"")
        with self.assertRaisesRegex(ValueError, "inventory"):
            pkg.check_zip(path, entries)
        path.write_bytes(path.read_bytes()[:16])
        with self.assertRaises(zipfile.BadZipFile):
            pkg.check_zip(path, entries)

    def test_changed_input(self):
        item = self.put("item")
        item.path.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "input changed"):
            item.content()

    def test_preview_is_distinct_and_keeps_gate(self):
        release = self.candidate()
        release.packages.update({pkg.ADDON: {}, pkg.SOURCE: {}})
        preview = pkg.preview_packages(release)
        self.assertEqual(len(preview), 3)
        self.assertTrue(all("UNOFFICIAL-PREVIEW" in k for k in preview))
        self.assertFalse(set(preview) & release.packages.keys())
        for action in ("--publish", "--verify"):
            with patch.object(sys, "argv", ["package_release.py", action]), self.assertRaises(SystemExit) as raised:
                pkg.main()
            self.assertEqual(raised.exception.code, 2)
        self.assertFalse((self.root / "dist").exists())

    def test_numbered_candidate_retired(self):
        self.put(".build/verification build 26/portable.flag", b"")
        self.put(".build/integrated/baseline-26.json", b"[]")
        with self.assertRaisesRegex(ValueError, "retired"):
            pkg.plan(self.root, "26")

    def test_no_private_archive_paths(self):
        for name in (".agent_bus/log.md", "data/user.txt", "assets/old.exe", "scripts/__pycache__/stale.pyc",
                     ".cargo/credentials.toml", "apps/.cargo/config.toml", "ui_host/gpui_shell/.cargo/extra.toml",
                     "ui_host/gpui_shell/.Cargo/config.toml", "scripts/.private/example.py", "scripts/token.toml"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                pkg.check_contents({pkg.SOURCE: {name: self.put("bad")}})

    def source_tree(self):
        for folder in pkg.SOURCE_DIRS:
            self.put(folder + "/fixture.cpp")
        for name in (*pkg.ROOT_SOURCE, "resources/i18n/README.md", "resources/i18n/verify.py",
                     "resources/i18n/test_verify.py", "ui_host/gpui_shell/Cargo.lock", "ui_host/gpui_shell/Cargo.toml",
                     "ui_host/gpui_shell/patches/gpui-pre-windows/frames.patch", "scripts/package_release.py",
                     "scripts/gates/test_package_release.py", "scripts/run_chaos_soak.py", "scripts/build_release.ps1",
                     "scripts/build_gpui.ps1", "scripts/release_build.py", "scripts/gates/test_release_build.py"):
            self.put(name)
        configs = (".cargo/config.toml", "ui_host/gpui_shell/.cargo/config.toml")
        for name in configs:
            self.put(name, b'[target.x86_64-pc-windows-msvc]\nrustflags = ["-C", "target-feature=+crt-static"]\n')
        return configs

    def test_source_restores_cargo_policy(self):
        from release_build import build_inputs
        configs = self.source_tree()
        self.put(".cargo/credentials.toml")
        source = pkg.source_files(self.root)
        self.assertEqual({key for key in source if ".cargo/" in key}, set(configs))
        pkg.check_contents({pkg.SOURCE: source})
        archive = self.root / pkg.SOURCE
        pkg.write_zip(archive, source)
        pkg.check_zip(archive, source)
        extracted = self.root / "extracted"
        with zipfile.ZipFile(archive) as zipped:
            zipped.extractall(extracted)
        self.assertEqual(pkg.inventory(pkg.source_files(extracted)), pkg.inventory(source))
        self.assertEqual(pkg.inventory(build_inputs(extracted)), pkg.inventory(build_inputs(self.root)))
        for name in configs:
            for package in (pkg.PORTABLE, pkg.ADDON):
                with self.subTest(name=name, package=package), self.assertRaises(ValueError):
                    pkg.check_contents({package: {name: source[name]}})

    def test_source_rejects_private_paths_and_modified_cargo_policy(self):
        configs = self.source_tree()
        for name in ("ui_host/gpui_shell/.cargo/credentials.toml", "ui_host/gpui_shell/.cargo/other.toml",
                     "apps/.cargo/config.toml", "scripts/.private/tiny.py", "scripts/secret.toml"):
            item = self.put(name)
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "private path"):
                pkg.source_files(self.root)
            item.path.unlink()
        for name in configs:
            path = self.root / name
            raw = path.read_bytes()
            path.unlink()
            with self.subTest(name=name), self.assertRaises((FileNotFoundError, ValueError)):
                pkg.source_files(self.root)
            path.write_bytes(raw + b'[env]\nPRIVATE = "do not ship"\n')
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "Cargo"):
                pkg.source_files(self.root)
            path.write_bytes(raw)


if __name__ == "__main__":
    unittest.main()

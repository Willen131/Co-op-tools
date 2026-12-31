# Purpose: fail-closed tests using tiny locally generated inputs only.
# Entry: py -3 -B scripts/gates/test_package_release.py
# Scope: input selection, evidence, ZIP readback and checksum failures.
# Thread: sequential unittest runner.
# Ownership: temporary fixture trees under .build/relux only.
# Failure: no release command, no product execution, no live inputs.
import json
import stat
import subprocess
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

    def release_gate_fixture(self):
        # Isolated offline fixtures, never controller/production receipts. All
        # paths, SHA256, baseline and other gates satisfy the real check_gates.
        release = self.candidate()
        release.hashes = {"fixture.zip": pkg.digest(b"fixture inventory")}
        receipt = dict(baseline_sha256=release.baseline.sha256, packages=release.hashes,
                       session="unit-fixture", gates={})
        def gate(name, raw, path=None, **extra):
            path = path or ".build/" + name + ".log"
            item = self.put(path, raw)
            receipt["gates"][name] = dict(path=path, sha256=item.sha256, status="passed", exit_code=0, **extra)
        uid = "abcd1234-abcd-1234-abcd-123456789abc"
        desktop = "CoopSoak-{01234567-89AB-CDEF-0123-456789ABCDEF}"
        report_path = ".build/wu02/" + uid + "/report.json"
        controller_path = ".build/wu02/native/" + desktop + ".log"
        controller = (f"WU02 {self.root / report_path.rsplit('/',1)[0]}\n"
                      "cleanup role=controller job_drained=1 default_desktop=1 clipboard_ok=1 snapshot=none receipt=clear recovery=verified-empty\n"
                      "cleanup role=supervisor job_drained=1 default_desktop=1 clipboard_ok=1 snapshot=none receipt=controller-only recovery=untouched\n")
        outer = f"Controller output: {controller_path}\nWU02 supervisor exit 0\n"
        controller_entry = self.put(controller_path,controller.encode())
        gate("ux-capture",json.dumps(dict(id=uid,desktop=desktop,mode="live",state="captured",
                                          candidate=str(release.candidate),baseline=pkg.parse(release.baseline.content()),
                                          baseline_path=str(release.baseline.path))).encode(),report_path)
        gate("wu02-supervisor",outer.encode(),controller=dict(path=controller_path,sha256=controller_entry.sha256))
        logs = {
            "supervisor": b"Controller output: .build/u4soak/runner/unit-fixture.log\nST-01 supervisor exit 0\n",
            "architecture": b"architecture: 0 violation(s)\n",
            "ux": b"Scanned 20 source files and 16 locales, 0 findings\n",
            "i18n": b"PASS 16 x 42 leaves\n", "map": b"map current (20 files)\n",
            "pe-imports": ("PE images checked=6 failed=0\n" + "".join(
                f"PASS {name}: verified\n" for name in pkg.PRODUCTS.values())).encode(),
        }
        for name,raw in logs.items():
            gate(name, raw)
        attachment_path = ".build/review.txt"
        attachment = self.put(attachment_path, b"offline test fixture")
        for name in ("acceptance", "license"):
            gate(name, json.dumps(dict(gate=name, status="passed", findings=[],
                                      baseline_sha256=release.baseline.sha256,
                                      evidence=[dict(path=attachment_path, sha256=attachment.sha256)])).encode())
        return release, receipt, gate, controller, outer

    def test_ctest_gate_rejects_skipped_and_incomplete_receipts(self):
        release, receipt, gate, _, _ = self.release_gate_fixture()
        first = " 1/2 Test  #1: foundation_tests ...................   Passed    0.20 sec\n"
        second = " 2/2 Test  #2: platform_win_tests .................   Passed    0.18 sec\n"
        summary = "\n100% tests passed, 0 tests failed out of 2\n\nTotal Test time (real) = 0.38 sec\n"
        complete = first + second + summary
        malformed = {
            "skipped": first + second.replace("   Passed", "***Skipped") + summary,
            "skip-tail": complete + "The following tests did not run:\n  2 - platform_win_tests (Skipped)\n",
            "not-run": first + second.replace("Passed", "Not Run") + summary,
            "not-run-list": complete + "The following tests did not run:\n  2 - platform_win_tests\n",
            "failed-row": first + second.replace("Passed", "***Failed") + summary,
            "missing-row": first + summary,
            "summary-only": summary,
            "duplicate-result": first + first + summary,
            "wrong-total": first + second.replace("2/2", "2/3") + summary,
            "duplicate-test-id": first + second.replace("#2:", "#1:") + summary,
            "filtered-test-id": first + second.replace("#2:", "#3:") + summary,
            "multiple-summaries": complete + summary,
            "no-tests": "No tests were found!!!\n" + summary.replace("out of 2", "out of 0"),
        }
        with patch.object(pkg, "capture"):
            gate("ctest", complete.encode())
            pkg.check_gates(release, receipt, [])
            # Completion order can differ in a parallel CTest run.
            gate("ctest", (first.replace("#1:", "#2:") + second.replace("#2:", "#1:") + summary).encode())
            pkg.check_gates(release, receipt, [])
            for case, text in malformed.items():
                gate("ctest", text.encode())
                with self.subTest(case=case), self.assertRaisesRegex(ValueError, "ctest"):
                    pkg.check_gates(release, receipt, [])


    def test_release_requires_same_wu02_supervisor_and_recovery_receipt(self):
        release,receipt,gate,controller,outer = self.release_gate_fixture()
        gate("ctest",b"1/1 Test #1: foundation_tests .... Passed 0.10 sec\n100% tests passed, 0 tests failed out of 1\n")
        gates = receipt['gates']
        good = gates['wu02-supervisor']
        controller_path = good['controller']['path']
        def outer_gate(raw, proof=None):
            gate('wu02-supervisor',raw.encode(),controller=good['controller'] if proof is None else proof)
        with patch.object(pkg,'capture'):
            # All other gates are independently valid. Missing outer success
            # must not be accepted on the strength of a captured report alone.
            del gates['wu02-supervisor']
            with self.subTest(case='missing'),self.assertRaisesRegex(ValueError,'wu02-supervisor'):
                pkg.check_gates(release,receipt,[])
            gates['wu02-supervisor'] = good
            with self.subTest(case='valid'):
                pkg.check_gates(release,receipt,[])
            for case,raw in dict(exit_nonzero=outer.replace('exit 0','exit 1'),
                                 unrelated_desktop=outer.replace('01234567','12345678'),
                                 trailing_failure=outer+'outer failure\n',missing_marker='WU02 supervisor exit 0\n',
                                 duplicate_marker=outer+outer).items():
                outer_gate(raw)
                with self.subTest(case=case),self.assertRaisesRegex(ValueError,'wu02-supervisor'):
                    pkg.check_gates(release,receipt,[])
            for case,raw in dict(wrong_run=controller.replace('abcd1234','dcba4321'),
                                 failed_job=controller.replace('job_drained=1','job_drained=0',1),
                                 failed_desktop=controller.replace('default_desktop=1','default_desktop=0',1),
                                 failed_clipboard=controller.replace('clipboard_ok=1','clipboard_ok=0',1),
                                 dirty_receipt=controller.replace('receipt=clear recovery=verified-empty','receipt=invalid recovery=failed-preserved'),
                                 missing_controller='\n'.join(line for line in controller.splitlines() if 'role=controller' not in line),
                                 missing_supervisor='\n'.join(line for line in controller.splitlines() if 'role=supervisor' not in line),
                                 duplicate_recovery=controller+controller).items():
                # The damaged log is actually present with the claimed fresh
                # SHA. Its semantics, not just its digest, must be rejected.
                entry = self.put(controller_path,raw.encode())
                outer_gate(outer,dict(path=controller_path,sha256=entry.sha256))
                with self.subTest(case=case),self.assertRaisesRegex(ValueError,'wu02-supervisor'):
                    pkg.check_gates(release,receipt,[])
            self.put(controller_path,controller.encode())
            for proof in ({},dict(path=controller_path,sha256='0'*64),
                          dict(path=controller_path.replace('01234567','12345678'),sha256=good['controller']['sha256'])):
                outer_gate(outer,proof)
                with self.subTest(proof=proof),self.assertRaisesRegex(ValueError,'wu02-supervisor'):
                    pkg.check_gates(release,receipt,[])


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

    def _single_ux_capture_fixture(self, native=False):
        # Build offline test data only, including the existing real picker
        # witness model. No supplied report is a production capture receipt.
        from io import BytesIO
        from PIL import Image, ImageDraw
        import numpy as np
        for checks in (pkg.ROOT / "tests/stability_soak", pkg.ROOT / "tests/ux_capture"):
            if str(checks) not in sys.path:
                sys.path.insert(0, str(checks))
                self.addCleanup(sys.path.remove, str(checks))
        import capture as live_capture
        import fixtures
        import picker_present as pp
        from test_picker_capture import sample
        from session import theme_pixels
        release = self.candidate()
        themes = {"clay-light": "#c96442", "clay-dark": "#db8566",
                  "blue-light": "#0067c0", "blue-dark": "#60b8f0"}
        report = dict(mode="live", state="captured", gaps=[], limits_exceeded=[],
                      candidate=str(release.candidate), baseline=pkg.parse(release.baseline.content()),
                      baseline_path=str(release.baseline.path), themes={}, qpc_hz=pp.HZ)
        w, h = 1120, 740
        selection = (w//4, h//4, 3*w//4, 3*h//5)
        def png(frame):
            with BytesIO() as stream:
                frame.save(stream, format="PNG")
                return stream.getvalue()
        def overlay(base, accent, box):
            frame = Image.blend(base, Image.new("RGB", base.size, "#151412"), .36)
            frame.paste(base.crop(box), box[:2])
            draw = ImageDraw.Draw(frame)
            draw.rectangle(box, outline=accent, width=2)
            for x in (box[0], box[2]):
                for y in (box[1], box[3]):
                    draw.ellipse((x-4,y-4,x+4,y+4), fill="white", outline=accent)
            return frame
        def home_image(theme,accent,dpi,origin):
            # The real selected-home sidebar marker and tinted row, modeled in
            # client DIPs then scaled into the composed native-window pixels.
            dark = theme.endswith('dark')
            shade = 25 if dark else 240
            tint = round(shade*.94+255*.06) if dark else round(shade*.95)
            client = Image.new('RGB',(320,400),(shade,)*3)
            draw = ImageDraw.Draw(client)
            draw.rectangle((12,64,14,79),fill=accent)
            draw.rectangle((170,53,205,91),fill=(tint,)*3)
            # Independent first-content oracle requires real strokes in the
            # body; even a perfect sidebar alone cannot certify first frame.
            for y in (110,150,190,230,270):
                draw.text((238,y),"Read  change",fill="black" if not dark else "white")
            client = client.resize((320*dpi//96,400*dpi//96),Image.Resampling.NEAREST)
            outer = Image.new('RGB',(client.width+origin[0]+8,client.height+origin[1]+8),'#888888')
            outer.paste(client,origin)
            proof = theme_pixels(np.asarray(outer)[:,:,::-1],theme,dpi,origin)
            self.assertEqual(proof,dict(matches=True,route='home',home_band_y=72))
            return png(outer),outer.size,proof
        small = Image.new("RGB", (160,96), "white")
        ImageDraw.Draw(small).text((12,20), "offline scene fixture", fill="black")
        normal_png = png(small)
        variants = {}
        run = live_capture.Run(self.root,report)
        gpui = {"home","search-empty","search-results","ocr-loading","ocr-text","ocr-empty","clipboard"}
        settled = {"home":.45,"search-empty":.24,"search-results":.45,"clipboard":.24,"recorder":.24,
                   "f3":.24,"f3-toolbar":.24,"f1":.24,"f1-hover":.60,"f1-secondary":.30,"toast":.26,"region":.24}
        for index, (theme, accent) in enumerate(themes.items(), 1):
            sample(run,index,theme,bridge_pid=1000+index,shell_pid=110+index) if native else sample(run,index,theme)
            group = report["themes"][theme]
            records = group["scenes"]
            host = group["processes"][0]["pid"]
            shell = host + 100
            group["processes"].append(dict(pid=shell, creation=100+index, image=fixtures.SHELL,
                                           running=False, exit_code=0))
            base = Image.new("RGB", (w,h))
            draw = ImageDraw.Draw(base)
            colors = ("#2385c1", "#eeb359", "#368f79", "#af475d", "#ecece6", "#343a54")
            for n,x in enumerate(range(0,w,80)):
                draw.rectangle((x,0,x+79,h), fill=colors[(n+index)%len(colors)])
            frame = overlay(base, accent, selection)
            variants[theme] = dict(blank=png(Image.new("RGB",(w,h),"orange")), stale=png(base),
                dim_only=png(Image.blend(base, Image.new("RGB", base.size, "#151412"), .36)),
                wrong_selection=png(overlay(base,accent,(w//8,h//8,w//2,h//2))),
                wrong_theme=png(overlay(base,"#13f510",selection)))
            def file_proof(name, raw):
                entry = self.put(theme + "/" + name + ".png",raw)
                return dict(name=entry.path.name, sha256=entry.sha256)
            start = index * pp.HZ
            for n,name in enumerate(fixtures.SCENES,1):
                if name == "picker":
                    continue
                rect = [0,0,w,h] if name == "region" else [12,24,172,120]
                pid = shell if name in gpui else host
                hwnd = {"search-empty":22,"search-results":22,"ocr-loading":23,"ocr-text":23,"ocr-empty":24,
                        "f1":25,"f1-hover":25,"f1-secondary":25,"region":5,"toast":88}.get(name,200+n)
                focused = name == "home" or name.startswith(("search-","ocr-","f1")) or name == "region"
                raw = png(frame) if name == "region" else normal_png
                dpi = 96
                if name == 'home':
                    dpi = 120 if theme.endswith('dark') else 96
                    origin = (8,12)
                    raw,(fw,fh),home_proof = home_image(theme,accent,dpi,origin)
                    rect = [12,24,12+fw,24+fh]
                rec = dict(scene=name, action="fixture", source="screen SRCCOPY|CAPTUREBLT", wda=0, visible=True,
                           matched=True, content_seen=True, focus_seen=focused, samples=1, rect=rect, first_rect=rect,
                           hwnd=hwnd, matched_hwnd=hwnd, pid=pid, matched_pid=pid, dpi=dpi,
                           layer="GPUI" if name in gpui else "native", foreground=hwnd if focused else 77,
                           start_qpc=start, matched_qpc=start+1, first_qpc=start+pp.HZ//100,
                           ms=(pp.HZ//100)*1000/pp.HZ)
                if name == "toast":
                    rec.update(records[name])
                    rec['matched_qpc'] = rec['first_qpc']-1
                if name in settled:
                    rec.update(settled_qpc=rec['first_qpc']+round(settled[name]*pp.HZ),
                               **{"file-first":file_proof(name+"-first",raw)})
                rec['file'] = file_proof(name,raw)
                records[name] = rec
                if name=='home':
                    rec.update(client_offset=list(origin),theme_pixels=home_proof)
            opening = records["ocr-loading"]
            completion = opening["first_qpc"]+pp.HZ//10
            opening.update(before_result=True,job_completed_qpc=completion,ack_qpc=start+2)
            result = records["ocr-text"]
            result.update(result_verified=True,job_completed_qpc=completion,request_qpc=start,
                          watch_error=None,first_qpc=completion+pp.HZ//100,
                          matched_qpc=completion,ms=(completion+pp.HZ//100-start)*1000/pp.HZ,
                          completion_to_frame_ms=(pp.HZ//100)*1000/pp.HZ)
            result = records["ocr-empty"]
            blank_open = dict(result,ack_qpc=start+2,job_completed_qpc=completion)
            result.update(opening=blank_open,result_verified=True,job_completed_qpc=completion,
                          request_qpc=start,watch_error=None,first_qpc=completion+pp.HZ//100,
                          matched_qpc=completion,ms=(completion+pp.HZ//100-start)*1000/pp.HZ,
                          completion_to_frame_ms=(pp.HZ//100)*1000/pp.HZ,
                          **{"file-final":file_proof("ocr-empty-final", normal_png)})
            del result['file']
            rec = records["region"]
            rec.update(action=["Summon",12,"region"], settled_content_seen=True,selection=list(selection),
                       dismissed=True,ack_qpc=start+1,drag_qpc=start+2,
                       **{"file-base":file_proof("region-base",png(base))})
        samples = [r for group in report["themes"].values() for r in group["scenes"].values()]
        report['stats'] = fixtures.summarize(samples)
        report['picker_submissions'] = pp.summary([r['submission'] for r in samples if r['scene']=='picker'])
        return release, report, variants, normal_png

    def cold_entry_fixture(self, theme, phase, home, hz, entry_qpc):
        # The literal application wire format, replayed against separate process identity.
        from gates import cold_start
        shell=next(p for p in phase["processes"] if p["image"]=="CoopTools_GpuiShell.exe")
        name=f"gpui-entry-{shell['pid']}.txt"
        payload=(f"pid={shell['pid']}\ncreation_100ns={shell['creation']}\n"
                 f"entry_qpc={entry_qpc}\nqpc_frequency={hz}\n").encode("ascii")
        stage=self.root/theme/"portable-cold"
        self.put(f"{theme}/portable-cold/{name}",payload)
        return cold_start.build(stage,shell["pid"],shell["creation"],home["start_qpc"],home["first_qpc"],hz)

    def separated_ux_fixture(self):
        # New protocol's offline fixture: two independent staged candidates and
        # two retained process cohorts. No real process, desktop or hook runs.
        from io import BytesIO
        from PIL import Image
        release,report,variants,normal_png = self._single_ux_capture_fixture(native=True)
        import picker_present as pp
        from test_wu02_physical_input import synthetic_receipt
        from input_guard import Wu02UnicodeBatch,WU02_UNICODE
        from session import KEYS,BINDINGS,PHYSICAL_ACTIONS
        from fixtures import CAPTURE_PROTOCOL,summarize
        report["capture_protocol"] = CAPTURE_PROTOCOL
        observer_events=[]
        bridge_path = ".build/wu02/native/coop_physical_verifier.exe"
        bridge = self.put(bridge_path,b"MZ dedicated native test fixture")
        for index,(theme,group) in enumerate(report["themes"].items(),1):
            # All six stage bytes match the actual offline candidate, not just
            # a report summary. Independent directories never share hardlinks.
            for stage in ("portable-cold","portable"):
                for name,entry in release.packages[pkg.PORTABLE].items():
                    self.put(f"{theme}/{stage}/{name}",entry.content())
            home = group["scenes"]["home"]
            t = index*pp.HZ
            cold_start = t-8*pp.HZ//10
            # Fresh-copy loader delay is visible; the application clock still starts at entry.
            loader = 7*pp.HZ//10 if index>1 else 0
            launch = cold_start-loader
            entry_qpc = cold_start+pp.HZ//500
            cold_complete = cold_start+5*pp.HZ//10
            warm_start = cold_start+6*pp.HZ//10
            warm_ready = cold_start+7*pp.HZ//10
            cold_host,cold_shell,bridge_pid = 2000+index,3000+index,1000+index
            epoch = 116444736000000000
            wall = 1700000000000000000+index*10**9
            cold_processes = [
                dict(pid=pid,image=image,creation=epoch+(wall+offset)//100,running=False,
                     exit_code=0,exit_hex="0x00000000",exit_time_ns=wall+500000000)
                for pid,image,offset in ((cold_host,"CoopTools.exe",1000),(cold_shell,"CoopTools_GpuiShell.exe",2000))]
            for name in ("home-first.png","home.png"):
                old = self.root/theme/name
                self.put(f"{theme}/cold-home/{name}",old.read_bytes())
                old.unlink()
            target_raw = BytesIO()
            Image.new("RGB",(1120,740),"#2385C1").save(target_raw,format="PNG")
            target = self.put(f"{theme}/cold-home/target.png",target_raw.getvalue())
            home.update(action=["CoopTools.exe"],pid=cold_shell,matched_pid=cold_shell,
                        start_qpc=launch,matched_qpc=entry_qpc+1,
                        first_qpc=cold_start+pp.HZ//100,
                        settled_qpc=cold_start+pp.HZ//100+45*pp.HZ//100,
                        ms=(loader+pp.HZ//100)*1000/pp.HZ)
            cold_steps = dict(clipboard=True,shutdown=True,job_drained=True,targets=True,stage_final=True,guard_final=True)
            cold_steps.update({f"process_{row['pid']}":True for row in cold_processes})
            group["cold_home"] = dict(stage="portable-cold",stage_verified_qpc=launch-10,
                launch_qpc=launch,launch_unix_ns=wall-loader*10**9//pp.HZ,host_pid=cold_host,shell_pid=cold_shell,
                processes=cold_processes,cleanup_steps=cold_steps,cleanup=True,
                completed_qpc=cold_complete,completed_unix_ns=wall+600000000,
                target=dict(scene="target",hwnd=500+index,pid=9,anchor=600+index,
                            anchor_rect=[1072,692,1104,724],dpi=96,point=[96,96],rgb="#2385C1",
                            file=dict(name="target.png",sha256=target.sha256)))
            phase=group["cold_home"]
            phase["cold_start"]=self.cold_entry_fixture(theme,phase,home,pp.HZ,entry_qpc)
            warm_host = next(row for row in group["processes"] if row["image"]=="CoopTools.exe")
            warm_shell = next(row for row in group["processes"] if row["image"]=="CoopTools_GpuiShell.exe")
            for proc in group["processes"]:
                proc.update(exit_hex="0x00000000",exit_time_ns=wall+900000000)
            warm_steps = dict(clipboard=True,shutdown=True,job_drained=True,targets=True,stage_final=True,guard_final=True)
            warm_steps.update({f"process_{row['pid']}":True for row in group["processes"]})
            group["cleanup_steps"] = warm_steps
            group["target"].update(anchor_pid=bridge_pid,anchor_rect=[1072,692,1104,724])
            group["warm_verifier"] = dict(stage="portable",protocol=1,
                stage_verified_qpc=warm_start-10,bridge_path=bridge_path,bridge_sha256=bridge.sha256,
                bridge_size=bridge.size,bridge_pid=bridge_pid,bridge_birth=80+index,
                host_pid=warm_host["pid"],host_birth=warm_host["creation"],
                shell_pid=warm_shell["pid"],shell_birth=warm_shell["creation"],
                anchor_hwnd=group["target"]["anchor"],anchor_rect=group["target"]["anchor_rect"],
                bridge_launch_qpc=warm_start,ready_qpc=warm_ready,completed_qpc=t+2*pp.HZ,
                bridge_exit=dict(pid=bridge_pid,image="coop_physical_verifier.exe",creation=80+index,
                                 running=False,exit_code=0,exit_hex="0x00000000",exit_time_ns=wall+950000000))
            warm=group["warm_verifier"]
            gui=warm_start+10
            moved,clicked,delivered=gui+10,gui+30,gui+60
            act=dict(mode="tagged-controller-anchor-click",hwnd=9000+index,pid=9,
                     move_qpc=moved,click_qpc=clicked,delivered_qpc=delivered,
                     point=[1088,708],tick=500+index,move_tick=499+index,marker=8000+index*3+2,
                     move_marker=8000+index*3+1,observed=2,clock_matched=True,message_tag_matched=True)
            warm.update(gui_ready_qpc=gui,exact_grant_qpc=delivered+5,anchor_activation=act)
            gui_proof=dict(hwnd=44500+index,pid=warm['shell_pid'],tid=50000+index,birth=warm['shell_birth'],
                hidden=True,queue=True,same_desktop=True,probe_qpc=delivered+8,observed_qpc=delivered+10,empty_samples=1)
            warm['shell_gui']=gui_proof
            observer_events.append(dict(event='warm-shell-gui',phase='warm',theme=theme,qpc=delivered+12,**gui_proof))
            for count,issued,stamp in ((1,moved,act["tick"]-1),(2,clicked,act["tick"])):
                observer_events.append(dict(event="input",theme=theme,phase="warm",error=None,
                    qpc=issued+4,qpc_ns=(issued-1)*10**9//pp.HZ,send_return_ns=(issued+1)*10**9//pp.HZ,
                    hwnd=act["hwnd"],pid=act["pid"],expected=count,sent=count,observed=count,
                    keyboard=0,mouse=count,marker=8000+index*3+count,clock_matched=True,
                    before_tick=stamp-1,tick=stamp,after_tick=stamp,input_timing=dict(phase="matched")))
            observer_events.append(dict(event='warm-anchor-activation',phase='warm',theme=theme,qpc=delivered+1,**act))
            # The offline receipt exercises the same fixed native parser and
            # independently stored observer and host routing records as live.
            order=("search-empty","clipboard","f3","f1","picker")
            identity=(bridge_pid,warm_host["pid"],warm_shell["pid"],group["target"]["anchor"])
            routes=[]
            for ordinal,name in enumerate(order,1):
                row=group["scenes"][name]
                action,tool,_=PHYSICAL_ACTIONS[name]
                start=t-(5-ordinal)*pp.HZ//50
                shift=start-row["start_qpc"]
                if name!="picker":
                    for key in ("start_qpc","matched_qpc","first_qpc","settled_qpc"):
                        if key in row: row[key]+=shift
                proof=synthetic_receipt(action,identity,start,sequence=3*ordinal+1,tag_seed=10000*index+ordinal*100)
                if name=="f1":
                    # A genuine registered WM_HOTKEY may have no low-level
                    # product receipt bits. The independent message route is required.
                    proof["raw_receipt"]=[0]*len(proof["raw_receipt"])
                n=proof["raw_observed"]+proof["mask_observed"]
                gesture=dict(mode="physical-ticket",pid=identity[0],hwnd=identity[3],marker=index*10+ordinal,
                    before_tick=proof["native_before_tick"],tick=proof["raw_stamp_tick64"]&0xffffffff,
                    after_tick=proof["observed_final_tick"],clock_matched=True,mouse=0,keyboard=n,
                    expected=n,sent=n,observed=n,qpc_ns=start*10**9//pp.HZ,physical_receipt=proof)
                row.update(action=KEYS[name],binding=BINDINGS[name][0],bound=True,hook_rearmed=True,
                    anchor=identity[3],host_pid=identity[1],binding_qpc=start-3,dispatch_start_qpc=start-2,
                    gesture=gesture,observation_end_qpc=max(row.get("settled_qpc",start),proof['receipt_qpc'])+20)
                stage="message" if name=="f1" else "hook_message"
                stamp=(start+1)*10**6//pp.HZ
                route=dict(stage=stage,t_us=stamp,ok=True)
                row["host_route"]=[route]
                routes.append(f"t_us={stamp} tool={tool} stage={stage} elapsed_us=0 status=0")
                if name=="search-empty":
                    for stage,delta in (("pipe_write",2),("pipe_done",3)):
                        pipe_stamp=(start+delta)*10**6//pp.HZ
                        row["host_route"].append(dict(stage=stage,t_us=pipe_stamp,ok=True))
                        routes.append(f"t_us={pipe_stamp} tool={tool} stage={stage} elapsed_us=0 status=0")
                observer_events.append(dict(event="input",theme=theme,phase="warm",error=None,
                                             qpc=proof["receipt_qpc"]+1,**gesture))
            # Replay native success only after the one original search SEND,
            # and each separately observed grant before the two OCR IPCs.
            scenes=group["scenes"]
            blank=scenes["ocr-empty"]
            # Separate the two original OCR request lifetimes in the fixture.
            for entry in (blank,blank["opening"]):
                for key in ("start_qpc","matched_qpc","first_qpc","ack_qpc","job_completed_qpc","request_qpc"):
                    if key in entry: entry[key]+=pp.HZ//4
            for scene_name,mode,entry in (
                ("search-empty",1,scenes["search-empty"]),("ocr-loading",2,scenes["ocr-loading"]),
                ("ocr-empty",2,blank["opening"])):
                if mode==1:
                    receipt=entry["gesture"]["physical_receipt"]["receipt_qpc"]
                    grant,event_qpc=receipt,receipt+2
                else:
                    receipt=0
                    grant,event_qpc=entry["start_qpc"]-2,entry["start_qpc"]-1
                handoff=dict(mode=mode,status=0,target_pid=warm["shell_pid"],winerror=0,
                             target_birth=warm["shell_birth"],owner_anchor=warm["anchor_hwnd"],
                             foreground_hwnd=warm["anchor_hwnd"],grant_qpc=grant,receipt_qpc=receipt)
                fields=("status","winerror","target_pid","prepare_sequence","target_birth","owner_anchor","qpc")
                pre=(0,0,warm["shell_pid"],entry["gesture"]["physical_receipt"]["prepare_sequence"],
                     warm["shell_birth"],warm["anchor_hwnd"],entry["start_qpc"]-1) if mode==1 else (0,)*7
                handoff.update({"pregrant_"+k:v for k,v in zip(fields,pre)})
                entry["foreground_handoff"]=handoff
                observer_events.append(dict(event="foreground-handoff",phase="warm",theme=theme,
                                            scene=scene_name,qpc=event_qpc,**handoff))
            # Reconstruct the real fixed Unicode schema through the canonical
            # observer using only synthetic fixture tags; no desktop/input call.
            search=scenes["search-results"]
            start=scenes["search-empty"]["observation_end_qpc"]+100
            shift=start-search["start_qpc"]
            for key in ("start_qpc","matched_qpc","first_qpc","settled_qpc"):
                if key in search: search[key]+=shift
            hwnd,pid=search["hwnd"],search["pid"]
            batch=Wu02UnicodeBatch(tuple(0x100000001+i for i in range(18)),900,(hwnd,pid))
            batch.arm(1000,start)
            batch.sample_clock(900)
            for i,(scan,up) in enumerate(WU02_UNICODE):
                batch.observe(batch.tags[i],1005,0x90 if up else 0x10,1005,True,0xe7,scan,
                              start+i+1,(hwnd,pid),1005)
            proof=batch.confirm(18,1005,1006,start+19,start+20)
            gesture=dict(hwnd=hwnd,pid=pid,mode="wu02-fixed-unicode",before_tick=proof["prior_tick"],
                tick=0,expected=18,keyboard=18,mouse=0,qpc_ns=start*10**9//pp.HZ,sent=18,
                after_tick=proof["final_tick"],clock_matched=True,observed=18,unicode_receipt=proof,
                input_timing=dict(phase="matched",clock_transitions=list(proof["clock_transitions"]),
                                  edges=[dict(e) for e in proof["edges"]]))
            search.update(action="unicode wuxsample",unicode_call_entry_qpc=start-1,gesture=gesture)
            observer_events.append(dict(event="input",theme=theme,phase="warm",error=None,
                                         qpc=proof["receipt_qpc"]+1,**gesture))
            group["host_routing"]="portable/data/hotkey-diag.log"
            group["host_routing_sha256"]=self.put(f"{theme}/"+group["host_routing"],
                                                     ("\n".join(routes)+"\n").encode("ascii")).sha256
        ledger=self.put("events.jsonl",("\n".join(json.dumps(e) for e in observer_events)+"\n").encode("utf8"))
        report["events_sha256"]=ledger.sha256
        groups=report["themes"].values()
        report["stats"]=summarize([s for g in groups for s in g["scenes"].values()],
                                  cold_starts=[g["cold_home"]["cold_start"] for g in groups])
        return release,report,variants,normal_png

    def ux_capture_fixture(self):
        return self.separated_ux_fixture()

    def test_missing_retained_shell_gui_queue_fails_release(self):
        release,report,_,_=self.separated_ux_fixture()
        warm=report["themes"]["clay-light"]["warm_verifier"]
        warm.pop("shell_gui",None)
        with self.assertRaises(ValueError):
            pkg.capture(release,self.root/"report.json",report)

    def test_warm_shell_gui_proof_rejects_wrong_owner_clock_and_duplicate_ledger(self):
        release,report,_,_=self.separated_ux_fixture()
        theme="clay-light"
        warm=report["themes"][theme]["warm_verifier"]
        g=warm["shell_gui"]
        rows=[json.loads(line) for line in (self.root/"events.jsonl").read_bytes().splitlines()]
        ledger=next(r for r in rows if r.get("event")=="warm-shell-gui" and r.get("theme")==theme)
        def replay():
            report["events_sha256"]=self.put("events.jsonl",("\n".join(json.dumps(r) for r in rows)+"\n").encode()).sha256
            pkg.capture(release,self.root/"report.json",report)
        for key,value in (("pid",warm["host_pid"]),("birth",warm["shell_birth"]+1),("queue",False),
                          ("hidden",False),("same_desktop",False),("tid",0),("empty_samples",-1),
                          ("observed_qpc",warm["ready_qpc"]+1)):
            with self.subTest(field=key),patch.dict(g,{key:value}),patch.dict(ledger,{key:value}),self.assertRaises(ValueError):
                replay()
        for key,value in (("hwnd",g["hwnd"]+1),("queue",1),("pid",float(g["pid"]))):
            with self.subTest(ledger=key),patch.dict(ledger,{key:value}),self.assertRaises(ValueError):
                replay()
        rows.append(ledger)
        with self.assertRaises(ValueError): replay()
        rows.remove(ledger);rows.remove(ledger)
        with self.assertRaises(ValueError): replay()

    def test_missing_pregrant_in_both_scene_and_ledger_rejected(self):
        release,report,_,_=self.separated_ux_fixture()
        theme="clay-light"
        handoff=report["themes"][theme]["scenes"]["search-empty"]["foreground_handoff"]
        rows=[json.loads(line) for line in (self.root/"events.jsonl").read_bytes().splitlines()]
        event=next(r for r in rows if r.get("event")=="foreground-handoff" and
                   r["theme"]==theme and r["scene"]=="search-empty")
        for row in (handoff,event):
            for key in list(row):
                if key.startswith("pregrant_"):
                    del row[key]
        report["events_sha256"]=self.put("events.jsonl",("\n".join(json.dumps(r) for r in rows)+"\n").encode()).sha256
        with self.assertRaisesRegex(ValueError,theme):
            pkg.capture(release,self.root/"report.json",report)

    def test_missing_unicode_in_both_scene_and_ledger_rejected(self):
        release,report,_,_=self.separated_ux_fixture()
        theme="clay-light"
        row=report["themes"][theme]["scenes"]["search-results"]
        row.pop("gesture",None)
        row.pop("unicode_call_entry_qpc",None)
        rows=[json.loads(line) for line in (self.root/"events.jsonl").read_bytes().splitlines()]
        rows=[r for r in rows if not (r.get("theme")==theme and r.get("event")=="input" and
                    (r.get("mode")=="wu02-fixed-unicode" or "unicode_receipt" in r))]
        report["events_sha256"]=self.put("events.jsonl",("\n".join(json.dumps(r) for r in rows)+"\n").encode()).sha256
        with self.assertRaisesRegex(ValueError,theme):
            pkg.capture(release,self.root/"report.json",report)

    def test_rehashed_unicode_receipt_and_event_cannot_forge_input(self):
        import copy
        release,report,_,_=self.separated_ux_fixture()
        theme="clay-light"
        row=report["themes"][theme]["scenes"]["search-results"]
        path=self.root/"report.json"
        ledger=[json.loads(line) for line in (self.root/"events.jsonl").read_bytes().splitlines()]
        idx=next(i for i,r in enumerate(ledger) if r.get("mode")=="wu02-fixed-unicode" and r["theme"]==theme)
        original=copy.deepcopy(row["gesture"])
        def write_rows(rows):
            report["events_sha256"]=self.put("events.jsonl",("\n".join(json.dumps(r) for r in rows)+"\n").encode()).sha256
        pkg.capture(release,path,report)
        for key,value in (("mode","legacy"),("hwnd",row["hwnd"]+1),("pid",row["pid"]+1),
                          ("qpc_ns",1),("expected",17),("clock_matched",False),("clock_matched",1),
                          ("after_tick",900),("tick",1005)):
            changed=copy.deepcopy(original);changed[key]=value
            rows=copy.deepcopy(ledger);rows[idx].update(changed)
            with self.subTest(gesture=key),patch.dict(row,gesture=changed):
                write_rows(rows)
                with self.assertRaisesRegex(ValueError,theme): pkg.capture(release,path,report)
        for label,edit in (
            ("edge",lambda p:p["edges"][1].update(scan=ord("z"))),
            ("flags",lambda p:p["edges"][1].update(flags=0x10)),
            ("vk",lambda p:p["edges"][1].update(vk=ord("W"))),
            ("clock",lambda p:p["clock_transitions"].insert(1,999)),
            ("nonce",lambda p:p.update(nonce_distinct=False)),
            ("too-late",lambda p:p.update(receipt_qpc=row["first_qpc"]+1)),
            ("replayed-sequence",lambda p:p.update(send_begin_qpc=row["start_qpc"]-1))):
            changed=copy.deepcopy(original);edit(changed["unicode_receipt"])
            proof=changed["unicode_receipt"]
            changed["input_timing"].update(edges=proof["edges"],clock_transitions=proof["clock_transitions"])
            rows=copy.deepcopy(ledger);rows[idx].update(changed)
            with self.subTest(proof=label),patch.dict(row,gesture=changed):
                write_rows(rows)
                with self.assertRaisesRegex(ValueError,theme): pkg.capture(release,path,report)
        for key,value in (("phase","cold"),("event","setup"),("error","fake"),("qpc",row["first_qpc"]+1)):
            rows=copy.deepcopy(ledger);rows[idx][key]=value
            with self.subTest(ledger=key):
                write_rows(rows)
                with self.assertRaisesRegex(ValueError,theme): pkg.capture(release,path,report)
        for extra in (ledger[idx],dict(ledger[idx],theme="unreviewed")):
            write_rows(ledger+[extra])
            with self.assertRaisesRegex(ValueError,theme): pkg.capture(release,path,report)
        write_rows(ledger)
        with patch.dict(row,unicode_call_entry_qpc=row["start_qpc"]+1),self.assertRaisesRegex(ValueError,theme):
            pkg.capture(release,path,report)
        with patch.dict(row,hwnd=row["hwnd"]+1),self.assertRaisesRegex(ValueError,theme):
            pkg.capture(release,path,report)
        pkg.capture(release,path,report)

    def test_rehashed_actual_host_pipe_and_ocr_pregrant_rejected(self):
        release,report,_,_=self.separated_ux_fixture()
        theme="clay-light"
        group=report["themes"][theme]
        row=group["scenes"]["search-empty"]
        path=self.root/"report.json"
        name=theme+"/"+group["host_routing"]
        original=(self.root/name).read_bytes()
        original_route=list(row["host_route"])
        for stage in ("pipe_write","pipe_done"):
            mutated=b"\n".join(l for l in original.splitlines() if ("tool=1 stage="+stage+" ").encode() not in l)+b"\n"
            changed_route=[r for r in original_route if r["stage"]!=stage]
            with self.subTest(stage=stage),patch.dict(group,host_routing_sha256=self.put(name,mutated).sha256), \
                    patch.dict(row,host_route=changed_route),self.assertRaisesRegex(ValueError,"physical"):
                pkg.capture(release,path,report)
        swapped=original.splitlines()
        write_ix=next(i for i,l in enumerate(swapped) if b"tool=1 stage=pipe_write " in l)
        done_ix=next(i for i,l in enumerate(swapped) if b"tool=1 stage=pipe_done " in l)
        swapped[write_ix],swapped[done_ix]=swapped[done_ix],swapped[write_ix]
        forged_route=[original_route[0],original_route[2],original_route[1]]
        with patch.dict(group,host_routing_sha256=self.put(name,b"\n".join(swapped)+b"\n").sha256), \
                patch.dict(row,host_route=forged_route),self.assertRaisesRegex(ValueError,"physical"):
            pkg.capture(release,path,report)
        self.put(name,original)
        ocr=group["scenes"]["ocr-loading"]["foreground_handoff"]
        rows=[json.loads(line) for line in (self.root/"events.jsonl").read_bytes().splitlines()]
        event=next(r for r in rows if r.get("event")=="foreground-handoff" and r["theme"]==theme and r["scene"]=="ocr-loading")
        for field in tuple(k for k in ocr if k.startswith("pregrant_")):
            with self.subTest(field=field),patch.dict(ocr,{field:1}),patch.dict(event,{field:1}):
                report["events_sha256"]=self.put("events.jsonl",("\n".join(json.dumps(r) for r in rows)+"\n").encode()).sha256
                with self.assertRaisesRegex(ValueError,theme):pkg.capture(release,path,report)
        report["events_sha256"]=self.put("events.jsonl",("\n".join(json.dumps(r) for r in rows)+"\n").encode()).sha256
        pkg.capture(release,path,report)

    def test_missing_exact_product_handoff_fails_release(self):
        release,report,_,_=self.separated_ux_fixture()
        row=report["themes"]["clay-light"]["scenes"]["search-empty"]
        row.pop("foreground_handoff",None)
        with self.assertRaises(ValueError):
            pkg.capture(release,self.root/"report.json",report)

    def test_product_handoff_denial_identity_and_time_are_not_success(self):
        release,report,_,_=self.separated_ux_fixture()
        theme="clay-light"
        group=report["themes"][theme]
        path=self.root/"report.json"
        search=group["scenes"]["search-empty"]
        handoff=search["foreground_handoff"]
        rows=[json.loads(line) for line in (self.root/"events.jsonl").read_bytes().splitlines()]
        event=next(r for r in rows if r.get("event")=="foreground-handoff" and
                   r["theme"]==theme and r["scene"]=="search-empty")
        def write_rows():
            report["events_sha256"]=self.put("events.jsonl",("\n".join(json.dumps(r) for r in rows)+"\n").encode()).sha256
        def check(key,value):
            # Change both report and ledger and rehash: replay still rejects.
            with patch.dict(handoff,{key:value}),patch.dict(event,{key:value}):
                write_rows()
                with self.subTest(field=key),self.assertRaisesRegex(ValueError,theme):
                    pkg.capture(release,path,report)
        for key,value in (("target_pid",group["warm_verifier"]["host_pid"]),("target_birth",1),
                          ("status",2),("winerror",5),("mode",2),("receipt_qpc",0),
                          ("foreground_hwnd",handoff["owner_anchor"]+1),
                          ("grant_qpc",search["start_qpc"]-1),
                          ("pregrant_status",1),("pregrant_winerror",5),
                          ("pregrant_target_pid",group["warm_verifier"]["host_pid"]),
                          ("pregrant_target_birth",1),("pregrant_prepare_sequence",0),
                          ("pregrant_owner_anchor",0),("pregrant_qpc",search["start_qpc"]+1),
                          ("pregrant_qpc",group["warm_verifier"]["ready_qpc"])):
            check(key,value)
        # Natural already-foreground is valid for search, but only where the
        # captured, same shell HWND corroborates the real native state.
        with patch.dict(handoff,status=1,foreground_hwnd=search["hwnd"]), \
                patch.dict(event,status=1,foreground_hwnd=search["hwnd"]):
            write_rows()
            pkg.capture(release,path,report)
            with patch.dict(handoff,foreground_hwnd=search["hwnd"]+1), \
                    patch.dict(event,foreground_hwnd=search["hwnd"]+1):
                write_rows()
                with self.assertRaisesRegex(ValueError,theme):
                    pkg.capture(release,path,report)
        write_rows()
        blank=group["scenes"]["ocr-empty"]["opening"]
        with patch.dict(blank["foreground_handoff"],status=1),self.assertRaisesRegex(ValueError,theme):
            pkg.capture(release,path,report)
        original=rows.pop(rows.index(event))
        write_rows()
        with self.assertRaisesRegex(ValueError,theme):
            pkg.capture(release,path,report)

    def test_missing_warm_activation_proof_fails_release(self):
        release,report,_,_=self.separated_ux_fixture()
        group=report["themes"]["clay-light"]
        group["warm_verifier"].pop("anchor_activation",None)
        with self.assertRaisesRegex(ValueError,"clay-light"):
            pkg.capture(release,self.root/"report.json",report)

    def test_warm_grant_requires_independent_exact_anchor_ledger(self):
        release,report,_,_=self.separated_ux_fixture()
        theme="clay-light"
        warm=report["themes"][theme]["warm_verifier"]
        act=warm["anchor_activation"]
        path=self.root/"report.json"
        rows=[json.loads(line) for line in (self.root/"events.jsonl").read_bytes().splitlines()]
        indexes=[i for i,r in enumerate(rows) if r["theme"]==theme and
                 (r["event"]=="warm-anchor-activation" or
                  r["event"]=="input" and r.get("hwnd")==act["hwnd"])]
        self.assertEqual(len(indexes),3)
        for i in indexes:
            remaining=[r for j,r in enumerate(rows) if i!=j]
            e=self.put("events.jsonl",("\n".join(json.dumps(r) for r in remaining)+"\n").encode())
            with self.subTest(missing=i),patch.dict(report,events_sha256=e.sha256),self.assertRaisesRegex(ValueError,theme):
                pkg.capture(release,path,report)
        self.put("events.jsonl",("\n".join(json.dumps(r) for r in rows)+"\n").encode())
        for obj,key,v in ((warm,"exact_grant_qpc",act["click_qpc"]),(act,"pid",warm["bridge_pid"]),
                          (act,"hwnd",warm["anchor_hwnd"]),(act,"point",[0,0]),(act,"message_tag_matched",False)):
            with self.subTest(key=key),patch.dict(obj,{key:v}),self.assertRaisesRegex(ValueError,theme):
                pkg.capture(release,path,report)

    def test_cold_first_frame_replays_composed_content_not_just_png_hash(self):
        from io import BytesIO
        from PIL import Image
        release,report,_,_=self.separated_ux_fixture()
        theme="clay-light"
        row=report["themes"][theme]["scenes"]["home"]
        box=row["first_rect"]
        blank=Image.new("RGB",(box[2]-box[0],box[3]-box[1]),"white")
        stream=BytesIO()
        blank.save(stream,format="PNG")
        proof=row["file-first"]
        proof["sha256"]=self.put(f"{theme}/cold-home/home-first.png",stream.getvalue()).sha256
        with self.assertRaisesRegex(ValueError,theme):
            pkg.capture(release,self.root/"report.json",report)

    def test_legacy_single_host_ux_report_no_longer_releases(self):
        release,report,_,_ = self._single_ux_capture_fixture()
        with self.assertRaises(ValueError):
            pkg.capture(release,self.root/"report.json",report)

    def test_independent_cold_home_and_warm_verifier_release_evidence(self):
        release,report,_,_ = self.separated_ux_fixture()
        pkg.capture(release,self.root/"report.json",report)

    def test_cold_home_requires_replayed_entry_clock(self):
        release,report,_,_=self.separated_ux_fixture()
        theme="clay-light"
        phase=report["themes"][theme]["cold_home"]
        phase.pop("cold_start",None)
        with self.assertRaisesRegex(ValueError,theme):
            pkg.capture(release,self.root/"report.json",report)

    def test_dual_cold_preserves_raw_and_refuses_forged_or_late_certificates(self):
        release,report,_,_=self.separated_ux_fixture()
        theme,path="clay-dark",self.root/"report.json"
        group=report["themes"][theme]
        phase,home=group["cold_home"],group["scenes"]["home"]
        proof=phase["cold_start"]
        hz=report["qpc_hz"]
        self.assertGreater(proof["fresh_copy_total_ms"],600)
        self.assertEqual(proof["fresh_copy_total_ms"],home["ms"])
        self.assertLess(proof["app_cold_first_frame_ms"],600)
        pkg.capture(release,path,report)
        for key,bad in (("entry_qpc",proof["launch_qpc"]),("launch_qpc",proof["entry_qpc"]),
                        ("shell_pid",group["warm_verifier"]["shell_pid"]),("shell_creation_100ns",1),
                        ("fresh_copy_total_ms",10),("app_cold_first_frame_ms",0),("entry_sha256","0"*64)):
            with self.subTest(key=key),patch.dict(proof,{key:bad}),self.assertRaisesRegex(ValueError,theme):
                pkg.capture(release,path,report)
        with patch.dict(phase,cold_start={k:v for k,v in proof.items() if k!="fresh_copy_total_ms"}), \
                self.assertRaisesRegex(ValueError,theme):
            pkg.capture(release,path,report)
        item=self.root/theme/"portable-cold"/proof["entry_file"]
        raw=item.read_bytes()
        item.write_bytes(raw.replace(b"pid=",b"PID="))
        with self.assertRaisesRegex(ValueError,theme):
            pkg.capture(release,path,report)
        item.write_bytes(raw)
        # A self-consistent rewritten fixture still fails one tick above the hard limit.
        late=self.cold_entry_fixture(theme,phase,home,hz,home["first_qpc"]-600*hz//1000-1)
        self.assertGreater(late["app_cold_first_frame_ms"],600)
        with patch.dict(phase,cold_start=late),self.assertRaisesRegex(ValueError,'600ms'):
            pkg.capture(release,path,report)

    def test_physical_hotkeys_require_each_observer_event_and_real_host_route(self):
        release,report,_,_=self.separated_ux_fixture()
        path=self.root/"report.json"
        pkg.capture(release,path,report)
        group=report["themes"]["clay-light"]
        for name in ("search-empty","clipboard","f3","f1","picker"):
            row=group["scenes"][name]
            with self.subTest(scene=name),patch.dict(row,gesture={}),self.assertRaises(ValueError):
                pkg.capture(release,path,report)
        f1=group["scenes"]["f1"]
        routes_path="clay-light/portable/data/hotkey-diag.log"
        original=(self.root/routes_path).read_bytes()
        # Even after rehashing the modified actual host log, a zero-bitmap
        # registered gesture cannot claim a fallback route.
        modified=original.replace(b"tool=7 stage=message",b"tool=7 stage=hook_message")
        with patch.dict(group,host_routing_sha256=self.put(routes_path,modified).sha256), \
                patch.dict(f1,host_route=[dict(f1["host_route"][0],stage="hook_message")]),self.assertRaises(ValueError):
            pkg.capture(release,path,report)
        self.put(routes_path,original)
        ledger=(self.root/"events.jsonl").read_bytes()
        events=[json.loads(line) for line in ledger.splitlines()]
        next(e for e in events if "physical_receipt" in e)["physical_receipt"]["raw_receipt"][0]=0
        modified=self.put("events.jsonl",("\n".join(json.dumps(e) for e in events)+"\n").encode("utf8"))
        with patch.dict(report,events_sha256=modified.sha256),self.assertRaises(ValueError):
            pkg.capture(release,path,report)
        self.put("events.jsonl",ledger)
        events=json.loads(ledger.splitlines()[0])
        changed=self.put("events.jsonl",ledger+json.dumps(events).encode("utf8")+b"\n")
        with patch.dict(report,events_sha256=changed.sha256),self.assertRaises(ValueError):
            pkg.capture(release,path,report)

    def test_cold_warm_provenance_tampering_rejected(self):
        release,report,_,_ = self.separated_ux_fixture()
        path=self.root/"report.json"
        pkg.capture(release,path,report)
        group=report["themes"]["clay-light"]
        cold,warm,home=group["cold_home"],group["warm_verifier"],group["scenes"]["home"]
        for field,mapping,bad in (
            ("protocol",report,"legacy"),
            ("cold stage",cold,"portable"),
            ("warm stage",warm,"portable-cold"),
            ("cold launch",cold,warm["bridge_launch_qpc"]),
            ("cold complete",cold,home["first_qpc"]),
            ("home PID",home,warm["shell_pid"]),
            ("warm host PID",warm,cold["host_pid"]),
            ("warm shell birth",warm,warm["shell_birth"]+1),
            ("bridge hash",warm,"0"*64),
            ("bridge anchor",warm,warm["anchor_hwnd"]+1),
            ("target anchor PID",group["target"],group["target"]["pid"]),
            ("bridge exit",warm["bridge_exit"],1),
            ("cold exit",cold["processes"][0],1),
            ("cold drain",cold["cleanup_steps"],False),
            ("warm drain",group["cleanup_steps"],False),
            ("warm ready",warm,group["scenes"]["search-empty"]["start_qpc"]+1),
            ("cold cleanup",cold,False),
        ):
            key={"protocol":"capture_protocol","cold stage":"stage","warm stage":"stage",
                 "cold launch":"launch_qpc","cold complete":"completed_qpc","home PID":"pid",
                 "warm host PID":"host_pid","warm shell birth":"shell_birth","bridge hash":"bridge_sha256",
                 "bridge anchor":"anchor_hwnd","target anchor PID":"anchor_pid","bridge exit":"exit_code",
                 "cold exit":"exit_code","cold drain":"job_drained","warm drain":"job_drained",
                 "warm ready":"ready_qpc","cold cleanup":"cleanup"}[field]
            with self.subTest(field=field),patch.dict(mapping,{key:bad}),self.assertRaises(ValueError):
                pkg.capture(release,path,report)
        for key in ("cold_home","warm_verifier"):
            previous=group.pop(key)
            try:
                with self.subTest(missing=key),self.assertRaises(ValueError):
                    pkg.capture(release,path,report)
            finally:
                group[key]=previous

    def test_cold_png_never_falls_back_to_warm_directory_and_stage_hashes_are_replayed(self):
        release,report,_,_ = self.separated_ux_fixture()
        path=self.root/"report.json"
        pkg.capture(release,path,report)
        theme="clay-light"
        original=self.root/theme/"cold-home/home.png"
        warm_substitute=self.root/theme/"home.png"
        warm_substitute.write_bytes(original.read_bytes())
        original.unlink()
        with self.assertRaises(ValueError):
            pkg.capture(release,path,report)
        original.write_bytes(warm_substitute.read_bytes())
        warm_substitute.unlink()
        for relative in (f"{theme}/portable-cold/CoopTools.exe",
                         f"{theme}/portable/CoopTools_GpuiShell.exe",
                         ".build/wu02/native/coop_physical_verifier.exe"):
            item=self.root/relative
            data=item.read_bytes()
            try:
                item.write_bytes(data+b"tampered")
                with self.subTest(relative=relative),self.assertRaises(ValueError):
                    pkg.capture(release,path,report)
            finally:
                item.write_bytes(data)

    def test_each_live_theme_requires_region_window_and_actual_final_pixels(self):
        release, report, variants, _ = self.ux_capture_fixture()
        path = self.root / "report.json"
        pkg.capture(release, path, report)
        for theme in report["themes"]:
            records = report["themes"][theme]["scenes"]
            region = records.pop("region")
            with self.subTest(theme=theme, case="missing"), self.assertRaisesRegex(ValueError, theme):
                pkg.capture(release, path, report)
            records["region"] = region
            for field, value in {"action": ["Summon", 12, "other"], "source": "identity-only",
                                 "visible": False, "matched_pid": -1, "matched_hwnd": 6, "foreground": 6,
                                 "first_qpc": 99, "settled_qpc": 120, "settled_content_seen": False,
                                 "content_seen": False, "rect": [1,2,1120,740], "selection": [1,2,3,4],
                                 "dismissed": False, "file-base": {}, "file-first": {}, "file-final": {}}.items():
                with self.subTest(theme=theme, field=field), patch.dict(region, {field: value}), \
                        self.assertRaisesRegex(ValueError, theme):
                    pkg.capture(release, path, report)
            for field in ("file", "file-first"):
                name = region[field]["name"]
                original = (self.root / theme / name).read_bytes()
                for case,raw in variants[theme].items():
                    entry = self.put(theme + "/" + name, raw)
                    # A recomputed hash cannot certify blank, stale or mismatched pixels.
                    with self.subTest(theme=theme, field=field, case=case), patch.dict(region[field], sha256=entry.sha256), \
                            self.assertRaisesRegex(ValueError, theme):
                        pkg.capture(release, path, report)
                self.put(theme + "/" + name, original)
            other = self.put(theme + "/region-final.png", (self.root / theme / "region.png").read_bytes())
            with patch.dict(region, {"file-final": dict(name=other.path.name, sha256=other.sha256)}), self.assertRaisesRegex(ValueError, theme):
                pkg.capture(release, path, report)

    def test_home_theme_claim_replays_persisted_final_pixels(self):
        from io import BytesIO
        from PIL import Image
        release,report,_,small_png = self.ux_capture_fixture()
        path = self.root/'report.json'
        pkg.capture(release,path,report)
        for theme,other in (('clay-light','blue-light'),('clay-dark','blue-dark'),
                            ('blue-light','clay-light'),('blue-dark','clay-dark')):
            rec = report['themes'][theme]['scenes']['home']
            filename = theme+'/cold-home/home.png'
            original = (self.root/filename).read_bytes()
            proof = rec['file']
            wrong_theme = (self.root/other/'cold-home/home.png').read_bytes()
            with Image.open(BytesIO(original)) as frame:
                blank = Image.new('RGB',frame.size,'white')
            with BytesIO() as stream:
                blank.save(stream,format='PNG')
                blank = stream.getvalue()
            for case,raw in (('wrong_theme',wrong_theme),('blank',blank)):
                entry = self.put(filename,raw)
                with self.subTest(theme=theme,case=case),patch.dict(proof,sha256=entry.sha256),self.assertRaisesRegex(ValueError,theme):
                    pkg.capture(release,path,report)
            entry = self.put(filename,small_png)
            # Claim different final bounds with the correct digest. Geometry
            # alone permits a resized frame, but it cannot prove the sidebar.
            with self.subTest(theme=theme,case='too_small'),patch.dict(proof,sha256=entry.sha256), \
                    patch.dict(rec,rect=[12,24,172,120]),self.assertRaisesRegex(ValueError,theme):
                pkg.capture(release,path,report)
            self.put(filename,original)
            for field,value in (('theme_pixels',dict(matches=True,route='home',home_band_y=71)),
                                ('theme_pixels',dict(matches=True)),('client_offset',[100,100]),
                                ('client_offset',[-1,0]),('dpi',192)):
                with self.subTest(theme=theme,field=field,value=value),patch.dict(rec,{field:value}),self.assertRaisesRegex(ValueError,theme):
                    pkg.capture(release,path,report)


    def test_all_live_scenes_replay_owned_windows_frames_and_timing(self):
        import copy
        release,report,_,valid_png = self.ux_capture_fixture()
        from fixtures import summarize
        theme = "clay-light"
        path = self.root / "report.json"
        initial = copy.deepcopy(report)
        pkg.capture(release,path,report)
        self.assertEqual(report,initial,"release audit must not rewrite the receipt")
        scenes = report['themes'][theme]['scenes']
        # Every ordinary scene is subject to the real report validation, even
        # those without a 35ms goal or a separate settled frame.
        for name,row in scenes.items():
            if name in ('picker','region'):
                continue
            for field,bad in dict(source="ack only",content_seen=False,matched=False,matched_pid=-1,
                                  matched_hwnd=0,visible=False,ms=-1.,pid=99999,first_qpc=1).items():
                with self.subTest(scene=name,field=field),patch.dict(row,{field:bad}),self.assertRaises(ValueError):
                    pkg.capture(release,path,report)
        for name in ('home','f1','ocr-loading','ocr-text','ocr-empty','toast'):
            row = scenes[name]
            for key in ('file-first','file','file-final'):
                if key not in row:
                    continue
                proof = row[key]
                name_on_disk = theme + ('/cold-home/' if name=='home' else '/') + proof['name']
                original = (self.root/name_on_disk).read_bytes()
                for payload in (valid_png[:24], b'\x89PNG\r\n\x1a\nnot a PNG',
                                (self.root/theme/'region.png').read_bytes()):
                    entry = self.put(name_on_disk,payload)
                    with self.subTest(scene=name,file=key,bad=payload[:24]),patch.dict(proof,sha256=entry.sha256), \
                            self.assertRaises(ValueError):
                        pkg.capture(release,path,report)
                self.put(name_on_disk,original)
        for name,field in (('home','file-first'),('f1','settled_qpc'),('ocr-empty','opening')):
            row = scenes[name]
            original = row.pop(field)
            with self.subTest(scene=name,missing=field),self.assertRaises(ValueError):
                pkg.capture(release,path,report)
            row[field] = original
        with patch.dict(scenes['ocr-empty']['opening'],source='ack only'), self.assertRaises(ValueError):
            pkg.capture(release,path,report)
        with patch.dict(report['stats']['home'],maximum=0), self.assertRaises(ValueError):
            pkg.capture(release,path,report)
        row = scenes['f1']
        late = row['start_qpc'] + report['qpc_hz'] // 20
        with patch.dict(row,first_qpc=late, ms=(late-row['start_qpc'])*1000/report['qpc_hz']):
            stats = summarize([r for group in report['themes'].values() for r in group['scenes'].values()])
            with patch.dict(report,stats=stats),self.assertRaises(ValueError):
                pkg.capture(release,path,report)


    @unittest.skipUnless(sys.platform == "win32", "PowerShell launchers")
    def test_physical_runners_expose_python_override_without_launching(self):
        # Get-Command inspects declared parameters; do not execute either runner.
        for script in ("run_isolated_soak.ps1", "run_ux_capture.ps1"):
            command = f"$s = Get-Command './scripts/{script}'; if (!$s.Parameters.ContainsKey('PythonExe')) {{ exit 29 }}"
            with self.subTest(script=script):
                status = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", command],
                                        cwd=pkg.ROOT, capture_output=True)
                self.assertEqual(status.returncode, 0, "missing configurable Python interpreter")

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

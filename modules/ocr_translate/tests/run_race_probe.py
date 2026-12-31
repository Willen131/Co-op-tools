# Purpose: Run the real file-only OCR workflow in isolated fresh processes against D4r inputs.
# Entry: python -B -I run_race_probe.py --exe PATH --portable PATH --out NEW_PATH [--observe]
# Layer: L4 ocr_translate tests
# Thread: The driver is serial; only the real OCR prewarm/recognition workers overlap.
# Ownership: Only synthetic fixture hashes, timing, status, backend and narrow crash metadata recorded.
# License: GPL-3.0
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import shutil
import uuid
import time

MODES = ("concurrent", "directml", "cpu", "windows", "ready")
MODULE_MODES = ("module-concurrent", "module-ready", "module-immediate")
TABLE_SHA = "9ccfe8a5a126a924d254ee5882689c4cbe09862e77bc84b3782bc09f609761ad"
MODELS = {
    "arabic_PP-OCRv5_rec_mobile.onnx": "c1192e632d0baa9146ae5b756a0e635e3dc63c1733737ebfd1629e87144e9295",
    "ch_ppocr_mobile_v2.0_cls_mobile.onnx": "e47acedf663230f8863ff1ab0e64dd2d82b838fceb5957146dab185a89d6215c",
    "cyrillic_PP-OCRv5_rec_mobile.onnx": "90f761b4bfcce0c8c561c0cb5c887b0971d3ec01c32164bdf7374a35b0982711",
    "korean_PP-OCRv5_rec_mobile.onnx": "cd6e2ea50f6943ca7271eb8c56a877a5a90720b7047fe9c41a2e541a25773c9b",
    "PP-OCRv6_det_small.onnx": "090f04abcd9d9a7498bc4ebf677e4cb9bdce1fe4197ddb7e529f1ef44e1ff94f",
    "PP-OCRv6_rec_medium.onnx": "eef444829dbbe18d7fea59a3f6eb75647518d2b3a9568d27c92e42940204894b",
    "PP-OCRv6_rec_small.onnx": "6f327246b50388f3c176ae304bd95767ea6dc0c9ae92153ef8cbe210b3c14884",
    "th_PP-OCRv5_rec_mobile.onnx": "de541dd83161c241ff426f7ecfd602a0ba77d686cf3ab9a6c255ea82fd08006e",
}

def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as src:
        for chunk in iter(lambda: src.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--exe", type=Path, required=True)
    p.add_argument("--portable", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True, help="new directory only")
    p.add_argument("--modes", choices=MODES + MODULE_MODES, nargs="+", default=MODES)
    p.add_argument("--rounds", type=int, default=6, help="fresh processes per selected mode")
    p.add_argument("--timeout", type=int, default=60)
    p.add_argument("--observe", action="store_true", help="narrow child debug events, no dumps")
    p.add_argument("--stop-on-fail", action="store_true")
    a = p.parse_args()
    if not (1 <= a.rounds <= 30 and 5 <= a.timeout <= 120):
        p.error("rounds must be 1..30; timeout must be 5..120")
    exe, portable, out = a.exe.resolve(strict=True), a.portable.resolve(strict=True), a.out.resolve()
    if out.drive.upper() not in ("D:", "F:"):
        p.error("output must be on the designated workspace drive (D: or F:)")
    image, models = portable / "data" / "table.png", portable / "models"
    if digest(image) != TABLE_SHA or {q.name: digest(q) for q in models.glob("*.onnx")} != MODELS:
        p.error("D4r fixture or model fingerprints mismatch")
    out.mkdir(parents=True, exist_ok=False)
    temp = out / "tmp"
    temp.mkdir()
    env = dict(os.environ, TEMP=str(temp), TMP=str(temp), PYTHONDONTWRITEBYTECODE="1")
    for variable, name in (("APPDATA", "roaming"), ("LOCALAPPDATA", "local")):
        directory = out / name
        directory.mkdir()
        env[variable] = str(directory)
    env.update(COOP_PURE_OFFLINE="1", COOP_OFFLINE="1")
    source_exe = exe
    source_portable = portable
    stage = None
    if any(mode in MODULE_MODES for mode in a.modes):
        # Mirror the production opt-in trace layout under this diagnostic output only.
        stage = out / ".build" / "wu02" / str(uuid.uuid4()) / "clay-light" / "portable"
        (stage / "data").mkdir(parents=True)
        (stage / "models").mkdir()
        (stage / "portable.flag").touch()
        (stage / "data" / "pure_offline.flag").touch()
        for name in MODELS:
            shutil.copyfile(models / name, stage / "models" / name)
        shutil.copyfile(image, stage / "data" / "table.png")
        shutil.copyfile(exe, stage / exe.name)
        if exe.with_suffix(".pdb").is_file():
            shutil.copyfile(exe.with_suffix(".pdb"), stage / exe.with_suffix(".pdb").name)
        exe, image, models = stage / exe.name, stage / "data" / "table.png", stage / "models"
        if (digest(exe) != digest(source_exe) or digest(image) != TABLE_SHA or
                {q.name: digest(q) for q in models.glob("*.onnx")} != MODELS):
            p.error("staged copy fingerprint mismatch")
        env.update(COOP_PORTABLE_DIR=str(stage), COOP_WU02_OCR_TRACE="1")
    # Never consult external symbol servers through an inherited environment.
    env.pop("_NT_SYMBOL_PATH", None)
    env.pop("_NT_ALT_SYMBOL_PATH", None)
    records = []
    expected = a.rounds * len(a.modes)
    report = {"probe_sha256": digest(exe), "fixture_sha256": TABLE_SHA, "models_sha256": MODELS,
              "portable": str(source_portable), "staged_copy": str(stage) if stage else None, "expected": expected, "observed_debugger": a.observe,
              "rounds_per_mode": a.rounds, "timeout_seconds": a.timeout, "runs": records}
    for round_id in range(1, a.rounds + 1):
        for mode in a.modes:
            trace = None
            offset = 0
            if mode in MODULE_MODES:
                request = stage / "data" / f"request-{round_id}-{mode}"
                request.mkdir()
                env["COOP_DATA_ROOT"] = str(request)
                trace = stage / "data" / "wu02-ocr-phase.log"
                offset = trace.stat().st_size if trace.exists() else 0
            cmd = [str(exe), *(["--observe"] if a.observe else []), str(image), str(models), mode]
            start = time.perf_counter()
            proc = subprocess.Popen(cmd, cwd=out, env=env, stdin=subprocess.DEVNULL,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    creationflags=subprocess.CREATE_NO_WINDOW)
            timed_out = False
            try:
                raw = proc.communicate(timeout=a.timeout)[0]
            except subprocess.TimeoutExpired:
                timed_out = True
                proc.kill()
                raw = proc.communicate()[0]
            elapsed = time.perf_counter() - start
            output = raw.decode("utf-8", "replace")
            log = out / f"{round_id:02}-{mode}.log"
            log.write_bytes(raw)
            entry = {"round": round_id, "mode": mode, "pid": proc.pid, "debug_wrapper_pid": a.observe,
                     "wall_seconds": round(elapsed, 4), "timed_out": timed_out,
                     "exit_hex": f"0x{proc.returncode & 0xffffffff:08x}", "log": log.name}
            real_trace_complete = True
            if trace is not None:
                phases = []
                if trace.exists():
                    with trace.open("rb") as src:
                        src.seek(offset)
                        phases = src.read().decode("ascii", "replace").splitlines()
                entry["production_phases"] = phases
                expected_order = ["job_parsed", "worker_enter", "apartment_begin", "apartment_end",
                                  "image_begin", "image_end", "recognize_begin", "recognize_end",
                                  "table_begin", "table_end", "commit_begin", "commit_end"]
                actual = [s.split()[-1] for s in phases if s.strip()]
                real_trace_complete = actual == expected_order
            for line in output.splitlines():
                if line.startswith(("phase=recognize_", "phase=module_")):
                    sample = dict(re.findall(r"(\w+)=([^ ]*)", line))
                    entry[sample.pop("phase")] = sample
                elif line.startswith("exception=") or line.startswith("frame="):
                    entry.setdefault("exception_trace", []).append(line)
            entry["pass"] = (not timed_out and proc.returncode == 0 and
                             "phase=finished status=0" in output and real_trace_complete and
                             ("module_end" if mode in MODULE_MODES else "recognize_end") in entry)
            records.append(entry)
            passed = sum(bool(r["pass"]) for r in records)
            report.update(passed=passed, failed=len(records)-passed, completed=len(records),
                          skipped=expected-len(records),
                          result="passed" if passed == expected else "incomplete" if passed == len(records) else "failed")
            (out / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
            print(f"{round_id}/{a.rounds} {mode}: {entry['exit_hex']} pass={entry['pass']} {elapsed:.2f}s", flush=True)
            if a.stop_on_fail and not entry["pass"]:
                return 1
    return int(report["result"] != "passed")

if __name__ == "__main__":
    raise SystemExit(main())

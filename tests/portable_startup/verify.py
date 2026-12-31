# Purpose: Verify six portable PE identities and safely exercise four auxiliary programs.
# Entry: py -3 -B tests/portable_startup/verify.py bin/release .build/integrated/baseline-release.json
# Scope: Workspace-only inputs, no Host, GPUI, service, hook, or input actions.
# Ownership: Fresh space-containing copy and append-only evidence under .build/g22.
# Thread: Serial execution under the shared desktop test mutex.
# Failure: Nonzero on input, isolation, assertion, cleanup or evidence failure.
import sys

sys.dont_write_bytecode = True

import argparse
from contextlib import ExitStack
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import time
import traceback
import uuid

from PIL import Image
import win32api
import win32file

from isolation import exclusive, require, run_case

ROOT = Path(__file__).absolute().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import release_build
BUILD = ROOT / ".build"
OUTPUT = BUILD / "g22"
CLI, VIEWER = "coop-tools-cli.exe", "CoopTools_PhotoViewer.exe"
GUARD, SERVICE = "CoopTools_KeyGuard.exe", "CoopTools_SearchService.exe"
PROGRAMS = {CLI, VIEWER, GUARD, SERVICE, "CoopTools.exe", "CoopTools_GpuiShell.exe"}
DOCS = {"LICENSE", "LICENSE-EXCEPTION.md", "NOTICE.md", "THIRD_PARTY_NOTICES.txt",
        "使用说明.txt", "OCR_MODELS.md"}
RESOURCE = re.compile(r"assets/(brand/coop\.ico|brand/coop_brand_(64|128)\.png|icons/(tool-map|manifest)\.json|"
                      r"(brand|icons|illustrations)/[A-Za-z0-9_-]+\.svg)|"
                      r"resources/i18n/(languages\.manifest|(hud|locales)/[a-zA-Z-]+)\.json|"
                      r"third_party/notices/[0-9a-fA-F]{64}\.txt")
LIMIT = 300 * 1024 * 1024


def inspect(path, directory):
    require(path.is_relative_to(ROOT), f"outside workspace: {path}")
    for name in path.relative_to(ROOT).parts:
        require(name != ".." and not os.path.isreserved(name), f"unsafe path component: {name}")
    for node in [*reversed(path.parents), path]:
        meta = node.lstat()
        require(not meta.st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT, f"reparse: {node}")
    require(path.resolve(strict=True) == path, f"noncanonical path: {path}")
    require(stat.S_ISDIR(meta.st_mode) if directory else stat.S_ISREG(meta.st_mode) and meta.st_nlink == 1,
            f"unexpected file type or link: {path}")
    return meta.st_size


def files(folder, skip=()):
    for path in folder.iterdir():
        if path.name in skip:
            continue
        directory = stat.S_ISDIR(path.lstat().st_mode)
        size = inspect(path, directory)
        if directory:
            yield from files(path)
        else:
            yield path, size


def unique(pairs):
    result = dict(pairs)
    require(len(result) == len(pairs), "duplicate JSON key")
    return result


def baseline(data):
    rows = json.loads(data.decode("utf-8-sig"), object_pairs_hook=unique)
    require(type(rows) is list and len(rows) == 6, "expected six baseline entries")
    table = {}
    for row in rows:
        name, size, digest = row["name"], row["size"], row["sha256"]
        require(name in PROGRAMS and name not in table and type(size) is int and size > 0
                and re.fullmatch("[a-fA-F0-9]{64}", digest), "invalid or duplicate PE entry")
        table[name] = {"size": size, "sha256": digest.lower()}
    return table


def inventory(folder, expected, mode):
    found, total, paths = {}, 0, []
    require(inspect(folder / "portable.flag", False) == 0, "invalid portable.flag")
    for name in PROGRAMS:
        require(inspect(folder / name, False) == expected[name]["size"], f"PE size: {name}")
    require(mode != "extracted" or not (folder / "data").exists(), "data in extracted package")
    skip = ("data", "models", "ocr-models") if mode == "release" else ()
    for file, size in files(folder, skip):
        name = file.relative_to(folder).as_posix()
        total += size
        require(total < LIMIT, "input exceeds budget")
        if name.startswith("data/"):
            flags = {"data/search-fixture.flag", "data/pure_offline.flag"}
            require(mode != "extracted" and name in flags and size == 0, "unexpected portable data")
            continue
        with file.open("rb") as stream:
            mz = stream.read(2) == b"MZ"
            if name in PROGRAMS:
                require(mz and size == expected[name]["size"], f"PE size or signature: {name}")
                stream.seek(0)
                digest = hashlib.file_digest(stream, "sha256").hexdigest()
                found[name] = {"size": size, "sha256": digest}
                require(found[name] == expected[name], f"PE hash mismatch: {name}")
            else:
                require(not mz, f"additional PE: {name}")
                require((name == "portable.flag" and not size) or name in DOCS or RESOURCE.fullmatch(name),
                        f"unexpected file: {name}")
        paths.append(file)
    require(found == expected, "missing or renamed PE")
    require(folder / "portable.flag" in paths, "missing portable.flag")
    return found, total, paths


def prepare(source, manifest, run, report, stack):
    require(source not in (ROOT, BUILD) and not source.is_relative_to(OUTPUT)
            and not OUTPUT.is_relative_to(source), "invalid input directory")
    require(manifest == ROOT / release_build.BASELINE, "expected integrated release baseline")
    require(not (source.parent == BUILD and source.name.lower().startswith("verification build")),
            "numeric builds retired")
    inspect(source, True)
    inspect(manifest, False)
    current, receipt, _ = release_build.verify(ROOT)
    mode = "release" if source == current else "extracted"
    raw = receipt.content()
    expected = baseline(raw)
    report.update(source=str(source), baseline=str(manifest), mode=mode,
                  baseline_sha256=hashlib.sha256(raw).hexdigest())
    report["source_pe"], total, paths = inventory(source, expected, mode)
    # Historical receipts stay immutable. Charge only this run for its copy.
    required = total + 1024 * 1024
    require(required <= LIMIT and shutil.disk_usage(run).free >= required,
            "insufficient space for the portable verification copy")
    folder = run / "Portable Tools"
    folder.mkdir()
    for path in paths:
        dest = folder / path.relative_to(source)
        dest.parent.mkdir(parents=True, exist_ok=True)
        with path.open("rb") as src, dest.open("xb") as dst:
            shutil.copyfileobj(src, dst)
    for name in sorted(PROGRAMS | {"portable.flag"}):
        handle = win32file.CreateFile(str(folder / name), 0x80000000, 1, None, 3, 0, None)
        stack.callback(handle.Close)
    report["copy_pe"] = inventory(folder, expected, "copy")[0]
    data = folder / "data"
    (data / "search-fixtures").mkdir(parents=True)
    for flag in ("search-fixture.flag", "pure_offline.flag"):
        (data / flag).touch(exist_ok=False)
    return folder, expected


def environment(run):
    home = run / "Isolated profile"
    for name in ("Local", "Roaming", "Desktop", "Documents", "Downloads"):
        (home / name).mkdir(parents=True)
    system = win32api.GetWindowsDirectory()
    tmp = str(BUILD / "tmp")
    return dict(SystemRoot=system, WINDIR=system, PATH=win32api.GetSystemDirectory(),
                HOME=str(home), USERPROFILE=str(home), HOMEDRIVE=home.drive,
                HOMEPATH=str(home)[2:], APPDATA=str(home / "Roaming"),
                LOCALAPPDATA=str(home / "Local"), TEMP=tmp, TMP=tmp)


def cases(run):
    image = run / "Fixture images" / "test stripes.png"
    image.parent.mkdir()
    with Image.new("RGB", (113, 67), "navy") as fixture:
        fixture.paste("orange", (17, 3, 64, 61))
        fixture.save(image)
    yield "keyguard", GUARD, []
    yield "service", SERVICE, []
    yield "version", CLI, ["--version"]
    yield "help", CLI, ["--help"]
    yield "decode", VIEWER, ["--probe-decode", str(image), "--report", str(run / "decode.json")]
    yield "smoke", VIEWER, ["--smoke-test", "--no-single-instance", "--light",
                            "--report", str(run / "smoke.json"), str(image)]


def validate(run, row):
    case = row["case"]
    if row["suspended_only"]:
        require(not row["resumed"], "unsafe execution")
    elif row["program"] == CLI:
        text = (run / (case + ".out")).read_text(encoding="utf-8")
        if case == "version":
            require(re.fullmatch(r"coop-tools-cli \d+\.\d+\.\d+\s*", text), "bad version")
        else:
            require(text.startswith("coop-tools-cli ") and "coop-tools-cli search <query>" in text
                    and "coop-tools-cli mcp" in text, "bad help")
    else:
        result = json.loads((run / (case + ".json")).read_text("utf-8"), object_pairs_hook=unique)
        row["viewer"] = result
        require(result["ok"] is True and result["width"] == 113 and result["height"] == 67
                and result["errorCode"] == 0 and result["fallback"] is False
                and result["format"].upper() == "PNG" and result["decoder"]
                and (result["frames"] == 1 if case == "decode" else result["exit"] == 0),
                "unexpected viewer result")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, nargs="?", default=Path(release_build.CANDIDATE))
    parser.add_argument("baseline", type=Path, nargs="?", default=Path(release_build.BASELINE))
    args = parser.parse_args()
    os.environ["TEMP"] = os.environ["TMP"] = str(BUILD / "tmp")
    inspect(BUILD, True)
    inspect(BUILD / "tmp", True)
    OUTPUT.mkdir(exist_ok=True)
    inspect(OUTPUT, True)
    run = OUTPUT / ("Clean PATH " + uuid.uuid4().hex)
    run.mkdir()
    print(run, flush=True)
    report = {"status": "failed", "cases": [], "started_ns": time.perf_counter_ns(),
              "scope": "six PE identities, CLI and viewer execution, guard and service suspended only"}
    try:
        with exclusive(PROGRAMS), ExitStack() as stack:
            folder, expected = prepare(ROOT / args.directory, ROOT / args.baseline, run, report, stack)
            report["environment"] = env = environment(run)
            for case, program, arguments in cases(run):
                row = dict(case=case, program=program, args=arguments, suspended_only=program in {GUARD, SERVICE})
                report["cases"].append(row)
                run_case(folder, run, env, row, PROGRAMS)
                validate(run, row)
                row["passed"] = True
                print(case, row["pid"], row["exit_code"], flush=True)
            require(len(report["cases"]) == 6, "incomplete case set")
            report["after_pe"] = inventory(folder, expected, "copy")[0]
            inventory(Path(report["source"]), expected, report["mode"])
            require(hashlib.sha256(Path(report["baseline"]).read_bytes()).hexdigest()
                    == report["baseline_sha256"], "baseline changed during run")
            require(sum(size for _, size in files(run)) < LIMIT, "g22 run budget exceeded")
        report["status"] = "passed"
    except BaseException:
        report["error"] = traceback.format_exc()
        print(report["error"], file=sys.stderr)
    finally:
        report["finished_ns"] = time.perf_counter_ns()
        with (run / "receipt.json").open("x", encoding="utf-8") as out:
            json.dump(report, out, indent=2, ensure_ascii=False)
    return int(report["status"] != "passed")


if __name__ == "__main__":
    sys.exit(main())

# Purpose: Regress real GPUI search-to-QuickLook activation in portable builds.
# Entry: py -3 -B tests/auxiliary_windows/verify.py CANDIDATE BASELINE.json
# Scope: Verify the canonical shell and run isolated copies on private desktops.
# Ownership: One exclusive .build/g18 run directory and one copy per case.
# Thread: Main controller pumps local IPC and samples the shell's windows.
# Failure: Any preparation, content, process, cleanup or isolation failure exits nonzero.
import sys

sys.dont_write_bytecode = True

import argparse
from contextlib import ExitStack
import ctypes
from functools import lru_cache
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import statistics
import time
import traceback
import uuid

from PIL import Image, ImageDraw, ImageFont, ImageStat

from pipes import Pipes
from sandbox import Session, USER, capture, checked, dpi, isolation_state, require, press, type_query

ROOT = Path(__file__).absolute().parents[2]
BUILD = ROOT / ".build"
OUTPUT = BUILD / "g18"
SHELL = "CoopTools_GpuiShell.exe"
PROGRAMS = {SHELL, "coop-tools-cli.exe", "CoopTools.exe", "CoopTools_KeyGuard.exe",
            "CoopTools_PhotoViewer.exe", "CoopTools_SearchService.exe"}
HOME = "Co-op Tools"
SEARCH = HOME + " · 全局秒搜"
PREVIEW = HOME + " · 空格极速预览"
CASES = ("cold_space", "warm_reuse", "double_space", "clear_reopen")


def inspect_path(path, directory):
    require(path.is_absolute() and path.is_relative_to(ROOT), f"outside repository: {path}")
    for part in path.parts[1:]:
        require(part != ".." and not os.path.isreserved(part), f"unsafe component: {part}")
    for node in [*reversed(path.parents), path]:
        attributes = ctypes.windll.kernel32.GetFileAttributesW(str(node))
        require(attributes != -1 and not attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT,
                f"missing path or reparse point: {node}")
    require(path.resolve(strict=True) == path, f"noncanonical path: {path}")
    meta = path.lstat()
    if directory:
        require(stat.S_ISDIR(meta.st_mode), f"expected directory: {path}")
    else:
        require(stat.S_ISREG(meta.st_mode) and meta.st_nlink == 1, f"expected single-link file: {path}")
    return meta


def input_path(value, directory):
    raw = Path(value)
    require(not raw.anchor or raw.is_absolute(), "drive-relative input")
    path = ROOT / raw
    expected = ROOT / "bin/release" if directory else BUILD / "integrated/baseline-release.json"
    require(path == expected, f"expected canonical input: {expected}")
    inspect_path(path, directory)
    return path


def asset_files(folder):
    inspect_path(folder, True)
    for child in folder.iterdir():
        attr = ctypes.windll.kernel32.GetFileAttributesW(str(child))
        require(attr != -1 and not attr & stat.FILE_ATTRIBUTE_REPARSE_POINT, f"bad asset: {child}")
        if attr & stat.FILE_ATTRIBUTE_DIRECTORY:
            yield from asset_files(child)
        else:
            inspect_path(child, False)
            yield child


def fingerprint(path):
    size = inspect_path(path, False).st_size
    with path.open("rb") as stream:
        return {"name": path.name, "size": size, "sha256": hashlib.file_digest(stream, "sha256").hexdigest()}


def validate(source, baseline):
    require(not baseline.is_relative_to(source) and baseline.suffix.lower() == ".json",
            "external baseline JSON required")
    require(inspect_path(baseline, False).st_size <= 65536, "oversized baseline")
    entries = json.loads(baseline.read_text(encoding="utf-8-sig"))
    require(isinstance(entries, list) and len(entries) == len(PROGRAMS), "expected six baseline records")
    require({row["name"] for row in entries} == PROGRAMS, "missing, duplicate or unexpected program")
    children = list(source.iterdir())
    for child in children:
        attr = ctypes.windll.kernel32.GetFileAttributesW(str(child))
        require(attr != -1 and not attr & stat.FILE_ATTRIBUTE_REPARSE_POINT, f"bad candidate entry: {child}")
    require({p.name for p in children if p.suffix.lower() == ".exe"} == PROGRAMS,
            "candidate must contain exactly the six programs")
    verified = {}
    for row in entries:
        name = row["name"]
        require(type(row["size"]) is int and row["size"] > 0 and
                re.fullmatch("[a-fA-F0-9]{64}", row["sha256"]), f"bad baseline entry: {name}")
        actual = fingerprint(source / name)
        require(actual["size"] == row["size"] and actual["sha256"] == row["sha256"].lower(),
                f"baseline mismatch: {name}")
        verified[name] = actual
    inspect_path(source / "portable.flag", False)
    return verified


def prepare(source, folder, verified):
    folder.mkdir()
    inspect_path(folder, True)
    for name in (SHELL, "portable.flag"):
        inspect_path(source / name, False)
        shutil.copyfile(source / name, folder / name)
    require(fingerprint(folder / SHELL) == verified[SHELL], "copied shell mismatch")
    for tree in ("assets", "resources"):
        for path in asset_files(source / tree):
            dest = folder / path.relative_to(source)
            dest.parent.mkdir(parents=True, exist_ok=True)
            inspect_path(dest.parent, True)
            shutil.copyfile(path, dest)
    return {"TEMP": str(BUILD / "tmp"), "TMP": str(BUILD / "tmp"),
            "CARGO_TARGET_DIR": str(BUILD / "cargo_target")}


# Two distinct ordered palettes identify the selected PNG even when the native
# window title is static. The default preview always differs from the selection.
PALETTE = [(16, 72, 223), (224, 17, 91), (14, 199, 109), (247, 167, 9),
           (104, 13, 216), (8, 177, 213), (197, 219, 27), (237, 64, 17)]
MARKERS = {"alpha": PALETTE, "beta": PALETTE[::-1]}


def fixtures(folder):
    folder = folder / "data" / "search-fixtures"
    folder.mkdir(parents=True)
    for flag in ("pure_offline.flag", "search-fixture.flag"):
        (folder.parent / flag).touch(exist_ok=False)
    files = {}
    for query, colors in MARKERS.items():
        image = Image.new("RGB", (320, 200))
        for i, color in enumerate(colors):
            x, y = i % 4 * 80, i // 4 * 100
            image.paste(color, (x, y, x + 80, y + 100))
        files[query] = folder / (query + ".png")
        image.save(files[query])
    return files


def identify(image, scale):
    # Native-size 320x200 DIP image centered in the preview body.
    samples = []
    for i in range(8):
        x = round(image.width / 2 + (i % 4 * 80 - 120) * scale)
        y = round(image.height * .52 + (i // 4 * 100 - 50) * scale)
        samples.append(image.getpixel((x, y)))
    for name, palette in MARKERS.items():
        if all(abs(a - b) <= 12 for pixel, color in zip(samples, palette)
               for a, b in zip(pixel, color)):
            return name
    return None


def normalized_ink(mask):
    box = mask.getbbox()
    if not box:
        return None
    ink = mask.crop(box).resize((36, 10), Image.Resampling.BILINEAR)
    stats = ImageStat.Stat(ink)
    if not stats.stddev[0]:
        return None
    mean, dev = stats.mean[0], stats.stddev[0]
    return [(value - mean) / dev for value in ink.tobytes()]


@lru_cache(maxsize=4)
def reference_ink(filename, preview):
    # Render the literal basename with the system UI font. Compare shapes
    # independently of antialiasing, font size and the plate background.
    font_path = Path(os.environ["SystemRoot"]) / "Fonts" / ("seguisb.ttf" if preview else "segoeui.ttf")
    font = ImageFont.truetype(str(font_path), 48)
    mask = Image.new("L", (400, 100))
    ImageDraw.Draw(mask).text((0, 0), filename, font=font, fill=255)
    return normalized_ink(mask)


def filename_from_pixels(image, scale, preview):
    # Light theme, DIP bounds of the first result title or QuickLook header.
    # Include descenders in the filename above the path. At 125% the
    # final "g" extends below DIP 116 with the 44-DIP search caption.
    # QuickLook now centers the basename in one 44-DIP title row. Stop
    # before the adjacent format chip, including the shorter beta fixture.
    rect = (39, 9, 106, 35) if preview else (62, 95, 155, 120)
    region = image.crop(tuple(round(x * scale) for x in rect)).convert("L")
    ink = normalized_ink(region.point(lambda x: 255 if x < 115 else 0))
    if not ink:
        return None, {}
    scores = {}
    for key in MARKERS:
        name = key + ".png"
        ref = reference_ink(name, preview)
        scores[name] = round(sum(a * b for a, b in zip(ink, ref)) / len(ink), 3)
    best, other = sorted(scores, key=scores.get, reverse=True)
    matched = scores[best] >= .72 and scores[best] - scores[other] >= .15
    return best if matched else None, scores


class Scenario:
    def __init__(self, app, pipes, folder, report):
        self.app, self.pipes = app, pipes
        self.folder, self.report = folder, report
        self.expected = {HOME}
        self.seen = {}
        report.update(windows=self.seen, previews=[], search_frames=[], events=[],
                      capture_method="PrintWindow(PW_CLIENTONLY | PW_RENDERFULLCONTENT)",
                      clock="QPC ns", file_click="OpenFile (not sent)",
                      desktop_mode="non-input, no foreground activation", theme="clay light")

    def poll(self):
        self.app.check()
        self.pipes.poll(self.app.pid)
        windows = self.app.windows()
        require(windows.keys() <= self.expected, f"unexpected visible windows: {windows}")
        for title, hwnd in self.seen.items():
            require(windows.get(title) == hwnd, f"lost or replaced {title}: {windows}")
        self.seen.update(windows)
        return windows

    def wait(self, predicate, reason, timeout=8):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if predicate(self.poll()):
                return
            time.sleep(.01)
        raise TimeoutError(reason)

    def pump(self, seconds):
        until = time.monotonic() + seconds
        self.wait(lambda _: time.monotonic() >= until, "settling timeout", seconds + 2)

    def show(self, surface, title, repeat=False):
        self.expected.add(title)
        self.report["events"].append([time.perf_counter_ns(), surface, 2 if repeat else 1])
        self.pipes.send("show " + surface)
        if repeat:
            self.pipes.send("show " + surface)
        self.wait(lambda windows: title in windows, f"no {title}")
        self.pump(.35)

    def preview(self, target, label):
        self.wait(lambda windows: PREVIEW in windows, "no QuickLook window")
        hwnd = self.seen[PREVIEW]
        scale = checked(dpi(hwnd)) / 96
        deadline = time.monotonic() + 6
        while True:
            self.poll()
            image = capture(self.app, hwnd)
            sample = time.perf_counter_ns()
            observed = identify(image, scale)
            title, scores = filename_from_pixels(image, scale, True)
            matched = observed == target and title == self.pipes.files[target].name
            if matched or time.monotonic() > deadline:
                break
            self.pump(.01)
        image.save(self.folder / (label + ".png"))
        self.report["previews"].append({"expected": str(self.pipes.files[target]), "observed": observed,
                                        "filename": title, "scores": scores, "qpc_ns": sample,
                                        "dpi": round(scale * 96), "hwnd": hwnd, "capture": label + ".png"})
        require(matched, f"wrong preview: expected {target}, saw {observed} / {title}")

    def compact(self, hwnd, label):
        image = capture(self.app, hwnd)
        sample = time.perf_counter_ns()
        image.save(self.folder / (label + ".png"))
        scale = checked(dpi(hwnd)) / 96
        self.report["search_frames"].append({"capture": label + ".png", "size": image.size,
                                              "dpi": round(scale * 96), "qpc_ns": sample})
        require(abs(image.height - 58 * scale) <= 2, f"expected 58 DIP, got {image.size} at {scale}")
        rect = (62, 8, 250, 49)
        pixels = image.crop(tuple(round(x * scale) for x in rect)).convert("L")
        require(sum(pixels.histogram()[:145]) > 80 * scale**2, "missing input placeholder")

    def search(self, hwnd, target):
        start = len(self.pipes.requests)
        type_query(self.app, hwnd, target, self.pump)
        path = self.pipes.files[target]
        expected = [{"kind": "file", "name": path.name, "path": str(path)}]
        self.wait(lambda _: any(r.get("query") == target and r["results"] == expected
                                for r in self.pipes.requests[start:]), "missing exact file query")
        self.pump(.4)
        image = capture(self.app, hwnd)
        sample = time.perf_counter_ns()
        label = "results-" + target + ".png"
        image.save(self.folder / label)
        scale = checked(dpi(hwnd)) / 96
        title, scores = filename_from_pixels(image, scale, False)
        self.report["search_frames"].append({"capture": label, "size": image.size, "filename": title,
                                              "dpi": round(scale * 96), "scores": scores, "qpc_ns": sample})
        require(image.height >= 140 * scale, "missing results panel")
        require(title == path.name, f"missing filename in result row: {scores}")

    def run(self, case):
        self.wait(lambda windows: HOME in windows and self.pipes.event.connected, "no home or events", 12)
        self.pump(.6)
        warm = case == "warm_reuse"
        target = "beta" if warm else "alpha"
        if warm:
            self.show("quicklook", PREVIEW)
            self.preview("alpha", "before")
        self.show("search", SEARCH, repeat=case == "double_space")
        hwnd = self.seen[SEARCH]
        self.compact(hwnd, "empty")
        if case == "clear_reopen":
            self.search(hwnd, "beta")
            press(self.app, hwnd, "escape")
            self.pump(.35)
            self.compact(hwnd, "cleared")
            self.show("search", SEARCH)
        self.search(hwnd, target)
        self.expected.add(PREVIEW)
        count = 2 if case == "double_space" else 1
        self.report.update(trigger="down+space", trigger_count=count)
        press(self.app, hwnd, "down")
        self.pump(.08)
        press(self.app, hwnd, "space", count)
        self.preview(target, "after")
        first = self.report["previews"][-1]["qpc_ns"]
        self.report["space_to_sample_ms"] = (first - self.report["keys"][-count][0]) / 1e6
        self.pump(.7)
        self.preview(target, "settled")
        self.poll()
        self.app.quit(self.pipes)


def run_case(name, source, folder, verified, before, result):
    result["ok"] = False
    try:
        env = prepare(source, folder, verified)
        files = fixtures(folder)
        with ExitStack() as stack:
            app = Session(stack, result, before)
            pipes = Pipes(stack, files, result)
            env.update(pipes.env)
            default = files["alpha" if name == "warm_reuse" else "beta"]
            app.launch(folder, pipes.args, env, default)
            Scenario(app, pipes, folder, result).run(name)
    finally:
        result["after"] = isolation_state()
        require(result["after"] == before, "desktop or clipboard changed, stopping")
        inspect_path(folder, True)
        result["panic"] = [p.name for p in folder.iterdir() if p.name.lower().startswith("gpui-panic-")]
    result["ok"] = (not result["panic"] and result["exit"] == "0x00000000"
                    and result["active_before_cleanup"] == result["active_after_cleanup"] == 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("candidate")
    parser.add_argument("baseline")
    args = parser.parse_args()
    inspect_path(BUILD / "tmp", True)
    if not os.path.lexists(OUTPUT):
        OUTPUT.mkdir()
    inspect_path(OUTPUT, True)
    run = OUTPUT / uuid.uuid4().hex
    run.mkdir()
    inspect_path(run, True)
    print(run, flush=True)
    report = {"ok": False, "cases": {}}
    try:
        checked(USER.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4)))
        source = input_path(args.candidate, True)
        baseline = input_path(args.baseline, False)
        sys.path.insert(0, str(ROOT / "scripts"))
        import release_build
        release_build.verify_pair(ROOT, source, baseline)
        report.update(source=str(source), baseline=str(baseline))
        verified = report["verified"] = validate(source, baseline)
        before = report["before"] = isolation_state()
        for name in CASES:
            result = report["cases"][name] = {}
            try:
                run_case(name, source, run / name, verified, before, result)
            except Exception:
                result["error"] = traceback.format_exc()
                result["timeout"] = bool(result.get("watchdog") or "TimeoutError:" in result["error"])
                if (result.get("isolation_changed") or result.get("after") != before
                        or result.get("active_after_cleanup") != 0 or result.get("total_processes") != 1):
                    raise
            print(name, result["ok"], result.get("exit"), result["panic"], flush=True)
        require(isolation_state() == before, "final isolation mismatch")
        require(verified == validate(source, baseline), "candidate changed during run")
        report["ok"] = all(report["cases"][name]["ok"] for name in CASES)
    except Exception:
        report["error"] = traceback.format_exc()
        print(report["error"])
    finally:
        cases = report["cases"]
        samples = sorted(c["space_to_sample_ms"] for c in cases.values() if "space_to_sample_ms" in c)
        report["failed"] = [name for name, c in cases.items() if not c.get("ok")]
        report["timeouts"] = [name for name, c in cases.items() if c.get("timeout")]
        report["unrun"] = sorted(set(CASES) - cases.keys())
        if samples:
            # PrintWindow sampling includes the controller's polling delay.
            report["space_to_valid_sample_ms"] = {
                "count": len(samples), "p50": statistics.median(samples),
                "p95": samples[math.ceil(.95 * len(samples)) - 1], "max": max(samples)}
        with (run / "report.json").open("x", encoding="utf-8") as out:
            json.dump(report, out, ensure_ascii=False, indent=2)
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())

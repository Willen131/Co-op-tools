# Purpose: bind the six portable executables to one integrated release build.
# Entry: python -B scripts/release_build.py --verify
# Scope: fixed project paths, no artifact discovery or product execution.
# Thread: build_release.ps1 owns the build mutex, verification is read-only.
# Ownership: only product files, assets, translations and the flag are replaced.
# Failure: mixed inputs or an interrupted installation invalidate the candidate.
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import struct
import tempfile
import time
import tomllib
import uuid

import package_release as pkg
from gates import verify_pe_imports
from package_release import Entry, checked, inspect, require

INTEGRATED = ".build/integrated"
CANDIDATE = "bin/release"
BASELINE = INTEGRATED + "/baseline-release.json"
FINGERPRINT = INTEGRATED + "/fingerprint-release.json"
FOLDERS = dict(host="apps/coop_tools_host", guard="apps/coop_tools_host", service="apps/coop_tools_search_svc",
               cli="apps/coop_tools_cli", viewer="ui_host/photo_viewer", shell="gpui")
ORIGINS = {role: f"{INTEGRATED}/{FOLDERS[role]}/{name}" for role, name in pkg.PRODUCTS.items()}
OWNED = {*pkg.PRODUCTS.values(), "assets", "resources", "portable.flag"}
HISTORICAL = ((".build/relux", "Clean Preview "),
              (INTEGRATED + "/apps/coop_tools_host", "host test 便携 "))
CRT_CONFIG = ".cargo/config.toml"
SHELL_CRT_CONFIG = "ui_host/gpui_shell/" + CRT_CONFIG


def check_crt(root, name):
    path = checked(root, name)
    target = tomllib.loads(path.read_text(encoding="utf-8-sig"))["target"]["x86_64-pc-windows-msvc"]
    require(target["rustflags"] == ["-C", "target-feature=+crt-static"], f"invalid static CRT flags: {name}")


def historical_candidates(root):
    for folder, prefix in HISTORICAL:
        parent = root
        for part in folder.split("/"):
            parent = parent / part
            if not os.path.lexists(parent):
                break
            inspect(parent, True)
        else:
            for child in parent.iterdir():
                if child.name.casefold().startswith(prefix.casefold()):
                    inspect(child, True)
                    require(child.resolve(strict=True).parent == parent.resolve(strict=True)
                            and child.resolve().is_relative_to(root.resolve(strict=True)),
                            f"candidate escapes build tree: {child}")
                    yield child


def clear_candidates(root):
    # Only the two generated fixture families are disposable. Inspect every
    # descendant first so a junction or hardlink aborts before any removal.
    inspect(root, True)
    stale = list(historical_candidates(root))
    for folder in stale:
        for _ in pkg.walk(folder):
            pass
    for folder in stale:
        inspect(folder, True)
        require(folder.resolve(strict=True) == root.resolve(strict=True) / folder.relative_to(root),
                f"candidate changed: {folder}")
        shutil.rmtree(folder)
    require(not list(historical_candidates(root)), "historical candidates remain")


def build_inputs(root):
    # Fingerprint static CRT policies in the checkout and extracted sources.
    # Older source inventories without a root policy use the package walker.
    if not os.path.lexists(root / CRT_CONFIG):
        return pkg.source_files(root)
    check_crt(root, CRT_CONFIG)
    files = {CRT_CONFIG: Entry.read(checked(root, CRT_CONFIG))}
    for name in (*pkg.ROOT_SOURCE, "resources/i18n/verify.py", "resources/i18n/test_verify.py"):
        if name not in (".gitignore", pkg.MODEL_INDEX) and not name.endswith(".md"):
            files[name] = Entry.read(checked(root, name))
    for folder in pkg.SOURCE_DIRS:
        for path in pkg.walk(checked(root, folder, True), source=True):
            relative = path.relative_to(root)
            name = relative.as_posix()
            if path.suffix.lower() in {".pyc", ".pdb", ".obj", ".dmp", ".log", ".md"}:
                continue
            if name == SHELL_CRT_CONFIG:
                check_crt(root, name)
            else:
                require(not any(part.startswith(".") for part in relative.parts), f"private path {name}")
                require(path.name in {"Cargo.lock", "CMakeLists.txt", "LICENSE-APACHE"}
                        or path.suffix in pkg.SOURCE_EXT, f"unreviewed source path {name}")
            files[name] = Entry.read(path)
    return files


def source_hash(root):
    # Documentation and the external model index are independently bound by the
    # package inventory. Regenerating the code map does not change the build.
    files = {name: entry for name, entry in build_inputs(root).items()
             if not name.endswith(".md") and name not in (".gitignore", pkg.MODEL_INDEX)}
    return pkg.inventory(files | pkg.resources(root, project=True))


def marker(build_id):
    return ("CoopTools.Release.v1=" + build_id).encode("ascii")


def pe_timestamp(raw, build_id, relative):
    image = verify_pe_imports.Image(raw)
    offset, = struct.unpack_from("<I", raw, 60)
    timestamp, = struct.unpack_from("<I", raw, offset + 8)
    base, size = image.directory(2)
    resources = raw[base:base + size]
    require(not image.dll and resources.count(b"CoopTools.Release.v1=") == 1 and marker(build_id) in resources,
            f"missing or mixed release identity: {relative}")
    return timestamp


def fingerprint(root, build_id, started, finished):
    require(re.fullmatch(pkg.HEX + "-[0-9a-f]{32}", build_id), "invalid build identity")
    tree = source_hash(root)
    require(tree == build_id[:64], "source changed since build started")
    require(type(started) is int and type(finished) is int and 0 < started <= finished <= int(time.time()),
            "invalid build interval")
    images = {}
    files = {}
    for role, relative in ORIGINS.items():
        item = Entry.read(checked(root, relative))
        timestamp = pe_timestamp(item.content(), build_id, relative)
        # GPUI build.rs uses /BREPRO. That COFF field is a content tag, not
        # wall time. Bind it exactly and check the merged file's write time.
        if role == "shell":
            written = int(inspect(item.path).st_mtime)
            require(started <= written <= finished, "stale merged shell timestamp")
        else:
            require(started <= timestamp <= finished, f"stale PE timestamp: {relative}")
        written_ns = inspect(item.path).st_mtime_ns
        require(started <= written_ns // 1_000_000_000 <= finished, f"stale write timestamp: {relative}")
        images[role] = dict(**item.identity(), origin=relative, pe_timestamp=timestamp, written_ns=written_ns)
        files[item.path.name] = item
    return dict(build_id=build_id, source_sha256=tree, started=started, finished=finished, images=images), files


def check_runtime(folder, expected):
    require(not inspect(checked(folder, "portable.flag")).st_size, "expected empty portable.flag")
    require({p.name for p in checked(folder, "resources", True).iterdir()} == {"i18n"},
            "unexpected resource directory")
    require(pkg.inventory(pkg.resources(folder)) == pkg.inventory(expected), "runtime resource mismatch")


def verify(root):
    require(not list(historical_candidates(root)), "historical release candidates remain")
    candidate = checked(root, CANDIDATE, True)
    recorded = pkg.parse(Entry.read(checked(root, FINGERPRINT)).content())
    actual, files = fingerprint(root, recorded["build_id"], recorded["started"], recorded["finished"])
    require(actual == recorded, "integrated PE fingerprint changed")
    baseline = Entry.read(checked(root, BASELINE))
    require(pkg.parse(baseline.content()) == [item.identity() for item in files.values()], "baseline changed")
    products = pkg.products(candidate, baseline)
    require(len(products) == 6 and set(products) == set(pkg.PRODUCTS.values()), "expected six products")
    for role, name in pkg.PRODUCTS.items():
        product = products[name]
        image = actual["images"][role]
        require(inspect(product.path).st_mtime_ns == image["written_ns"], f"release timestamp mismatch: {name}")
        require(product.sha256 == image["sha256"], f"release fingerprint mismatch: {name}")
    check_runtime(candidate, pkg.resources(root, project=True))
    return candidate, baseline, products


def verify_pair(root, candidate, baseline):
    require(candidate == root / CANDIDATE and baseline == root / BASELINE,
            f"expected {CANDIDATE} and {BASELINE}")
    _, receipt, _ = verify(root)
    return pkg.parse(receipt.content())


def install(root, private, candidate):
    # Never enumerate data or models. Move the prior owned items aside until
    # both the independent receipts and the installed tree have been checked.
    for path in candidate.iterdir():
        require(path.name in OWNED | {"data", "models", "ocr-models"}, f"unexpected item {path}")
        directory = path.name not in {*pkg.PRODUCTS.values(), "portable.flag"}
        inspect(path, directory)
        if path.name in ("assets", "resources"):
            for child in pkg.walk(path):
                require(child.suffix in {".svg", ".json", ".ico"} or
                        child.relative_to(candidate).as_posix() in {
                            "assets/brand/coop_brand_64.png", "assets/brand/coop_brand_128.png"},
                        f"unmanaged resource {child}")
    targets = [candidate / name for name in sorted(OWNED)] + [root / BASELINE, root / FINGERPRINT]
    moved = []
    try:
        for target in targets:
            backup = private / ("old-" + target.name)
            if os.path.lexists(target):
                inspect(target, target.name in ("assets", "resources"))
                target.rename(backup)
            moved.append((target, backup))
            (private / target.name).rename(target)
        verify(root)
    except BaseException:
        for target, backup in reversed(moved):
            if os.path.lexists(target):
                target.rename(private / target.name)
            if backup.exists():
                backup.rename(target)
        raise


def assemble(root, build_id, started):
    record, files = fingerprint(root, build_id, started, int(time.time()))
    clear_candidates(root)
    runtime = pkg.resources(root, project=True)
    with tempfile.TemporaryDirectory(dir=checked(root, INTEGRATED, True)) as tmp:
        private = Path(tmp)
        for name, entry in (files | runtime).items():
            target = private / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(entry.content())
            if name in files:
                written = inspect(entry.path).st_mtime_ns
                os.utime(target, ns=(written, written))
        (private / "portable.flag").touch()
        check_runtime(private, runtime)
        require(verify_pe_imports.audit(private) == 0, "release PE verification failed")
        for receipt, value in ((BASELINE, [item.identity() for item in files.values()]), (FINGERPRINT, record)):
            (private / Path(receipt).name).write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")
        for folder in (root / "bin", root / CANDIDATE):
            folder.mkdir(exist_ok=True)
            inspect(folder, True)
        install(root, private, root / CANDIDATE)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--verify", action="store_true")
    action.add_argument("--clean-candidates", action="store_true", help="remove obsolete test/preview copies")
    action.add_argument("--identity", action="store_true", help="for build_release.ps1")
    action.add_argument("--assemble", metavar="BUILD_ID", help="for build_release.ps1")
    parser.add_argument("--started", type=int)
    args = parser.parse_args()
    if args.clean_candidates:
        clear_candidates(pkg.ROOT)
        return
    if args.identity:
        print(source_hash(pkg.ROOT) + "-" + uuid.uuid4().hex)
        return
    if args.assemble:
        assemble(pkg.ROOT, args.assemble, args.started)
    else:
        verify(pkg.ROOT)
    print(f"Verified {CANDIDATE} (6 PE images). See {FINGERPRINT}")


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        sys.exit(f"BLOCKED: {error}")

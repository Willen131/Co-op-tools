# Purpose: plan, publish and independently verify the three 0.1.0 release archives.
# Entry: py -3 -B scripts/package_release.py --build release --plan
# Scope: fixed repository inputs and same-build verification evidence.
# Thread: single controller, no product execution or desktop interaction.
# Ownership: private staging under .build/relux, exclusive publication of dist.
# Failure: missing evidence, unexpected paths or any byte mismatch block publication.
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import os
import re
import stat
import tempfile
import tomllib
import xml.etree.ElementTree as ET
import zipfile
from dataclasses import dataclass
from pathlib import Path, PureWindowsPath
from types import SimpleNamespace

ROOT = Path(__file__).absolute().parents[1]
PREFIX = "Co-op-Tools-v0.1.0-"
PORTABLE, ADDON, SOURCE = (PREFIX + key + ".zip" for key in ("win64-portable", "ocr-models-addon", "source"))
SUMS = "SHA256SUMS.txt"
PRODUCTS = dict(host="CoopTools.exe", guard="CoopTools_KeyGuard.exe", service="CoopTools_SearchService.exe",
                cli="coop-tools-cli.exe", viewer="CoopTools_PhotoViewer.exe", shell="CoopTools_GpuiShell.exe")
DOCS = ("LICENSE", "LICENSE-EXCEPTION.md", "NOTICE.md", "THIRD_PARTY_NOTICES.txt", "使用说明.txt", "OCR_MODELS.md")
MODEL_INDEX = "ocr-models.sha256"
CARGO_CONFIGS = {".cargo/config.toml", "ui_host/gpui_shell/.cargo/config.toml"}
ROOT_SOURCE = (".gitignore", "Cargo.toml", "Cargo.lock", "CMakeLists.txt", "vcpkg.json", "CODEBASE_MAP.md",
               "README.md", MODEL_INDEX, ".cargo/config.toml")
SOURCE_DIRS = ("apps", "crates", "include", "libs", "modules", "scripts", "tests", "ui_host")
SOURCE_EXT = set(".c .cpp .h .hpp .inc .rs .toml .cmake .manifest .rc .py .ps1 .patch".split())
SKIP = {"__pycache__", "target", ".cargo_target", ".git", ".vs", ".idea", ".venv", ".pytest_cache",
        "data", "models", "node_modules", "dist", ".build", "out", "build", "vcpkg_installed", ".agent_bus"}
GATES = {"supervisor", "ux-capture", "acceptance", "license", "pe-imports", "architecture", "ux",
         "ctest", "i18n", "map"}
HEX = r"[0-9a-f]{64}"


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def unique(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, f"duplicate JSON field {key}")
        result[key] = value
    return result


def parse(raw):
    def invalid(number):
        raise ValueError("non-finite number " + number)
    return json.loads(raw.decode("utf-8-sig"), object_pairs_hook=unique, parse_constant=invalid)


def name_ok(name):
    require(isinstance(name, str) and name, "empty or invalid path")
    for part in name.split("/"):
        reserved = os.path.isreserved(part) if hasattr(os.path, "isreserved") else PureWindowsPath(part).is_reserved()
        require(part and part == part.rstrip(". ") and not re.search(r'[\\:*?"<>|\x00-\x1f]', part)
                and not reserved, f"unsafe relative name {name!r}")
    return name


def inspect(path, directory=False):
    s = path.lstat()
    require(not (getattr(s, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)
            and (stat.S_ISDIR(s.st_mode) if directory else stat.S_ISREG(s.st_mode) and s.st_nlink == 1),
            f"unexpected file type, link or reparse point: {path}")
    return s


def checked(root, name, directory=False):
    inspect(root, True)
    parts = name_ok(name).split("/")
    for part in parts[:-1]:
        root = root / part
        inspect(root, True)
    path = root / parts[-1]
    inspect(path, directory)
    return path


def walk(base, *, source=False):
    inspect(base, True)
    for child in sorted(base.iterdir()):
        name_ok(child.name)
        if stat.S_ISDIR(child.lstat().st_mode):
            inspect(child, True)
            if not source or child.name.lower() not in SKIP:
                yield from walk(child, source=source)
        else:
            inspect(child)
            yield child


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


@dataclass(frozen=True)
class Entry:
    path: Path | None
    size: int
    sha256: str

    @classmethod
    def read(cls, path):
        size = inspect(path).st_size
        with path.open("rb") as stream:
            sha = hashlib.file_digest(stream, "sha256").hexdigest()
        return cls(path, size, sha)

    def identity(self):
        return dict(name=self.path.name, size=self.size, sha256=self.sha256)

    def content(self):
        if self.path is None:
            return b""
        checked(ROOT, self.path.relative_to(ROOT).as_posix())
        raw = self.path.read_bytes()
        require(len(raw) == self.size and digest(raw) == self.sha256, f"input changed: {self.path}")
        return raw


def insert(entries, name, entry):
    name_ok(name)
    require(name not in entries, f"duplicate entry {name}")
    entries[name] = entry


def inventory(entries):
    seen = {}
    for name in sorted(entries):
        parts = name_ok(name).split("/")
        for i in range(1, len(parts) + 1):
            sub = "/".join(parts[:i])
            key = sub.casefold()
            require(key not in seen or (i < len(parts) and seen[key] == sub + "/"), f"name conflict {name}")
            seen[key] = sub + ("/" if i < len(parts) else "")
    return digest("".join(f"{entries[k].sha256}  {k}\n" for k in sorted(entries)).encode())


def products(candidate, baseline):
    names = set(PRODUCTS.values())
    rows = parse(baseline.content())
    require(type(rows) is list and len(rows) == 6 and {r["name"] for r in rows} == names,
            "expected six distinct baseline entries")
    for path in candidate.iterdir():
        require(path.name in names | {"assets", "resources", "portable.flag", "data", "models", "ocr-models"},
                f"unexpected candidate item {path.name}")
        inspect(path, path.name not in names | {"portable.flag"})
    entries = {}
    for row in rows:
        name = row["name"]
        entry = Entry.read(checked(candidate, name))
        require(type(row["size"]) is int and row["size"] == entry.size and row["sha256"].lower() == entry.sha256,
                f"baseline mismatch {name}")
        with entry.path.open("rb") as stream:
            require(stream.read(2) == b"MZ", f"missing MZ {name}")
        insert(entries, name, entry)
    return entries


def licenses(root):
    docs = {name: Entry.read(checked(root, name)) for name in DOCS}
    require(all(entry.size and not entry.content().startswith(b"MZ") for entry in docs.values()),
            "invalid release documentation")
    notices = {}
    for path in walk(checked(root, "third_party/notices", True)):
        entry = Entry.read(path)
        name = path.relative_to(root).as_posix()
        require(name == f"third_party/notices/{entry.sha256}.txt" and entry.size
                and not entry.content().startswith(b"MZ"), f"invalid notice {name}")
        insert(notices, name, entry)
    ocr = docs["OCR_MODELS.md"].content().decode("utf-8-sig")
    refs = set(re.findall(r"third_party/notices/[^)\s\]<>]+", ocr))
    require(refs and refs <= notices.keys(), "unresolved OCR license links")
    index = docs["THIRD_PARTY_NOTICES.txt"].content() + docs["NOTICE.md"].content()
    required = {"third_party/notices/" + n for n in re.findall(HEX + r"\.txt", index.decode("utf-8-sig"))}
    require(required and required <= notices.keys(), "unresolved dependency notice")
    return docs | notices, {"OCR_MODELS.md": docs["OCR_MODELS.md"]} | {n: notices[n] for n in refs}


def models(root, candidate, index):
    items = {}
    for line in index.content().decode("utf-8-sig").splitlines():
        sha, name = line.split()
        require(re.fullmatch(HEX, sha.lower()) and re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9_.-]*\.onnx", name)
                and name not in items, "invalid OCR checksum row")
        items[name] = sha.lower()
    require(len(items) == 8, "expected eight distinct OCR models")
    folders = [p for p in candidate.iterdir() if p.name in ("models", "ocr-models")]
    require(len(folders) <= 1, "ambiguous model roots")
    folder = folders[0] if folders else checked(root, ".build/ocr-models", True)
    entries = {}
    for path in walk(folder):
        name = path.relative_to(folder).as_posix()
        if name.endswith(".err") and name[:-4] in items:
            continue
        require(name in items, f"unexpected model file {name}")
        entry = Entry.read(path)
        require(entry.size and entry.sha256 == items[name], f"OCR digest mismatch {name}")
        insert(entries, "models/" + name, entry)
    require(len(entries) == 8, "missing OCR files")
    return entries


def resources(base, *, project=False):
    entries = {}
    for folder in ("assets", "resources/i18n"):
        for path in walk(checked(base, folder, True), source=project):
            name = path.relative_to(base).as_posix()
            if project and name in ("resources/i18n/README.md", "resources/i18n/verify.py", "resources/i18n/test_verify.py"):
                continue
            require(re.fullmatch(r"assets/(brand/coop\.ico|icons/(tool-map|manifest)\.json|"
                                 r"(brand|icons|illustrations)/[A-Za-z0-9_-]+\.svg)|"
                                 r"resources/i18n/(languages\.manifest|(hud|locales)/[a-zA-Z-]+)\.json", name),
                    f"unexpected runtime resource {name}")
            entry = Entry.read(path)
            require(entry.size, f"empty resource {name}")
            if path.suffix == ".json":
                parse(entry.content())
            elif path.suffix == ".ico":
                require(entry.content().startswith(b"\0\0\1\0"), "invalid brand ICO")
            else:
                svg = ET.fromstring(entry.content())
                require(svg.tag.rsplit("}", 1)[-1] == "svg" and
                        all(node.tag.rsplit("}", 1)[-1].lower() != "script" for node in svg.iter()),
                        f"invalid or scripted SVG {name}")
            insert(entries, name, entry)
    locales = {Path(k).stem for k in entries if k.startswith("resources/i18n/locales/")}
    hud = {Path(k).stem for k in entries if k.startswith("resources/i18n/hud/")}
    require(len(locales) == 16 and hud == locales and {"en", "zh"} <= locales and
            {"assets/brand/coop.ico", "assets/icons/tool-map.json", "assets/icons/manifest.json",
             "resources/i18n/languages.manifest.json"} <= entries.keys(), "incomplete runtime resources")
    return entries


def model_index(root):
    private = ".agent_bus/" + MODEL_INDEX
    return checked(root, private if os.path.lexists(root / private) else MODEL_INDEX)


def public_path(package, name):
    if package == SOURCE and (name == ".gitignore" or name in CARGO_CONFIGS):
        return True
    return not any(p.startswith(".") or re.search(r"(?i)^(credentials?|secrets?|tokens?|cookies?)[.-]", p)
                   for p in name.split("/"))


def source_files(root):
    result = {}
    for folder in SOURCE_DIRS:
        for path in walk(checked(root, folder, True), source=True):
            name = path.relative_to(root).as_posix()
            if path.suffix.lower() in {".pyc", ".pdb", ".obj", ".dmp", ".log"}:
                continue
            require(path.name in {"Cargo.lock", "CMakeLists.txt", "LICENSE-APACHE", "README.md"}
                    or path.suffix in SOURCE_EXT, f"unreviewed source path {name}")
            require(public_path(SOURCE, name), f"private path {name}")
            insert(result, name, Entry.read(path))
    for name in (*ROOT_SOURCE, "resources/i18n/README.md", "resources/i18n/verify.py", "resources/i18n/test_verify.py"):
        # Only the eight public checksums can cross from the controller tree.
        # The extracted source archive can rebuild without a private bus.
        path = model_index(root) if name == MODEL_INDEX else checked(root, name)
        insert(result, name, Entry.read(path))
    require({*CARGO_CONFIGS, "ui_host/gpui_shell/Cargo.lock", "ui_host/gpui_shell/Cargo.toml",
             "ui_host/gpui_shell/patches/gpui-pre-windows/frames.patch", "scripts/package_release.py",
             "scripts/gates/test_package_release.py", "scripts/run_chaos_soak.py",
             "scripts/build_release.ps1", "scripts/build_gpui.ps1", "scripts/release_build.py",
             "scripts/gates/test_release_build.py"} <= result.keys(),
            "incomplete source tree")
    for name, entry in result.items():
        text = entry.content().decode("utf-8-sig")
        require("\0" not in text and not text.startswith("MZ") and not re.search(
            r"-----BEGIN (?:[A-Z0-9 ]+ )?PRIVATE KEY-----|(?:gh[pousr]_|github_pat_|sk-)[A-Za-z0-9_-]{30,}"
            r"|(?im:^\s*(?:api[_-]?key|password|token|secret)\s*[:=]\s*['\"][^'\"\n]{8,}['\"])", text),
            f"binary or possible credential in {name}")
        if name in CARGO_CONFIGS:
            # These two files carry only the reproducible static CRT policy.
            flags = {"rustflags": ["-C", "target-feature=+crt-static"]}
            require(tomllib.loads(text) == {"target": {"x86_64-pc-windows-msvc": flags}},
                    f"unexpected Cargo configuration in {name}")
    return result


def check_contents(packages):
    for package, entries in packages.items():
        forbidden = SKIP - ({"models"} if package == ADDON else set())
        for name in entries:
            parts = name_ok(name).casefold().split("/")
            require(public_path(package, name) and not forbidden.intersection(parts)
                    and not parts[-1].endswith((".pdb", ".obj", ".pyc", ".dmp")),
                    f"private or generated archive member {name}")
            if name.lower().endswith((".exe", ".dll")):
                require(package == PORTABLE and name in PRODUCTS.values(), f"unexpected archive PE {name}")


def plan(root, number="release"):
    require(number == "release", "numbered candidates retired; use --build release")
    from release_build import verify as verify_build
    candidate, baseline, pes = verify_build(root)
    docs, addon = licenses(root)
    source = source_files(root)
    runtime = resources(candidate)
    originals = resources(root, project=True)
    require(inventory(runtime) == inventory(originals), "candidate and project runtime resources differ")
    weights = models(root, candidate, source[MODEL_INDEX])
    table = docs["OCR_MODELS.md"].content().decode("utf-8-sig").splitlines()
    for name, model in weights.items():
        require(any(f"[{Path(name).name}]" in line and model.sha256 in line.lower() for line in table),
                f"model not documented or wrong checksum: {name}")
    packages = {
        PORTABLE: pes | {"portable.flag": Entry(None, 0, digest(b""))} | runtime | docs,
        ADDON: addon | weights,
        SOURCE: source | originals | docs,
    }
    check_contents(packages)
    hashes = {name: inventory(items) for name, items in packages.items()}
    return SimpleNamespace(root=root, candidate=candidate, baseline=baseline, packages=packages, hashes=hashes,
                           resources={k: v.sha256 for k, v in (runtime | weights).items()})


def check_soak_record(release, data, mode):
    require(data["mode"] == mode and data["status"] == "passed" and data["release_pass"] is (mode == "full")
            and data["errors"] == [] and data["dumps"] == [] and not data.get("phase_failures")
            and not data.get("pixel_cleanup_errors"), f"unsuccessful {mode} soak")
    require(data["candidate"] == str(release.candidate) and data["baseline"] == release.baseline.identity(),
            f"{mode} soak baseline mismatch")
    require(set(data["files"]) == set(PRODUCTS) | {"probe"}, "soak PE inventory")
    for role, name in PRODUCTS.items():
        entry = release.packages[PORTABLE][name]
        require(data["files"][role] == dict(source=str(entry.path), **entry.identity()), f"soak PE mismatch {name}")
    if mode == "full":
        audit = data["checks"]["audit"]
        require(audit["hotkeys"] == 1000 and audit["page_cells"] == 800 and data["checks"]["pages"]["pages"] == 5600,
                "incomplete storm or page matrix")


def check_soak(release, receipt):
    # Reuse the real runner's read-only audit. Never instantiate Run (creates a sandbox).
    import run_chaos_soak as soak
    session = soak.session_name(receipt["session"])
    for mode, suffix in (("tray", "-tray"), ("full", "")):
        folder = checked(release.root, ".build/u4soak/" + session + suffix, True)
        result = Entry.read(checked(folder, "result.json"))
        if mode == "full":
            require(result.sha256 == receipt["soak_sha256"], "soak report digest mismatch")
        data = parse(result.content())
        check_soak_record(release, data, mode)
        require(soak.complete(data), "incomplete soak phases")
        manifest = Entry.read(checked(folder, "resources.json"))
        require(data["resources"] == dict(files=len(release.resources), sha256=manifest.sha256)
                and parse(manifest.content()) == release.resources, "soak resource mismatch")
        for path in walk(folder):
            require(path.suffix.lower() != ".dmp", "unexpected dump")
        for name in PRODUCTS.values():
            require(Entry.read(checked(folder, name)).identity() == release.packages[PORTABLE][name].identity(),
                    f"{mode} staged executable changed {name}")
    require(soak.audit(SimpleNamespace(root=folder, data=data)) == data["checks"]["audit"], "soak replay mismatch")


def check_picker_capture(report, theme, png):
    # Desktop capture must remain disabled on the picker. Authenticate the
    # product's synthetic fixture canvas separately from its timing witness.
    checks = str(ROOT / "tests/stability_soak")
    if checks not in sys.path:
        sys.path.insert(0, checks)
    import picker_present

    group = report["themes"][theme]
    row = group["scenes"]["picker"]
    target = group["target"]
    hosts = [p for p in group["processes"] if p["image"] == "CoopTools.exe"]
    require(len(hosts) == 1 and hosts[0]["pid"] == row["pid"] and hosts[0]["exit_code"] == 0
            and hosts[0]["running"] is False, "unverified picker host")
    require(row["wda"] == 17 and row["source"] == picker_present.SOURCE
            and row["canvas_source"] == picker_present.CANVAS_SOURCE
            and row["visible"] is True and row["foreground"] == row["hwnd"]
            and row["copied"] == target["rgb"] == "#2385C1" and row["point"] == target["point"] == [96, 96],
            "unverified protected picker or swatch")
    freq = report["qpc_hz"]
    require(type(freq) is int and freq > 0 and type(row["start_qpc"]) is int, "invalid picker clock")
    start = row["start_qpc"] * 1_000_000_000 // freq
    proof = row["submission"]
    require(proof["dpi"] == row["dpi"] and proof["qpc_hz"] == freq, "picker geometry or clock mismatch")
    end = picker_present.audit(proof, start, row["pid"], row["hwnd"], hosts[0]["creation"],
                               1, target["hwnd"], theme)
    require(0 < end - start <= 35_000_000 and row["ms"] == (end - start) / 1_000_000,
            "late or inconsistent picker presentation")
    require(picker_present.audit_canvas(proof, png, theme), "invalid picker canvas")


def capture(release, path, report):
    require(report["mode"] == "live" and report["state"] == "captured" and report["gaps"] == []
            and report["limits_exceeded"] == [] and report["candidate"] == str(release.candidate)
            and report["baseline"] == parse(release.baseline.content())
            and report["baseline_path"] == str(release.baseline.path), "missing/mismatched live capture")
    scenes = set("home search-empty search-results ocr-loading ocr-text ocr-empty clipboard recorder "
                 "f3 f3-toolbar f1 f1-hover f1-secondary picker toast".split())
    canvases = {}
    for theme in ("clay-light", "clay-dark", "blue-light", "blue-dark"):
        records = report["themes"][theme]["scenes"]
        require(report["themes"][theme]["cleanup"] is True and scenes <= records.keys(),
                f"incomplete {theme} capture or cleanup")
        require(records["home"]["theme_pixels"]["matches"] is True and records["ocr-loading"]["before_result"]
                and all(records[s]["result_verified"] for s in ("ocr-empty", "ocr-text")),
                f"unverified theme or OCR state {theme}")
        for name in scenes:
            record = records[name]
            image = record.get("file-final") or record.get("file")
            if name == "picker":
                require("file-final" not in record and image and image["name"] == "picker.png",
                        "picker must use its original canvas")
            require(record["scene"] == name and not record.get("timeout")
                    and type(record.get("wda")) is int and record["wda"] == (17 if name == "picker" else 0)
                    and image and image["name"] in (name + ".png", name + "-final.png"),
                    f"invalid visual proof {theme}/{name}")
            entry = Entry.read(checked(path.parent, theme + "/" + image["name"]))
            require(entry.sha256 == image["sha256"] and entry.content().startswith(b"\x89PNG\r\n\x1a\n"),
                    f"missing visual evidence {theme}/{name}")
            if name == "picker":
                canvases[theme] = entry.content()
                check_picker_capture(report, theme, canvases[theme])
    capture_tests = str(ROOT / "tests/ux_capture")
    if capture_tests not in sys.path:
        sys.path.insert(0, capture_tests)
    import picker_capture
    require(picker_capture.audit_matrix(report, canvases) is True, "inconsistent picker capture matrix")


def evidence_file(root, name):
    require(name_ok(name).startswith(".build/") and Path(name).suffix in {".txt", ".log", ".json", ".md"},
            "use a project-relative evidence file under .build/")
    return Entry.read(checked(root, name))


def check_gates(release, receipt, extra):
    require(receipt["baseline_sha256"] == release.baseline.sha256 and receipt["packages"] == release.hashes,
            "receipt covers different inputs")
    gates = receipt["gates"]
    missing = (GATES | set(extra)) - gates.keys()
    require(not missing, f"missing gates {sorted(missing)}")
    patterns = {"ctest": r"100% tests passed, 0 tests failed out of [1-9]\d*",
                "architecture": r"architecture: 0 violation\(s\)", "ux": r"Scanned \d+ source files and 16 locales, 0 findings",
                "i18n": r"PASS 16 x \d+ leaves", "map": r"map current \(\d+ files\)",
                "pe-imports": r"PE images checked=6 failed=0"}
    for key, gate in gates.items():
        require(type(gate["exit_code"]) is int and gate["exit_code"] == 0 and gate["status"] == "passed",
                f"failed gate {key}")
        file = evidence_file(release.root, gate["path"])
        require(file.size and file.sha256 == gate["sha256"], f"changed evidence {key}")
        raw = file.content()
        if key == "ux-capture":
            capture(release, file.path, parse(raw))
            continue
        text = raw.decode("utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig")
        if key == "supervisor":
            require(f"Controller output: .build/u4soak/runner/{receipt['session']}.log" in text
                    and text.strip().endswith("ST-01 supervisor exit 0"), "missing same-session supervisor success")
        elif key in patterns:
            require(re.search(patterns[key], text), f"no passing summary in {key}")
            if key == "pe-imports":
                require(all(f"PASS {name}: " in text for name in PRODUCTS.values()), "missing PE checks")
        else:
            # Human reviews and additional user gates are explicit, build-bound controller attestations.
            review = parse(raw)
            require(review["gate"] == key and review["status"] == "passed" and review["findings"] == []
                    and review["baseline_sha256"] == release.baseline.sha256 and review["evidence"],
                    f"incomplete review {key}")
            for item in review["evidence"]:
                proof = evidence_file(release.root, item["path"])
                require(proof.size and proof.sha256 == item["sha256"] and proof.path != file.path,
                        f"unverified review attachment {key}")


def evidence(release, name, extra):
    receipt = parse(evidence_file(release.root, name).content())
    check_gates(release, receipt, extra)
    check_soak(release, receipt)


def write_zip(path, entries):
    inventory(entries)
    with zipfile.ZipFile(path, "x", compression=zipfile.ZIP_DEFLATED) as archive:
        for name in sorted(entries):
            info = zipfile.ZipInfo(name)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 0
            info.external_attr = 0x20
            archive.writestr(info, entries[name].content())


def check_zip(path, entries):
    inspect(path)
    with zipfile.ZipFile(path, "r") as archive:
        require(archive.namelist() == sorted(entries), f"unexpected ZIP inventory {path.name}")
        for info in archive.infolist():
            entry = entries[info.filename]
            require(info.orig_filename == info.filename and info.file_size == entry.size and info.create_system == 0
                    and info.external_attr == 0x20 and info.compress_type == zipfile.ZIP_DEFLATED
                    and not info.flag_bits & ~0x800 and digest(archive.read(info)) == entry.sha256,
                    f"ZIP integrity mismatch {info.filename}")


def sums(folder, packages):
    return "".join(f"{Entry.read(checked(folder, name)).sha256}  {name}\n" for name in sorted(packages)).encode()


def verify(folder, packages):
    inspect(folder, True)
    require({p.name for p in folder.iterdir()} == set(packages) | {SUMS}, "unexpected release files")
    for name, entries in packages.items():
        check_zip(checked(folder, name), entries)
    require(checked(folder, SUMS).read_bytes() == sums(folder, packages), "SHA256SUMS mismatch")


def stage(folder, packages):
    inspect(folder, True)
    require(not any(folder.iterdir()), "non-empty staging area")
    for name, entries in packages.items():
        require("/" not in name_ok(name), "archive must use a simple name")
        write_zip(folder / name, entries)
    with (folder / SUMS).open("xb") as stream:
        stream.write(sums(folder, packages))
    verify(folder, packages)


def audit_archived_executables(folder, private, portable=PORTABLE):
    sys.path.insert(0, str(ROOT / "scripts/gates"))
    import verify_pe_imports
    audit = private / "pe"
    audit.mkdir()
    with zipfile.ZipFile(checked(folder, portable)) as archive:
        for name in PRODUCTS.values():
            with (audit / name).open("xb") as stream:
                stream.write(archive.read(name))
    require(verify_pe_imports.audit(audit) == 0, "archived PE import or manifest failure")


def preview_name(name):
    return name.replace(PREFIX, PREFIX + "UNOFFICIAL-PREVIEW-", 1)


def preview_packages(release):
    return {preview_name(name): entries for name, entries in release.packages.items()}


def publish(release, args):
    require(os.name == "nt", "exclusive directory rename requires Windows")
    dest = release.root / "dist"
    require(not os.path.lexists(dest), "dist already exists")
    work = checked(release.root, ".build", True) / "relux"
    work.mkdir(exist_ok=True)
    inspect(work, True)
    packages = preview_packages(release) if args.preview else release.packages
    with tempfile.TemporaryDirectory(dir=work) as private:
        folder = Path(private) / "release"
        folder.mkdir()
        stage(folder, packages)
        audit_archived_executables(folder, Path(private), preview_name(PORTABLE) if args.preview else PORTABLE)
        current = plan(release.root, args.build)
        require(vars(current) == vars(release), "release inputs changed during packaging")
        if not args.preview:
            evidence(current, args.evidence, args.require_gate)
        verify(folder, packages)
        folder.rename(dest)  # Windows fails if the destination appeared concurrently.
    verify(dest, packages)


def main():
    parser = argparse.ArgumentParser(description="Co-op Tools 0.1.0 release controller")
    parser.add_argument("--build", default="release", choices=["release"], help="verified bin/release candidate")
    mode = parser.add_mutually_exclusive_group(required=True)
    for key in ("plan", "publish", "verify", "preview", "verify-preview"):
        mode.add_argument("--" + key, action="store_true")
    parser.add_argument("--evidence", help="project-relative controller receipt under .build/")
    parser.add_argument("--require-gate", action="append", default=[], help="additional mandatory review ID (repeatable)")
    args = parser.parse_args()
    if (args.publish or args.verify) and not args.evidence:
        parser.error("--publish and --verify require --evidence")
    preview = args.preview or args.verify_preview
    if preview and (args.evidence or args.require_gate):
        parser.error("an unofficial preview cannot attest to release gates")
    release = plan(ROOT, args.build)
    packages = preview_packages(release) if preview else release.packages
    print(json.dumps(dict(build=args.build, candidate=str(release.candidate), baseline_sha256=release.baseline.sha256,
                          packages={k: inventory(v) for k, v in packages.items()},
                          counts={k: len(v) for k, v in packages.items()},
                          required_gates=sorted(GATES | set(args.require_gate))), indent=2))
    if args.evidence:
        evidence(release, args.evidence, args.require_gate)
    if args.plan:
        print("PLAN ONLY. No output written. Evidence " + ("checked." if args.evidence else "NOT checked."))
    elif args.verify or args.verify_preview:
        verify(checked(ROOT, "dist", True), packages)
        print("Verified UNOFFICIAL PREVIEW only. No release sign-off." if preview
              else "Verified three archives and SHA256SUMS.")
    else:
        publish(release, args)
        print("UNOFFICIAL PREVIEW in dist. No release sign-off." if preview else "Published and verified dist.")


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        sys.exit(f"BLOCKED: {error}")

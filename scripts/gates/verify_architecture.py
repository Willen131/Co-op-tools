# Purpose: enforce layer boundaries, source contracts and the repository map.
# Entry: py -3 -B scripts/gates/verify_architecture.py [--root PATH]
# Scope: project files only, no caches, work logs or external links.
# Thread: single build worker, deterministic traversal.
# Ownership: read-only, diagnostics on stdout.
# Failure: any violation returns a nonzero exit code.
from __future__ import annotations

import argparse
import os
import posixpath
import re
import sys
from pathlib import Path, PurePosixPath

sys.dont_write_bytecode = True


def ensure_repo_temp(root: Path | None = None, *, create: bool = False) -> Path | None:
    base = (root or Path(__file__).resolve().parents[2]).resolve()
    build = base / ".build"
    if not build.is_dir():
        if not create:
            return None
        build.mkdir(parents=True, exist_ok=True)
    tmp = build / "tmp"
    if not tmp.exists():
        tmp.mkdir(parents=True, exist_ok=True)
    for key in ("TEMP", "TMP"):
        current = os.environ.get(key)
        inside = False
        if current:
            try:
                inside = Path(current).resolve().is_relative_to(base)
            except OSError:
                inside = False
        if not inside:
            os.environ[key] = str(tmp)
    return tmp


ensure_repo_temp()

SKIP = {".git", ".build", ".agent_bus", ".cargo_target", "target", "dist", "out",
        "__pycache__", "node_modules", "vcpkg_installed", ".vs", ".idea", ".venv"}
NATIVE = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".ixx", ".inl", ".inc", ".rs"}
SCRIPTS = {".py", ".ps1", ".bat", ".cmd", ".sh"}
CONFIG = {".json", ".toml", ".rc", ".xml", ".manifest", ".cmake", ".svg", ".yaml", ".yml"}
REGISTERED_ROOTS = {"libs", "crates", "include", "modules", "apps", "ui_host", "tests", "scripts", "resources"}
LAYERS = {"libs/foundation": 0, "libs/platform_win": 1,
          "include/coop": 2, "libs/plugin_sdk": 2,
          "crates/rust_content": 3, "libs/ui_d2d": 3,
          "modules": 4, "apps": 5, "ui_host": 5}
CMAKE_TARGET_LAYERS = {
    "foundation": 0, "coop::foundation": 0, "coop_foundation": 0,
    "platform_win": 1, "coop::platform_win": 1, "coop_platform_win": 1,
    "coop_plugin_sdk": 2, "coop::plugin_sdk": 2, "plugin_sdk": 2,
    "rust_content": 3, "coop::rust_content": 3,
    "coop_ui_d2d": 3, "coop::ui_d2d": 3, "ui_d2d": 3,
    "coop_host_core": 5, "cooptools": 5, "coop_cli_core": 5, "coop-tools-cli": 5,
    "cooptools_searchservice": 5, "coop_photo_viewer_core": 5, "cooptools_photoviewer": 5,
}
CMAKE_TARGET_COMPONENTS = {
    "rust_content": "crates/rust_content", "coop::rust_content": "crates/rust_content",
    "coop_ui_d2d": "libs/ui_d2d", "coop::ui_d2d": "libs/ui_d2d", "ui_d2d": "libs/ui_d2d",
}
BRAND = re.compile(r"tools3000|(?<![a-z0-9])(?:t3k|yy1)(?![a-z0-9])", re.I)
INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)
RUST_PATH = re.compile(r'#\s*\[\s*path\s*=\s*(?:r#*)?"([^"]+)"#*\s*\]')
# Retain literals for UI checks, mask comments without moving line numbers.
TOKENS = re.compile(r'"(?:\\.|[^"\\])*"|//[^\n]*|/\*.*?\*/', re.S)
BUTTON = r"(?:\b(?!MouseButton\b)\w*(?:button|pill|btn)\w*\b)"
WIDTH = r"(?:\.(?:w|width|fixed_width|setwidth)\s*\(\s*(?:px\s*\(\s*)?\d|(?:fixed_?)?width\s*[:=]\s*(?:px\s*\(\s*)?\d)"
GLYPH = r"""(?:L|u8|u|U)?["'](?:[^\s"'\\]|\\u[0-9a-f]{4}|\\U[0-9a-f]{8})["']"""
RULES = [
    ("text-icon", rf"\b\w*(?:icon|glyph|pictogram)\w*\s*(?:[:=(,{{]\s*|\.child\(\s*){GLYPH}"),
    ("text-icon", rf"(?:\.child|drawtextw?|drawicon|render_icon)\s*\(\s*{GLYPH}"),
    ("fixed-button", rf"{BUTTON}[^;{{}}]{{0,220}}?{WIDTH}"),
    ("fixed-button", rf"\b\w*(?:button|pill|btn)\w*width\s*(?:=|:)\s*\d"),
    ("fixed-button", r"\b(?:button|pill|btn)\w*\s*\([^,;\n]*,\s*(?:px\s*\(\s*)?\d+(?:\.\d*)?[fu]?\s*[,)]"),
    ("fixed-button", r'\b(?:createwindow(?:ex)?[aw]?)\s*\(\s*(?:[^,]+,\s*)?L?"button"\s*,(?:[^,]*,){4}\s*\d+'),
    ("socket-listener", r"(?<!std::)\b(?:bind|listen|WSAListen)\s*\("),
    ("native-dialog", r"\bMessageBox(?:Ex|Indirect)?[AW]?\s*\("),
    ("tray-balloon", r"\bNIF_INFO\b"),
    ("runtime-script", r"\b(?:_?[w]?popen|_?w?system)\s*\("),
    ("runtime-script", r'\b(?:cmd|powershell|pwsh|wscript|cscript|pythonw?\d*|node)\.exe[ \t]+[-/]'),
    ("runtime-script", r'\b(?:CreateProcess[AW]?|ShellExecute(?:Ex)?[AW]?|(?:Command|Process)::new|'
                       r'_?w?(?:spawn|exec)[lv]p?e?)\s*\([^;{}]{0,300}?"(?:[^"\n]*[\\/])?'
                       r'(?:(?:cmd|powershell|pwsh|wscript|cscript|pythonw?\d*|node)(?:\.exe)?|'
                       r'[^"\n]*\.(?:bat|cmd|ps1|pyw?|vbs|[cm]?js))(?="|\s)'),
    ("polling-loop", r"\b(?:while\s*\([^{};]*\)|for\s*\(\s*;\s*;\s*\)|loop)\s*\{"
                     r"\s*(?:(?:std::)?(?:this_)?thread::sleep(?:_for)?|Sleep(?:Ex)?)\s*\("),
]
TIMER = re.compile(r"\bSet(?:Coalescable)?Timer\s*\(\s*[^,]+,\s*[^,]+,\s*([^,]+),", re.I)
CONST = re.compile(r"(?:#define\s+|\b)(\w+)\s*(?:=\s*|\s+)(\d+)(?:u?l*)\b", re.I)
WINML = "winrt::Windows::AI::MachineLearning"
CPP_TOKENS = re.compile(r'R"([^\s()\\]{0,16})\(.*?\)\1"|' + r"'(?:\\.|[^'\\])'|" + TOKENS.pattern, re.S)


def winml_bind_offsets(text):
    """Recognize only consecutive direct Bind statements after a typed C++ declaration."""
    # Keep offsets into the original source. Literal contents cannot establish types or scopes.
    source = CPP_TOKENS.sub(lambda m: " " * len(m[0]), text)
    namespaces = [{WINML}]
    receiver = None
    for statement in re.finditer(r"([^;{}]*)([;{}]|\Z)", source):
        body, end = statement.groups()
        if end == "{":
            # A nested namespace can hide a WinML alias in its enclosing scope.
            nested = re.search(r"\bnamespace\s+(\w+)\s*$", body)
            if nested:
                namespaces[-1].discard(nested[1])
            namespaces.append(namespaces[-1].copy())
        elif end == "}" and len(namespaces) > 1:
            namespaces.pop()
        if end != ";":
            receiver = None
            continue

        alias = re.search(r"\bnamespace\s+(\w+)\s*=\s*(.+)", body, re.S)
        if alias:
            namespaces[-1].discard(alias[1])
            if alias[2].strip().removeprefix("::") == WINML:
                namespaces[-1].add(alias[1])

        if receiver:
            call = re.match(r"\s*(\w+)\s*\.\s*(Bind)\s*\(", body)
            if call and call[1] == receiver:
                yield statement.start() + call.start(2)
                continue
        # Any intervening statement or block invalidates the proof, including shadowing.
        decl = re.fullmatch(r"\s*((?:\w+::)*\w+)::LearningModelBinding\s+(\w+)\s*\([^()]+\)\s*", body)
        receiver = decl[2] if decl and decl[1] in namespaces[-1] else None


def walk(root: Path):
    for base, dirs, files in os.walk(root, onerror=raise_error):
        folder = Path(base)
        if folder == root / "bin" and "release" in dirs:
            dirs.remove("release")
        dirs[:] = sorted(d for d in dirs if d not in SKIP and not linked(folder / d))
        for name in sorted(files):
            file = folder / name
            if not linked(file):
                yield file.relative_to(root).as_posix()


def raise_error(exc):
    raise exc


def linked(path):
    return path.is_symlink() or getattr(path, "is_junction", lambda: False)()


def layer(path):
    path = path.replace("\\", "/").lower()
    for prefix, level in LAYERS.items():
        if path.startswith(prefix + "/"):
            return level
    return None


def module(path):
    parts = path.split("/")
    return parts[1] if len(parts) >= 3 and parts[0] == "modules" else None


def component(path):
    parts = path.split("/")
    if len(parts) >= 3 and parts[0] in ("libs", "crates", "modules", "apps", "ui_host"):
        return f"{parts[0]}/{parts[1]}"
    return None


def _check_dep(name, dest, line, target):
    src, dst = layer(name), layer(dest)
    if src is not None and dst is not None:
        if dst > src:
            yield line, "reverse-include", target
        elif src in (3, 5) and dst == src:
            sc, dc = component(name), component(dest)
            if sc and dc and sc != dc:
                yield line, "sibling-component", target
    if module(dest) and module(dest) != module(name):
        if module(name):
            yield line, "sibling-include", target
        elif posixpath.basename(dest) != "register.h":
            yield line, "private-module", target


def check_includes(name, code, paths, exports):
    src = layer(name)
    if name.endswith(".rs"):
        for match in RUST_PATH.finditer(code):
            target = match[1].replace("\\", "/").lower()
            dest = posixpath.normpath(posixpath.join(posixpath.dirname(name), target))
            line = code.count("\n", 0, match.start(1)) + 1
            yield from _check_dep(name, dest, line, target)
        return
    for match in INCLUDE.finditer(code):
        target = match[1].replace("\\", "/").lower()
        local = posixpath.normpath(posixpath.join(posixpath.dirname(name), target))
        direct = posixpath.normpath(target)
        if local in paths:
            dest = local
        elif direct in paths:
            dest = direct
        elif direct in exports:
            dest = exports[direct]
        elif "/modules/" in "/" + direct:
            dest = "modules/" + ("/" + direct).split("/modules/", 1)[1]
        elif direct.startswith("../") and not local.startswith("..") and layer(local) is not None:
            dest = local
        elif direct.startswith("../") and src == 4:
            dest = local
        elif src == 4 and "/" in direct and any(p.startswith("modules/" + direct.split("/")[0] + "/") for p in paths):
            dest = "modules/" + direct
        elif layer(direct) is not None:
            dest = direct
        else:
            dest = direct.removeprefix("coop/")
            matched = False
            if dest == "singleflightgate.h":
                dest = "libs/foundation/include/coop/singleflightgate.h"
                matched = True
            else:
                for library in ("foundation", "platform_win", "ui_d2d", "plugin_sdk"):
                    if dest.startswith((library + "/", library + ".")):
                        dest = "libs/" + library + "/" + dest
                        matched = True
                        break
            if not matched and direct.startswith("coop/"):
                dest = "include/" + direct
        line = code.count("\n", 0, match.start(1)) + 1
        yield from _check_dep(name, dest, line, target)


def port_fixture_offsets(name, code):
    # B30 needs a disposable owner of an OS-assigned port. Match only this
    # contiguous loopback setup, never an entire file or another socket.
    if name != "tests/physical_e2e/suite_tail_child.cpp":
        return set()
    setup = """sockaddr_in endpoint{};
        endpoint.sin_family=AF_INET;
        endpoint.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        int len=sizeof(endpoint);
        BOOL exclusive=TRUE;
        if(socketHandle==INVALID_SOCKET || setsockopt(socketHandle,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,
           reinterpret_cast<const char*>(&exclusive),sizeof(exclusive)) ||
           bind(socketHandle,reinterpret_cast<sockaddr*>(&endpoint),len) || listen(socketHandle,1) ||
           getsockname(socketHandle,reinterpret_cast<sockaddr*>(&endpoint),&len)) return 3;"""
    block = re.search(r"\s+".join(map(re.escape, setup.split())), code)
    if not block:
        return set()
    return {block.start() + block[0].index(call) for call in ("bind(", "listen(")}


def check_cmake(name, text):
    parts = PurePosixPath(name).parts
    if "tests" in parts or not (name.startswith("libs/") or name.startswith("modules/")):
        return
    src, src_mod, src_comp = layer(name), module(name), component(name)
    cleaned = re.sub(r"#[^\n]*", lambda m: " " * len(m[0]), text)
    local_targets = {m[1].strip('"').lower()
                     for m in re.finditer(r"\badd_(?:library|executable)\s*\(\s*([^\s)]+)", cleaned, re.I)}
    keywords = {"public", "private", "interface", "link_public", "link_private", "optimized", "debug", "general"}
    for match in re.finditer(r"\btarget_link_libraries\s*\(([^)]*)\)", cleaned, re.I):
        tokens = [t.strip('"') for t in match[1].split() if t.strip('"')]
        if len(tokens) < 2:
            continue
        owner, deps = tokens[0].lower(), tokens[1:]
        is_test_target = bool(re.search(r"(?:^|_)tests?$", owner))
        line = cleaned.count("\n", 0, match.start()) + 1
        for raw_dep in deps:
            dep = raw_dep.lower()
            if dep in keywords or any(ch in dep for ch in ("$", "/", "\\", ".")):
                continue
            dst = CMAKE_TARGET_LAYERS.get(dep)
            dep_mod = None
            if dst is None and dep.startswith(("coop_", "coop::")):
                suffix_mod = dep.split("::", 1)[1] if "::" in dep else dep[5:]
                if dep not in local_targets and not re.search(r"(?:^|_)tests?$", dep):
                    dep_mod, dst = suffix_mod, 4
            if src_mod:
                if dep_mod and dep_mod != src_mod:
                    yield line, "sibling-link", raw_dep
                elif dst is not None and dst > src:
                    yield line, "reverse-link", raw_dep
            elif src is not None and not is_test_target:
                if dst is not None and dst > src:
                    yield line, "reverse-link", raw_dep
                elif src == 3 and dst == 3:
                    dc = CMAKE_TARGET_COMPONENTS.get(dep)
                    if dc and src_comp and dc != src_comp:
                        yield line, "sibling-component", raw_dep


def check_contract_globals(name, code):
    if not name.startswith("include/coop/") or PurePosixPath(name).suffix not in {".h", ".hpp"}:
        return
    if name == "include/coop/physicalinput.h":
        return
    masked = re.sub(r'"(?:\\.|[^"\\])*"', lambda m: m[0] if m[0] in ('"C"', '"C++"') else '""', code)
    skip_until = 0
    for match in re.finditer(r"\b(?:inline|extern)\b", masked):
        if match.start() < skip_until:
            continue
        line_start = masked.rfind("\n", 0, match.start()) + 1
        if masked[line_start:match.start()].lstrip().startswith("#"):
            continue
        tail = masked[match.end():]
        if match[0] == "extern" and re.match(r'\s*(?:"C(?:\+\+)?"\s*\{|template\b)', tail):
            continue
        if match[0] == "inline" and re.match(r"\s*namespace\b", tail):
            continue
        pos, depth_p, depth_a = match.start(), 0, 0
        while pos < len(masked):
            ch = masked[pos]
            if ch == "(":
                depth_p += 1
            elif ch == ")" and depth_p:
                depth_p -= 1
            elif ch == "<":
                depth_a += 1
            elif ch == ">" and depth_a:
                depth_a -= 1
            elif depth_p == 0 and (ch in ";{}" or (depth_a == 0 and ch == "=")):
                break
            pos += 1
        skip_until = pos
        head = masked[match.start():pos]
        stripped = re.sub(r'"C(?:\+\+)?"', " ", head)
        while "<" in stripped and ">" in stripped:
            nxt = re.sub(r"<[^<>]*>", "", stripped)
            if nxt == stripped:
                break
            stripped = nxt
        if re.search(r"\bconstexpr\b", stripped):
            continue
        if "(" in stripped and not re.search(r"\(\s*\*", stripped) and not re.search(r'\(\s*(?:\d|""|\')', stripped):
            continue
        consts = list(re.finditer(r"\bconst\b", stripped))
        if consts and "*" not in stripped[consts[-1].end():]:
            continue
        yield masked.count("\n", 0, match.start()) + 1, "mutable-contract-global", " ".join(head.split())[:90]


def check_source(name, text, paths, exports):
    name = name.replace("\\", "/").lower()
    suffix = PurePosixPath(name).suffix
    parts = PurePosixPath(name).parts
    lines = text.splitlines()
    if len(lines) > 1400:
        yield 1401, "size", f"{len(lines)} lines"
    if suffix in NATIVE | {".py", ".ps1"} and suffix != ".inc":
        head = [ln.strip() for ln in lines[:10] if ln.strip() and not ln.startswith(("#!", "#pragma once"))][:6]
        if len(head) < 6 or not all(ln.startswith(("//", "#", "/*", "*")) for ln in head) or not re.search(
                r"thread|线程", " ".join(head), re.I):
            yield 1, "header", "expected six contract comment lines including thread ownership"
    if PurePosixPath(name).name == "cmakelists.txt":
        yield from check_cmake(name, text)
        return
    if suffix not in NATIVE:
        return
    if len(parts) < 2 or parts[0] not in REGISTERED_ROOTS:
        yield 1, "unregistered-source", name
    code = TOKENS.sub(lambda m: m[0] if m[0].startswith('"') else re.sub(r"[^\n]", " ", m[0]), text)
    yield from check_includes(name, code, paths, exports)
    yield from check_contract_globals(name, code)
    allowed_calls = port_fixture_offsets(name, code)
    if suffix not in {".c", ".rs"} and "LearningModelBinding" in code:
        allowed_calls.update(winml_bind_offsets(text))
    # Build scripts and bounded fixture waits run outside the shipped processes.
    runtime = ("tests" not in parts and parts[-1] != "build.rs"
               and parts[0] in {"apps", "crates", "ui_host", "modules", "libs", "include"})
    for rule, pattern in RULES:
        if rule in {"runtime-script", "polling-loop"} and not runtime:
            continue
        for match in re.finditer(pattern, code, re.I):
            if rule == "socket-listener" and match.start() in allowed_calls:
                continue
            yield code.count("\n", 0, match.start()) + 1, rule, " ".join(match[0].split())[:90]
    constants = dict(CONST.findall(code))
    for match in TIMER.finditer(code):
        arg = match[1].strip()
        value = constants.get(arg, arg)
        literal = re.fullmatch(r"(0[xX][\da-fA-F]+|\d+)[uUlL]*", value)
        # An unresolved interval cannot establish that a periodic timer is safe.
        if not literal or int(literal[1], 16 if literal[1].lower().startswith("0x") else 10) < 100:
            yield code.count("\n", 0, match.start()) + 1, "fast-timer", arg


def check_map(root, tracked, files):
    name = "CODEBASE_MAP.md"
    doc = root / name
    if not doc.is_file() or linked(doc):
        yield f"{name}:1: map-missing"
        return
    text = doc.read_text(encoding="utf-8-sig").replace("\\", "/")
    if len(re.findall(r"^##\s+\S", text, re.M)) < 5:
        yield f"{name}:1: map-sections: expected at least five sections"
    directories = {p.as_posix() for file in files for p in PurePosixPath(file).parents if str(p) != "."}
    for path in sorted(tracked | directories):
        if not re.search(r"(?<![\w./-])" + re.escape(path) + r"(?![\w.-])", text, re.ASCII):
            yield f"{name}:1: map-unlisted: {path}"
    for match in re.finditer(r"\x60((?:[\w.-]+/)*[\w.-]+\.[a-zA-Z0-9]+)\x60", text):
        path = match[1]
        if PurePosixPath(path).suffix.lower() in NATIVE | SCRIPTS | {".cmake", ".toml"}:
            if not path.startswith((".", "/")) and "/" in path and path not in tracked:
                line = text.count("\n", 0, match.start()) + 1
                yield f"{name}:{line}: map-stale: {path}"


def release_contract(root):
    # Import only the gate's own driver, never a script from --root.
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    try:
        import release_build as build
    finally:
        sys.path.pop(0)
    if (root / "Cargo.toml").is_file():
        for config in (build.CRT_CONFIG, build.SHELL_CRT_CONFIG):
            if config != build.CRT_CONFIG and not os.path.lexists(root / config):
                continue
            try:
                build.check_crt(root, config)
            except (KeyError, TypeError, ValueError, OSError) as error:
                yield f"{config}:1: invalid static CRT policy: {error}"
    try:
        stale = list(build.historical_candidates(root))
        for folder in stale:
            yield f"{folder.relative_to(root)}:1: obsolete release candidate"
        # A source archive has no build receipts. Once published, a partial
        # release (even a deleted candidate with receipts) must fail closed.
        if not stale and any(os.path.lexists(root / item)
                             for item in (build.CANDIDATE, build.FINGERPRINT, build.BASELINE)):
            build.verify(root)
    except (ValueError, OSError, KeyError, TypeError, IndexError) as error:
        yield f"bin/release:1: release integrity: {error}"


def verify(root):
    yield from release_contract(root)
    files = set(walk(root))
    paths = {p.lower() for p in files}
    exports = {}
    for path in sorted(paths):
        if "/include/" in path or path.startswith("include/"):
            exports[path.split("include/", 1)[1]] = path
        if path.startswith("modules/"):
            exports[path[8:]] = path
    tracked = set()
    for path in sorted(files):
        file = root / path
        suffix = file.suffix.lower()
        source = suffix in NATIVE | SCRIPTS | {".cmake", ".toml"} or file.name == "CMakeLists.txt"
        if source or path in ("vcpkg.json", "Cargo.lock"):
            tracked.add(path)
        if not source and suffix not in CONFIG:
            continue
        if BRAND.search(path):
            yield f"{path}:1: legacy-brand in path"
        text = file.read_text(encoding="utf-8-sig")
        if path != "scripts/gates/verify_architecture.py":
            for match in BRAND.finditer(text):
                line = text.count("\n", 0, match.start()) + 1
                yield f"{path}:{line}: legacy-brand"
        if suffix == ".svg" and re.search(r"<(?:\w+:)?text\b", text, re.I):
            yield f"{path}:1: text-icon in SVG"
        if source:
            for line, rule, detail in check_source(path.lower(), text, paths, exports):
                yield f"{path}:{line}: {rule}: {detail}"
    yield from check_map(root, tracked, files)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    root = parser.parse_args().root.resolve()
    ensure_repo_temp(root)
    try:
        errors = list(verify(root))
    except (OSError, UnicodeError) as exc:
        print(f"architecture: read failure: {exc}")
        return 2
    for error in errors:
        print(error)
    print(f"architecture: {len(errors)} violation(s)")
    return int(bool(errors))


if __name__ == "__main__":
    raise SystemExit(main())

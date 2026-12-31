# Purpose: validate source and command inventory; refresh compact map digest.
# Entry: python -B scripts/gates/update_codebase_map.py [--check]
# Scope: use the architecture gate's project tree, including non-source assets.
# Thread: single maintenance worker, deterministic ordering.
# Ownership: only a single generated SHA256 marker in the hand-written map.
# Failure: reject incomplete contracts or ambiguous registration before writing.
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from itertools import islice
from pathlib import Path, PurePosixPath

sys.dont_write_bytecode = True

from verify_architecture import NATIVE, SCRIPTS, check_map, check_cross_lang_tables, ensure_repo_temp, walk

ROOT = Path(__file__).resolve().parents[2]
MAP = ROOT / "CODEBASE_MAP.md"
FIELD = re.compile(r"^\s*(?://[!/]?|#|/\*|\*)\s*(Purpose|Role|Entry|Thread(?: Affinity)?):\s*(.+)")
D2D = {
    "ThemeTokens": "GetThemeTokens",
    "IconRegistry": "FindIconByToolKey / GetIconDescriptor",
    "SvgPathGeometry": "ParseSvgPathToD2D / SvgIconCache",
    "NoiseBrush": "GeneratePaperNoise64x64 / PaperNoiseBrush",
    "HudAvoidanceEngine": "HudAvoidanceEngine::ComputePlacement",
    "DynamicPillLayout": "MeasureDynamicPill",
    "test_ui_d2d": "main",
}
# These headers name the file itself instead of its callable entry point.
GESTURE = {
    "domain": "Register / Domain / Pump",
    "effects": "Injector / brightness / volume",
    "guard": "ExitGuard",
    "input": "Filter::feed",
    "layout": "Workspace / Overlay",
    "sandbox": "sandbox",
    "watcher": "wmain",
    "windows": "place / Workspace::save",
    "tests": "wmain",
}
STATIC = {
    ".gitignore": "版本控制排除项",
    "CODEBASE_MAP.md": "架构、文件与命令索引",
    "LICENSE": "GPL v3 许可正文",
    "LICENSE-EXCEPTION.md": "Windows 链接例外",
    "NOTICE.md": "来源及依赖许可说明",
    "vcpkg.json": "原生依赖基线与可选特性",
    "Cargo.lock": "本工作区 Rust 依赖版本锁",
    "rust-toolchain.toml": "GPUI Rust 工具链固定版本",
    "manifest.json": "图标分类、枚举和几何统计",
    "tool-map.json": "工具键到 SVG 名称的映射",
    "languages.manifest.json": "语言清单",
    "README.md": "目录使用说明",
    "IconData.inc": "编译期 SVG 路径数据，由 gen_icons.py 生成",
    "x64-windows-static.cmake": "x64 Release 静态库与静态 CRT",
}


def describe(name, icons):
    path = PurePosixPath(name)
    if name in {".cargo/config.toml", "ui_host/gpui_shell/.cargo/config.toml"}:
        return "Windows x64 Rust 静态 CRT 编译策略", "target.x86_64-pc-windows-msvc.rustflags", "Cargo 构建机"
    if name.startswith("assets/icons/") and path.suffix == ".svg":
        return "SVG · " + icons[path.stem], "—", "—"
    if name.startswith("resources/i18n/locales/"):
        return "本地化词典", path.stem, "—"
    if path.name in STATIC:
        return STATIC[path.name], "—", "—"
    if name == "libs/ui_d2d/CMakeLists.txt":
        return "D2D 视觉库与测试", "coop_ui_d2d", "构建期"
    if path.suffix in NATIVE | SCRIPTS | {".toml", ".cmake"} or path.name == "CMakeLists.txt":
        with (ROOT / name).open(encoding="utf-8-sig") as source:
            fields = dict(m.groups() for line in islice(source, 10) if (m := FIELD.match(line)))
        role = fields.get("Purpose") or fields.get("Role")
        entry = fields.get("Entry")
        if name.startswith("libs/ui_d2d/") and not entry:
            entry = D2D.get(path.stem)
        if name.startswith("modules/window_gesture/") and path.stem in GESTURE:
            entry = GESTURE[path.stem]
        if name.startswith("modules/") and path.name == "register.h":
            entry = f"coop::{path.parts[1]}::Register"
            if path.parts[1] == "todo_sync":
                entry += " / DispatchLocalJson"
        thread = fields.get("Thread") or fields.get("Thread Affinity")
        return (
            role or "源码文件",
            (entry or "—").replace("`", "").rstrip("."),
            thread or "—",
        )
    resources = {".rc": "Windows 资源脚本", ".manifest": "Windows 应用清单",
                 ".ico": "应用图标", ".svg": "品牌矢量图"}
    return resources.get(path.suffix, f"{path.suffix} 文件"), "—", "—"


def row(*values):
    return "| " + " | ".join(s.replace("|", r"\|") for s in values) + " |"


def inventory(files):
    manifest = json.loads((ROOT / "assets/icons/manifest.json").read_text("utf-8-sig"))
    icons = {i["slug"]: i["category"] + " / " + i["enum"] for i in manifest["icons"]}
    # The GPUI shell also ships standalone SVGs outside the compiled D2D registry.
    icons["hotkey-warning"] = "shell / HotkeyWarning"
    groups = {parent: [] for name in files for parent in PurePosixPath(name).parents}
    for name in files:
        groups[PurePosixPath(name).parent].append(name)
    yield f"共 {len(files)} 个文件、{len(groups) - 1} 个子目录。路径从仓库根起算。"
    for folder in sorted(groups, key=lambda p: p.parts):
        yield ""
        yield f"#### `{folder}`" if folder.parts else "#### 仓库根目录"
        yield ""
        if not groups[folder]:
            yield "下级目录包括 " + "、".join(f"`{p.name}`" for p in sorted(groups) if p.parent == folder) + "。"
            continue
        yield "| 文件 | 职责 | 入口或标识 | 线程 |"
        yield "|---|---|---|---|"
        for name in groups[folder]:
            role, entry, thread = describe(name, icons)
            yield row(f"`{name}`", role, f"`{entry}`" if entry != "—" else entry, thread)


def commands(files):
    header = (ROOT / "include/coop/ToolId.h").read_text("utf-8-sig")
    ids = {key: int(n) for key, n in re.findall(r"^\s*(\w+)\s*=\s*(\d+),", header, re.M) if int(n)}
    tools = re.findall(r'ToolInfo\{ToolId::(\w+),\s*"(\w+)",\s*"(\w+)"\}', header)
    if not ids or len(tools) != len(ids) or {t[0] for t in tools} != ids.keys():
        raise ValueError("ToolId and kTools do not match")
    registrations = {}
    for name in files:
        if re.fullmatch(r"modules/[^/]+/src/.+\.cpp", name):
            if re.search(r"\bStatus\s+Register\s*\(\s*CommandBus\s*&", (ROOT / name).read_text("utf-8-sig")):
                domain = name.split("/")[1]
                if domain in registrations:
                    raise ValueError(f"ambiguous Register for {domain}")
                registrations[domain] = name
    yield "| ID | ToolId | 字符串键 | 目录归属（kTools） | 注册实现 |"
    yield "|---:|---|---|---|---|"
    for key, slug, domain in sorted(tools, key=lambda t: ids[t[0]]):
        source = ("apps/coop_tools_host/launch.cpp" if key in {"CliMcp", "PhotoViewer"}
                  else registrations[domain])
        yield row(str(ids[key]), f"`{key}`", f"`{slug}`", f"`{domain}`", f"`{source}`")


def digest_generated_map(file_inventory, command_table):
    payload = json.dumps([list(file_inventory), list(command_table)], ensure_ascii=False,
                         separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(payload).hexdigest()


def render_inventory(file_inventory, command_table, digest):
    return "\n".join(["# Co-op Tools code inventory", "", f"SHA256: {digest}", "",
                        "## File inventory", "", *file_inventory, "",
                        "## Command register", "", *command_table, ""])


MARKER_PREFIX = "<!-- GENERATED MAP SHA256:"
MARKER_PATTERN = re.compile(r"<!-- GENERATED MAP SHA256: [0-9a-f]{64} -->")


def refresh_marker(doc, digest):
    if not re.fullmatch(r"[0-9a-f]{64}", digest):
        raise ValueError("invalid map digest")
    lines = doc.splitlines(keepends=True)
    if not lines or not lines[0].startswith("# "):
        raise ValueError("missing map title")
    matches = [i for i, line in enumerate(lines) if MARKER_PREFIX in line]
    if len(matches) > 1:
        raise ValueError("duplicate map digest marker")
    marker = f"{MARKER_PREFIX} {digest} -->"
    if matches:
        i = matches[0]
        content = lines[i].rstrip("\r\n")
        if not MARKER_PATTERN.fullmatch(content):
            raise ValueError("invalid map digest marker")
        lines[i] = marker + lines[i][len(content):]
    else:
        newline = "\r\n" if lines[0].endswith("\r\n") else "\n"
        if not lines[0].endswith(("\n", "\r")):
            lines[0] += newline
        lines.insert(1, marker + newline)
    updated = "".join(lines)
    if len(updated.splitlines()) > 80:
        raise ValueError("compact code map exceeds 80 lines")
    return updated


def main():
    parser = argparse.ArgumentParser(description="Validate the compact map and refresh its generated source/command digest")
    parser.add_argument("--check", action="store_true", help="report drift without writing")
    parser.add_argument("--export", type=Path, help="export the reviewed full tables to a Markdown file under .build")
    args = parser.parse_args()
    if args.check and args.export:
        parser.error("--check is read-only; export separately")
    ensure_repo_temp(ROOT)
    files = sorted(walk(ROOT))
    if MAP.name not in files:
        raise ValueError("missing or linked CODEBASE_MAP.md")
    violations = list(check_map(ROOT, set(files), set(files))) + list(check_cross_lang_tables(ROOT))
    if violations:
        raise ValueError("\n".join(violations))
    raw = MAP.read_bytes()
    original = raw.decode("utf-8-sig")
    if args.check:
        matches = [ln.rstrip("\r\n") for ln in original.splitlines() if MARKER_PREFIX in ln]
        if len(matches) > 1 or any(not MARKER_PATTERN.fullmatch(m) for m in matches):
            print("invalid CODEBASE_MAP.md digest marker")
            return 1
        print(f"map current ({len(files)} files)")
        return 0
    file_inventory, command_table = list(inventory(files)), list(commands(files))
    digest = digest_generated_map(file_inventory, command_table)
    if args.export:
        build_root = (ROOT / ".build").resolve()
        destination = (ROOT / args.export).resolve()
        if (not destination.is_relative_to(build_root) or destination.suffix.lower() != ".md"
                or not destination.parent.is_dir()):
            raise ValueError("code inventory export must be a Markdown file under the existing .build tree")
        destination.write_bytes(render_inventory(file_inventory, command_table, digest).encode("utf-8"))
        print(f"map exported ({len(files)} files)")
        return 0
    updated = refresh_marker(original, digest)
    if original == updated:
        print(f"map current ({len(files)} files)")
    else:
        bom = b"\xef\xbb\xbf" if raw.startswith(b"\xef\xbb\xbf") else b""
        MAP.write_bytes(bom + updated.encode("utf-8"))
        print(f"map updated ({len(files)} files)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

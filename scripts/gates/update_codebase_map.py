# Purpose: refresh the file inventory and command index in CODEBASE_MAP.md.
# Entry: py -3 -B scripts/gates/update_codebase_map.py [--check]
# Scope: use the architecture gate's project tree, including non-source assets.
# Thread: single maintenance worker, deterministic ordering.
# Ownership: only the two marked sections belong to this generator.
# Failure: reject incomplete contracts or ambiguous registration before writing.
from __future__ import annotations

import argparse
import json
import re
import sys
from itertools import islice
from pathlib import Path, PurePosixPath

sys.dont_write_bytecode = True

from verify_architecture import NATIVE, SCRIPTS, ensure_repo_temp, walk

ROOT = Path(__file__).resolve().parents[2]
ensure_repo_temp(ROOT)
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
    "AUTONOMOUS_LOG.md": "决策和验证记录",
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
        if not (role and entry and thread):
            raise ValueError(f"{name}: missing purpose, entry or thread, add a reviewed description")
        return role, entry.replace("`", "").rstrip("."), thread
    resources = {".rc": "Windows 资源脚本", ".manifest": "Windows 应用清单",
                 ".ico": "应用图标", ".svg": "品牌矢量图"}
    return resources.get(path.suffix, f"{path.suffix} 文件"), "—", "—"


def row(*values):
    return "| " + " | ".join(s.replace("|", r"\|") for s in values) + " |"


def inventory(files):
    manifest = json.loads((ROOT / "assets/icons/manifest.json").read_text("utf-8-sig"))
    icons = {i["slug"]: i["category"] + " / " + i["enum"] for i in manifest["icons"]}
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


def replace_block(doc, tag, lines):
    start, end = f"<!-- BEGIN {tag} -->", f"<!-- END {tag} -->"
    if doc.count(start) != 1 or doc.count(end) != 1 or doc.index(start) > doc.index(end):
        raise ValueError(f"invalid map markers for {tag}")
    return doc.split(start)[0] + start + "\n\n" + "\n".join(lines) + "\n\n" + end + doc.split(end)[1]


def main():
    parser = argparse.ArgumentParser(description="Refresh generated tables in CODEBASE_MAP.md")
    parser.add_argument("--check", action="store_true", help="report drift without writing")
    args = parser.parse_args()
    files = sorted(walk(ROOT))
    if MAP.name not in files:
        raise ValueError("missing or linked CODEBASE_MAP.md")
    original = MAP.read_text("utf-8-sig")
    updated = replace_block(original, "FILES", inventory(files))
    updated = replace_block(updated, "COMMANDS", commands(files))
    if original == updated:
        print(f"map current ({len(files)} files)")
        return 0
    if args.check:
        print("stale CODEBASE_MAP.md")
        return 1
    MAP.write_bytes(updated.encode("utf-8"))
    print(f"map updated ({len(files)} files)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

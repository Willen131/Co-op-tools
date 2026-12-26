# Purpose: Reject legacy native prompts, direct presentation of error codes and stale home badges.
# Entry: py -3 -B scripts/gates/verify_ux.py [--self-test]
# Dependencies: Python 3, repository walker from verify_architecture.
# Ownership: Read-only source and locale checks, no generated files.
# Thread: Single caller, no UI or IPC.
# Failure: Nonzero on regressions or missing inputs. Pixel and behavior tests remain separate.
import sys

sys.dont_write_bytecode = True

import argparse
import json
import re
from pathlib import Path

from verify_architecture import CPP_TOKENS, NATIVE, TOKENS, walk

ROOT = Path(__file__).resolve().parents[2]
HOME = "ui_host/gpui_shell/crates/coop_shell/src/views/home.rs"
NATIVE_UI = re.compile(
    r"\b(?:MessageBox(?:Ex|Indirect|Timeout)?[AW]?|MessageBeep|NIF_INFO)\b"
)
RAW_LABEL = re.compile(
    r'\b(?:child|text|label|ShowGlobalToast|SetWindowText[AW]?|DrawText[AW]?)'
    r'\s*\(\s*(?:\w+\s*,\s*)?(?:L|u8)?"(?:no_text|invalid_response|read_failed|invalid_argument)"'
)
BADGE = re.compile(r'\bstatus_display\s*\(|请求(?:失败|已受理)|\bcoop\.shell\.(?:accepted|failed)\b')


def violations(name, source):
    # Keep quoted arguments and dynamic symbol lookups, skip documentation.
    def mask(m):
        return re.sub(r"[^\n]", " ", m[0]) if m[0].startswith("/") else m[0]

    tokens = TOKENS if name.endswith(".rs") else CPP_TOKENS
    code = tokens.sub(mask, source)
    rules = [("native-prompt", NATIVE_UI), ("raw-label", RAW_LABEL)]
    if name == HOME:
        rules.append(("home-status", BADGE))
    for rule, pattern in rules:
        for match in pattern.finditer(code):
            line = code.count("\n", 0, match.start()) + 1
            yield f"{name}:{line}: {rule} {match[0]}"


def check(root):
    names = [s for s in walk(root) if Path(s).suffix.lower() in NATIVE | {".ipp", ".tpp", ".m", ".mm"}]
    if HOME not in names or "apps/coop_tools_host/main.cpp" not in names:
        raise ValueError("missing product sources")
    issues = []
    for name in names:
        issues.extend(violations(name, (root / name).read_text(encoding="utf-8-sig")))
    locales = root / "resources" / "i18n" / "locales"
    locale_files = sorted(locales.glob("*.json"))
    if len(locale_files) != 16:
        raise ValueError("expected 16 locales")
    for file in locale_files:
        stack = [json.loads(file.read_text(encoding="utf-8-sig"))]
        while stack:
            value = stack.pop()
            if isinstance(value, dict):
                stack.extend(value.values())
            elif isinstance(value, list):
                stack.extend(value)
            elif isinstance(value, str) and value.strip() in {"no_text", "invalid_response", "read_failed"}:
                issues.append(f"{file.name}: literal error label {value}")
    print(f"Scanned {len(names)} source files and {len(locale_files)} locales, {len(issues)} findings")
    for issue in issues:
        print(issue)
    return int(bool(issues))


def self_test():
    bad = [
        "MessageBoxW (h, msg, 0, 0)", "MessageBoxA\n(nullptr,", "::MessageBox(nullptr,",
        "x.uFlags |= NIF_INFO;", 'lookup("MessageBoxW")', "unsafe { MessageBoxW(a,b,c,d) }",
        "MessageBeep(0)", 'div().child("no_text")', 'DrawTextW(dc, L"no_text", len, rect, fmt)',
        'self.status_display()', 't("coop.shell.accepted")', 'label("请求失败")',
    ]
    good = [
        "Shell_NotifyIconW(NIM_ADD, &icon)", "NIF_ICON | NIF_TIP",
        'if error == "no_text" { empty() }', '/* NIF_INFO */ // MessageBoxA',
        'void HandleMessageBoxEvent()', 'toast("已复制")',
    ]
    for expected, samples in [(True, bad), (False, good)]:
        for code in samples:
            if bool(list(violations(HOME, code))) != expected:
                raise ValueError(code)
    # Quoted character constants must not consume the line comment after them.
    snippet = """auto quote = '"'; auto name = "a"; // MessageBox is forbidden
auto p = GetProcAddress(user32, "MessageBoxW");"""
    if list(violations("test.cpp", snippet)) != ["test.cpp:2: native-prompt MessageBoxW"]:
        raise ValueError("C++ character literal or symbol lookup")
    print(f"UX static checks OK ({len(bad)} negative, {len(good)} positive, C++ symbol lookup)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--self-test", action="store_true")
    if parser.parse_args().self_test:
        self_test()
    else:
        raise SystemExit(check(ROOT))


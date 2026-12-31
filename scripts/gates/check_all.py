# Purpose: One-click static architecture, UX, i18n, and unit-test self-check gate.
# Entry: py -3 -B scripts/gates/check_all.py [--with-tests --dedicated-session]
# Scope: Repository-wide static gates; optional offline Rust/CTest suites via --with-tests.
# Thread: Single orchestrator process running deterministic subprocess gates.
# Ownership: Read-only verification; redirects TEMP/TMP into repository .build/tmp.
# Failure: Exits nonzero on the first or any failed gate with clear step labels.
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

from verify_architecture import ensure_repo_temp

ROOT = Path(__file__).resolve().parents[2]


def run_step(label: str, cmd: list[str]) -> bool:
    print(f"==> [{label}] {' '.join(cmd)}", flush=True)
    counted = label in {"ctest-integrated", "gpui-shell-test", "gpui-pre-windows-test", "rust-content-test"}
    proc = subprocess.run(cmd, cwd=ROOT, **(
        dict(stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace") if counted else {}
    ))
    if proc.returncode != 0:
        if counted and proc.stdout:
            print(proc.stdout, end="", flush=True)
        print(f"FAIL [{label}] exit={proc.returncode}", flush=True)
        return False
    if label == "ctest-integrated":
        output = proc.stdout or ""
        m = re.search(r"100% tests passed, 0 tests failed out of ([1-9]\d*)", output)
        if (not m
                or re.search(r"\*\*\*Skipped|\(Skipped\)|\bNot Run\b|following tests did not run", output, re.I)):
            print(output, end="", flush=True)
            print(f"FAIL [{label}] empty, skipped or incomplete test run", flush=True)
            return False
        print(f"PASS [{label}] {m[1]} tests passed", flush=True)
    elif counted:
        output = proc.stdout or ""
        totals = re.findall(r"test result: ok\. (\d+) passed; (\d+) failed; (\d+) ignored; "
                            r"\d+ measured; (\d+) filtered out", output)
        passed = sum(int(row[0]) for row in totals)
        if not totals or not passed or any(any(int(n) for n in row[1:]) for row in totals):
            print(output, end="", flush=True)
            print(f"FAIL [{label}] empty, failed, ignored or filtered tests", flush=True)
            return False
        print(f"PASS [{label}] {passed} tests passed", flush=True)
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description="Run all Co-op Tools self-check gates")
    parser.add_argument("--with-tests", action="store_true",
                        help="also run full Cargo and CTest suites, including live/physical tests")
    parser.add_argument("--dedicated-session", action="store_true",
                        help="confirm the current session is reserved, unattended and ready for physical tests")
    args = parser.parse_args()
    if args.with_tests and not args.dedicated_session:
        print("check_all: FAILED (full CTest includes physical tests; dedicated session required)")
        return 1
    ensure_repo_temp(ROOT, create=False)
    py = sys.executable
    steps: list[tuple[str, list[str]]] = [
        ("architecture-gate", [py, "-B", "scripts/gates/verify_architecture.py"]),
        ("architecture-unit", [py, "-B", "scripts/gates/test_runtime_architecture.py"]),
        ("map-gate", [py, "-B", "scripts/gates/update_codebase_map.py", "--check"]),
        ("map-unit", [py, "-B", "scripts/gates/test_codebase_map.py"]),
        ("release-build-unit", [py, "-B", "scripts/gates/test_release_build.py"]),
        ("package-release-unit", [py, "-B", "scripts/gates/test_package_release.py"]),
        ("ux-self-test", [py, "-B", "scripts/gates/verify_ux.py", "--self-test"]),
        ("ux-gate", [py, "-B", "scripts/gates/verify_ux.py"]),
        ("i18n-verify", [py, "-B", "resources/i18n/verify.py"]),
        ("i18n-unit", [py, "-B", "resources/i18n/test_verify.py"]),
    ]
    if args.with_tests:
        if not (ROOT / ".build/integrated/CTestTestfile.cmake").is_file():
            print("check_all: FAILED (CTest build not configured)")
            return 1
        # Keep every Rust build/cache in the project, including direct calls.
        os.environ.update(CARGO_TARGET_DIR=str(ROOT / ".cargo_target"),
                          CARGO_HOME=str(ROOT / ".build/cargo"),
                          RUSTUP_HOME=str(ROOT / ".build/rustup"),
                          CARGO_NET_OFFLINE="true")
        steps.extend([
            ("rust-content-test", ["cargo", "test", "--release", "--locked", "--offline", "-p", "rust_content"]),
            ("gpui-pre-windows-test", [
                "cargo", "test", "--manifest-path", "ui_host/gpui_shell/Cargo.toml",
                "-p", "gpui-pre-windows", "--lib", "--locked", "--offline", "-j", "1",
            ]),
            ("gpui-shell-test", [
                "cargo", "test", "--manifest-path", "ui_host/gpui_shell/Cargo.toml",
                "--workspace", "--locked", "--offline", "-j", "1",
            ]),
        ])
        steps.append(("ctest-integrated", ["ctest", "--test-dir", ".build/integrated", "--output-on-failure", "--no-tests=error"]))
    failed = [label for label, cmd in steps if not run_step(label, cmd)]
    if failed:
        print(f"check_all: FAILED ({', '.join(failed)})")
        return 1
    print(f"check_all: ALL {len(steps)} GATES PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

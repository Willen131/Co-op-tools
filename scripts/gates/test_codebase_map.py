# Purpose: regression tests for compact, honest code map publication evidence.
# Entry: python -B scripts/gates/test_codebase_map.py
# Scope: map digest and marker contract, no repository mutation.
# Thread: single offline unittest worker.
# Ownership: only in-memory fixtures.
# Failure: fail on stale, malformed, duplicate, or bloated map metadata.
from __future__ import annotations

import io
import os
import unittest
import sys
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock


class CodebaseMapTests(unittest.TestCase):
    def test_adds_marker_without_replacing_handwritten_map(self):
        from update_codebase_map import refresh_marker

        doc = "# Architecture\r\n\r\nRetain this hand-written boundary.\r\n"
        digest = "a" * 64
        updated = refresh_marker(doc, digest)
        self.assertEqual(updated, "# Architecture\r\n<!-- GENERATED MAP SHA256: " +
                         digest + " -->\r\n\r\nRetain this hand-written boundary.\r\n")
        self.assertEqual(refresh_marker(updated, digest), updated)

    def test_refresh_replaces_only_existing_marker(self):
        from update_codebase_map import refresh_marker

        old = "<!-- GENERATED MAP SHA256: " + "a" * 64 + " -->"
        new = "<!-- GENERATED MAP SHA256: " + "b" * 64 + " -->"
        doc = "# Architecture\n" + old + "\n\nKeep intact.\n"
        self.assertEqual(refresh_marker(doc, "b" * 64), doc.replace(old, new))

    def test_rejects_duplicate_malformed_and_bloated_markers(self):
        from update_codebase_map import refresh_marker

        marker = "<!-- GENERATED MAP SHA256: " + "a" * 64 + " -->\n"
        for doc in ("# Map\n" + marker * 2, "# Map\n<!-- GENERATED MAP SHA256: not-a-hash -->\n",
                    "# Map\n" + "boundary\n" * 79):
            with self.subTest(doc=doc[:80]), self.assertRaises(ValueError):
                refresh_marker(doc, "b" * 64)

    def test_export_preserves_readable_inventory_and_command_tables(self):
        from update_codebase_map import render_inventory

        rows = ["| File | Purpose | Entry | Thread |", "| foo.rs | index | search | UI |"]
        commands = ["| ID | Tool |", "| 1 | search |"]
        report = render_inventory(rows, commands, "a" * 64)
        self.assertIn("## File inventory", report)
        self.assertIn("## Command register", report)
        self.assertIn("a" * 64, report)
        self.assertTrue(all(line in report for line in rows + commands))

    def test_digest_changes_on_inventory_or_command_changes(self):
        from update_codebase_map import digest_generated_map

        original = digest_generated_map(["inventory a", "inventory b"], ["command 1"])
        self.assertEqual(original, digest_generated_map(iter(["inventory a", "inventory b"]), iter(["command 1"])))
        self.assertNotEqual(original, digest_generated_map(["inventory a"], ["command 1"]))
        self.assertNotEqual(original, digest_generated_map(["inventory a", "inventory b"], ["command 2"]))



class CheckAllContractTests(unittest.TestCase):
    def setUp(self):
        # Simulated outcomes must not appear as real CI gate results.
        self.output = io.StringIO()
        capture = redirect_stdout(self.output)
        capture.__enter__()
        self.addCleanup(capture.__exit__, None, None, None)

    def test_static_run_requires_real_map_verification(self):
        import check_all

        with mock.patch.object(sys, "argv", ["check_all.py"]), mock.patch.object(check_all, "run_step", return_value=True) as invoke:
            self.assertEqual(check_all.main(), 0)
        steps = [call.args[1] for call in invoke.call_args_list]
        self.assertTrue(any("scripts/gates/update_codebase_map.py" in command and "--check" in command
                            for command in steps))
        self.assertTrue(any("scripts/gates/test_codebase_map.py" in command for command in steps))
        self.assertTrue(any("scripts/gates/test_package_release.py" in command for command in steps))
        self.assertTrue(any("scripts/gates/test_release_build.py" in command for command in steps))

    def test_with_tests_checks_full_debug_workspace_and_requires_ctest_entries(self):
        import check_all

        with mock.patch.object(sys, "argv", ["check_all.py", "--with-tests", "--dedicated-session"]), \
             mock.patch.object(Path, "is_file", return_value=True), \
             mock.patch.dict(os.environ), \
             mock.patch.object(check_all, "run_step", return_value=True) as invoke:
            self.assertEqual(check_all.main(), 0)
        commands = dict(call.args for call in invoke.call_args_list)
        gpui = commands["gpui-shell-test"]
        with self.subTest("workspace"):
            self.assertIn("--workspace", gpui)
            self.assertNotIn("--release", gpui)
        with self.subTest("gpui-pre-windows"):
            self.assertIn("gpui-pre-windows", commands["gpui-pre-windows-test"])
        with self.subTest("empty CTest registry"):
            self.assertIn("--no-tests=error", commands["ctest-integrated"])

    def test_zero_failures_is_not_enough_when_tests_are_skipped(self):
        import check_all
        import contextlib
        import io
        import subprocess

        for label, output in (
            ("ctest-integrated", "1/2 Test #1: Foo ..........***Skipped\n100% tests passed, 0 tests failed out of 2\n"),
            ("gpui-shell-test", "test result: ok. 100 passed; 0 failed; 1 ignored; 0 measured; 0 filtered out\n"),
            ("rust-content-test", "test result: ok. 0 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out\n"),
        ):
            with self.subTest(label=label), mock.patch.object(check_all.subprocess, "run",
                    return_value=subprocess.CompletedProcess(["fixture"], 0, stdout=output)), \
                    contextlib.redirect_stdout(io.StringIO()):
                self.assertFalse(check_all.run_step(label, ["fixture"]))

    def test_full_test_run_accepts_real_nonempty_summaries(self):
        import check_all
        import contextlib
        import io
        import subprocess

        for label, output in (
            ("ctest-integrated", "100% tests passed, 0 tests failed out of 13"),
            ("gpui-shell-test", "test result: ok. 232 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 1s\n"
             "test result: ok. 2 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0s\n"
             "test result: ok. 0 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0s"),
        ):
            with self.subTest(label=label), mock.patch.object(check_all.subprocess, "run",
                    return_value=subprocess.CompletedProcess(["fixture"], 0, stdout=output)), \
                    contextlib.redirect_stdout(io.StringIO()):
                self.assertTrue(check_all.run_step(label, ["fixture"]))

    def test_with_tests_requires_explicit_dedicated_session(self):
        import check_all
        import contextlib
        import io

        with mock.patch.object(sys, "argv", ["check_all.py", "--with-tests"]), \
             mock.patch.object(check_all, "run_step", return_value=True) as invoke, \
             contextlib.redirect_stdout(io.StringIO()):
            self.assertNotEqual(check_all.main(), 0)
        invoke.assert_not_called()

    def test_with_tests_fails_closed_if_ctest_unconfigured(self):
        import check_all

        missing = Path(__file__).parent / "test-fixture-does-not-exist"
        self.assertFalse(missing.exists())
        with mock.patch.object(sys, "argv", ["check_all.py", "--with-tests", "--dedicated-session"]), \
             mock.patch.object(check_all, "ROOT", missing), \
             mock.patch.object(check_all, "run_step", return_value=True):
            self.assertNotEqual(check_all.main(), 0)


if __name__ == "__main__":
    unittest.main()

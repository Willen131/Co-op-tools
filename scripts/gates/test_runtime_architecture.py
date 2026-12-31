# Purpose: prevent development-only dependencies from entering the runtime.
# Entry: python -B scripts/gates/test_runtime_architecture.py
# Scope: synthetic Win32 and Rust snippets, plus a throwaway source tree.
# Thread: single test runner, no product startup.
# Ownership: temporary directories belong to each test case.
# Failure: surface regressions as unittest assertions.
import os
from pathlib import Path
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True

import verify_architecture as gate

ROOT = Path(__file__).resolve().parents[2]
TMP_DIR = gate.ensure_repo_temp(ROOT, create=True)


class RuntimeRules(unittest.TestCase):
    def test_b30_loopback_exception_is_local_to_one_setup(self):
        name = "tests/physical_e2e/suite_tail_child.cpp"
        body = (Path(__file__).resolve().parents[2] / name).read_text(encoding="utf-8")
        self.assertEqual(len(gate.port_fixture_offsets(name, body)), 2)
        self.assertNotIn("socket-listener", self.rules(body, name))
        self.assertIn("socket-listener", self.rules(body))
        for unsafe in (body.replace("INADDR_LOOPBACK", "INADDR_ANY"),
                       body + "\nlisten(other,1);", body + "\nbind(other,addr,len);"):
            self.assertIn("socket-listener", self.rules(unsafe, name))

    def rules(self, body, source="modules/example/src/example.cpp"):
        return {rule for _, rule, _ in gate.check_source(source, body, set(), {})}

    def test_block_modal_and_balloon(self):
        for api in ("MessageBoxW", "MessageBox", "MessageBoxIndirectA", "MessageBoxExW"):
            self.assertIn("native-dialog", self.rules(f"::{api}(args);"))
        self.assertIn("tray-balloon", self.rules("note.uFlags |= NIF_INFO;"))

    def test_shell_and_script_launch(self):
        for body in (r'CreateProcessW(L"C:\\Windows\\System32\\cmd.exe", args);',
                     'ShellExecuteW(hwnd, L"open", L"helper.ps1", args);',
                     'std::process::Command::new("python3").spawn();',
                     'const auto cmd = L"PowerShell.exe -File foo";',
                     'std::system("dir");', '_wpopen(L"dir", L"r");'):
            with self.subTest(body=body):
                self.assertIn("runtime-script", self.rules(body))

    def test_listener_and_busy_loop(self):
        self.assertIn("socket-listener", self.rules('TcpListener::bind(addr)?'))
        for body in ("while (running) { Sleep(5); }", "loop { std::thread::sleep(delay); }"):
            self.assertIn("polling-loop", self.rules(body))

    def test_documents_and_exclusions(self):
        for body in ('// MessageBoxW(hwnd);', '/* NIF_INFO */', 'return name == "cmd.exe";',
                     'auto ext = L".cmd";', 'guard.bindings();', 'Sleep(1);',
                     'ShellExecuteW(hwnd, L"open", userPath, args);'):
            self.assertFalse(self.rules(body))

    def test_exclude_only_the_product_output(self):
        with tempfile.TemporaryDirectory(dir=TMP_DIR) as folder:
            root = Path(folder)
            for name in ("bin/release/data/ignored.rs", "bin/keep.rs", "apps/bin/release/source.rs"):
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            self.assertEqual(set(gate.walk(root)), {"bin/keep.rs", "apps/bin/release/source.rs"})

    def test_repo_temp_redirect(self):
        self.assertIsNotNone(TMP_DIR)
        self.assertTrue(TMP_DIR.is_relative_to(ROOT / ".build"))
        for key in ("TEMP", "TMP"):
            self.assertTrue(Path(os.environ[key]).resolve().is_relative_to(ROOT))

    def test_l0_to_l5_reverse_includes(self):
        self.assertEqual(gate.layer("include/coop/rustcontentkernel.h"), 2)
        self.assertEqual(gate.layer("crates/rust_content/src/lib.rs"), 3)
        self.assertEqual(gate.layer("libs/ui_d2d/src/ThemeTokens.cpp"), 3)
        bad = [
            ("libs/foundation/src/a.cpp", "#include <coop/platform_win.h>\n"),
            ("libs/platform_win/src/a.cpp", "#include <coop/ToolId.h>\n"),
            ("libs/platform_win/src/a.cpp", "#include <coop/RustContentKernel.h>\n"),
            ("libs/plugin_sdk/a.cpp", "#include <coop/ui_d2d/Acrylic.h>\n"),
            ("libs/ui_d2d/src/a.cpp", '#include "modules/capture_pin/register.h"\n'),
            ("modules/capture_pin/src/a.cpp", '#include "apps/coop_tools_host/host.h"\n'),
        ]
        for src, body in bad:
            with self.subTest(src=src, body=body.strip()):
                self.assertIn("reverse-include", self.rules(body, src))
        good = [
            ("libs/plugin_sdk/ContentAbiTests.c", "#include <coop/RustContentKernel.h>\n"),
            ("libs/ui_d2d/src/a.cpp", "#include <coop/PluginSdk.h>\n"),
            ("apps/coop_tools_host/main.cpp", '#include "modules/capture_pin/register.h"\n'),
        ]
        for src, body in good:
            with self.subTest(src=src, body=body.strip()):
                self.assertNotIn("reverse-include", self.rules(body, src))

    def test_sibling_component_and_rust_path_isolation(self):
        bad_sibling = [
            ("libs/ui_d2d/src/a.cpp", '#include "../../../crates/rust_content/src/lib.rs"\n'),
            ("apps/coop_tools_host/main.cpp", '#include "../coop_tools_cli/src/policy.h"\n'),
            ("apps/coop_tools_cli/src/main.cpp", '#include "ui_host/photo_viewer/src/viewer_app.h"\n'),
            ("crates/rust_content/src/lib.rs", '#[path = "../../../libs/ui_d2d/src/a.rs"]\nmod a;\n'),
            ("ui_host/gpui_shell/crates/coop_shell/src/a.rs",
             '#[path = "../../../../../apps/coop_tools_host/ipc.rs"]\nmod ipc;\n'),
            ("ui_host/gpui_shell/crates/coop_shell/src/a.rs",
             '#[path = "../../../../photo_viewer/src/a.rs"]\nmod pv;\n'),
        ]
        for src, body in bad_sibling:
            with self.subTest(src=src):
                self.assertIn("sibling-component", self.rules(body, src))
        self.assertIn(
            "reverse-include",
            self.rules('#[path = "../../crates/rust_content/src/lib.rs"]\nmod rc;\n',
                       "libs/plugin_sdk/gpui_ipc.rs"),
        )
        self.assertIn(
            "reverse-include",
            self.rules('#[path = "../../../modules/search_omni/src/x.rs"]\nmod x;\n',
                       "crates/rust_content/src/lib.rs"),
        )
        self.assertNotIn(
            "reverse-include",
            self.rules('#[path = "../../../../../libs/plugin_sdk/gpui_ipc.rs"]\nmod sdk;\n',
                       "ui_host/gpui_shell/crates/coop_shell/src/kernel_ipc.rs"),
        )
        self.assertNotIn(
            "sibling-component",
            self.rules('#[path = "launch.rs"]\nmod launch;\n',
                       "ui_host/gpui_shell/crates/coop_shell/src/shell_view.rs"),
        )

    def test_cmake_links_contract_globals_and_unregistered(self):
        self.assertIn(
            "sibling-link",
            self.rules("target_link_libraries(coop_alpha PRIVATE coop_beta)\n",
                       "modules/alpha/CMakeLists.txt"),
        )
        self.assertIn(
            "reverse-link",
            self.rules("target_link_libraries(coop_plugin_sdk PRIVATE coop::rust_content)\n",
                       "libs/plugin_sdk/CMakeLists.txt"),
        )
        self.assertIn(
            "sibling-component",
            self.rules("target_link_libraries(coop_ui_d2d PRIVATE coop::rust_content)\n",
                       "libs/ui_d2d/CMakeLists.txt"),
        )
        self.assertNotIn(
            "reverse-link",
            self.rules("target_link_libraries(coop_content_abi_tests PRIVATE coop_plugin_sdk coop::rust_content)\n",
                       "libs/plugin_sdk/CMakeLists.txt"),
        )
        for bad_hdr in (
            "namespace coop { inline DWORD cleanPasteSequence{}; }",
            "extern int g_shared_counter;",
            'inline const char* g_mutable_ptr = "x";',
            "extern void (*g_hook)(int);",
        ):
            with self.subTest(bad_hdr=bad_hdr):
                self.assertIn("mutable-contract-global", self.rules(bad_hdr, "include/coop/cleanpaste.h"))
        for ok_hdr in (
            "inline constexpr int kTools[] = {1, 2};",
            'inline const char* const kName = "ok";',
            'extern "C" { size_t coop_fn(void* bus); }',
            "inline int helper(int x) noexcept { return x; }",
        ):
            with self.subTest(ok_hdr=ok_hdr):
                self.assertNotIn("mutable-contract-global", self.rules(ok_hdr, "include/coop/toolid.h"))
        self.assertNotIn(
            "mutable-contract-global",
            self.rules("inline Receiver receiver;", "include/coop/physicalinput.h"),
        )
        self.assertIn("unregistered-source", self.rules("int x = 1;\n", "bin/keep.rs"))
        self.assertIn("unregistered-source", self.rules("int x = 1;\n", "orphan.cpp"))

    def test_single_writer_sibling_hwnd_and_fix_hints(self):
        self.assertIn(
            "single-writer",
            self.rules('MoveFileExW(tmp, L"settings.json", MOVEFILE_REPLACE_EXISTING);\n',
                       "apps/coop_tools_host/settings.cpp"),
        )
        self.assertIn(
            "single-writer",
            self.rules('MoveFileExW(tmp, L"runtime_settings.json", MOVEFILE_REPLACE_EXISTING);\n',
                       "modules/example/src/a.cpp"),
        )
        self.assertIn(
            "single-writer",
            self.rules('std::fs::write("hotkeys.effective.json", "{}")?;\n',
                       "ui_host/gpui_shell/crates/coop_shell/src/settings_store.rs"),
        )
        self.assertIn(
            "single-writer",
            self.rules('std::fs::write("settings.json", "{}")?;\n',
                       "ui_host/gpui_shell/crates/coop_shell/src/views/other.rs"),
        )
        self.assertNotIn(
            "single-writer",
            self.rules('#[cfg(test)]\nmod tests { fn t() { std::fs::write("pure_offline.flag", b"1"); } }\n',
                       "ui_host/gpui_shell/crates/coop_shell/src/views/other.rs"),
        )
        self.assertIn(
            "network-egress",
            self.rules('WinHttpOpen(L"ua", 0, nullptr, nullptr, 0);\n',
                       "modules/capture_pin/src/pin.cpp"),
        )
        self.assertNotIn(
            "network-egress",
            self.rules('WinHttpOpen(L"ua", 0, nullptr, nullptr, 0);\n',
                       "modules/ocr_translate/src/translate.cpp"),
        )
        self.assertIn(
            "manual-pack-sync",
            self.rules('invoke(ToolId::ManualPackSync);\n',
                       "apps/coop_tools_cli/src/mcp.cpp"),
        )
        self.assertIn(
            "prod-includes-tests",
            self.rules('include!(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../../tests/x/y.rs"));\n',
                       "ui_host/gpui_shell/crates/coop_shell/src/foo.rs"),
        )
        self.assertIn(
            "sibling-hwnd",
            self.rules('FindWindowW(L"CoopTools_OtherDomain", nullptr);\n',
                       "modules/capture_pin/src/pin.cpp"),
        )
        self.assertIn("[Fix:", gate.format_violation("a.cpp", 1, "single-writer", "detail"))


class CrossLanguageTables(unittest.TestCase):
    shell = Path("ui_host/gpui_shell")
    src = shell / "crates/coop_shell/src"
    tables = (Path("include/coop/ToolId.h"), src / "catalog.rs", src / "hotkeys.rs")
    # A single real tool exercises the contract without pinning the release's tool count.
    cpp = ('enum class ToolId : int {\n    Invalid = 0,\n    One = 1,\n};\n'
           'inline constexpr std::array kTools{\n    ToolInfo{ToolId::One, "one", "test"},\n};\n')
    catalog = ('pub const TOOL_CATALOG: &[ToolDescriptor] = &[\n'
               '    ToolDescriptor { tool_id: 1, key: "one", domain: "test", },\n];\n')
    hotkeys = ('pub const REVERSE: &str = "dialog_jump.reverse";\n'
               'pub const AUDIO: &str = "audio_clean_paste.audio";\n'
               'pub(crate) const SECTIONS: [&str; 3] = ["one", REVERSE, AUDIO];\n')

    def fixture(self, contents, *, product=True):
        with tempfile.TemporaryDirectory(dir=TMP_DIR) as tmp:
            root = Path(tmp)
            if product:
                manifest = root / self.shell / "Cargo.toml"
                manifest.parent.mkdir(parents=True)
                manifest.write_text("[workspace]\n", encoding="utf-8")
            for path, value in zip(self.tables, contents):
                if value is not None:
                    (root / path).parent.mkdir(parents=True, exist_ok=True)
                    (root / path).write_text(value, encoding="utf-8")
            return list(gate.check_cross_lang_tables(root))

    def test_minimal_fixture_and_valid_product(self):
        self.assertEqual(self.fixture([], product=False), [])
        self.assertEqual(self.fixture([self.cpp, self.catalog, self.hotkeys]), [])

    def test_product_missing_table_reports_path(self):
        for i, path in enumerate(self.tables):
            with self.subTest(path=path):
                contents = [self.cpp, self.catalog, self.hotkeys]
                contents[i] = None
                self.assertIn(path.as_posix(), "\n".join(self.fixture(contents)))
        self.assertTrue(self.fixture([]))

    def test_comment_or_string_is_not_a_declaration(self):
        declarations = self.hotkeys.splitlines()
        for fake in ("// " + declarations[-1],
                     'pub const EXAMPLE: &str = r#"' + declarations[-1] + '"#;'):
            with self.subTest(fake=fake):
                hotkeys = "\n".join(declarations[:2] + [fake])
                self.assertIn("table-drift", "\n".join(self.fixture([self.cpp, self.catalog, hotkeys])))
        annotated = self.hotkeys.replace("REVERSE, AUDIO]", "REVERSE, /* AUDIO, */ AUDIO]")
        self.assertEqual(self.fixture([self.cpp, self.catalog, annotated]), [])

    def test_sections_declaration_count_duplicates_and_alias_values(self):
        for broken in (
            self.hotkeys.replace("const SECTIONS:", "const OTHER:"),
            self.hotkeys.replace("&str; 3", "&str; 4"),
            self.hotkeys.replace("&str; 3", "&str; 4").replace("AUDIO];", "AUDIO, AUDIO];"),
            self.hotkeys.replace("AUDIO];", "UNKNOWN];"),
            self.hotkeys.replace("dialog_jump.reverse", "wrong.reverse"),
        ):
            with self.subTest(declaration=broken):
                self.assertIn("table-drift", "\n".join(self.fixture([self.cpp, self.catalog, broken])))

    def test_tool_enum_catalog_and_rows_must_match_even_if_both_tables_omit_a_row(self):
        extended = self.cpp.replace("    One = 1,", "    One = 1,\n    Two = 2,")
        duplicate = self.catalog.replace('    ToolDescriptor {',
            '    ToolDescriptor { tool_id: 1, key: "one", domain: "test", },\n    ToolDescriptor {')
        duplicate_cpp = self.cpp.replace('    ToolInfo{',
            '    ToolInfo{ToolId::One, "one", "test"},\n    ToolInfo{')
        for cpp, catalog in [(extended, self.catalog), (duplicate_cpp, duplicate), ("", "")]:
            with self.subTest(cpp=cpp):
                self.assertIn("table-drift", "\n".join(self.fixture([cpp, catalog, self.hotkeys])))


if __name__ == "__main__":
    unittest.main()

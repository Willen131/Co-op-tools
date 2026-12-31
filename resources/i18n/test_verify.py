# Purpose: exercise HUD validation with deliberately invalid catalogs and calls.
# Entry: py -3 -B resources/i18n/test_verify.py
# Inputs: shipped HUD catalogs and the compiled fallback source.
# Ownership: mutate only independent in-memory copies.
# Thread: single-threaded unittest runner.
# Output: nonzero exit on an accepted regression.
import unittest

import verify


class HudChecks(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.reference = verify.hud_fallbacks(verify.ROOT.parents[1])
        cls.catalogs = {p.stem: verify.read(p) for p in (verify.ROOT / "hud").glob("*.json")}

    def setUp(self):
        self.packs = {k: v.copy() for k, v in self.catalogs.items()}

    def reject(self, reason):
        with self.assertRaisesRegex(ValueError, reason):
            verify.check_hud_packs(self.packs, self.reference)

    def test_shipped_catalogs(self):
        verify.check_hud_packs(self.packs, self.reference)

    def test_scroll_and_viewer_surface_text_uses_catalogs(self):
        # Both surfaces render native controls rather than GPUI locale bundles.
        # Catch direct wide-string UI text and two-language shortcuts which
        # otherwise pass catalog parity checks while ignoring fourteen locales.
        workspace = verify.ROOT.parents[1]
        for name in ("modules/capture_scroll/src/Scroll.cpp", "ui_host/photo_viewer/src/viewer_app.cpp", "ui_host/photo_viewer/src/viewer_file_actions.cpp", "ui_host/photo_viewer/src/viewer_folder.cpp", "ui_host/photo_viewer/src/viewer_layout.cpp", "ui_host/photo_viewer/src/viewer_renderer.cpp"):
            with self.subTest(source=name):
                code = (workspace / name).read_text(encoding="utf-8-sig")
                for line_no, line in enumerate(code.splitlines(), 1):
                    if line.lstrip().startswith(("//", "/*", "*")):
                        continue
                    for pattern in (r'L"[^"\n]*[\u3400-\u9fff]', r'\.language\s*\.starts_with\(\s*"zh"\s*\)'):
                        self.assertNotRegex(line, pattern, f"{name}:{line_no}")
                verify.check_hud_calls(code, name, self.catalogs["en"])


    def test_wrong_file(self):
        self.packs["pt"] = self.packs.pop("pt-BR")
        self.reject("files differ")

    def test_missing_extension_everywhere(self):
        for pack in self.packs.values():
            del pack["audio.output"]
        self.reject("unmatched keys")

    def test_extra_key(self):
        self.packs["en"]["unexpected"] = "Unexpected"
        self.reject("unmatched keys")

    def test_bad_values(self):
        for value in (" ", {}, None, "\u200f", "common.failed", "[ERROR] Bad input",
                      "ERROR_ACCESS_DENIED", "E_FAIL", "Status::Failed", "0x80070005", "-1",
                      "hr=0x80070005", "AccessDenied"):
            with self.subTest(value=value):
                self.packs["zh"]["common.failed"] = value
                self.reject("expected text|raw status")

    def test_changed_tokens_even_in_english(self):
        for template in ("Copied", "Copied {1}", "Copied {0}{0}", "Copied {0} {", "Copied {{0}}"):
            with self.subTest(template=template):
                self.packs["en"]["toast.color.copied"] = template
                self.reject("toast.color.copied")

    def test_english_copy(self):
        self.packs["de"] = self.packs["en"].copy()
        self.reject("mostly English")

    def test_arabic(self):
        for value in ("Color \u2068{0}\u2069", "اللون {0}", "اللون \u2068{0}", "اللون \u2069{0}"):
            with self.subTest(value=value):
                self.packs["ar"]["toast.color.copied"] = value
                self.reject("Arabic|RTL|bidi")

    def test_calls(self):
        keys = self.catalogs["en"]
        verify.check_hud_calls('/* ShowKey("bad") */ ResolveHudText("common.copy", "ar");'
                               'local("color.help", L"甲", L"A"); // toast("bad")', "ok", keys)
        for call in ('hud.ShowKey("missing")', 'ShowGlobalToastKey(\n ok() ? "common.save" : "missing")',
                     'ResolveHudText("missing")', 'FormatHudText("missing", args)',
                     'toast("missing")', 'local("missing", L"甲", L"A")',
                     'tray.warn(L"消息", "missing")', 'feedback("missing", tone)'):
            with self.subTest(call=call), self.assertRaisesRegex(ValueError, "missing HUD key"):
                verify.check_hud_calls(call, "test.cpp", keys)


if __name__ == "__main__":
    unittest.main()

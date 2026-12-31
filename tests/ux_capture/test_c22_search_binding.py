# Purpose: Prevent search result layout from rediscovering its current Window by title.
# Entry: python -B -I tests/ux_capture/test_c22_search_binding.py
# Scope: Read-only source wiring checks alongside Rust owner identity tests.
# Ownership: Search-specific hot path only, no test-harness timing changes.
# Thread: Offline; no windows, clipboard, injected keys, or monitor changes.
# Failure: A title scan, stale handle fallback, or missing native guard fails the test.
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2] / 'ui_host/gpui_shell'
VIEWS = ROOT / 'crates/coop_shell/src/views'


class SearchWindowBinding(unittest.TestCase):
    def test_hot_paths_use_borrowed_window_not_localized_title(self):
        source = (VIEWS / 'search.rs').read_text(encoding='utf-8')
        visibility = source.split('fn is_window_currently_visible(')[1].split('fn mark_hidden_and_cancel')[0]
        self.assertNotIn('self.window_title', visibility)
        self.assertIn('is_own_window_visible(window)', visibility)
        layout = source.split('fn sync_window_height(')[1].split('fn next_icon_tick')[0]
        self.assertIn('own_window_monitor_work_area(window)', layout)
        self.assertNotIn('self.window_title', layout)

    def test_native_queries_require_current_borrow_and_verified_owner(self):
        view = (VIEWS / 'search.rs').read_text(encoding='utf-8')
        visible = view.split('fn is_own_window_visible(')[1].split('\n}')[0]
        self.assertIn('with_search_hwnd(window,', visible)
        self.assertNotIn('own_window(title)', visible)
        icons = (VIEWS / 'search_icons.rs').read_text(encoding='utf-8')
        monitor = icons.rsplit('fn own_window_monitor_work_area(', 1)[1].split('\n    }')[0]
        self.assertIn('MonitorFromWindow(', monitor)
        self.assertNotIn('own_window(title)', monitor)
        self.assertIn('with_search_hwnd(window,', icons)
        native = (ROOT / 'patches/gpui-pre-windows/search_turn.rs').read_text(encoding='utf-8')
        binding = native.split('fn with_search_hwnd')[1].split('\n}')[0]
        for token in ('window.window_handle()', 'RawWindowHandle::Win32', 'GetWindowThreadProcessId',
                      'GetCurrentThreadId', 'verified_search_owner'):
            self.assertIn(token, binding)


if __name__ == '__main__':
    unittest.main()

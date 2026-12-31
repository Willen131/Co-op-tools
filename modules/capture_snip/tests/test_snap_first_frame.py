# Purpose: Verify desktop freeze and lens preparation ordering.
# Entry: python -B modules/capture_snip/tests/test_snap_first_frame.py
# Layer: L4 capture_snip tests
# Thread: offline, no desktop or clipboard access
# Ownership: read-only source contract
# License: GPL-3.0
from pathlib import Path
import unittest

BASE = Path(__file__).resolve().parents[1] / "src"
SRC = (BASE / "Overlay.cpp").read_text(encoding="utf-8")
HUD = (BASE / "Hud.cpp").read_text(encoding="utf-8")


class SnapFirstFrame(unittest.TestCase):
    def test_capture_and_lens_resources_overlap(self):
        opening = SRC.split("Status Overlay::open(", 1)[1].split("void Overlay::close()", 1)[0]
        self.assertNotIn("EnumWindows(", opening)
        order = ("capture.start(", "preparedSnap = probeSnapWindow(", "EnumerateSystemMonitors()", "hud.prepareLens()")
        cursor = 0
        for call in order:
            pos = opening.find(call, cursor)
            self.assertGreaterEqual(pos, 0, call)
            cursor = pos + len(call)

    def test_ready_uses_frozen_hit_before_present(self):
        ready = SRC.split("case ready: {", 1)[1].split("case WM_PAINT:", 1)[0]
        self.assertLess(ready.index("selection = snap(p, bool(direct))"), ready.index("hud.paint("))
        snap = SRC.split("RECT Overlay::snap(", 1)[1].split("Status Overlay::open(", 1)[0]
        probe = SRC.split("std::optional<Overlay::SnapProbe> probeSnapWindow(", 1)[1].split("} // namespace", 1)[0]
        self.assertIn("EnumWindows(collect,", probe)
        self.assertIn("!complete && !list.hit", probe)
        self.assertIn("if (probe->hit) return descend(", snap)
        self.assertIn("usePrepared ? std::exchange(preparedSnap, std::nullopt)", snap)
        self.assertIn("probe->point.x != p.x || probe->point.y != p.y", snap)
        self.assertIn("probe = probeSnapWindow(wnd, desktop, p, trace);", snap)
        self.assertIn('if (!probe) {', snap)
        self.assertLess(ready.index("hud.paint("), ready.index("ShowWindow("))
        self.assertLess(ready.index("SetForegroundWindow(wnd)"), ready.index("EnumWindows(collect,"))
        self.assertLess(ready.index("EnumWindows(collect,"), ready.index("snapListReady = true"))
        self.assertLess(ready.index("snapListReady = true"), ready.index("invalidate();"))
        self.assertIn("if (!complete) {", ready)
        self.assertIn("wnd == showing && !closing && showDeadline == CaptureTrace::Clock::time_point{}", ready)
        self.assertLess(ready.index("SetForegroundWindow(wnd)"), ready.index("SetFocus(wnd)"))
        self.assertIn("if (!sameSession() || !IsWindowVisible(wnd)) return 0;", ready)
        self.assertIn("if (snapProbeFailed)", ready)
        self.assertNotIn("freezeSnapWindow(", ready)

    def test_point_probe_does_not_publish_partial_snapshot(self):
        collect = SRC.split("BOOL CALLBACK collect(", 1)[1].split("std::optional<Overlay::SnapProbe> probeSnapWindow(", 1)[0]
        self.assertIn("list.point ? &*list.point : nullptr", collect)
        hit = collect.split("if (list.point) {", 1)[1].split("}", 1)[0]
        self.assertIn("list.hit.emplace(w, *r);", hit)
        self.assertIn("return FALSE;", hit)
        self.assertNotIn("windows.push_back", hit)
        self.assertNotIn("roots.push_back", hit)
        self.assertNotIn("o.windows", collect)
        self.assertNotIn("o.roots", collect)
        self.assertIn("windows.swap(list.windows);", SRC)
        self.assertIn("roots.swap(list.roots);", SRC)
        self.assertIn("snapListReady = snapProbeFailed = false;", SRC)

    def test_pre_show_frame_retains_frozen_lens_without_bar_blur(self):
        ready = SRC.split("case ready: {", 1)[1].split("case WM_PAINT:", 1)[0]
        self.assertIn("if (direct) p = direct->probe;", ready)
        self.assertIn("hud.paint(wnd, desktop, screen, selection, nullptr, false, trace, true)", ready)
        paint = HUD.split("HRESULT Hud::paint(", 1)[1].split("HRESULT Hud::prepareLens(", 1)[0]
        self.assertIn("if (!frameOnly) hr = drawBar(", paint)
        self.assertIn("hr = drawLens(", paint)
        lens = HUD.split("HRESULT Hud::drawLens(", 1)[1].split("int Hud::beautyAt(", 1)[0]
        self.assertNotIn("frozenBlurPatch(", lens)

    def test_existing_native_target_needs_no_second_factory(self):
        prepare = HUD.split("HRESULT Hud::prepare(", 1)[1].split("HRESULT Hud::paint(", 1)[0]
        self.assertLess(prepare.index("if (!target)"), prepare.index("D2D1CreateFactory("))

    def test_no_concurrent_gdi_race_and_warm_surface_wired(self):
        backend = (BASE / "Backend.cpp").read_text(encoding="utf-8")
        queue = (BASE / "CaptureQueue.cpp").read_text(encoding="utf-8")
        warm = (BASE / "WarmSurface.cpp").read_text(encoding="utf-8")
        reg = (BASE / "Register.cpp").read_text(encoding="utf-8")
        self.assertNotIn("pointerOnly", backend)
        self.assertNotIn("pointerOnly", queue)
        self.assertNotIn("racing ? 12ms", queue)
        self.assertIn("sampleProbeAndGrid8x8(", backend)
        self.assertIn("hasNonBlackSamples8x8(", backend)
        self.assertIn("prewarmedChain", backend)
        self.assertIn("warmWnd", SRC)
        self.assertIn("attachWarmSwapChain", warm)
        self.assertIn("releaseWarmWindow", warm)
        self.assertIn("session->releaseWarmWindow();", reg)
        self.assertIn("session->prepareWarmWindow();", reg)

    def test_first_frame_hot_path_and_dark_hover_tooltip_contract(self):
        backend = (BASE / "Backend.cpp").read_text(encoding="utf-8")
        acquire = backend.split("bool acquire(", 1)[1].split("bool gdi(", 1)[0]
        self.assertNotIn("singleSdrDesktop()", acquire)
        self.assertNotIn("(std::min<DWORD>)(remaining(), 4u)", acquire)
        prime = backend.split("void primePresenter(", 1)[1].split("void DeviceCache::warmup(", 1)[0]
        self.assertIn("CreateHudTextFormat(", prime)
        self.assertIn("D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR", prime)
        self.assertIn("C 复制色值 · Shift 切格式", prime)
        self.assertIn("appendGroupSummary(", HUD)
        self.assertIn("tipMat.outerBorder", HUD)


if __name__ == "__main__":
    unittest.main()

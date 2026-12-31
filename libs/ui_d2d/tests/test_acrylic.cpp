// Purpose: Real pixel and interactive C++20 tests for Acrylic backdrop, Win10 fallback, theme sync, controls, Tooltip, Toast HUD, Confirm dialog, and 16-lang HUD i18n.
// Entry: main (CTest target coop_ui_d2d_acrylic_tests).
// Layer: L2 libs/ui_d2d
// Thread: STA main thread with isolated background threads for cross-thread Toast, file watcher, and modal keystroke tests.
// Ownership: All COM/Win32/sandbox resources cleaned up via RAII; sandbox stays under .build/nu01.
// License: GPL-3.0

#include <Windows.h>
#include <winternl.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "coop/ui_d2d/Acrylic.h"
#include "../src/ToastTimer.h"

namespace {

using namespace coop::ui_d2d;
using Microsoft::WRL::ComPtr;

int gFailures = 0;

void Check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] test_acrylic.cpp:%d: %s\n", line, expr);
        ++gFailures;
    }
}

#define CHECK(expr) Check(static_cast<bool>(expr), #expr, __LINE__)

bool Near(float a, float b, float eps = 0.015f) {
    return std::fabs(a - b) <= eps;
}

uint32_t CountNonZeroAlpha(const std::vector<uint8_t>& bgra) {
    uint32_t count = 0;
    for (size_t i = 3; i < bgra.size(); i += 4) {
        if (bgra[i] > 0) ++count;
    }
    return count;
}

bool AllPremultipliedValid(const std::vector<uint8_t>& bgra) {
    for (size_t i = 0; i + 3 < bgra.size(); i += 4) {
        const uint8_t a = bgra[i + 3];
        if (bgra[i] > a || bgra[i + 1] > a || bgra[i + 2] > a) return false;
    }
    return true;
}

void TestAcrylicMaterials() {
    const auto& cd = GetAcrylicMaterial(ThemeAccent::Clay, ResolvedThemeMode::Dark);
    const auto& cl = GetAcrylicMaterial(ThemeAccent::Clay, ResolvedThemeMode::Light);
    const auto& bd = GetAcrylicMaterial(ThemeAccent::Blue, ResolvedThemeMode::Dark);
    const auto& bl = GetAcrylicMaterial(ThemeAccent::Blue, ResolvedThemeMode::Light);

    for (const AcrylicMaterial* m : {&cd, &bd}) {
        const bool clay = m == &cd;
        CHECK(Near(m->tint.r, (clay ? 38.0f : 36.0f) / 255.0f));
        CHECK(Near(m->tint.g, (clay ? 37.0f : 36.0f) / 255.0f));
        CHECK(Near(m->tint.b, (clay ? 35.0f : 38.0f) / 255.0f));
        CHECK(Near(m->tint.a, 0.82f));
        CHECK(Near(m->cornerRadiusDip, clay ? 12.f : 8.f));
        CHECK(Near(m->controlRadiusDip, clay ? 6.f : 4.f));
        CHECK(Near(m->outerBorder.r, 1.0f) && Near(m->outerBorder.a, 0.11f));
        CHECK(Near(m->hoverFill.r, 1.0f) && Near(m->hoverFill.a, 0.08f));
        CHECK(m->tintWin10Fallback.a > 0.75f && m->tintWin10Fallback.a < 0.92f);
        CHECK(Near(m->borderWidthDip, 1.0f));
        CHECK(Near(m->separatorWidthDip, 1.0f));
        CHECK(Near(m->selectedBarWidthDip, 12.0f));
        CHECK(Near(m->selectedBarHeightDip, 2.5f));
    }

    for (const AcrylicMaterial* m : {&cl, &bl}) {
        const bool clay = m == &cl;
        CHECK(Near(m->tint.r, (clay ? 252.0f : 246.0f) / 255.0f));
        CHECK(Near(m->tint.g, (clay ? 250.0f : 246.0f) / 255.0f));
        CHECK(Near(m->tint.b, (clay ? 247.0f : 246.0f) / 255.0f));
        CHECK(Near(m->tint.a, 0.84f));
        CHECK(Near(m->cornerRadiusDip, clay ? 12.f : 8.f));
        CHECK(Near(m->controlRadiusDip, clay ? 6.f : 4.f));
        CHECK(Near(m->outerBorder.r, 0.0f) && Near(m->outerBorder.a, 0.09f));
        CHECK(m->tintWin10Fallback.a > 0.80f && m->tintWin10Fallback.a < 0.94f);
        CHECK(Near(m->selectedBarWidthDip, 12.0f));
        CHECK(Near(m->selectedBarHeightDip, 2.5f));
    }
    CHECK(cl.noiseOpacity > 0.0f && cd.noiseOpacity > 0.0f);
    CHECK(Near(bl.noiseOpacity, 0.0f) && Near(bd.noiseOpacity, 0.0f));
}

void TestAppearanceSyncAndWatcher(const std::filesystem::path& sandboxDir) {
    namespace fs = std::filesystem;
    const fs::path appFile = sandboxDir / L"appearance.txt";
    fs::create_directories(sandboxDir);

    AppearanceState init{ThemeAccent::Clay, ThemeMode::Light, ResolvedThemeMode::Light, "zh", 0};
    CHECK(WriteAppearanceFileAtomic(appFile.wstring(), init));
    CHECK(SyncAppearanceFromFile(appFile.wstring()));
    CHECK(CurrentAppearance().accent == ThemeAccent::Clay);
    CHECK(CurrentAppearance().resolvedMode == ResolvedThemeMode::Light);
    CHECK(CurrentAppearance().language == "zh");

    std::mutex mtx;
    std::condition_variable cv;
    AppearanceState lastNotified{};
    int notifyCount = 0;
    bool sawUnsynced = false;

    auto sub = SubscribeAppearance([&](const AppearanceState& st) {
        std::lock_guard lock(mtx);
        lastNotified = st;
        sawUnsynced |= st.language == "de";
        ++notifyCount;
        cv.notify_all();
    });
    CHECK(static_cast<bool>(sub));

    // Pre-stage both files: Start(false) must not publish the existing contents,
    // and the very first post-return rename must not wait for worker scheduling.
    AppearanceState unsynced = init;
    unsynced.language = "de";
    CHECK(WriteAppearanceFileAtomic(appFile.wstring(), unsynced));
    const fs::path staged = sandboxDir / L"appearance.staged";
    AppearanceState next1{ThemeAccent::Blue, ThemeMode::Dark, ResolvedThemeMode::Dark, "en", 0};
    CHECK(WriteAppearanceFileAtomic(staged.wstring(), next1));
    AppearanceFileWatcher watcher;
    CHECK(watcher.Start(appFile.wstring(), false));
    CHECK(MoveFileExW(staged.c_str(), appFile.c_str(), MOVEFILE_REPLACE_EXISTING));
    CHECK(watcher.IsRunning());
    {
        std::unique_lock lock(mtx);
        CHECK(cv.wait_for(lock, std::chrono::seconds(3), [&]() { return notifyCount >= 1; }));
        CHECK(lastNotified.accent == ThemeAccent::Blue);
        CHECK(lastNotified.resolvedMode == ResolvedThemeMode::Dark);
        CHECK(lastNotified.language == "en");
    }

    AppearanceState next2{ThemeAccent::Clay, ThemeMode::Dark, ResolvedThemeMode::Dark, "ja", 0};
    CHECK(WriteAppearanceFileAtomic(appFile.wstring(), next2));
    {
        std::unique_lock lock(mtx);
        CHECK(cv.wait_for(lock, std::chrono::seconds(3), [&]() { return notifyCount >= 2; }));
        CHECK(lastNotified.accent == ThemeAccent::Clay);
        CHECK(lastNotified.language == "ja");
    }

    watcher.Stop();
    CHECK(!watcher.IsRunning());
    CHECK(!sawUnsynced);
    // Stopping with a registered, still-pending read must also drain safely.
    CHECK(watcher.Start(appFile.wstring(), false));
    watcher.Stop();
    CHECK(!watcher.IsRunning());
    sub.Reset();

    // Parse edge cases
    AppearanceState p{};
    CHECK(ParseAppearanceLine("blue dark zh-TW\r\n", &p, false));
    CHECK(p.accent == ThemeAccent::Blue && p.mode == ThemeMode::Dark && p.language == "zh-TW");
    CHECK(ParseAppearanceLine("clay system pt-BR", &p, true));
    CHECK(p.resolvedMode == ResolvedThemeMode::Dark && p.language == "pt-BR");
    CHECK(!ParseAppearanceLine("invalid dark en", &p, false));
}

HWND CreateTestPopup(bool layered) {
    static bool registered = false;
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = inst;
        wc.lpszClassName = L"CoopUiD2d_TestAcrylicHost";
        RegisterClassExW(&wc);
        registered = true;
    }
    const DWORD ex = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | (layered ? WS_EX_LAYERED : WS_EX_NOREDIRECTIONBITMAP);
    return CreateWindowExW(
        ex, L"CoopUiD2d_TestAcrylicHost", L"", WS_POPUP,
        -2400, -2400, 320, 72, nullptr, nullptr, inst, nullptr);
}

void TestWin11DcompAndWin10FallbackPixels(IDWriteFactory* dwrite) {
    const uint32_t build = QueryWindowsBuildNumber();
    CHECK(build >= 17134u);

    // 1. True Win11 DWM + DirectComposition surface test (real HWND + real GPU/WARP swapchain readback)
    {
        HWND hwnd = CreateTestPopup(false);
        CHECK(hwnd != nullptr);
        if (hwnd) {
            AcrylicSurface surface;
            AcrylicWindowOptions opts{};
            opts.mode = ResolvedThemeMode::Dark;
            opts.backdrop = BackdropMode::Auto;
            opts.corners = WindowCornerStyle::Round;
            CHECK(SUCCEEDED(surface.Initialize(hwnd, 320, 72, opts)));
            if (build >= 22621u) {
                CHECK(surface.ActiveTier() == WindowsBackdropTier::Win11DwmAcrylic);
                CHECK(surface.LastApplyResult().dwmBackdropApplied);
            }

            SvgIconCache icons;
            CHECK(SUCCEEDED(icons.Initialize(surface.D2DFactory())));
            const auto& mat = GetAcrylicMaterial(ThemeAccent::Clay, ResolvedThemeMode::Dark);
            const auto& theme = GetThemeTokens(ThemeAccent::Clay, ResolvedThemeMode::Dark);

            ID2D1RenderTarget* rt = nullptr;
            CHECK(SUCCEEDED(surface.BeginDraw(&rt)) && rt != nullptr);
            rt->SetDpi(96.0f, 96.0f);
            rt->Clear(D2D1::ColorF(0, 0, 0, 0));
            CHECK(SUCCEEDED(DrawAcrylicPanel(rt, D2D1::RectF(10, 10, 310, 62), mat, 10.0f, nullptr, true, false)));
            CHECK(SUCCEEDED(DrawGhostIconButton(
                rt, dwrite, &icons, D2D1::RectF(20, 18, 56, 54),
                GhostButtonSpec{IconId::ActRect, L""}, mat, theme, GhostButtonState::Normal)));
            CHECK(SUCCEEDED(DrawGhostIconButton(
                rt, dwrite, &icons, D2D1::RectF(64, 18, 100, 54),
                GhostButtonSpec{IconId::ActArrow, L""}, mat, theme, GhostButtonState::Hovered)));
            CHECK(SUCCEEDED(DrawGhostIconButton(
                rt, dwrite, &icons, D2D1::RectF(108, 18, 144, 54),
                GhostButtonSpec{IconId::ActPen, L""}, mat, theme, GhostButtonState::Selected)));
            CHECK(SUCCEEDED(DrawAcrylicSeparator(rt, D2D1::RectF(152, 18, 160, 54), true, mat, 6.0f)));
            CHECK(SUCCEEDED(surface.EndDraw(nullptr, 255)));

            std::vector<uint8_t> pixels;
            uint32_t rw = 0, rh = 0;
            CHECK(surface.ReadbackLastFrameBgra(&pixels, &rw, &rh));
            CHECK(rw == 320u && rh == 72u);
            CHECK(AllPremultipliedValid(pixels));
            CHECK(CountNonZeroAlpha(pixels) > 8000u);

            // Both shadows extend behind the translucent panel at its centre.
            const size_t bareIdx = (36u * rw + 240u) * 4u;
            const uint8_t bareA = pixels[bareIdx + 3];
            const float transmission = (1 - mat.tint.a) * (1 - mat.shadowFar.a) * (1 - mat.shadowNear.a);
            CHECK(std::abs(bareA - std::lround(255 * (1 - transmission))) <= 2 && bareA < 255);

            // Normal Ghost button top-left corner (22, 20) must equal bare panel (zero box/border in normal state!)
            const size_t normalCornerIdx = (20u * rw + 22u) * 4u;
            CHECK(std::abs(static_cast<int>(pixels[normalCornerIdx + 3]) - static_cast<int>(bareA)) <= 3);

            // Hovered Ghost button corner (66, 20) must show white @ 0.08 lift above bare panel!
            const size_t hoverCornerIdx = (20u * rw + 66u) * 4u;
            CHECK(pixels[hoverCornerIdx + 2] > pixels[normalCornerIdx + 2] + 6);

            // Selected Ghost button bottom 12x2.5 indicator bar at center (126, 51) must show Clay accent red-orange!
            const size_t barIdx = (51u * rw + 126u) * 4u;
            CHECK(pixels[barIdx + 2] > pixels[barIdx + 0] + 40); // R > B for Clay terracotta accent

            surface.TrimGraphicsMemory();
            CHECK(surface.ReadbackLastFrameBgra(&pixels, &rw, &rh));
            CHECK(FAILED(surface.Resize(UINT32_MAX, 30)));
            CHECK(SUCCEEDED(surface.BeginDraw(&rt)));
            surface.TrimGraphicsMemory();
            CHECK(SUCCEEDED(surface.EndDraw()));
            CHECK(SUCCEEDED(surface.BeginDraw(&rt)));
            surface.Reset(); // aborting between BeginDraw and EndDraw is legal
            surface.Reset();
            CHECK(!surface.IsInitialized() && FAILED(surface.EndDraw()));
            DestroyWindow(hwnd);
        }
    }

    // 2. Win10 true translucent fallback test (forced Win10Fallback mode on Win11!)
    {
        HWND hwnd = CreateTestPopup(true);
        CHECK(hwnd != nullptr);
        if (hwnd) {
            AcrylicSurface surface;
            AcrylicWindowOptions opts{};
            opts.mode = ResolvedThemeMode::Light;
            opts.backdrop = BackdropMode::Win10Fallback;
            opts.corners = WindowCornerStyle::Round;
            CHECK(SUCCEEDED(surface.Initialize(hwnd, 260, 64, opts)));
            CHECK(surface.ActiveTier() != WindowsBackdropTier::Win11DwmAcrylic);
            CHECK(surface.LastApplyResult().layeredFallbackActive);
            if (build >= 22621u) {
                CHECK(surface.LastApplyResult().simulatedWin10Fallback);
            }

            const auto& mat = GetAcrylicMaterial(ThemeAccent::Blue, ResolvedThemeMode::Light);
            ID2D1RenderTarget* rt = nullptr;
            CHECK(SUCCEEDED(surface.BeginDraw(&rt)) && rt != nullptr);
            rt->SetDpi(96.0f, 96.0f);
            rt->Clear(D2D1::ColorF(0, 0, 0, 0));
            CHECK(SUCCEEDED(DrawAcrylicPanel(rt, D2D1::RectF(10, 10, 250, 54), mat, 10.0f, nullptr, true, true)));
            CHECK(SUCCEEDED(surface.EndDraw(nullptr, 255)));

            std::vector<uint8_t> pixels;
            uint32_t rw = 0, rh = 0;
            CHECK(surface.ReadbackLastFrameBgra(&pixels, &rw, &rh));
            CHECK(rw == 260u && rh == 64u);
            CHECK(AllPremultipliedValid(pixels));
            // Light Win10 fallback tint alpha ~0.90 (230): truly translucent (< 248), never opaque 255!
            const size_t midIdx = (32u * rw + 130u) * 4u;
            CHECK(pixels[midIdx + 3] >= 210 && pixels[midIdx + 3] <= 245);
            // Outside panel corner (1, 1) must remain transparent!
            CHECK(pixels[3] == 0);

            CHECK(SUCCEEDED(surface.BeginDraw(&rt)));
            const auto resize = surface.Resize(264, 68);
            CHECK(FAILED(resize));
            if (FAILED(resize)) CHECK(SUCCEEDED(surface.EndDraw()));
            surface.Reset();
            DestroyWindow(hwnd);
        }
    }
}

void PumpMessages() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

// Snapshot only this process. NtQueryObject reports the type without opening another handle.
int CountAlpcPorts() {
    struct Entry {
        HANDLE handle;
        ULONG_PTR handles, pointers;
        ULONG access, type, attributes, reserved;
    };
    struct Snapshot {
        ULONG_PTR count, reserved;
        Entry entries[1];
    };
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto query = reinterpret_cast<decltype(&NtQueryInformationProcess)>(
        GetProcAddress(ntdll, "NtQueryInformationProcess"));
    const auto object = reinterpret_cast<decltype(&NtQueryObject)>(GetProcAddress(ntdll, "NtQueryObject"));
    if (!query || !object) return -1;
    std::vector<ULONG_PTR> buffer(65536);
    constexpr auto processHandles = static_cast<PROCESSINFOCLASS>(51);
    const auto size = static_cast<ULONG>(buffer.size() * sizeof(ULONG_PTR));
    if (query(GetCurrentProcess(), processHandles, buffer.data(), size, nullptr) < 0) return -1;
    const auto* info = reinterpret_cast<const Snapshot*>(buffer.data());
    int count = 0;
    for (ULONG_PTR i = 0; i < info->count; ++i) {
        alignas(void*) BYTE type[2048]{};
        if (object(info->entries[i].handle, ObjectTypeInformation, type, sizeof(type), nullptr) < 0) continue;
        const auto& name = reinterpret_cast<const PUBLIC_OBJECT_TYPE_INFORMATION*>(type)->TypeName;
        if (std::wstring_view(name.Buffer, name.Length / sizeof(wchar_t)) == L"ALPC Port") ++count;
    }
    return count;
}

struct Counts {
    DWORD gdi{}, user{}, kernel{};
    int alpc{};
};

Counts SnapshotCounts() {
    PumpMessages();
    GdiFlush();
    Sleep(200); // let asynchronous DWM releases drain at both sample points
    PumpMessages();
    Counts c;
    const HANDLE process = GetCurrentProcess();
    c.gdi = GetGuiResources(process, GR_GDIOBJECTS);
    c.user = GetGuiResources(process, GR_USEROBJECTS);
    CHECK(GetProcessHandleCount(process, &c.kernel));
    c.alpc = CountAlpcPorts();
    CHECK(c.alpc >= 0);
    return c;
}

void CheckCounts(const char* label, Counts a, Counts b) {
    std::printf("%s GDI %lu->%lu USER %lu->%lu Kernel %lu->%lu ALPC %d->%d\n", label,
                a.gdi, b.gdi, a.user, b.user, a.kernel, b.kernel, a.alpc, b.alpc);
    CHECK(b.gdi <= a.gdi && b.user <= a.user && b.kernel <= a.kernel && b.alpc <= a.alpc);
}

void ExerciseSurface(bool layered, int cycles) {
    const HWND h = CreateTestPopup(layered);
    CHECK(h);
    AcrylicSurface surface;
    CHECK(SUCCEEDED(surface.Initialize(h, 96, 48)));
    if (!layered && QueryWindowsBuildNumber() >= 22621)
        CHECK(surface.ActiveTier() == WindowsBackdropTier::Win11DwmAcrylic);
    ShowWindow(h, SW_SHOWNOACTIVATE);
    constexpr std::string_view themes[] = {"clay dark zh", "blue dark zh", "blue light zh", "clay light zh"};
    for (int round = 0; round < (cycles ? cycles : 1); ++round) {
        for (auto line : themes) {
            if (cycles) CHECK(PublishAppearanceLine(line));
            PumpMessages();
            const auto& m = CurrentAcrylicMaterial();
            if (cycles) {
                CHECK(m.accent == (line.starts_with("blue") ? ThemeAccent::Blue : ThemeAccent::Clay));
                CHECK(m.mode == (line.find("dark") != line.npos ? ResolvedThemeMode::Dark : ResolvedThemeMode::Light));
            }
            ID2D1RenderTarget* target{};
            CHECK(SUCCEEDED(surface.BeginDraw(&target)));
            if (!target) break;
            target->Clear(D2D1::ColorF(0, 0, 0, 0));
            CHECK(SUCCEEDED(DrawAcrylicPanel(target, {0, 0, 96, 48}, m)));
            CHECK(SUCCEEDED(surface.EndDraw()));
            if (!cycles) break;
        }
        TrimGraphicsMemory();
        PumpMessages();
    }
    ShowWindow(h, SW_HIDE);
    surface.Reset();
    DestroyWindow(h);
}

void TestSurfaceSoak() {
    std::printf("Windows build %u\n", QueryWindowsBuildNumber());
    for (bool layered : {true, false}) {
        for (int i = 0; i < 12; ++i) ExerciseSurface(layered, 1);
        const auto initial = SnapshotCounts();
        for (int i = 0; i < 1000; ++i) ExerciseSurface(layered, 0);
        const auto after = SnapshotCounts();
        CheckCounts(layered ? "Layered 1000" : "Auto 1000", initial, after);
        ExerciseSurface(layered, 100);
        CheckCounts(layered ? "Layered themes" : "Auto themes", after, SnapshotCounts());
        std::fflush(stdout);
    }
}

void TestTooltipAnchorStability(IDWriteFactory* dwrite, const ThemeTokens& theme) {
    const auto monitors = HudAvoidanceEngine::EnumerateSystemMonitors();
    const auto* screen = HudAvoidanceEngine::SelectMonitorForAnchor(monitors, {0, 0, 1, 1});
    CHECK(screen != nullptr);
    if (!screen) return;
    const auto work = screen->workAreaPx;
    const float x = work.CenterX(), y = work.CenterY();
    TooltipSpec spec{};
    spec.label = L"Save";
    spec.viewportRectPx = work;
    spec.anchorRectPx = {x - 16, y - 16, x + 16, y + 16};
    spec.toolbarRectPx = {x - 100, y - 24, x + 140, y + 24};
    const auto place = [&] {
        TooltipLayout result{};
        CHECK(SUCCEEDED(ComputeExternalTooltipLayout(dwrite, spec, theme, &result)));
        CHECK(work.Contains(result.windowRectPx));
        CHECK(!result.overlapsToolbar && !result.overlapsAnchor);
        return result;
    };
    const auto above = place();
    const auto expected = above.windowRectPx;
    CHECK(above.placedAbove && Near(expected.CenterX(), x));
    const auto unchanged = [&] {
        const auto actual = place().windowRectPx;
        CHECK(actual.left == expected.left && actual.top == expected.top &&
              actual.right == expected.right && actual.bottom == expected.bottom);
    };
    // Place a focused input directly behind the tooltip, then move it away.
    HWND edit = CreateWindowExW(WS_EX_TOOLWINDOW, L"EDIT", L"", WS_POPUP,
                                int(expected.left), int(expected.top), int(expected.Width()),
                                int(expected.Height()), nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(edit != nullptr);
    if (edit) {
        ShowWindow(edit, SW_SHOW);
        SetFocus(edit);
        unchanged();
        CHECK(SetWindowPos(edit, nullptr, int(work.left), int(work.top), 0, 0,
                           SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE));
        unchanged();
        DestroyWindow(edit);
    }
    spec.secondaryObstaclePx = expected;
    const auto below = place();
    CHECK(below.windowRectPx.top + below.shadowMarginDip * below.dpiScale >= spec.toolbarRectPx.bottom);
    spec.secondaryObstaclePx.reset();
    unchanged();
    spec.toolbarRectPx = {};
    const auto fallback = place();
    CHECK(fallback.placedAbove && Near(fallback.windowRectPx.CenterX(), x));
    CHECK(Near(fallback.windowRectPx.top - expected.top, spec.anchorRectPx.top - (y - 24)));
    spec.isVerticalToolbar = true;
    spec.toolbarRectPx = {x - 24, y - 100, x + 24, y + 140};
    const auto right = place();
    CHECK(!right.placedLeft && Near(right.windowRectPx.CenterY(), y));
    spec.secondaryObstaclePx = right.windowRectPx;
    CHECK(place().placedLeft);
}

void TestExternalTooltip(ID2D1Factory* d2d, IDWriteFactory* dwrite, IWICImagingFactory* wic) {
    const auto& theme = GetThemeTokens(ThemeAccent::Clay, ResolvedThemeMode::Dark);
    const auto& mat = GetAcrylicMaterial(theme);
    TestTooltipAnchorStability(dwrite, theme);

    TooltipSpec spec{};
    spec.label = L"保存 PNG";
    spec.shortcut = L"Ctrl+S";
    spec.anchorRectPx = {400, 600, 436, 636};
    spec.toolbarRectPx = {320, 594, 720, 642};
    spec.viewportRectPx = {0, 0, 1920, 1040};
    spec.dpiScale = 1.0f;
    spec.isVerticalToolbar = false;

    TooltipLayout layout{};
    CHECK(SUCCEEDED(ComputeExternalTooltipLayout(dwrite, spec, theme, &layout)));
    CHECK(!layout.overlapsAnchor && !layout.overlapsToolbar);
    CHECK(layout.keycaps.size() == 2u);
    CHECK(layout.windowRectPx.Width() > 80.0f && layout.windowRectPx.Height() > 30.0f);

    // Vertical sidebar tooltip places horizontally to avoid vertical neighbor icons
    TooltipSpec vertSpec = spec;
    vertSpec.isVerticalToolbar = true;
    vertSpec.toolbarRectPx = {100, 200, 148, 520};
    vertSpec.anchorRectPx = {106, 260, 142, 296};
    TooltipLayout vertLay{};
    CHECK(SUCCEEDED(ComputeExternalTooltipLayout(dwrite, vertSpec, theme, &vertLay)));
    CHECK(!vertLay.overlapsAnchor && !vertLay.overlapsToolbar);

    // Render tooltip pixels via WIC D2D target
    ComPtr<IWICBitmap> bmp;
    const UINT w = static_cast<UINT>(std::ceil(layout.widthDip));
    const UINT h = static_cast<UINT>(std::ceil(layout.heightDip));
    CHECK(SUCCEEDED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &bmp)));
    ComPtr<ID2D1RenderTarget> rt;
    const auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    CHECK(SUCCEEDED(d2d->CreateWicBitmapRenderTarget(bmp.Get(), props, &rt)));
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    CHECK(SUCCEEDED(DrawAcrylicTooltip(rt.Get(), dwrite, spec, layout, mat, theme, false)));
    CHECK(SUCCEEDED(rt->EndDraw()));

    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4u);
    WICRect rc{0, 0, static_cast<INT>(w), static_cast<INT>(h)};
    CHECK(SUCCEEDED(bmp->CopyPixels(&rc, w * 4u, static_cast<UINT>(px.size()), px.data())));
    CHECK(CountNonZeroAlpha(px) > 1000u);

    // Real external layered tooltip window style + non-activating smoke test
    AcrylicTooltipWindow win;
    CHECK(win.Initialize());
    const DWORD ex = static_cast<DWORD>(GetWindowLongPtrW(win.Hwnd(), GWL_EXSTYLE));
    CHECK((ex & WS_EX_LAYERED) != 0);
    CHECK((ex & WS_EX_TRANSPARENT) != 0);
    CHECK((ex & WS_EX_TOPMOST) != 0);
    CHECK((ex & WS_EX_NOACTIVATE) != 0);
    spec.viewportRectPx = {-2600, -2600, -1800, -1800};
    spec.toolbarRectPx = {-2300, -2100, -2000, -2050};
    spec.anchorRectPx = {-2200, -2094, -2164, -2058};
    CHECK(win.Show(spec));
    CHECK(win.IsVisible());
    PumpMessages();
    RECT rect{};
    CHECK(GetWindowRect(win.Hwnd(), &rect));
    AcrylicSurface::NotifyPointerDown({rect.left + 2, rect.top + 2});
    PumpMessages();
    CHECK(win.IsVisible());
    const auto start = std::chrono::steady_clock::now();
    AcrylicSurface::NotifyPointerDown({rect.right + 10, rect.bottom + 10});
    PumpMessages();
    const double ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    std::printf("Outside press to hidden %.3f ms\n", ms);
    CHECK(!win.IsVisible() && !IsWindowVisible(win.Hwnd()) && ms < 30.0);
    CHECK(win.Show(spec));
    win.Hide();
    CHECK(!win.IsVisible());
    // Deferred tooltip timer must cancel cleanly on Hide/Shutdown without firing.
    CHECK(win.ShowDeferred(spec, 60));
    win.Hide();
    PumpMessages();
    CHECK(!win.IsVisible());
    CHECK(win.ShowDeferred(spec, 60));
    win.Shutdown();
}

void TestToastPixels(ID2D1Factory* d2d, IDWriteFactory* dwrite, IWICImagingFactory* wic) {
    CHECK(ToastOptions{}.holdDurationMs == 1400u);
    CHECK(StripToastStatusPrefix(L"[OK] 截图已复制") == L"截图已复制");
    CHECK(StripToastStatusPrefix(L"[WARN] Line1\nLine2") == L"Line1 Line2");

    const auto& theme = GetThemeTokens(ThemeAccent::Clay, ResolvedThemeMode::Dark);
    const auto& mat = GetAcrylicMaterial(theme);

    ToastCapsuleMetrics m{};
    CHECK(SUCCEEDED(MeasureToastCapsule(dwrite, L"[OK] 截图已复制到剪贴板", theme, 1.0f, 480.0f, &m)));
    CHECK(m.lineCount == 1u && !m.trimmed);
    CHECK(m.dotRectDip.right < m.textRectDip.left);

    ToastCapsuleMetrics trimmedM{};
    const std::wstring longText = L"这是一条非常长的提示文本 " + std::wstring(120, L'字');
    CHECK(SUCCEEDED(MeasureToastCapsule(dwrite, longText, theme, 1.0f, 260.0f, &trimmedM)));
    CHECK(trimmedM.lineCount == 1u && trimmedM.trimmed && trimmedM.widthDip <= 261.0f);

    // Real pixel check: verify colored green dot + translucent capsule + text ink
    const UINT w = static_cast<UINT>(std::ceil(m.windowWidthDip));
    const UINT h = static_cast<UINT>(std::ceil(m.windowHeightDip));
    ComPtr<IWICBitmap> bmp;
    CHECK(SUCCEEDED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &bmp)));
    ComPtr<ID2D1RenderTarget> rt;
    const auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    CHECK(SUCCEEDED(d2d->CreateWicBitmapRenderTarget(bmp.Get(), props, &rt)));
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    CHECK(SUCCEEDED(DrawToastCapsule(
        rt.Get(), dwrite, L"[OK] 截图已复制到剪贴板", m, mat, theme, ToastTone::Success, 1.0f, false)));
    CHECK(SUCCEEDED(rt->EndDraw()));

    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4u);
    WICRect rc{0, 0, static_cast<INT>(w), static_cast<INT>(h)};
    CHECK(SUCCEEDED(bmp->CopyPixels(&rc, w * 4u, static_cast<UINT>(px.size()), px.data())));
    CHECK(AllPremultipliedValid(px));
    const uint32_t dotCx = static_cast<uint32_t>((m.dotRectDip.left + m.dotRectDip.right) * 0.5f);
    const uint32_t dotCy = static_cast<uint32_t>((m.dotRectDip.top + m.dotRectDip.bottom) * 0.5f);
    const size_t dotIdx = (dotCy * w + dotCx) * 4u;
    CHECK(px[dotIdx + 1] > px[dotIdx + 2] + 40); // Green channel dominates for ToastTone::Success!

    ToastOptions options;
    CHECK(!options.dotSrgb && options.fadeInDurationMs && options.fadeOutDurationMs);
    options.tone = ToastTone::Success;
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    CHECK(SUCCEEDED(DrawToastCapsule(rt.Get(), dwrite, L"#1265cB", m, mat, theme, options, 1.0f, true)));
    CHECK(SUCCEEDED(rt->EndDraw()));
    CHECK(SUCCEEDED(bmp->CopyPixels(&rc, w * 4u, static_cast<UINT>(px.size()), px.data())));
    CHECK(px[dotIdx] == 0xcb && px[dotIdx + 1] == 0x65 && px[dotIdx + 2] == 0x12);
    for (const uint32_t rgb : {0x000000u, 0xff0080u, 0x1265cbu, 0xffffffu}) {
        options.dotSrgb = rgb;
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        CHECK(SUCCEEDED(DrawToastCapsule(rt.Get(), dwrite, L"#123456", m, mat, theme, options, 1.0f, true)));
        CHECK(SUCCEEDED(rt->EndDraw()));
        CHECK(SUCCEEDED(bmp->CopyPixels(&rc, w * 4u, static_cast<UINT>(px.size()), px.data())));
        CHECK(px[dotIdx] == (rgb & 255u) && px[dotIdx + 1] == ((rgb >> 8) & 255u));
        CHECK(px[dotIdx + 2] == (rgb >> 16) && px[dotIdx + 3] == 255u);
    }
}

void TestHudReadingDirection(IDWriteFactory* factory) {
    const auto saved = CurrentAppearance();
    for (const auto* language : {"ar", "en"}) {
        auto appearance = saved;
        appearance.language = language;
        PublishAppearance(appearance);
        // Latin text forces the Arabic setting, not script detection, to select RTL.
        ComPtr<IDWriteTextFormat> format;
        CHECK(SUCCEEDED(CreateHudTextFormat(factory, L"CPU 42%", L"Segoe UI", 14.5f,
                                            DWRITE_FONT_WEIGHT_NORMAL, false, format.GetAddressOf())));
        if (!format) continue;
        const bool arabic = appearance.language == "ar";
        CHECK(format->GetReadingDirection() == (arabic ? DWRITE_READING_DIRECTION_RIGHT_TO_LEFT
                                                        : DWRITE_READING_DIRECTION_LEFT_TO_RIGHT));
        if (arabic) {
            wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
            CHECK(SUCCEEDED(format->GetLocaleName(locale, LOCALE_NAME_MAX_LENGTH)));
            // DirectWrite may normalize the case of BCP 47 locale tags.
            CHECK(CompareStringOrdinal(locale, -1, L"ar-SA", -1, TRUE) == CSTR_EQUAL);
        }
    }
    PublishAppearance(saved);
}

// A timer which posts to HWNDs must retire its own USER-capable callback thread,
// rather than converting an arbitrary number of process-wide thread-pool workers.
void TestToastTimerLifetime() {
    struct Receipt {
        HWND hwnd; HANDLE done; HANDLE firstThread{}; DWORD firstTid{}; unsigned hits{};
        bool uniqueThread=true, posted=true;
        static void CALLBACK Tick(PTP_CALLBACK_INSTANCE, void* data, PTP_TIMER) noexcept {
            auto& r=*static_cast<Receipt*>(data);
            const DWORD tid=GetCurrentThreadId();
            if (!r.hits) { r.firstTid=tid; r.firstThread=OpenThread(SYNCHRONIZE,FALSE,tid); }
            else r.uniqueThread &= r.firstTid==tid;
            ++r.hits;
            r.posted &= PostMessageW(r.hwnd,WM_APP+77,r.hits,0)!=FALSE;
            SetEvent(r.done);
        }
    };
    HWND h=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
    HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr); CHECK(h && event);
    if(h && event) {
        Receipt r{h,event};
        detail::ToastTimer timer;
        const bool opened=timer.Open(Receipt::Tick,&r); CHECK(opened);
        for(unsigned i=1;opened && i<=16;++i) {
            const ULARGE_INTEGER t{.QuadPart=static_cast<ULONGLONG>(-10000LL)};
            timer.Arm(FILETIME{t.LowPart,t.HighPart});
            DWORD status=WaitForSingleObject(event,3000);
            timer.CancelAndDrain(); CHECK(status==WAIT_OBJECT_0);
            if(status!=WAIT_OBJECT_0) break;
            MSG m{};
            CHECK(PeekMessageW(&m,h,WM_APP+77,WM_APP+77,PM_REMOVE) && m.wParam==i);
        }
        timer.Close(); CHECK(!timer);
        CHECK(r.hits==16 && r.posted && r.uniqueThread && r.firstThread);
        if(r.firstThread) {
            CHECK(WaitForSingleObject(r.firstThread,3000)==WAIT_OBJECT_0);
            CloseHandle(r.firstThread);
        }
    }
    if(event) CloseHandle(event);
    if(h) DestroyWindow(h);
}
void TestToastHud() {
    using Clock = std::chrono::steady_clock;
    {
        AcrylicToastHud unused;
        CHECK(!unused.Hwnd());
        const auto start = Clock::now();
        unused.Shutdown();
        CHECK(Clock::now() - start < std::chrono::milliseconds(5));
        CHECK(!unused.Hwnd() && !unused.HasActiveTimer() && !unused.IsVisible());
    }
    {
        AcrylicToastHud lazy;
        CHECK(!lazy.Hwnd() && !lazy.HasActiveTimer());
        ToastOptions quick{};
        quick.holdDurationMs = 250;
        quick.fadeOutDurationMs = 25;
        quick.dotSrgb = 0xC96442u;
        std::atomic<bool> success{true};
        std::atomic<HWND> first{};
        std::vector<std::thread> senders;
        for (int i = 0; i < 6; ++i) {
            senders.emplace_back([&] {
                for (int j = 0; j < 50; ++j) {
                    if (!lazy.Show(j % 2 ? L"音量 30%" : L"暗屏 75%", quick)) success = false;
                    HWND expected = nullptr;
                    if (!first.compare_exchange_strong(expected, lazy.Hwnd()) && expected != lazy.Hwnd())
                        success = false;
                }
            });
        }
        for (auto& sender : senders) sender.join();
        CHECK(success && first.load() && first.load() == lazy.Hwnd());
        CHECK(lazy.Show(L"#C96442", quick));
        for (int i = 0; i < 100 && !lazy.IsVisible(); ++i) Sleep(10);
        CHECK(lazy.IsVisible() && lazy.Hwnd() == first.load());
        for (int i = 0; i < 150 && (lazy.IsVisible() || lazy.HasActiveTimer()); ++i) Sleep(10);
        CHECK(!lazy.IsVisible() && !lazy.HasActiveTimer());
        CHECK(lazy.ShowKey("common.cancel", quick));
        lazy.Hide();
        lazy.Shutdown();
        CHECK(!lazy.Hwnd() && !lazy.HasActiveTimer());
    }
    {
        AcrylicToastHud local;
        CHECK(local.Initialize());
        std::thread sender([&] { (void)local.Show(L"queued"); });
        sender.join();
        local.Hide();
        PumpMessages();
        CHECK(!local.IsVisible() && !local.HasActiveTimer());
    }
    // Real multi-threaded AcrylicToastHud lifecycle + exact ExStyle + zero idle timers + auto fade-out
    AcrylicToastHud hud;
    CHECK(hud.InitializeDedicatedThread());
    const DWORD ex = hud.WindowExStyle();
    CHECK((ex & WS_EX_LAYERED) != 0);
    CHECK((ex & WS_EX_TRANSPARENT) != 0);
    CHECK((ex & WS_EX_TOPMOST) != 0);
    CHECK((ex & WS_EX_TOOLWINDOW) != 0);
    CHECK((ex & WS_EX_NOACTIVATE) != 0);
    CHECK(!hud.IsVisible() && !hud.HasActiveTimer());

    ToastOptions fastOpts{};
    fastOpts.tone = ToastTone::Success;
    fastOpts.dotSrgb = 0x1265cbu;
    fastOpts.fadeInDurationMs = 30;
    fastOpts.holdDurationMs = 120;
    fastOpts.fadeOutDurationMs = 60;
    std::thread bgSender([&]() { CHECK(hud.Show(L"跨线程轻胶囊测试", fastOpts)); });
    bgSender.join();

    bool sawVisible = false;
    for (int i = 0; i < 60; ++i) {
        if (hud.IsVisible()) {
            sawVisible = true;
            break;
        }
        Sleep(10);
    }
    CHECK(sawVisible);

    // Wait for on-demand auto fade-out to complete and timers to disarm completely
    bool fadedOut = false;
    for (int i = 0; i < 120; ++i) {
        if (!hud.IsVisible() && !hud.HasActiveTimer() && !IsWindowVisible(hud.Hwnd())) {
            fadedOut = true;
            break;
        }
        Sleep(15);
    }
    CHECK(fadedOut);
    const HWND hidden = hud.Hwnd();
    CHECK(hidden && IsWindow(hidden) && !IsWindowVisible(hidden));
    const DWORD tid = GetWindowThreadProcessId(hidden, nullptr);
    HANDLE worker = OpenThread(SYNCHRONIZE, FALSE, tid);
    CHECK(worker && tid != GetCurrentThreadId());
    const auto start = Clock::now();
    hud.Shutdown();
    const auto elapsed = Clock::now() - start;
    CHECK(elapsed <= std::chrono::milliseconds(150));
    CHECK(!hud.Hwnd() && !IsWindow(hidden) && !hud.IsVisible() && !hud.HasActiveTimer());
    if (worker) {
        CHECK(WaitForSingleObject(worker, 0) == WAIT_OBJECT_0);
        CloseHandle(worker);
    }
}

enum class PressOrigin { None, Blank, Cancel, Confirm };
struct PointerTrace {
    const char* name;
    PressOrigin down;
    UINT interrupt;
    bool shouldConfirm;
};
struct PointerDriver {
    const PointerTrace* trace;
    ConfirmDialogLayout layout;
    ULONGLONG deadline;
    bool sent = false;
};
thread_local PointerDriver* activePointerDriver = nullptr;

// Only send to the fixture's own modal on this private desktop. No global input.
void CALLBACK DriveConfirmPointer(HWND, UINT, UINT_PTR timer, DWORD) {
    auto* d = activePointerDriver;
    if (!d || d->sent) return;
    HWND h = FindWindowW(L"CoopTools_AcrylicConfirmDialog_v1", L"Pointer gesture fixture");
    if (!h || GetWindowThreadProcessId(h, nullptr) != GetCurrentThreadId() || !IsWindowVisible(h)) {
        if (GetTickCount64() >= d->deadline) {
            KillTimer(nullptr, timer);
            PostQuitMessage(1); // Fail boundedly if the real dialog never appears.
        }
        return;
    }
    RECT rect{};
    if (!GetClientRect(h, &rect) || rect.right <= 0 || rect.bottom <= 0) {
        KillTimer(nullptr, timer);
        PostQuitMessage(1);
        return;
    }
    d->sent = true;
    KillTimer(nullptr, timer);
    const auto at = [&](D2D1_RECT_F button) {
        const long x = std::lround((button.left + button.right) * 0.5f *
                                  static_cast<float>(rect.right) / d->layout.widthDip);
        const long y = std::lround((button.top + button.bottom) * 0.5f *
                                  static_cast<float>(rect.bottom) / d->layout.heightDip);
        return MAKELPARAM(x, y);
    };
    const LPARAM confirm = at(d->layout.confirmButtonDip);
    const auto& t = *d->trace;
    if (t.down != PressOrigin::None) {
        const LPARAM from = t.down == PressOrigin::Confirm ? confirm :
            (t.down == PressOrigin::Cancel ? at(d->layout.cancelButtonDip) : MAKELPARAM(1, 1));
        SendMessageW(h, WM_LBUTTONDOWN, MK_LBUTTON, from);
    }
    if (t.interrupt == WM_CAPTURECHANGED) {
        // Drive the OS-generated notification, not a fabricated change of capture.
        ReleaseCapture();
    } else if (t.interrupt != 0) {
        SendMessageW(h, t.interrupt, 0, 0);
    }
    SendMessageW(h, WM_LBUTTONUP, 0, confirm);
    SendMessageW(h, WM_KEYDOWN, VK_ESCAPE, 0); // Ends ignored gestures; cannot replace a committed result.
}

void TestConfirmPointerOnPrivateDesktop() {
    HDESK isolated = nullptr;
    std::thread worker([&] {
        const std::wstring name = L"CoopConfirmPointer_" + std::to_wstring(GetCurrentProcessId()) +
            L"_" + std::to_wstring(GetCurrentThreadId()) + L"_" + std::to_wstring(GetTickCount64());
        isolated = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
        // A fresh thread has no windows or hooks. Never call SwitchDesktop.
        if (!isolated || !SetThreadDesktop(isolated)) {
            CHECK(false && "cannot create a private desktop for pointer test");
            return;
        }
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        CHECK(SUCCEEDED(hr));
        if (FAILED(hr)) return;
        {
            ComPtr<IDWriteFactory> dw;
            const HRESULT factory = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(dw.GetAddressOf()));
            CHECK(SUCCEEDED(factory));
            AcrylicConfirmRequest req{};
            req.title = L"Pointer gesture fixture";
            req.cancelLabel = L"Cancel";
            req.confirmLabel = L"Confirm";
            req.backdrop = BackdropMode::LayeredTranslucent;
            const auto app = CurrentAppearance();
            ConfirmDialogLayout layout{};
            const HRESULT measured = dw ? MeasureConfirmDialog(dw.Get(), req,
                GetThemeTokens(app.accent, app.resolvedMode), 1.f, &layout) : E_FAIL;
            CHECK(SUCCEEDED(measured));
            constexpr PointerTrace cases[] = {
                {"up without down", PressOrigin::None, 0, false},
                {"blank to confirm", PressOrigin::Blank, 0, false},
                {"cancel to confirm", PressOrigin::Cancel, 0, false},
                {"capture lost", PressOrigin::Confirm, WM_CAPTURECHANGED, false},
                {"cancel mode", PressOrigin::Confirm, WM_CANCELMODE, false},
                {"focus lost", PressOrigin::Confirm, WM_KILLFOCUS, false},
                {"same button", PressOrigin::Confirm, 0, true},
            };
            if (SUCCEEDED(measured)) for (const auto& t : cases) {
                int commits = 0;
                req.revalidateBeforeConfirm = [&] { ++commits; return true; };
                PointerDriver driver{&t, layout, GetTickCount64() + 10000};
                activePointerDriver = &driver;
                const UINT_PTR timer = SetTimer(nullptr, 0, 100, DriveConfirmPointer);
                CHECK(timer != 0);
                if (!timer) { activePointerDriver = nullptr; break; }
                const auto res = ShowAcrylicConfirm(req);
                KillTimer(nullptr, timer);
                activePointerDriver = nullptr;
                const auto expected = t.shouldConfirm ? AcrylicConfirmResult::Confirmed : AcrylicConfirmResult::Cancelled;
                if (!driver.sent || res != expected || commits != (t.shouldConfirm ? 1 : 0)) {
                    std::fprintf(stderr, "[FAIL] gesture '%s': delivered=%d, result=%d, validations=%d\n",
                                 t.name, driver.sent ? 1 : 0, static_cast<int>(res), commits);
                    ++gFailures;
                }
                if (!driver.sent) break;
            }
        }
        CoUninitialize();
    });
    worker.join();
    if (isolated) CloseDesktop(isolated);
}

void TestConfirmDialogAndInteractiveModal(ID2D1Factory* d2d, IDWriteFactory* dwrite, IWICImagingFactory* wic) {
    // 1. State machine: default focus is ALWAYS Cancel; Enter/Esc cancels; Tab+Enter confirms.
    {
        AcrylicConfirmState s;
        CHECK(s.Focus() == ConfirmFocusTarget::Cancel);
        s.OnKeyDown(VK_RETURN);
        CHECK(s.Outcome().has_value() && *s.Outcome() == AcrylicConfirmResult::Cancelled);
    }
    {
        AcrylicConfirmState s;
        s.OnKeyDown(VK_ESCAPE);
        CHECK(s.Outcome().has_value() && *s.Outcome() == AcrylicConfirmResult::Cancelled);
    }
    {
        bool revalidated = false;
        AcrylicConfirmState s([&]() {
            revalidated = true;
            return true;
        });
        s.OnKeyDown(VK_TAB);
        CHECK(s.Focus() == ConfirmFocusTarget::Confirm);
        s.OnKeyDown(VK_RETURN);
        CHECK(revalidated);
        CHECK(s.Outcome().has_value() && *s.Outcome() == AcrylicConfirmResult::Confirmed);
    }
    {
        AcrylicConfirmState s([]() { return false; });
        s.OnClick(ConfirmFocusTarget::Confirm);
        CHECK(s.Outcome().has_value() && *s.Outcome() == AcrylicConfirmResult::RevalidationFailed);
    }

    // 2. Pixel rendering test with details box and long localized button labels
    AcrylicConfirmRequest req{};
    req.title = L"确认请求关闭占用程序";
    req.message = L"将请求关闭该程序的所有可见主窗口，未保存的工作可能丢失。";
    req.details = {{L"程序", L"sample_app.exe"}, {L"PID", L"4242"}};
    req.cancelLabel = L"Abbrechen";
    req.confirmLabel = L"Schließen anfordern";
    req.destructive = true;

    const auto& theme = GetThemeTokens(ThemeAccent::Clay, ResolvedThemeMode::Dark);
    const auto& mat = GetAcrylicMaterial(theme);
    ConfirmDialogLayout lay{};
    CHECK(SUCCEEDED(MeasureConfirmDialog(dwrite, req, theme, 1.0f, &lay)));
    CHECK(lay.cancelButtonDip.right < lay.confirmButtonDip.left);
    CHECK(lay.confirmButtonDip.right < lay.widthDip);

    const UINT w = static_cast<UINT>(std::ceil(lay.widthDip));
    const UINT h = static_cast<UINT>(std::ceil(lay.heightDip));
    ComPtr<IWICBitmap> bmp;
    CHECK(SUCCEEDED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &bmp)));
    ComPtr<ID2D1RenderTarget> rt;
    const auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    CHECK(SUCCEEDED(d2d->CreateWicBitmapRenderTarget(bmp.Get(), props, &rt)));
    SvgIconCache icons(d2d);
    AcrylicConfirmState st;
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    CHECK(SUCCEEDED(DrawConfirmDialog(rt.Get(), dwrite, &icons, req, lay, st, mat, theme, false)));
    CHECK(SUCCEEDED(rt->EndDraw()));

    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4u);
    WICRect rc{0, 0, static_cast<INT>(w), static_cast<INT>(h)};
    CHECK(SUCCEEDED(bmp->CopyPixels(&rc, w * 4u, static_cast<UINT>(px.size()), px.data())));
    CHECK(CountNonZeroAlpha(px) > 10000u);

    // 3. Real modal HWND interactive keyboard test: Enter -> Cancelled; Tab+Enter -> Confirmed.
    auto driveModalKeys = [](std::vector<UINT> keys) {
        return std::thread([keys = std::move(keys)]() {
            const DWORD pid = GetCurrentProcessId();
            HWND target = nullptr;
            for (int i = 0; i < 200 && !target; ++i) {
                HWND h = FindWindowW(L"CoopTools_AcrylicConfirmDialog_v1", nullptr);
                if (h) {
                    DWORD wpid = 0;
                    GetWindowThreadProcessId(h, &wpid);
                    if (wpid == pid && IsWindowVisible(h)) {
                        target = h;
                        break;
                    }
                }
                Sleep(10);
            }
            if (target) {
                for (UINT vk : keys) {
                    PostMessageW(target, WM_KEYDOWN, vk, 0);
                    Sleep(15);
                }
            }
        });
    };

    req.backdrop = BackdropMode::LayeredTranslucent;
    {
        auto driver = driveModalKeys({VK_RETURN});
        const auto res = ShowAcrylicConfirm(req);
        driver.join();
        CHECK(res == AcrylicConfirmResult::Cancelled);
    }
    {
        auto driver = driveModalKeys({VK_TAB, VK_RETURN});
        const auto res = ShowAcrylicConfirm(req);
        driver.join();
        CHECK(res == AcrylicConfirmResult::Confirmed);
    }
}

void TestHudI18n16Languages(const std::filesystem::path& sandboxDir) {
    namespace fs = std::filesystem;
    CHECK(SupportedHudLanguageCodes().size() == 16u);
    CHECK(CanonicalHudI18nKeys().size() == 135u);

    CHECK(NormalizeHudLanguageCode("zh-CN") == "zh");
    CHECK(NormalizeHudLanguageCode("zh_TW") == "zh-TW");
    CHECK(NormalizeHudLanguageCode("en-GB") == "en");
    CHECK(NormalizeHudLanguageCode("pt") == "pt-BR");
    CHECK(NormalizeHudLanguageCode("ar-SA") == "ar");
    CHECK(NormalizeHudLanguageCode("unknown-xx") == "en");
    CHECK(IsRtlHudLanguage("ar") && !IsRtlHudLanguage("zh"));

    const fs::path hudDir = sandboxDir / L"hud";
    fs::create_directories(hudDir);
    {
        std::ofstream ofs(hudDir / L"ja.json", std::ios::binary);
        ofs << "{\n  \"toast.color.copied\": \"\\u30ab\\u30e9\\u30fc {0} \\u3092\\u30b3\\u30d4\\u30fc\\u3057\\u307e\\u3057\\u305f\"\n}\n";
    }
    {
        std::ofstream ofs(hudDir / L"en.json", std::ios::binary);
        ofs << "{\n  \"toast.snip.copied\": \"Custom English Snip Copied\",\n"
            << "  \"test.pair\": \"{0} -> {1}\",\n"
            << "  \"test.lone\": \"A\\uD800B\"\n}\n";
    }

    SetHudI18nDirectory(hudDir.wstring());
    const std::wstring_view colorArgs[1] = {L"#C96442"};
    const std::wstring jaColor = FormatHudText("toast.color.copied", colorArgs, "ja");
    CHECK(jaColor == L"カラー #C96442 をコピーしました");
    const std::wstring_view injectArgs[2] = {L"{1}", L"SAFE"};
    CHECK(FormatHudText("test.pair", injectArgs, "en") == L"{1} -> SAFE");
    CHECK(ResolveHudText("test.lone", "en") == L"A\uFFFDB");

    // Missing key in ja.json falls back to en.json
    CHECK(ResolveHudText("toast.snip.copied", "ja") == L"Custom English Snip Copied");
    // Missing key in both ja.json and en.json falls back to compiled table (never empty!)
    CHECK(!ResolveHudText("toast.pin.empty_clipboard", "ja").empty());
    CHECK(ResolveHudText("common.cancel", "zh") == L"取消");
    CHECK(ResolveHudText("common.cancel", "en") == L"Cancel");

    // Every canonical key resolves non-empty in all 16 language codes even without files
    for (std::string_view lang : SupportedHudLanguageCodes()) {
        for (std::string_view key : CanonicalHudI18nKeys()) {
            CHECK(!ResolveHudText(key, lang).empty());
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc==2 && std::string_view(argv[1])=="--toast-timer") {
        TestToastTimerLifetime();
        if (!gFailures) std::puts("[PASS] owned toast timer lifecycle (16 notifications)");
        return gFailures ? 1 : 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--confirm-pointer") {
        TestConfirmPointerOnPrivateDesktop();
        if (!gFailures) std::puts("[PASS] isolated confirm pointer gestures");
        return gFailures ? 1 : 0;
    }
    const bool stress = argc == 2 && std::string_view(argv[1]) == "--stress";
    if (!stress && argc != 1 && !(argc == 2 && std::string_view(argv[1]) == "--toast-pixels")) return 2;
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CHECK(SUCCEEDED(comHr));

    ComPtr<ID2D1Factory> d2d;
    CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2d))));
    ComPtr<IDWriteFactory> dwrite;
    CHECK(SUCCEEDED(DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
    ComPtr<IWICImagingFactory> wic;
    CHECK(SUCCEEDED(CoCreateInstance(
        CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));

    if (argc == 2) {
        if (stress) TestSurfaceSoak();
        else if (d2d && dwrite && wic) TestToastPixels(d2d.Get(), dwrite.Get(), wic.Get());
        wic.Reset();
        dwrite.Reset();
        d2d.Reset();
        if (SUCCEEDED(comHr)) CoUninitialize();
        if (!gFailures) std::puts(stress ? "[PASS] acrylic soak" : "[PASS] offscreen toast pixels");
        return gFailures ? 1 : 0;
    }

    namespace fs = std::filesystem;
    auto isSystemDrivePath = [](const fs::path& p) -> bool {
        const std::wstring root = p.root_name().wstring();
        return root.size() >= 2u && (root[0] == L'C' || root[0] == L'c') && root[1] == L':';
    };
    std::error_code ec;
    fs::path sandboxBase = fs::current_path(ec);
    if (ec || sandboxBase.empty() || isSystemDrivePath(sandboxBase)) {
        ec.clear();
        sandboxBase.clear();
        const DWORD needed = GetEnvironmentVariableW(L"TEMP", nullptr, 0u);
        if (needed > 1u) {
            std::wstring envTemp(static_cast<size_t>(needed - 1u), L'\0');
            if (GetEnvironmentVariableW(L"TEMP", envTemp.data(), needed) == needed - 1u) {
                const fs::path candidate(envTemp);
                if (!isSystemDrivePath(candidate)) {
                    sandboxBase = candidate;
                }
            }
        }
    }
    if (sandboxBase.empty()) {
        std::wstring exePath(32768u, L'\0');
        const DWORD len = GetModuleFileNameW(nullptr, exePath.data(), static_cast<DWORD>(exePath.size()));
        if (len > 0u && len < exePath.size()) {
            exePath.resize(static_cast<size_t>(len));
            sandboxBase = fs::path(exePath).parent_path();
        }
    }
    CHECK(!sandboxBase.empty());
    const fs::path sandbox = sandboxBase / L"coop_ui_d2d_nu01_sandbox";
    fs::remove_all(sandbox, ec);
    fs::create_directories(sandbox, ec);
    { std::ofstream flag(sandbox / L"portable.flag"); flag << "1\n"; }

    TestConfirmPointerOnPrivateDesktop();
    TestAcrylicMaterials();
    TestAppearanceSyncAndWatcher(sandbox);
    if (dwrite) TestWin11DcompAndWin10FallbackPixels(dwrite.Get());
    if (d2d && dwrite && wic) {
        TestExternalTooltip(d2d.Get(), dwrite.Get(), wic.Get());
        TestToastPixels(d2d.Get(), dwrite.Get(), wic.Get());
        TestHudReadingDirection(dwrite.Get());
        TestToastTimerLifetime();
        TestToastHud();
        TestConfirmDialogAndInteractiveModal(d2d.Get(), dwrite.Get(), wic.Get());
    }
    TestHudI18n16Languages(sandbox);

    fs::remove_all(sandbox, ec);
    d2d.Reset();
    dwrite.Reset();
    wic.Reset();
    if (SUCCEEDED(comHr)) CoUninitialize();

    if (gFailures == 0) {
        std::printf("[PASS] coop_ui_d2d_acrylic_tests: all checks passed (0 failures)\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] coop_ui_d2d_acrylic_tests: %d failure(s)\n", gFailures);
    return 1;
}

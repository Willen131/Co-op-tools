// Purpose: Portable sandbox for native command dispatch, color and process guards
// Entry: wmain
// Layer: L4 dev_inspector
// Thread: UI thread
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <dwmapi.h>
#include "clean.h"
#include "../src/process.h"
#include "../src/color.h"
#include "../src/hud.h"
#include "../src/actions.h"
#include <tlhelp32.h>
#include <coop/KernelIpc.hpp>
#include <filesystem>
#include <cmath>
using namespace coop;
using namespace coop::dev_inspector;
namespace {
void expiryEvents() {
    Window sink;
    CHECK(sink.create(0, 0, L"", HWND_MESSAGE));
    const auto nextSignal = [&] {
        const auto until = GetTickCount64() + 3000;
        MSG msg{};
        while (!PeekMessageW(&msg, sink.hwnd, AwakeExpiry::signal, AwakeExpiry::signal, PM_REMOVE)) {
            const auto now = GetTickCount64();
            CHECK(now < until);
            CHECK(MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(until - now),
                                              QS_POSTMESSAGE, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0);
        }
        return msg.wParam;
    };
    AwakeExpiry expiry;
    CHECK(expiry.arm(sink.hwnd, 20));
    const auto stale = nextSignal();
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const auto trigger = event.get();
    CHECK(expiry.arm(sink.hwnd, 0, std::move(event)) && expiry.active());
    CHECK(SetEvent(trigger));
    const auto exited = nextSignal();
    CHECK(!expiry.consume(stale) && expiry.consume(exited) && !expiry.consume(exited));
    CHECK(!expiry.active());
    CHECK(!expiry.arm(sink.hwnd, 0, Handle(CreateEventW(nullptr, TRUE, TRUE, nullptr))));
    CHECK(expiry.arm(sink.hwnd, 20));
    while (!expiry.consume(nextSignal())) {}
    CHECK(!expiry.active());
    CHECK(expiry.arm(sink.hwnd, 60000));
    expiry.cancel();
    CHECK(!expiry.active());
    {
        AwakeExpiry unloading;
        CHECK(unloading.arm(sink.hwnd, 0, Handle(CreateEventW(nullptr, TRUE, FALSE, nullptr))));
        CHECK(unloading.arm(sink.hwnd, 60000));
    }
}
void powerAndAudio() {
    CHECK(pasteChord(L"CASCADIA_HOSTING_WINDOW_CLASS") == PasteChord::ControlShiftV);
    CHECK(pasteChord(L"mintty") == PasteChord::ShiftInsert);
    CHECK(pasteChord(L"ConsoleWindowClass") == PasteChord::ControlV);
    CHECK(shadePercent(-1) == 1 && shadePercent(132) == 48 && shadePercent(300) == 95);
    CHECK(!expired(999, 1000, nullptr) && expired(1000, 1000, nullptr));
    CHECK(!available(false, 0) && !available(true, 0) && !available(false, 1));
    CHECK(available(true, 1) && available(false, 2));
    CHECK(pasteKey('V') && pasteKey(VK_LSHIFT) && pasteKey(VK_RCONTROL) && pasteKey(VK_LWIN));
    CHECK(!pasteKey('X') && !pasteKey(VK_RETURN));
    CHECK(pasteCancelKey(WM_KEYDOWN, VK_ESCAPE) && pasteCancelKey(WM_SYSKEYDOWN, VK_ESCAPE));
    CHECK(!pasteCancelKey(WM_KEYUP, VK_ESCAPE) && !pasteCancelKey(WM_KEYDOWN, 'V'));
    {
        ConfirmGate gate;
        CHECK(!gate.busy());
        {
            auto outer = gate.enter();
            CHECK(outer && outer.valid() && gate.busy());
            auto reentrant = gate.enter();
            CHECK(!reentrant);
            gate.invalidate();
            CHECK(!outer.valid());
        }
        CHECK(!gate.busy());
        auto next = gate.enter();
        CHECK(next && next.valid());
    }
    CHECK(onPasteRelease(true, false, true) == PasteAction::Wait);
    CHECK(onPasteRelease(false, false, false) == PasteAction::Cancel);
    CHECK(onPasteRelease(true, true, false) == PasteAction::Cancel);
    CHECK(onPasteRelease(true, false, false) == PasteAction::Commit);
    {
        // Verify one-shot -10 ms threadpool settle timer re-arm loop converges on Wait -> Commit.
        Window sink;
        CHECK(sink.create(0, 0, L"", HWND_MESSAGE));
        struct SettleProbe {
            enum : UINT { kReleased = WM_APP + 499 };
            HWND target{};
            std::atomic<WPARAM> ticket{1};
            PTP_TIMER timer{};
            explicit SettleProbe(HWND h) noexcept : target(h) {}
            static void CALLBACK notify(PTP_CALLBACK_INSTANCE, void *ctx, PTP_TIMER) noexcept {
                const auto &self = *static_cast<SettleProbe *>(ctx);
                PostMessageW(self.target, kReleased, self.ticket.load(std::memory_order_acquire), 0);
            }
            void arm() noexcept {
                LARGE_INTEGER delay{};
                delay.QuadPart = -100000;
                FILETIME due{delay.LowPart, static_cast<DWORD>(delay.HighPart)};
                SetThreadpoolTimer(timer, &due, 0, 0);
            }
            ~SettleProbe() {
                if (timer) {
                    SetThreadpoolTimer(timer, nullptr, 0, 0);
                    WaitForThreadpoolTimerCallbacks(timer, TRUE);
                    CloseThreadpoolTimer(timer);
                }
            }
        } probe(sink.hwnd);
        probe.timer = CreateThreadpoolTimer(SettleProbe::notify, &probe, nullptr);
        CHECK(probe.timer);
        int heldChecks = 2;
        bool committed = false;
        probe.arm();
        const auto deadline = GetTickCount64() + 1000;
        while (!committed && GetTickCount64() < deadline) {
            MSG msg{};
            if (PeekMessageW(&msg, sink.hwnd, SettleProbe::kReleased, SettleProbe::kReleased, PM_REMOVE)) {
                CHECK(msg.wParam == 1);
                const auto act = onPasteRelease(true, false, heldChecks > 0);
                if (act == PasteAction::Wait) {
                    --heldChecks;
                    probe.arm();
                } else {
                    CHECK(act == PasteAction::Commit);
                    committed = true;
                }
            } else {
                MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_POSTMESSAGE, MWMO_INPUTAVAILABLE);
            }
        }
        CHECK(committed && heldChecks == 0);
    }
    CHECK(clean("utm", "(https://a.com/?id=1&utm_source=x)") == "(https://a.com/?id=1)");
    CHECK(clean("utm", "[doc](https://a.com/?utm_source=x)") == "[doc](https://a.com/)");
    CHECK(clean("utm", "https://a.com/?id=1&utm_source=x,") == "https://a.com/?id=1,");
    CHECK(clean("utm", "https://a.com/?&utm_source=1&") == "https://a.com/");
    CHECK(clean("utm", "https://en.wikipedia.org/wiki/C_(lang)?utm_source=x") ==
          "https://en.wikipedia.org/wiki/C_(lang)");
    {
        const std::string parens = "https://a/" + std::string(100000, ')');
        CHECK(clean("utm", parens) == parens);
    }
    unsigned state = 0;
    auto change = [&](UINT i) {
        state |= 1U << i;
        return S_OK;
    };
    auto restore = [&](UINT i) { state &= ~(1U << i); };
    CHECK(applyEndpoints(0, change, restore) == Status::Unsupported && state == 0);
    CHECK(applyEndpoints(3, [&](UINT i) { return i == 2 ? E_FAIL : change(i); }, restore) == fail && state == 0);
    CHECK(applyEndpoints(3, change, restore) == ok && state == 7);
}
void textureGrid() {
    ComPtr<ID3D11Device> gpu;
    ComPtr<ID3D11DeviceContext> context;
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                      &gpu, nullptr, &context)));
    std::array<unsigned, 32 * 24> pixels{};
    for (unsigned i = 0; i < pixels.size(); ++i)
        pixels[i] = 0xff000000 | i;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 32;
    desc.Height = 24;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    D3D11_SUBRESOURCE_DATA initial{pixels.data(), 32 * 4, 0};
    ComPtr<ID3D11Texture2D> image, staging;
    CHECK(SUCCEEDED(gpu->CreateTexture2D(&desc, &initial, &image)));
    desc.Width = desc.Height = 11;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(SUCCEEDED(gpu->CreateTexture2D(&desc, nullptr, &staging)));
    Grid grid{};
    auto fetch = [&](LONG x, LONG y, DXGI_MODE_ROTATION rotation) {
        return readGrid(context.Get(), image.Get(), staging.Get(), {x, y}, rotation, grid);
    };
    CHECK(fetch(16, 12, DXGI_MODE_ROTATION_IDENTITY) == S_OK);
    for (unsigned i = 0; i < 121; ++i)
        CHECK(grid[i] == (7 + i / 11) * 32 + 11 + i % 11);
    CHECK(fetch(0, 0, DXGI_MODE_ROTATION_IDENTITY) == S_OK && grid[0] == 0 && grid[60] == 0 && grid[120] == 165);
    CHECK(fetch(0, 0, DXGI_MODE_ROTATION_ROTATE90) == S_OK && grid[60] == 736);
    CHECK(fetch(0, 0, DXGI_MODE_ROTATION_ROTATE180) == S_OK && grid[60] == 767);
    CHECK(fetch(0, 0, DXGI_MODE_ROTATION_ROTATE270) == S_OK && grid[60] == 31);
    CHECK(fetch(32, 0, DXGI_MODE_ROTATION_IDENTITY) == E_INVALIDARG);
    {
        // Verify HDR DXGI_FORMAT_R16G16B16A16_FLOAT half-precision to sRGB readout.
        std::array<uint16_t, 32 * 24 * 4> hdr{};
        auto put = [&](int x, int y, uint16_t r, uint16_t g, uint16_t b, uint16_t a) {
            const size_t idx = (static_cast<size_t>(y) * 32 + static_cast<size_t>(x)) * 4;
            hdr[idx] = r;
            hdr[idx + 1] = g;
            hdr[idx + 2] = b;
            hdr[idx + 3] = a;
        };
        put(16, 12, 0x3C00, 0x3800, 0x0000, 0x3C00); // linear (1.0, 0.5, 0.0) -> #FFBC00
        put(17, 12, 0xBC00, 0x4000, 0x7E00, 0x3C00); // (-1.0, 2.0, NaN) -> #00FF00
        D3D11_TEXTURE2D_DESC fdesc{};
        fdesc.Width = 32;
        fdesc.Height = 24;
        fdesc.MipLevels = fdesc.ArraySize = fdesc.SampleDesc.Count = 1;
        fdesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        D3D11_SUBRESOURCE_DATA finit{hdr.data(), 32 * 8, 0};
        ComPtr<ID3D11Texture2D> fimg, fstg;
        CHECK(SUCCEEDED(gpu->CreateTexture2D(&fdesc, &finit, &fimg)));
        fdesc.Width = fdesc.Height = 11;
        fdesc.Usage = D3D11_USAGE_STAGING;
        fdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        CHECK(SUCCEEDED(gpu->CreateTexture2D(&fdesc, nullptr, &fstg)));
        Grid hgrid{};
        CHECK(readGrid(context.Get(), fimg.Get(), fstg.Get(), {16, 12}, DXGI_MODE_ROTATION_IDENTITY, hgrid) == S_OK);
        CHECK(hgrid[60] == 0xFFBC00 && hgrid[61] == 0x00FF00);
        CHECK(readGrid(context.Get(), fimg.Get(), fstg.Get(), {32, 0}, DXGI_MODE_ROTATION_IDENTITY, hgrid) == E_INVALIDARG);
    }
}
void realDesktop() {
    const auto previous = GetForegroundWindow();
    struct RestoreForeground {
        HWND previous;
        ~RestoreForeground() {
            if (IsWindow(previous) && GetWindowThreadProcessId(GetForegroundWindow(), nullptr) == GetCurrentThreadId())
                SetForegroundWindow(previous);
        }
    };
    struct Swatch final : Window {
        LRESULT message(UINT msg, WPARAM w, LPARAM l) override {
            if (msg != WM_PAINT)
                return Window::message(msg, w, l);
            PAINTSTRUCT ps{};
            auto dc = BeginPaint(hwnd, &ps);
            SetDCBrushColor(dc, RGB(31, 127, 207));
            FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            EndPaint(hwnd, &ps);
            return 0;
        }
    } swatch;
    RestoreForeground restore{previous};
    CHECK(swatch.create(WS_EX_TOPMOST | WS_EX_TOOLWINDOW));
    POINT sample{GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2};
    const auto center = sample;
    for (POINT candidate : {center, POINT{center.x, center.y / 2}, POINT{center.x / 2, center.y},
                            POINT{center.x * 3 / 2, center.y * 3 / 2}}) {
        sample = candidate;
        CHECK(SetWindowPos(swatch.hwnd, HWND_TOPMOST, sample.x - 48, sample.y - 48, 96, 96,
                           SWP_SHOWWINDOW));
        if (WindowFromPoint(sample) == swatch.hwnd)
            break;
    }
    CHECK(UpdateWindow(swatch.hwnd) && SUCCEEDED(DwmFlush()));
    Grid before{}, after{};
    // Wait for DWM to present the new topmost window, including its opening animation.
    for (int i = 0; i < 30; ++i) {
        CHECK(SUCCEEDED(DwmFlush()) && sampleScreen(sample, before));
        if (before[60] == 0x1f7fcf)
            break;
    }
    if (before[60] != 0x1f7fcf) {
        RECT r{};
        GetWindowRect(swatch.hwnd, &r);
        DWORD cloaked{};
        DwmGetWindowAttribute(swatch.hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
        auto dc = GetDC(swatch.hwnd);
        const auto localColor = GetPixel(dc, 48, 48);
        ReleaseDC(swatch.hwnd, dc);
        std::fprintf(stderr, "dpi=%u local=%06lx visible=%d hit=%d cloaked=%lu rect=%ld,%ld,%ld,%ld\n",
                     GetDpiForWindow(swatch.hwnd), localColor, IsWindowVisible(swatch.hwnd),
                     WindowFromPoint(sample) == swatch.hwnd, cloaked, r.left, r.top, r.right, r.bottom);
    }
    CHECK(hasColor(before) && before[60] == 0x1f7fcf);
    auto dim = awake();
    auto command = [&](View value) { return dim->OnSummon({ToolId::AwakeNightDimmer, value}); };
    CHECK(command("awake 1") == ok && command("status awake") == ok);
    constexpr EXECUTION_STATE required = ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED;
    CHECK((SetThreadExecutionState(required) & required) == required);
    CHECK(command("sleep") == ok && command("status awake") == Status::Unsupported);
    CHECK(SetThreadExecutionState(ES_CONTINUOUS) == ES_CONTINUOUS);
    CHECK(command("dim 15") == ok && command("status dim") == ok);
    struct Pair { HWND shade{}, slider{}; } windows;
    CHECK(EnumThreadWindows(GetCurrentThreadId(), [](HWND h, LPARAM arg) -> BOOL {
        auto &pair = *reinterpret_cast<Pair *>(arg);
        DWORD affinity{};
        if (IsWindowVisible(h) && GetWindowDisplayAffinity(h, &affinity) && affinity == WDA_EXCLUDEFROMCAPTURE) {
            if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TRANSPARENT)
                pair.shade = h;
            else
                pair.slider = h;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&windows)));
    CHECK(windows.shade && windows.slider);
    CHECK(command("config dimmer_percent 35") == ok);
    BYTE alpha{};
    DWORD flags{};
    CHECK(GetLayeredWindowAttributes(windows.shade, nullptr, &alpha, &flags) && alpha == shadeAlpha(35));
    SendMessageW(windows.slider, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(0, 50));
    SendMessageW(windows.slider, WM_LBUTTONUP, 0, MAKELPARAM(0, 50));
    CHECK(GetLayeredWindowAttributes(windows.shade, nullptr, &alpha, &flags) && alpha == shadeAlpha(1));
    CHECK(command("dim 28") == ok);
    SendMessageW(windows.slider, WM_CLOSE, 0, 0);
    CHECK(!IsWindow(windows.slider) && command("status dim") == ok);
    CHECK(UpdateWindow(windows.shade) && SUCCEEDED(DwmFlush()));
    const bool sampled = sampleScreen(sample, after);
    CHECK(command("dim 0") == ok && command("status dim") == Status::Unsupported);
    CHECK(sampled && after == before);
    auto color = picker();
    CHECK(color->OnSummon({ToolId::ColorPicker, "hex"}) == ok);
    HWND magnifier{};
    CHECK(EnumThreadWindows(GetCurrentThreadId(), [](HWND h, LPARAM arg) -> BOOL {
        DWORD policy{};
        if (IsWindowVisible(h) && GetWindowDisplayAffinity(h, &policy) && policy == WDA_EXCLUDEFROMCAPTURE)
            *reinterpret_cast<HWND *>(arg) = h;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&magnifier)));
    CHECK(magnifier && (GetWindowLongPtrW(magnifier, GWL_EXSTYLE) & WS_EX_TOPMOST));
    if (GetCapture() == magnifier)
        ReleaseCapture();
    SendMessageW(magnifier, WM_ACTIVATE, WA_INACTIVE, reinterpret_cast<LPARAM>(swatch.hwnd));
    CHECK(IsWindowVisible(magnifier));
    SendMessageW(magnifier, WM_KEYDOWN, 'C', 0);
    SendMessageW(magnifier, WM_KEYDOWN, VK_SPACE, 0);
    SendMessageW(magnifier, WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(!IsWindowVisible(magnifier));
    color->OnDismiss();
    std::puts("PASS real nonblack swatch, excluded shade and slider, same 121 pixels, activation");
}
void graphics() {
    realDesktop();
    textureGrid();
    Window shade;
    CHECK(shade.create(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT));
    CHECK(SetLayeredWindowAttributes(shade.hwnd, 0, 64, LWA_ALPHA));
    DWORD affinity{};
    const bool verified = excluded(shade.hwnd);
    if (verified)
        CHECK(GetWindowDisplayAffinity(shade.hwnd, &affinity) && affinity == WDA_EXCLUDEFROMCAPTURE);
    CHECK(!IsWindowVisible(shade.hwnd));
    std::puts(verified ? "WDA exclusion verified on hidden layered window"
                       : "WDA unavailable, overlay must stay hidden");
    struct Paint final : Hud {
        bool drawn{}, injectError{};
        ComPtr<ID2D1RenderTarget> failed;
        void draw(ID2D1RenderTarget *canvas) override {
            if (injectError) {
                injectError = false;
                failed = canvas;
                // Force a real EndDraw failure by popping an empty clip stack.
                canvas->PopAxisAlignedClip();
                return;
            }
            CHECK(canvas != failed.Get());
            const ui_d2d::PillContent content{ui_d2d::IconId::ToolAudioSwitch, L"Co-op Tools", {}};
            ui_d2d::PillMetrics measured;
            ComPtr<ID2D1Factory> d2d;
            canvas->GetFactory(&d2d);
            ui_d2d::SvgIconCache cache(d2d.Get());
            CHECK(SUCCEEDED(ui_d2d::MeasureDynamicPill(write.Get(), content, {}, *theme, &measured)));
            CHECK(!measured.didWrap);
            CHECK(SUCCEEDED(
                ui_d2d::DrawDynamicPill(canvas, write.Get(), &cache, content, measured, {}, *theme, {0, 0})));
            drawn = true;
        }
    } paint;
    CHECK(paint.create());
    CHECK(SetWindowPos(paint.hwnd, nullptr, 0, 0, 320, 80, SWP_NOACTIVATE | SWP_NOZORDER));
    SendMessageW(paint.hwnd, WM_PAINT, 0, 0);
    CHECK(paint.drawn && !IsWindowVisible(paint.hwnd));
    paint.drawn = false;
    paint.injectError = true;
    SendMessageW(paint.hwnd, WM_PAINT, 0, 0);
    CHECK(paint.failed && !paint.drawn);
    SendMessageW(paint.hwnd, WM_PAINT, 0, 0);
    CHECK(paint.drawn);
    paint.failed.Reset();
    for (UINT change : {WM_SIZE, WM_DISPLAYCHANGE}) {
        paint.drawn = false;
        SendMessageW(paint.hwnd, change, 0, 0);
        SendMessageW(paint.hwnd, WM_PAINT, 0, 0);
        CHECK(paint.drawn && !IsWindowVisible(paint.hwnd));
    }
    std::puts(excluded(paint.hwnd) ? "WDA verified on hidden D2D window" : "WDA unavailable for D2D window");
    paint.clear();
}
void colors() {
    CHECK(std::wstring_view(wcagGrade(7)) == L"AAA" && std::wstring_view(wcagGrade(4.5)) == L"AA");
    CHECK(std::wstring_view(wcagGrade(3)) == L"AA Large" && std::wstring_view(wcagGrade(2.999)) == L"Fail");
    for (auto accent : {ui_d2d::ThemeAccent::Blue, ui_d2d::ThemeAccent::Clay})
        for (auto mode : {ui_d2d::ResolvedThemeMode::Light, ui_d2d::ResolvedThemeMode::Dark}) {
            const auto &mat = ui_d2d::GetAcrylicMaterial(accent, mode);
            CHECK(mat.mode == mode && mat.accent == accent && mat.tint.a > 0.f && mat.tint.a < 1.f);
        }
    const auto red = describe(0xff0000);
    CHECK(red[0] == L"#FF0000" && red[1] == L"rgb(255, 0, 0)");
    CHECK(red[2] == L"oklch(62.80% 0.2577 29.23)");
    CHECK(red[3] == L"hsl(0.0 100.0% 50.0%)");
    const auto black = describe(0x000000), white = describe(0xffffff);
    CHECK(black[0] == L"#000000" && black[1] == L"rgb(0, 0, 0)" &&
          black[2] == L"oklch(0.00% 0.0000 0.00)" && black[3] == L"hsl(0.0 0.0% 0.0%)");
    CHECK(white[0] == L"#FFFFFF" && white[1] == L"rgb(255, 255, 255)" &&
          white[2] == L"oklch(100.00% 0.0000 0.00)" && white[3] == L"hsl(0.0 0.0% 100.0%)");
    unsigned copies{}, notifications{};
    std::wstring copied, shown;
    ui_d2d::ToastOptions opts;
    auto copy = [&](std::wstring_view value) { ++copies; copied = value; return true; };
    auto notify = [&](std::wstring_view text, const ui_d2d::ToastOptions &options) {
        ++notifications;
        shown = text;
        opts = options;
    };
    CHECK(finishPick(WM_KEYDOWN, VK_ESCAPE, 0, 0, 0, {}, copy, notify) == PickResult::Cancelled);
    CHECK(finishPick(WM_LBUTTONDOWN, 0, 0, 0, 0, {}, [](auto) { return false; }, notify) == PickResult::Failed);
    CHECK(copies == 0 && notifications == 0);
    for (size_t i = 0; i < red.size(); ++i) {
        CHECK(finishPick(WM_KEYDOWN, VK_RETURN, 0xff0000, 0xffffff, i, {-24, 52}, copy, notify) == PickResult::Copied);
        CHECK(copied == red[i] && shown == red[i] + L"  ·  WCAG AA Large  4.00:1");
        CHECK(opts.dotSrgb == 0xff0000u && opts.anchorScreenPx && opts.anchorScreenPx->x == -24.f);
    }
    CHECK(finishPick(WM_LBUTTONDOWN, 0, 0, 0xffffff, 0, {}, copy, notify) == PickResult::Copied);
    CHECK(copies == 5 && notifications == 5 && copied == L"#000000");
    CHECK(opts.dotSrgb == 0u && shown == L"#000000  ·  WCAG AAA  21.00:1");
    CHECK(describe(0x808080)[3] == L"hsl(0.0 0.0% 50.2%)");
    CHECK(contrast(0, 0xffffff) == 21.0 && contrast(0xff0000, 0xff0000) == 1);
    CHECK(std::abs(contrast(0x777777, 0xffffff) - 4.478) < .001);
    Grid grid{};
    CHECK(grid.size() == 121 && grid[60] == 0);
    grid.fill(0xff000000);
    CHECK(!hasColor(grid));
    grid[120] = 1;
    CHECK(hasColor(grid));
    Grid patch{};
    for (unsigned i = 0; i < patch.size(); ++i)
        patch[i] = i | 0xcc000000;
    centerPatch(patch.data(), {5, 5}, grid);
    for (unsigned i = 0; i < grid.size(); ++i)
        CHECK(grid[i] == i);
    centerPatch(patch.data(), {0, 0}, grid);
    CHECK(grid.front() == 0 && grid[60] == 0 && grid.back() == 60);
    centerPatch(patch.data(), {10, 10}, grid);
    CHECK(grid.front() == 60 && grid[60] == 120 && grid.back() == 120);
    CHECK(sourcePoint({1, 2}, 100, 80, DXGI_MODE_ROTATION_ROTATE90).y == 78);
    CHECK(sourcePoint({1, 2}, 100, 80, DXGI_MODE_ROTATION_ROTATE270).x == 97);
}
void commands(bool safe = false) {
    CommandBus bus;
    CHECK(bus.Register(ToolId::AwakeNightDimmer, awake()) == ok);
    CHECK(Register(bus) == Status::AlreadyRegistered);
    CHECK(!bus.Contains(ToolId::ColorPicker) && !bus.Contains(ToolId::PortProcessKiller));
    CHECK(bus.Unregister(ToolId::AwakeNightDimmer) == ok);
    CHECK(Register(bus) == ok);
    auto check = [&](ToolId id, View s, Status expected) {
        std::array<uint8_t, 2048> frame{}, reply{};
        const auto size = EncodeCommand(Request{47, Summon{id, s}}, frame);
        CHECK(size == s.size() + 20);
        CHECK(coop_dispatch_frame_v1(&bus, frame.data(), size, reply.data(), reply.size()) == 20);
        CHECK(reply[10] == static_cast<uint8_t>(expected) && reply[12] == 47);
    };
    check(ToolId::ColorPicker, "theme blue dark", ok);
    check(ToolId::ColorPicker, "garbage", invalid);
    check(ToolId::ColorPicker, "pick_at 3 abc", invalid);
    check(ToolId::PortProcessKiller, "theme blue dark", ok);
    check(ToolId::PortProcessKiller, "theme bad light", invalid);
    check(ToolId::PortProcessKiller, "settings port_confirm_kill false", ok);
    check(ToolId::PortProcessKiller, "settings port_confirm_kill 0", invalid);
    check(ToolId::PortProcessKiller, "settings port_confirm_kill true", ok);
    check(ToolId::PortProcessKiller, "kill_graceful pid:4", invalid);
    check(ToolId::PortProcessKiller, "kill port:65536", invalid);
    check(ToolId::AwakeNightDimmer, "config dimmer_percent 95", ok);
    check(ToolId::AwakeNightDimmer, "config awake_minutes 1", ok);
    check(ToolId::PortProcessKiller, "kill 4", invalid);
    check(ToolId::PortProcessKiller, ":port 65536", invalid);
    check(ToolId::AwakeNightDimmer, "awake 0", invalid);
    check(ToolId::AwakeNightDimmer, "awake 1441", invalid);
    check(ToolId::AwakeNightDimmer, "bind 4", invalid);
    check(ToolId::AwakeNightDimmer, "dim 96", invalid);
    for (int i = 0; i < 2; ++i) {
        check(ToolId::AwakeNightDimmer, "status awake", Status::Unsupported);
        check(ToolId::AwakeNightDimmer, "status dim", Status::Unsupported);
    }
    if (!safe) {
        check(ToolId::AwakeNightDimmer, "dim 0", ok);
        check(ToolId::AwakeNightDimmer, "off", ok);
    }
    check(ToolId::AudioCleanPaste, "theme clay light", ok);
    check(ToolId::AudioCleanPaste, "paste evil", invalid);
    CHECK(bus.Dispatch(PowerStateChange{PowerState::Suspend}) == ok);
    CHECK(bus.Dispatch(TrimMemory{TrimLevel::Critical}) == ok);
    for (int i = 29; i <= 32; i++)
        CHECK(bus.Dispatch(Dismiss{static_cast<ToolId>(i)}) == ok);
}
ULONGLONG fileTicks(FILETIME time) {
    return (static_cast<ULONGLONG>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}
Target startChild(const std::wstring &exe, const std::wstring &name) {
    std::wstring command = L"\"" + exe + L"\" --sandbox " + name;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // A hidden console can spawn a console host. Use a detached child with no console at all.
    CHECK(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr,
                         &si, &pi));
    Handle thread(pi.hThread);
    Target child{Handle(pi.hProcess), {}};
    CHECK(!authorized(child));
    auto id = identify(child.handle.get());
    CHECK(id && id->pid == pi.dwProcessId);
    child.identity = *id;
    CHECK(authorized(child));
    return child;
}
void syntheticTree(const Identity &older, const Identity &newer) {
    CHECK(older.born < newer.born);
    const auto image = std::filesystem::path(older.path).filename().wstring();
    ProcessSnapshot snap;
    snap.stamp = newer.born;
    // Simulate an orphan retaining its original parent's PID after reuse by the newer sibling.
    snap.rows[older.pid] = {newer.pid, image, {}};
    snap.rows[newer.pid] = {0, image, {}};
    snap.rows[4] = {older.pid, L"sample.exe", {}}; // Must not traverse the unrelated branch.
    auto leaf = snap.select(newer, true);
    CHECK(leaf.size() == 1 && leaf.front().identity == newer && authorized(leaf.front()));

    snap.rows.erase(4);
    snap.rows[older.pid].parent = 0;
    snap.rows[newer.pid].parent = older.pid;
    auto tree = snap.select(older, true);
    CHECK(tree.size() == 2 && tree.front().identity == older && tree.back().identity == newer);
    CHECK(authorized(tree.front()) && authorized(tree.back()));
    CHECK(snap.select(older, false).size() == 1);
    snap.rows[older.pid].parent = newer.pid;
    CHECK(snap.select(older, true).empty());
    snap.rows[older.pid].parent = 0;
    snap.stamp--;
    CHECK(snap.select(older, true).empty());
    snap.stamp++;
    snap.rows[newer.pid].name = L"other.exe";
    CHECK(snap.select(older, true).empty());
    snap.rows[newer.pid].name = L"csrss.exe";
    CHECK(snap.select(older, true).empty());
    snap.rows[newer.pid] = {newer.pid, image, {}};
    CHECK(snap.select(newer, true).empty());
}
void guards() {
    for (auto name : {L"CSRSS", L"smss.exe", L"Wininit", L"Winlogon.exe", L"services.exe", L"lsass", L"svchost",
                      L"dwm.exe", L"C:\\Windows\\Explorer.EXE", L"",
                      L"lsm.exe", L"Memory Compression", L"ntoskrnl.exe", L"SecurityHealthService.exe",
                      L"taskhostw.exe", L"MsMpEng.exe", L"StartMenuExperienceHost.exe", L"ShellExperienceHost.exe"})
        CHECK(protectedName(999999, name));
    for (DWORD i = 0; i <= 4; i++)
        CHECK(protectedName(i, L"sample.exe"));
    CHECK(protectedName(GetCurrentProcessId(), L"sample.exe"));
    CHECK(!authorized(Target{}));
    CHECK(portsStillMatch({80, 443}, {80, 443}, 0));
    CHECK(!portsStillMatch({80}, {443}, 0));
    CHECK(!portsStillMatch({80}, {}, 80));
    CHECK(!portsStillMatch({80}, {443}, 443));
    CHECK(portsStillMatch({80}, {80, 443}, 80));
    CHECK(!portsStillMatch({80}, {443}, 80));
    using namespace ui_d2d;
    int attempts = 0;
    AcrylicConfirmState def([&] { ++attempts; return true; });
    CHECK(def.Focus() == ConfirmFocusTarget::Cancel);
    def.OnKeyDown(VK_RETURN);
    CHECK(def.Outcome() == AcrylicConfirmResult::Cancelled && attempts == 0);
    AcrylicConfirmState changed([&] { ++attempts; return false; });
    changed.OnClick(ConfirmFocusTarget::Confirm);
    CHECK(changed.Outcome() == AcrylicConfirmResult::RevalidationFailed && attempts == 1);
    CHECK(micStatus(0, false) == fail && micStatus(3, false) == ok && micStatus(3, true) == Status::Unsupported);
}
int listenChild(PCWSTR name, bool ignoreClose) {
    struct Sink final : Window {
        bool ignore{};
        LRESULT message(UINT msg, WPARAM w, LPARAM l) override {
            if (msg == WM_CLOSE && ignore)
                return 0;
            return Window::message(msg, w, l);
        }
    } sink;
    struct Helper final : Window {
        bool receivedClose{};
        LRESULT message(UINT msg, WPARAM w, LPARAM l) override {
            if (msg == WM_CLOSE) {
                receivedClose = true;
                return 0;
            }
            return Window::message(msg, w, l);
        }
    } hidden, owned;
    sink.ignore = ignoreClose;
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    using namespace winrt::Windows::Networking;
    Sockets::StreamSocketListener listener;
    listener.ConnectionReceived([](auto const &, auto const &args) { args.Socket().Close(); });
    listener.BindEndpointAsync(HostName(L"127.0.0.1"), L"").get();
    CHECK(!listener.Information().LocalPort().empty() && sink.create());
    CHECK(hidden.create() && owned.create(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, WS_POPUP, L"Owned", sink.hwnd));
    ShowWindow(sink.hwnd, SW_SHOWNOACTIVATE);
    ShowWindow(owned.hwnd, SW_SHOWNOACTIVATE);
    CHECK(IsWindowVisible(sink.hwnd) && !GetWindow(sink.hwnd, GW_OWNER));
    CHECK(!IsWindowVisible(hidden.hwnd) && IsWindowVisible(owned.hwnd) && GetWindow(owned.hwnd, GW_OWNER) == sink.hwnd);
    Handle ready(OpenEventW(EVENT_MODIFY_STATE, FALSE, name));
    CHECK(ready && SetEvent(ready.get()));
    const auto deadline = GetTickCount64() + 15000;
    while (sink.hwnd && !hidden.receivedClose && !owned.receivedClose && GetTickCount64() < deadline) {
        MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            DispatchMessageW(&msg);
    }
    listener.Close();
    listener = nullptr;
    winrt::uninit_apartment();
    if (hidden.receivedClose || owned.receivedClose)
        return 3;
    return sink.hwnd ? 2 : 0;
}
void closeListeners(const std::wstring &exe) {
    auto module = processes();
    auto command = [&](View value) { return module->OnSummon({ToolId::PortProcessKiller, value}); };
    CHECK(command("settings port_confirm_kill false") == ok);
    for (int mode = 0; mode < 3; ++mode) {
        auto name = std::format(L"Local\\CoopTools.M07.{}.{}", GetCurrentProcessId(), mode);
        Handle ready(CreateEventW(nullptr, TRUE, FALSE, name.c_str()));
        CHECK(ready && GetLastError() != ERROR_ALREADY_EXISTS);
        auto child = startChild(exe, name + (mode ? L" ignore" : L" close"));
        CHECK(WaitForSingleObject(ready.get(), 5000) == WAIT_OBJECT_0);
        auto ports = ownedPorts(child.identity.pid);
        CHECK(ports.size() == 1 && authorized(child));
        auto byPort = std::format("kill_graceful port:{}", ports.front());
        auto byPid = std::format("kill pid:{}", child.identity.pid);
        if (mode == 1) {
            const auto start = GetTickCount64();
            CHECK(command(byPort) == fail && GetTickCount64() - start >= 380 && authorized(child));
        }
        CHECK(command(mode == 0 ? byPort : mode == 1 ? byPid : byPort + " --force") == ok);
        CHECK(WaitForSingleObject(child.handle.get(), 3000) == WAIT_OBJECT_0);
        DWORD code{};
        CHECK(GetExitCodeProcess(child.handle.get(), &code) && code == (mode ? 1U : 0U));
    }
    std::puts("PASS loopback WM_CLOSE, timeout without force, PID force and explicit escalation");
}
void sandbox(const std::wstring &exe) {
    closeListeners(exe);
    guards();
    auto name = std::format(L"Local\\CoopTools.M08.{}.{}", GetCurrentProcessId(), GetTickCount64());
    Handle done(CreateEventW(nullptr, TRUE, FALSE, name.c_str()));
    CHECK(done && GetLastError() != ERROR_ALREADY_EXISTS);
    auto child = startChild(exe, name);
    // Separate creation times even on a coarse system clock.
    const auto deadline = GetTickCount64() + 1000;
    FILETIME tick{};
    GetSystemTimeAsFileTime(&tick);
    while (fileTicks(tick) <= child.identity.born) {
        CHECK(GetTickCount64() < deadline);
        Sleep(1);
        GetSystemTimeAsFileTime(&tick);
    }
    auto sibling = startChild(exe, name);
    syntheticTree(child.identity, sibling.identity);
    const auto id = child.identity;
    CHECK(!expired(0, 0, child.handle.get()));
    Target opened{Handle(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_TERMINATE, FALSE,
                                     id.pid)),
                  id};
    CHECK(opened.handle && identify(opened.handle.get()) == id);
    CHECK(authorized(opened));
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    CHECK(fileTicks(now) >= id.born);
    Handle checkSnapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    CHECK(Process32FirstW(checkSnapshot.get(), &entry));
    do {
        if (entry.th32ParentProcessID == id.pid) {
            // No descendants are expected. A matching PPID must demonstrably predate this child.
            Handle candidate(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
            FILETIME born{}, exitTime{}, kernel{}, user{};
            CHECK(candidate && GetProcessId(candidate.get()) == entry.th32ProcessID);
            CHECK(GetProcessTimes(candidate.get(), &born, &exitTime, &kernel, &user));
            CHECK(fileTicks(born) && fileTicks(born) < id.born);
        }
    } while (Process32NextW(checkSnapshot.get(), &entry));
    CHECK(GetLastError() == ERROR_NO_MORE_FILES);
    CHECK(prepareSelection(id, false).size() == 1);
    auto targets = prepareSelection(id, true);
    CHECK(targets.size() == 1 && targets.front().identity == id && authorized(targets.front()));
    child.identity.born++;
    CHECK(!authorized(child));
    CHECK(prepareSelection(child.identity, false).empty());
    child.identity = id;
    child.identity.pid++;
    CHECK(!authorized(child));
    child.identity = id;
    child.identity.path = L"";
    CHECK(!authorized(child));
    child.identity = id;
    child.identity.path = L"other.exe";
    CHECK(!authorized(child));
    child.identity = id;
    CHECK(ownedPorts(id.pid).empty());
    CHECK(SetEvent(done.get()));
    CHECK(WaitForSingleObject(sibling.handle.get(), 5000) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(child.handle.get(), 5000) == WAIT_OBJECT_0);
    DWORD result{};
    CHECK(GetExitCodeProcess(sibling.handle.get(), &result) && !result);
    CHECK(GetExitCodeProcess(child.handle.get(), &result) && !result);
    CHECK(!authorized(child));
    CHECK(!authorized(targets.front()));
    CHECK(expired(0, 0, child.handle.get()));
}
} // namespace
int wmain(int argc, wchar_t **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::wstring exe(32768, 0);
    exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
    CHECK(std::filesystem::is_regular_file(std::filesystem::path(exe).parent_path() / L"portable.flag"));
    if (argc == 2 && std::wstring_view(argv[1]) == L"--safe") {
        checkClean();
        expiryEvents();
        powerAndAudio();
        colors();
        textureGrid();
        guards();
        commands(true);
        std::puts("PASS one-shot expiry/reset, synthetic WARP grid, copy, WCAG, Esc, guards, pure paste, read-only ACKs");
        return 0;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"--process-only") {
        sandbox(exe);
        std::puts("PASS synthetic trees, sandbox identities and natural exit");
        return 0;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"--hud-only") {
        powerAndAudio();
        graphics();
        return 0;
    }
    if (argc == 4 && std::wstring_view(argv[1]) == L"--sandbox")
        return listenChild(argv[2], std::wstring_view(argv[3]) == L"ignore");
    if (argc == 3 && std::wstring_view(argv[1]) == L"--sandbox") {
        Handle done(OpenEventW(SYNCHRONIZE, FALSE, argv[2]));
        return done && WaitForSingleObject(done.get(), 10000) == WAIT_OBJECT_0 ? 0 : 1;
    }
    checkClean();
    powerAndAudio();
    colors();
    commands();
    sandbox(exe);
    graphics();
    std::puts("PASS clean + colors + Kernel.v1 + child-only identity, IPv4/v6 owner tables and natural exit");
}

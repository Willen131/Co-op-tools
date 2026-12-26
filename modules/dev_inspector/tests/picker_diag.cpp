// Purpose: offline picker diagnostic authorization and paint result regression
// Entry: coop_picker_diag_tests
// Layer: dev_inspector tests
// Thread: optional private non-input desktop worker for synthetic D2D
// Ownership: CMake-generated synthetic flag files only
// License: GPL-3.0
#include "../src/hud.h"
#include "../src/picker_diag.h"
#include "../src/color.h"
#include <cstdio>
#include <thread>

#define EXPECT(condition) do { if (!(condition)) { std::printf("failed line %d\n", __LINE__); return 1; } } while (false)

namespace {
using namespace coop::dev_inspector;

struct Swatch final : Hud {
    bool failDraw{}, drew{};
    void draw(ID2D1RenderTarget *canvas) override {
        canvas->Clear(D2D1::ColorF(0x2385c1u));
        drew = true;
        if (failDraw)
            canvas->PopAxisAlignedClip(); // unbalanced clip causes a real EndDraw failure
    }
    int test(bool inject) {
        failDraw = inject;
        EXPECT(warmSurface(284, 348));
        EXPECT(excluded(hwnd));
        LARGE_INTEGER stamp{};
        const bool shown = place({96, 96}, 284, 348, &stamp);
        EXPECT(drew && shown == !inject && (stamp.QuadPart > 0) == !inject);
        std::vector<uint8_t> bgra;
        uint32_t width{}, height{};
        EXPECT(renderedSurface().ReadbackLastFrameBgra(&bgra, &width, &height) == !inject);
        if (!inject) {
            EXPECT(width && height && bgra.size() == size_t(width) * height * 4);
            EXPECT(bgra[0] == 193 && bgra[1] == 133 && bgra[2] == 35 && bgra[3] == 255);
        }
        DWORD policy{};
        EXPECT(GetWindowDisplayAffinity(hwnd, &policy) && policy == WDA_EXCLUDEFROMCAPTURE);
        clear();
        return 0;
    }
};

int frameLifecycle(HWND window) {
    struct Pending {
        Handle entered{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
        Handle resume{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
        Handle done{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
        bool cancelled{};
    } pending;
    EXPECT(pending.entered && pending.resume && pending.done);
    FrameWork work([](void *p, const std::atomic<bool> &stop) noexcept {
        auto &call = *static_cast<Pending *>(p);
        SetEvent(call.entered.get());
        if (WaitForSingleObject(call.resume.get(), 3000) == WAIT_OBJECT_0)
            call.cancelled = stop.load();
        SetEvent(call.done.get());
    }, &pending);
    WPARAM lastTicket{};
    for (int round = 0; round < 2; ++round) {
        EXPECT(work.submit(window));
        EXPECT(WaitForSingleObject(pending.entered.get(), 3000) == WAIT_OBJECT_0);
        EXPECT(!work.complete(lastTicket));
        if (!round) {
            work.cancel();
            EXPECT(work.retiring() && !work.submit(window));
            EXPECT(WaitForSingleObject(pending.done.get(), 0) == WAIT_TIMEOUT);
        }
        SetEvent(pending.resume.get());
        EXPECT(WaitForSingleObject(pending.done.get(), 3000) == WAIT_OBJECT_0);
        MSG msg{};
        const auto deadline = GetTickCount64() + 3000;
        while (!PeekMessageW(&msg, window, FrameWork::arrived, FrameWork::arrived, PM_REMOVE)) {
            EXPECT(GetTickCount64() < deadline);
            MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_POSTMESSAGE, MWMO_INPUTAVAILABLE);
        }
        EXPECT(msg.wParam != lastTicket && !work.complete(lastTicket));
        EXPECT(work.complete(msg.wParam) && !work.complete(msg.wParam));
        EXPECT(!work.retiring() && pending.cancelled == !round);
        lastTicket = msg.wParam;
        work.close();
    }
    return 0;
}

int warmLifecycle() {
    using namespace coop;
    auto module = picker();
    auto *hud = dynamic_cast<Hud *>(module.get());
    EXPECT(hud);
    const Summon warm{ToolId::ColorPicker, "warmup"};
    EXPECT(module->OnSummon(warm) == ok);
    const HWND first = hud->hwnd;
    EXPECT(first && IsWindow(first) && !IsWindowVisible(first));
    EXPECT(frameLifecycle(first) == 0);
    module->OnTrimMemory(TrimLevel::Idle);
    EXPECT(!hud->hwnd && !IsWindow(first));
    EXPECT(module->OnSummon(warm) == ok);
    const HWND second = hud->hwnd;
    EXPECT(second && !IsWindowVisible(second));
    // Hold the first expiry across a fresh warmup to simulate a queued stale WM_TIMER.
    for (int round = 0; round < 2; ++round) {
        const auto deadline = GetTickCount64() + 6000;
        MSG msg{};
        for (;;) {
            const auto now = GetTickCount64();
            EXPECT(now < deadline);
            EXPECT(MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(deadline - now),
                                              QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0);
            if (!PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
                continue;
            if (msg.hwnd == second && msg.message == WM_TIMER && !msg.lParam)
                break;
            DispatchMessageW(&msg);
        }
        if (!round)
            EXPECT(module->OnSummon(warm) == ok);
        DispatchMessageW(&msg);
        if (!round)
            EXPECT(hud->hwnd == second && !IsWindowVisible(second));
    }
    EXPECT(!hud->hwnd && !IsWindow(second));
    EXPECT(module->OnSummon(warm) == ok);
    module->OnTrimMemory(TrimLevel::Pressure);
    EXPECT(!hud->hwnd);
    EXPECT(module->OnSummon(warm) == ok);
    module->OnDismiss();
    EXPECT(!hud->hwnd);
    return 0;
}

int synthetic() {
    const auto red = describe(0xff0000);
    EXPECT(red[0] == L"#FF0000" && red[1] == L"rgb(255, 0, 0)");
    EXPECT(red[2] == L"oklch(62.80% 0.2577 29.23)" && red[3] == L"hsl(0.0 100.0% 50.0%)");
    EXPECT(colorText(0x808080, 3) == L"hsl(0.0 0.0% 50.2%)");
    Grid grid{}, patch{};
    for (unsigned i = 0; i < patch.size(); ++i)
        patch[i] = i | 0xcc000000;
    centerPatch(patch.data(), {5, 5}, grid);
    EXPECT(grid.size() == 121 && grid.front() == 0 && grid[60] == 60 && grid.back() == 120);
    centerPatch(patch.data(), {10, 10}, grid);
    EXPECT(grid.front() == 60 && grid[60] == 120 && grid.back() == 120);
    GUID id{};
    wchar_t name[40]{};
    EXPECT(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, name, 40));
    const auto desktop = CreateDesktopW(name, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    EXPECT(desktop);
    int result = 1;
    std::thread([&] {
        if (SetThreadDesktop(desktop))
            result = warmLifecycle() || Swatch{}.test(true) || Swatch{}.test(false);
    }).join();
    EXPECT(CloseDesktop(desktop));
    EXPECT(!result);
    std::puts("private desktop: formats, 11x11, warmup, worker cancel/restart, idle, stale timer, expiry, pressure, dismiss, WDA and EndDraw OK");
    return 0;
}
} // namespace

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--synthetic")
        return synthetic();
    using namespace coop::dev_inspector;
    using namespace picker_diag;
    constexpr auto desk = L"CoopSoak-{B89CDF69-EE08-47D9-A17D-768147CF95D6}";
    auto root = fs::path(L".build/u4soak") / desk;
    EXPECT(layout(root, desk));
    EXPECT(!layout(root, L"Default"));
    EXPECT(!layout(root, L"CoopSoak-{F89CDF69-EE08-47D9-A17D-768147CF95D6}"));
    EXPECT(!layout(root, L"CoopSoak-{X89CDF69-EE08-47D9-A17D-768147CF95D6}"));
    EXPECT(!layout(fs::path(L".build/other") / desk, desk));
    EXPECT(layout(L".build/wu02/b89cdf69-ee08-47d9-a17d-768147cf95d6/blue-dark/portable", desk));
    EXPECT(!layout(L".build/wu02/fake/blue-dark/portable", desk));
    EXPECT(!layout(L".build/wu02/b89cdf69-ee08-47d9-a17d-768147cf95d6/other/portable", desk));
    constexpr Text help = L"Tab format   Space compare   Enter copy   Esc cancel";
    Grid cells{};
    cells.fill(0x2385c1);
    EXPECT(fixture(cells, 0xffffff, 0, help));
    for (auto &cell : cells) {
        cell ^= 1;
        EXPECT(!fixture(cells, 0xffffff, 0, help));
        cell ^= 1;
    }
    EXPECT(!fixture(cells, 0x123456, 0, help));
    EXPECT(!fixture(cells, 0xffffff, 1, help));
    EXPECT(!fixture(cells, 0xffffff, 0, L"arbitrary"));
    std::vector<uint8_t> bgra(284 * 348 * 4);
    EXPECT(!canvasMatches(bgra, 284, 348, 96));
    for (unsigned y = 26; y < 258; y += 22)
        for (unsigned x = 31; x < 263; x += 22) {
            auto *pixel = bgra.data() + (y * 284 + x) * 4;
            pixel[0] = 193;
            pixel[1] = 133;
            pixel[2] = 35;
            pixel[3] = 255;
        }
    EXPECT(canvasMatches(bgra, 284, 348, 96));
    bgra[(246 * 284 + 251) * 4] = 0;
    EXPECT(!canvasMatches(bgra, 284, 348, 96));
    EXPECT(!canvasMatches(bgra, 285, 348, 96));
    EXPECT(!guarded(nullptr));
    coop::ui_d2d::AcrylicSurface empty;
    uint32_t present{};
    EXPECT(FAILED(empty.WaitForSubmission(&present)) && !empty.Presented(1, &present));
    const auto fixtures = fs::current_path() / L"picker-fixtures";
    EXPECT(flags(fixtures / L"valid"));
    for (auto name : {L"no-portable", L"no-search", L"no-offline", L"bad-value"})
        EXPECT(!flags(fixtures / name));
    LARGE_INTEGER stamp{};
    EXPECT(finishPaint(S_OK, S_OK, &stamp) && stamp.QuadPart > 0);
    EXPECT(!finishPaint(E_FAIL, S_OK, &stamp) && !stamp.QuadPart);
    stamp.QuadPart = 7;
    EXPECT(!finishPaint(S_OK, D2DERR_RECREATE_TARGET, &stamp) && !stamp.QuadPart);
    EXPECT(finishPaint(S_OK, S_FALSE, &stamp) && !stamp.QuadPart);
    EXPECT(finishPaint(S_OK, S_OK, nullptr));
    std::puts("picker diagnostic layout, flags and paint completion OK");
}

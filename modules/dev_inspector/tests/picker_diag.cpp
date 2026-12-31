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

// Exactly the 20 clauses of the original joint witness assertion below.
// Bits are set only from already captured values; never resample or wait for a
// different witness to manufacture success.
constexpr uint32_t witnessFailureMask(uint64_t start,const picker_diag::Record &r,
                                      const DWM_TIMING_INFO &w,uint64_t observed) noexcept {
    const bool pass[]{
        0<start, start<r.sampled, r.sampled<r.submitted, r.submitted<r.visible,
        r.visible<r.repainted, r.repainted<r.composed, r.composed<r.fence,
        r.fence<=observed, bool(r.blankBefore), r.blankBefore<=r.visible,
        r.repainted<w.qpcVBlank, (std::max)(w.qpcVBlank,w.qpcCompose)<=observed,
        r.composed<=w.qpcCompose, bool(r.refreshBefore), r.refreshBefore<w.cRefresh,
        bool(r.frameBefore), r.frameBefore<r.frameAfter, r.frameAfter<=w.cFrame,
        (r.frameAfter==w.cFrame)==(r.composed==w.qpcCompose), w.cFrameConfirmed<=w.cFrame
    };
    uint32_t mask{};
    for (unsigned i=0;i<std::size(pass);++i) if (!pass[i]) mask|=uint32_t(1)<<i;
    return mask;
}
void printWitnessFailure(uint32_t mask,uint64_t start,const picker_diag::Record &r,
                         const DWM_TIMING_INFO &w,uint64_t observed) {
    std::printf("picker-witness fail_mask=0x%05X start=%llu sampled=%llu submitted=%llu visible=%llu "
        "repainted=%llu composed=%llu fence=%llu observed=%llu blank_before=%llu refresh_before=%llu "
        "frame_before=%llu frame_after=%llu witness_blank=%llu witness_compose=%llu witness_refresh=%llu "
        "witness_frame=%llu witness_confirmed=%llu present=%llu flip=%llu\n",
        mask,start,r.sampled,r.submitted,r.visible,r.repainted,r.composed,r.fence,observed,
        r.blankBefore,r.refreshBefore,r.frameBefore,r.frameAfter,w.qpcVBlank,w.qpcCompose,w.cRefresh,
        w.cFrame,w.cFrameConfirmed,r.presentId,r.presentRefresh);
}

// A real visible case is intentionally not part of default CTest. It must be
// launched by an already-active private-desktop supervisor (never SwitchDesktop
// here), and it has no input, screen capture or clipboard operation.
struct FenceSwatch final : Hud {
    bool finalFrame{};
    unsigned draws{};
    void draw(ID2D1RenderTarget *canvas) override {
        ++draws;
        ComPtr<ID2D1SolidColorBrush> b;
        if (FAILED(canvas->CreateSolidColorBrush(D2D1::ColorF(finalFrame ? 0x2385c1u : 0x14671fu), &b)))
            throw std::runtime_error("swatch");
        for (unsigned j=0;j<11;++j)
            for (unsigned i=0;i<11;++i) {
                const float x=21.f+float(i)*22.f, y=16.f+float(j)*22.f;
                canvas->FillRectangle(D2D1::RectF(x,y,x+21.f,y+21.f),b.Get());
            }
    }
    int run() {
        using namespace picker_diag;
        EXPECT(warmSurface(284,348) && hwnd && !IsWindowVisible(hwnd));
        EXPECT(renderedSurface().ActiveTier()==coop::ui_d2d::WindowsBackdropTier::Win11DwmAcrylic);
        EXPECT(excluded(hwnd));
        const auto dpi=GetDpiForWindow(hwnd);
        EXPECT(dpi==120);
        Record row{};
        LARGE_INTEGER frequency{}, stamp{};
        EXPECT(QueryPerformanceFrequency(&frequency) && frequency.QuadPart>0);
        const auto start=ticks();
        DWORD initialPolicy{};
        EXPECT(GetWindowDisplayAffinity(hwnd,&initialPolicy) && initialPolicy==WDA_EXCLUDEFROMCAPTURE);
        row.sampled=ticks();
        EXPECT(start<row.sampled);
        EXPECT(place({96,96},284,348,&stamp) && stamp.QuadPart>0 && draws==1);
        row.submitted=uint64_t(stamp.QuadPart);
        // Fix the actual post-submit baseline before any final visible repaint,
        // then perform the visible-window checks before reading its actual clock.
        DWM_TIMING_INFO before{};
        EXPECT(timing(before));
        EXPECT(IsWindowVisible(hwnd) && !IsIconic(hwnd));
        RECT box{};
        DWORD beforePolicy{},beforeCloak{},beforePid{};
        EXPECT(GetClientRect(hwnd,&box));
        EXPECT(box.right==MulDiv(284,dpi,96) && box.bottom==MulDiv(348,dpi,96));
        EXPECT(GetWindowThreadProcessId(hwnd,&beforePid)==GetCurrentThreadId() && beforePid==GetCurrentProcessId());
        EXPECT(GetWindowDisplayAffinity(hwnd,&beforePolicy) && beforePolicy==WDA_EXCLUDEFROMCAPTURE &&
               DwmGetWindowAttribute(hwnd,DWMWA_CLOAKED,&beforeCloak,sizeof(beforeCloak))==S_OK && !beforeCloak);
        const auto visibleClock=crossDwmClock(before,row.submitted);
        EXPECT(visibleClock && IsWindowVisible(hwnd) && !IsIconic(hwnd));
        EXPECT(GetWindowThreadProcessId(hwnd,&beforePid)==GetCurrentThreadId() && beforePid==GetCurrentProcessId());
        EXPECT(GetWindowDisplayAffinity(hwnd,&beforePolicy) && beforePolicy==WDA_EXCLUDEFROMCAPTURE &&
               DwmGetWindowAttribute(hwnd,DWMWA_CLOAKED,&beforeCloak,sizeof(beforeCloak))==S_OK && !beforeCloak);
        row.visible=ticks();
        EXPECT(row.visible>=visibleClock && visibleClockReady(before,row.submitted,row.visible));
        row.frameBefore=before.cFrame;
        row.refreshBefore=before.cRefresh;
        row.blankBefore=before.qpcVBlank;
        finalFrame=true;
        EXPECT(paint(box.right,box.bottom,&stamp,true) && stamp.QuadPart>0 && draws==2);
        row.repainted=uint64_t(stamp.QuadPart);
        FenceStatus status{};
        if (!fence(renderedSurface(),row,&status)) {
            char message[640]{};
            (void)formatFenceFailure(message,sizeof(message),status);
            std::puts(message);
            return 1;
        }
        EXPECT(IsWindowVisible(hwnd) && !IsIconic(hwnd) &&
               GetWindowDisplayAffinity(hwnd,&beforePolicy) && beforePolicy==WDA_EXCLUDEFROMCAPTURE);
        std::vector<uint8_t> bgra;
        uint32_t width{},height{};
        EXPECT(renderedSurface().ReadbackLastFrameBgra(&bgra,&width,&height));
        EXPECT(canvasMatches(bgra, width, height, dpi));
        DWORD policy{},cloaked{},pid{};
        EXPECT(GetWindowThreadProcessId(hwnd,&pid)==GetCurrentThreadId() && pid==GetCurrentProcessId());
        EXPECT(GetWindowDisplayAffinity(hwnd,&policy) && policy==WDA_EXCLUDEFROMCAPTURE &&
               DwmGetWindowAttribute(hwnd,DWMWA_CLOAKED,&cloaked,sizeof(cloaked))==S_OK && !cloaked &&
               IsWindowVisible(hwnd) && !IsIconic(hwnd));
        DWM_TIMING_INFO witness{};
        EXPECT(timing(witness));
        const auto observed=crossDwmClock(witness);
        EXPECT(observed);
        // Clock and counter clauses of picker_present.py::_proof, without
        // replacing physical-ticket/PID/pipe/target proof with this synthetic test.
        const auto mask=witnessFailureMask(start,row,witness,observed);
        if (mask) printWitnessFailure(mask,start,row,witness,observed);
        EXPECT(0<start && start<row.sampled && row.sampled<row.submitted && row.submitted<row.visible &&
               row.visible<row.repainted && row.repainted<row.composed && row.composed<row.fence &&
               row.fence<=observed && row.blankBefore && row.blankBefore<=row.visible &&
               row.repainted<witness.qpcVBlank &&
               (std::max)(witness.qpcVBlank,witness.qpcCompose)<=observed &&
               row.composed<=witness.qpcCompose && row.refreshBefore && row.refreshBefore<witness.cRefresh &&
               row.frameBefore && row.frameBefore<row.frameAfter && row.frameAfter<=witness.cFrame &&
               (row.frameAfter==witness.cFrame)==(row.composed==witness.qpcCompose) &&
               witness.cFrameConfirmed<=witness.cFrame);
        // This test specifically demands real DComp, so layered zero-count
        // confirmation cannot satisfy its requirement.
        EXPECT(row.presentId && row.presentId<=MAXDWORD && row.presentRefresh && row.presentRefresh<=MAXDWORD);
        std::printf("DComp exact visible presentation; dpi=%u width=%u height=%u present=%llu refresh=%llu qpc_hz=%lld synthetic_ms=%.4f\n",
            dpi,width,height,row.presentId,row.presentRefresh,frequency.QuadPart,
            double(observed-start)*1000./double(frequency.QuadPart));
        clear();
        return 0;
    }
};

int syntheticFence() {
    using namespace picker_diag;
    wchar_t desktop[64]{}, station[64]{};
    DWORD size{};
    BOOL job{};
    EXPECT(GetUserObjectInformationW(GetProcessWindowStation(),UOI_NAME,station,sizeof(station),&size) &&
           Text(station)==L"WinSta0");
    EXPECT(GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,desktop,sizeof(desktop),&size));
    const Text desk=desktop;
    EXPECT(desk.size()==47 && desk.starts_with(L"CoopSoak-{") && desk.back()==L'}' && guid(desk.substr(10,36)));
    EXPECT(inputDesktop(desk) && IsProcessInJob(GetCurrentProcess(),nullptr,&job) && job);
    const auto old=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    EXPECT(old);
    const auto rc=FenceSwatch{}.run();
    EXPECT(SetThreadDpiAwarenessContext(old));
    EXPECT(inputDesktop(desk));
    return rc;
}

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
    const Summon resident{ToolId::ColorPicker, "warm_shell"};
    EXPECT(module->OnSummon(resident) == ok);
    EXPECT(hud->hwnd && !IsWindowVisible(hud->hwnd));
    EXPECT(module->OnSummon(resident) == ok);
    module->OnTrimMemory(TrimLevel::Idle);
    EXPECT(!hud->hwnd);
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

int rolloverTests() {
    using namespace picker_diag;
    constexpr uint64_t repainted = 577157152644ull, compose = 577157347185ull, observed = 577157347186ull;
    DWM_TIMING_INFO selected{};
    selected.cFrame = 6; selected.qpcCompose = compose; selected.qpcVBlank = compose;
    selected.cRefresh = 7; selected.cFrameConfirmed = 5;
    DWM_TIMING_INFO checked = selected;
    checked.cFrame = 7; checked.cRefresh = 8; checked.cFrameConfirmed = 6;
    const auto mask = dwmPairFailure(selected, checked, repainted);
    EXPECT(mask == (1u << 2) && retryableDwmPair(selected, checked, mask));
    auto caughtUp = checked;
    caughtUp.cFrameConfirmed = 7; // legitimate catch-up across VBlank (<= cFrame)
    EXPECT(!sameDwmSample(checked, caughtUp));
    EXPECT(confirmDwmRollover(checked, caughtUp, repainted, observed + 40));
    EXPECT(confirmDwmRollover(checked, checked, repainted, observed + 40));
    auto quietVBlank = caughtUp;
    quietVBlank.cRefresh = 9; quietVBlank.qpcVBlank = compose + 41666;
    EXPECT(confirmDwmRollover(checked, quietVBlank, repainted, quietVBlank.qpcVBlank + 5));
    EXPECT(!confirmDwmRollover(checked, quietVBlank, repainted, quietVBlank.qpcVBlank - 1)); // future confirm VBlank
    EXPECT(!confirmDwmRollover(checked, caughtUp, repainted, compose - 1)); // future checked clock
    EXPECT(!confirmDwmRollover(checked, caughtUp, repainted, 0));
    auto badChecked = checked; badChecked.cFrameConfirmed = 8;
    EXPECT(!confirmDwmRollover(badChecked, caughtUp, repainted, observed + 40));
    int flipCalls = 0;
    const char *stage = "dwm-pair";
    HRESULT code = S_FALSE;
    auto okFlip = [&](uint32_t id, uint32_t *r) noexcept {
        ++flipCalls;
        if (id != 42u) return E_INVALIDARG;
        *r = 99u;
        return S_OK;
    };
    EXPECT(resolveDwmRollover(selected, checked, mask, repainted, observed, 42u, 99u, 1,
                              S_OK, caughtUp, observed + 40, okFlip, stage, code) == RolloverAction::Accept);
    EXPECT(flipCalls == 1);
    Record proof{};
    proof.sampled = repainted - 30; proof.submitted = repainted - 20; proof.visible = repainted - 10;
    proof.repainted = repainted; proof.blankBefore = repainted - 15;
    proof.refreshBefore = 6; proof.frameBefore = 5;
    proof.frameAfter = checked.cFrame; proof.composed = checked.qpcCompose;
    proof.presentId = 42u; proof.presentRefresh = 99u; proof.fence = observed + 50;
    EXPECT(witnessFailureMask(repainted - 40, proof, caughtUp, observed + 60) == 0);
    EXPECT(witnessFailureMask(repainted - 40, proof, quietVBlank, quietVBlank.qpcVBlank + 10) == 0);
    // Strict rejection of regressions across all five DWM fields and confirmed > frame.
    for (int field = 0; field < 6; ++field) {
        auto bad = checked;
        if (field == 0) --bad.cFrame;
        if (field == 1) --bad.qpcCompose;
        if (field == 2) --bad.qpcVBlank;
        if (field == 3) --bad.cRefresh;
        if (field == 4) --bad.cFrameConfirmed;
        if (field == 5) bad.cFrameConfirmed = bad.cFrame + 1;
        EXPECT(!confirmDwmRollover(checked, bad, repainted, observed + 40));
        flipCalls = 0; stage = "dwm-pair"; code = S_FALSE;
        EXPECT(resolveDwmRollover(selected, checked, mask, repainted, observed, 42u, 99u, 1,
                                  S_OK, bad, observed + 40, okFlip, stage, code) == RolloverAction::Reject);
        EXPECT(std::string_view(stage) == "dwm-confirm-regress" && flipCalls == 0);
    }
    // Strict rejection of frame-mismatch and compose-mismatch (never splice counters onto clocks).
    for (int kind = 0; kind < 3; ++kind) {
        auto mismatch = caughtUp;
        if (kind == 0) ++mismatch.cFrame;
        if (kind == 1) ++mismatch.qpcCompose;
        if (kind == 2) { ++mismatch.cFrame; ++mismatch.qpcCompose; }
        EXPECT(!confirmDwmRollover(checked, mismatch, repainted, mismatch.qpcCompose + 50));
        flipCalls = 0; stage = "dwm-pair"; code = S_FALSE;
        EXPECT(resolveDwmRollover(selected, checked, mask, repainted, observed, 42u, 99u, 1,
                                  S_OK, mismatch, mismatch.qpcCompose + 50, okFlip, stage, code) == RolloverAction::Retry);
        EXPECT(resolveDwmRollover(selected, checked, mask, repainted, observed, 42u, 99u, 3,
                                  S_OK, mismatch, mismatch.qpcCompose + 50, okFlip, stage, code) == RolloverAction::Reject);
        EXPECT(flipCalls == 0);
    }
    // Strict rejection of future checked/confirm clocks, QPC regression, and timing failure.
    flipCalls = 0; stage = "dwm-pair"; code = S_FALSE;
    EXPECT(resolveDwmRollover(selected, checked, mask, repainted, compose - 2, 42u, 99u, 1,
                              S_OK, caughtUp, compose - 1, okFlip, stage, code) == RolloverAction::Reject);
    EXPECT(std::string_view(stage) == "dwm-future" && flipCalls == 0);
    EXPECT(resolveDwmRollover(selected, checked, mask, repainted, observed, 42u, 99u, 1,
                              S_OK, quietVBlank, observed + 40, okFlip, stage, code) == RolloverAction::Retry);
    EXPECT(resolveDwmRollover(selected, checked, mask, repainted, observed, 42u, 99u, 3,
                              S_OK, quietVBlank, observed + 40, okFlip, stage, code) == RolloverAction::Reject);
    EXPECT(resolveDwmRollover(selected, checked, mask, repainted, observed, 42u, 99u, 1,
                              S_OK, caughtUp, observed - 1, okFlip, stage, code) == RolloverAction::Reject);
    EXPECT(std::string_view(stage) == "fence-clock");
    EXPECT(resolveDwmRollover(selected, checked, mask, repainted, observed, 42u, 99u, 1,
                              E_FAIL, caughtUp, observed + 40, okFlip, stage, code) == RolloverAction::Reject);
    EXPECT(std::string_view(stage) == "dwm-confirm" && code == E_FAIL && flipCalls == 0);
    // Strict rejection of CheckPresentation refresh mismatch and DXGI errors.
    for (int mode = 0; mode < 4; ++mode) {
        flipCalls = 0; stage = "dwm-pair"; code = S_FALSE;
        auto badFlip = [&](uint32_t, uint32_t *r) noexcept {
            ++flipCalls;
            if (mode == 0) { *r = 100u; return S_OK; }
            if (mode == 1) { *r = 0u; return S_OK; }
            if (mode == 2) return S_FALSE;
            return DXGI_ERROR_FRAME_STATISTICS_DISJOINT;
        };
        EXPECT(resolveDwmRollover(selected, checked, mask, repainted, observed, 42u, 99u, 1,
                                  S_OK, caughtUp, observed + 40, badFlip, stage, code) == RolloverAction::Reject);
        EXPECT(flipCalls == 1 && std::string_view(stage) == "flip-confirm");
        EXPECT(code == (mode == 3 ? DXGI_ERROR_FRAME_STATISTICS_DISJOINT : S_FALSE));
    }
    EXPECT(resolveDwmRollover(selected, checked, mask, repainted, observed, 0u, 99u, 1,
                              S_OK, caughtUp, observed + 40, okFlip, stage, code) == RolloverAction::Reject);
    EXPECT(resolveDwmRollover(selected, checked, mask, repainted, observed, 42u, 0u, 1,
                              S_OK, caughtUp, observed + 40, okFlip, stage, code) == RolloverAction::Reject);
    // Settled real flush advance after per-call counter increment keeps original `selected` valid.
    auto perCall = checked;
    ++perCall.cFrame; ++perCall.cRefresh; ++perCall.cFrameConfirmed;
    auto settled = perCall;
    ++settled.cFrame; ++settled.cRefresh;
    settled.qpcCompose = compose + 41666; settled.qpcVBlank = compose + 41666;
    settled.cFrameConfirmed = perCall.cFrame;
    EXPECT(settledDwmAdvance(selected, perCall, settled));
    auto staleSettled = settled; staleSettled.qpcCompose = compose;
    EXPECT(!settledDwmAdvance(selected, perCall, staleSettled));
    auto regressedSettled = settled; regressedSettled.cFrameConfirmed = selected.cFrame - 1;
    EXPECT(!settledDwmAdvance(selected, perCall, regressedSettled));
    auto overConfirmed = settled; overConfirmed.cFrameConfirmed = settled.cFrame + 1;
    EXPECT(!settledDwmAdvance(selected, perCall, overConfirmed));
    Record settledProof = proof;
    settledProof.frameAfter = selected.cFrame; settledProof.composed = selected.qpcCompose;
    settledProof.fence = settled.qpcCompose + 5;
    auto witnessAfterSettle = settled; ++witnessAfterSettle.cFrame; ++witnessAfterSettle.cRefresh;
    EXPECT(witnessFailureMask(repainted - 40, settledProof, witnessAfterSettle, settled.qpcCompose + 20) == 0);
    return 0;
}
} // namespace

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--synthetic")
        return synthetic();
    if (argc == 3 && std::string_view(argv[1]) == "--synthetic-fence" &&
        std::string_view(argv[2]) == "--dedicated-empty-test-session")
        return syntheticFence();
    if (argc != 1) return 2;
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
    // Pure admission tests use only fixed clocks; native synthetic separately
    // proves that the real QPC actually crosses each sampled target.
    static_assert(qpcWaitBudget(10000000,60606)==121212);
    static_assert(qpcWaitBudget(10000000,166667)==150000);
    static_assert(qpcWaitBudget(10000000,0)==0);
    static_assert(qpcWaitBudget(0,60606)==0);
    static_assert(qpcWaitBudget(UINT64_MAX,UINT64_MAX)>0);
    static_assert(qpcWaitAllowed(100,150100,150000));
    static_assert(!qpcWaitAllowed(100,150101,150000));
    static_assert(!qpcWaitAllowed(100,99,150000));
    static_assert(!qpcWaitAllowed(100,101,0));
    static_assert(qpcWaitAllowed(UINT64_MAX-1,UINT64_MAX,1));
    static_assert(dwmClockTarget(110,100,105)==110);
    static_assert(dwmClockTarget(110,110,105)==111);
    static_assert(dwmClockTarget(110,100,112)==113);
    static_assert(dwmClockTarget(110,UINT64_MAX,0)==0);
    static_assert(dwmClockTarget(0,100,105)==0);
    DWM_TIMING_INFO fixed{};
    fixed.cFrame=3; fixed.cRefresh=5; fixed.qpcVBlank=110; fixed.qpcCompose=100;
    EXPECT(visibleClockReady(fixed,105,110)); // sampled target already reached
    EXPECT(!visibleClockReady(fixed,105,109)); // future cannot be scored
    EXPECT(!visibleClockReady(fixed,110,110)); // actual submit must precede visibility
    EXPECT(!visibleClockReady(fixed,0,111));   // missing initial submit
    fixed.qpcCompose=112;
    EXPECT(!visibleClockReady(fixed,105,112));
    EXPECT(visibleClockReady(fixed,105,113)); // strict compose crossing
    fixed.cFrame=0;
    EXPECT(!visibleClockReady(fixed,105,113));
    Record proof{};
    proof.sampled=2; proof.submitted=3; proof.visible=4; proof.repainted=5;
    proof.composed=6; proof.fence=7; proof.blankBefore=4; proof.refreshBefore=1;
    proof.frameBefore=1; proof.frameAfter=2;
    DWM_TIMING_INFO witness{};
    witness.qpcVBlank=8; witness.qpcCompose=6; witness.cRefresh=2;
    witness.cFrame=2; witness.cFrameConfirmed=2;
    EXPECT(witnessFailureMask(1,proof,witness,9)==0);
    EXPECT(witnessFailureMask(0,proof,witness,9)==(1u<<0));
    EXPECT(witnessFailureMask(2,proof,witness,9)==(1u<<1));
    auto inconsistent=witness; inconsistent.cFrame=3;
    EXPECT(witnessFailureMask(1,proof,inconsistent,9)==(1u<<18));
    inconsistent=witness; inconsistent.qpcCompose=7;
    EXPECT(witnessFailureMask(1,proof,inconsistent,9)==(1u<<18));
    inconsistent=witness; inconsistent.cFrameConfirmed=3;
    EXPECT(witnessFailureMask(1,proof,inconsistent,9)==(1u<<19));
    inconsistent=witness; inconsistent.qpcVBlank=10;
    EXPECT(witnessFailureMask(1,proof,inconsistent,9)==(1u<<11));
    EXPECT(dwmPairFailure(witness,witness,5)==0);
    inconsistent=witness; inconsistent.cFrame=3;
    EXPECT(dwmPairFailure(witness,inconsistent,5)==(1u<<2));
    inconsistent.qpcCompose=7;
    EXPECT(dwmPairFailure(witness,inconsistent,5)==0);
    inconsistent=witness; inconsistent.cFrame=1; inconsistent.qpcCompose=5;
    inconsistent.cFrameConfirmed=1;
    EXPECT(dwmPairFailure(witness,inconsistent,5)==((1u<<0)|(1u<<1)));
    inconsistent=witness; inconsistent.cFrameConfirmed=3;
    EXPECT(dwmPairFailure(witness,inconsistent,5)==(1u<<5));
    auto transitional=witness;
    ++transitional.cFrame; ++transitional.cRefresh;
    const auto transitionMask=dwmPairFailure(witness,transitional,5);
    EXPECT(transitionMask==(1u<<2));
    EXPECT(retryableDwmPair(witness,transitional,transitionMask));
    EXPECT(!retryableDwmPair(witness,transitional,transitionMask|(1u<<5)));
    // A real crossing may advance only the counters. The old row would be
    // impossible for an independent witness with the same compose clock.
    EXPECT(sameDwmSample(transitional,transitional));
    EXPECT(witnessFailureMask(1,proof,transitional,9)==(1u<<18));
    auto adopted=proof;
    adopted.frameAfter=transitional.cFrame; adopted.composed=transitional.qpcCompose;
    EXPECT(witnessFailureMask(1,adopted,transitional,9)==0);
    for (int field=0;field<5;++field) {
        auto different=transitional;
        if (field==0) ++different.cFrame;
        if (field==1) ++different.qpcCompose;
        if (field==2) ++different.qpcVBlank;
        if (field==3) ++different.cRefresh;
        if (field==4) ++different.cFrameConfirmed;
        EXPECT(!sameDwmSample(transitional,different));
    }
    EXPECT(rolloverTests()==0);
    const auto anchor=sampleDwm(transitional);
    EXPECT(!freshDwmRetry(transitional,anchor));
    auto fresh=transitional;
    ++fresh.qpcCompose; ++fresh.qpcVBlank;
    EXPECT(freshDwmRetry(fresh,anchor));
    --fresh.cFrame;
    EXPECT(!freshDwmRetry(fresh,anchor) && dwmRetryRegressed(fresh,anchor));
    auto composeOnly=witness; ++composeOnly.qpcCompose;
    EXPECT(!retryableDwmPair(witness,composeOnly,(1u<<2)));
    CrossBudget total{};
    EXPECT(total.tighten(150000) && total.spend(50000));
    EXPECT(total.tighten(121212) && total.remaining()==71212);
    EXPECT(!total.spend(71213) && total.spend(71212) && total.remaining()==0);
    EXPECT(!total.tighten(121211)); // a new shorter period cannot revive the budget
    using picker_scope::Facts;
    using picker_scope::verdict;
    const Facts direct{7, 7, 101, 101, true, true, false, false, false, false};
    const Facts nested{7, 7, 101, 101, true, false, true, true, true, true};
    EXPECT(verdict(direct) == "direct" && verdict(nested) == "nested");
    // A WU02 product-canvas request is never eligible for direct-member fallback,
    // even if a same-principal controller appears in the innermost Job.
    auto noCapability = direct; noCapability.canvas = true;
    EXPECT(verdict(noCapability) == "scope");
    auto bad = nested; bad.peer = 8; EXPECT(verdict(bad) == "identity");
    bad = nested; ++bad.born; EXPECT(verdict(bad) == "identity");
    bad = nested; bad.samePrincipal = false; EXPECT(verdict(bad) == "identity");
    bad = nested; bad.chain = false; EXPECT(verdict(bad) == "scope");
    bad = nested; bad.outer = false; EXPECT(verdict(bad) == "scope");
    bad.direct = true; EXPECT(verdict(bad) == "scope"); // no fallback on bad launch
    bad = direct; bad.direct = false; EXPECT(verdict(bad) == "scope");
    EXPECT(!picker_scope::authenticateSt01PickerScope(nullptr, nullptr, nullptr));
    EXPECT(!picker_scope::authenticateSt01PickerScope(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess()));
    EXPECT(!picker_scope::st01Scope.active());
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

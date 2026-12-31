// Purpose: protected picker presentation on a supervised offline fixture
// Entry: PickerDiag::begin, publish, reset
// Layer: L4 dev_inspector
// Thread: picker UI, one bounded local pipe message per armed invocation
// Ownership: U4 statistics only, WU02 fixed fixture render target only
// License: GPL-3.0
#pragma once
#include "internal.h"
#include "../picker_scope.h"
#include <coop/ui_d2d/Acrylic.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <dwmapi.h>
#include <filesystem>

namespace coop::dev_inspector::picker_diag {
namespace fs = std::filesystem;
using Text = std::wstring_view;

inline bool guid(Text s) noexcept {
    if (s.size() != 36)
        return false;
    for (size_t i = 0; i < s.size(); ++i) {
        const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? s[i] != L'-' : Text(L"0123456789abcdefABCDEF").find(s[i]) == Text::npos)
            return false;
    }
    return true;
}

inline bool layout(fs::path root, Text desk) {
    if (desk.size() != 47 || !desk.starts_with(L"CoopSoak-{") || desk.back() != L'}' ||
        !guid(desk.substr(10, 36)))
        return false;
    if (root.filename().native() == desk)
        return root.parent_path().filename() == L"u4soak" &&
               root.parent_path().parent_path().filename() == L".build";
    if (root.filename() != L"portable")
        return false;
    const auto theme = root.parent_path().filename();
    root = root.parent_path().parent_path();
    return (theme == L"clay-light" || theme == L"clay-dark" || theme == L"blue-light" ||
            theme == L"blue-dark") && guid(root.filename().native()) &&
           root.parent_path().filename() == L"wu02" && root.parent_path().parent_path().filename() == L".build";
}

inline bool flags(const fs::path &root) {
    if (!root.is_absolute() || root.root_name().native().size() != 2 ||
        GetDriveTypeW(root.root_path().c_str()) != DRIVE_FIXED)
        return false;
    for (auto dir = root / L"data"; dir != dir.root_path(); dir = dir.parent_path()) {
        const auto attr = GetFileAttributesW(dir.c_str());
        if ((attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != FILE_ATTRIBUTE_DIRECTORY)
            return false;
    }
    for (const auto name : {L"portable.flag", L"data\\search-fixture.flag", L"data\\pure_offline.flag"}) {
        Handle file(CreateFileW((root / name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        DWORD count{};
        char value[2]{};
        if (file.get() == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(file.get(), &info) ||
            info.nNumberOfLinks != 1 || (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            !ReadFile(file.get(), value, sizeof(value), &count, nullptr) || count != 1 || value[0] != '1')
            return false;
    }
    return true;
}

struct Record {
    uint64_t version, pid, created, hwnd, target, generation, frequency, sampled, submitted, matches;
    uint64_t visible, repainted, frameBefore, refreshBefore, blankBefore, frameAfter, composed;
    uint64_t presentId, presentRefresh, fence, dpi, width, height, theme;
};
static_assert(sizeof(Record) == 24 * sizeof(uint64_t));
static_assert(sizeof(DWM_TIMING_INFO) == 292 && offsetof(DWM_TIMING_INFO, qpcVBlank) == 28 &&
              offsetof(DWM_TIMING_INFO, cRefresh) == 36 && offsetof(DWM_TIMING_INFO, qpcCompose) == 48 &&
              offsetof(DWM_TIMING_INFO, cFrame) == 56 && offsetof(DWM_TIMING_INFO, cFrameConfirmed) == 88);

inline bool fixture(const std::array<unsigned, 121> &grid, unsigned reference, size_t format, Text help) noexcept {
    return reference == 0xffffff && !format &&
           (help == L"Tab 格式   Space 对比   Enter 复制   Esc 取消" ||
            help == L"Tab format   Space compare   Enter copy   Esc cancel" ||
            help == L"Tab format   Space compare   Enter copy   Esc") &&
           std::ranges::all_of(grid, [](unsigned color) { return color == 0x2385c1; });
}

inline bool canvasMatches(const std::vector<uint8_t> &bgra, uint32_t width, uint32_t height, UINT dpi) noexcept {
    if (dpi < 96 || dpi > 384 || width != (284 * dpi + 48) / 96 || height != (348 * dpi + 48) / 96 ||
        bgra.size() != size_t(width) * height * 4)
        return false;
    for (UINT j = 0; j < 11; ++j)
        for (UINT i = 0; i < 11; ++i) {
            const auto x = (31 + 22 * i) * dpi / 96;
            const auto y = (26 + 22 * j) * dpi / 96;
            const auto *p = bgra.data() + 4 * (y * width + x);
            if (p[0] != 193 || p[1] != 133 || p[2] != 35 || p[3] != 255)
                return false;
        }
    return true;
}

inline bool inputDesktop(Text expected) noexcept {
    wchar_t name[64]{};
    DWORD bytes{};
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input)
        return false;
    const bool match = GetUserObjectInformationW(input, UOI_NAME, name, sizeof(name), &bytes) && name == expected;
    return CloseDesktop(input) && match;
}

inline uint64_t ticks() noexcept {
    LARGE_INTEGER q{};
    return QueryPerformanceCounter(&q) ? uint64_t(q.QuadPart) : 0;
}

inline uint64_t birth(HANDLE process) noexcept {
    FILETIME born{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(process, &born, &exit, &kernel, &user))
        return 0;
    return (uint64_t(born.dwHighDateTime) << 32) | born.dwLowDateTime;
}

inline bool guarded(HWND window) noexcept {
    DWORD policy{}, cloaked{}, pid{};
    return window && GetWindowThreadProcessId(window, &pid) == GetCurrentThreadId() &&
           pid == GetCurrentProcessId() && IsWindowVisible(window) && !IsIconic(window) &&
           GetForegroundWindow() == window && GetFocus() == window && GetCapture() == window &&
           GetWindowDisplayAffinity(window, &policy) && policy == WDA_EXCLUDEFROMCAPTURE &&
           DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)) == S_OK && !cloaked;
}

inline HRESULT timingResult(DWM_TIMING_INFO &info) noexcept {
    info.cbSize = sizeof(info);
    const auto hr = DwmGetCompositionTimingInfo(nullptr, &info);
    if (hr != S_OK) return hr;
    return info.cFrame && info.cRefresh && info.qpcVBlank ? S_OK : S_FALSE;
}
inline bool timing(DWM_TIMING_INFO &info) noexcept { return timingResult(info)==S_OK; }

// DWM may report the upcoming refresh/compose tick. Keep that exact snapshot;
// do not chase a newly predicted tick or score a future time as observed.
constexpr uint64_t qpcWaitBudget(uint64_t frequency,uint64_t refreshPeriod) noexcept {
    const auto hard=frequency/1000*15+(frequency%1000)*15/1000;
    return refreshPeriod<=hard/2 ? refreshPeriod*2 : hard;
}
constexpr bool qpcWaitAllowed(uint64_t start,uint64_t target,uint64_t budget) noexcept {
    if (!start || target<=start || !budget || target-start>budget) return false;
    return true;
}
constexpr uint64_t dwmClockTarget(uint64_t blank,uint64_t composed,uint64_t prior) noexcept {
    const auto strict=(std::max)(composed,prior);
    if (!blank || strict==UINT64_MAX) return 0;
    return (std::max)(blank,strict+1);
}
// The pre-focus snapshot may overlap useful activation work. It is only
// eligible once the real visible clock has reached its fixed target; the
// bounded crossing below never substitutes a synthetic timestamp.
constexpr bool visibleClockReady(const DWM_TIMING_INFO &snapshot,uint64_t submitted,uint64_t observed) noexcept {
    const auto target=dwmClockTarget(snapshot.qpcVBlank,snapshot.qpcCompose,submitted);
    return snapshot.cFrame && snapshot.cRefresh && submitted && target && observed>=target;
}
// Across rejected DWM pairs in a single fence, share the original per-cross
// allowance. Actual elapsed crossing time is charged; a shorter reported
// refresh period only tightens the remaining allowance, never renews it.
struct CrossBudget {
    uint64_t limit=UINT64_MAX,spent{};
    constexpr bool tighten(uint64_t cap) noexcept {
        limit=(std::min)(limit,cap);
        return spent<=limit;
    }
    constexpr uint64_t remaining() const noexcept { return spent<=limit ? limit-spent : 0; }
    constexpr bool spend(uint64_t elapsed) noexcept {
        if (spent>limit || elapsed>remaining()) return false;
        spent+=elapsed;
        return true;
    }
};
inline uint64_t crossDwmClock(const DWM_TIMING_INFO &snapshot,uint64_t prior=0,CrossBudget *shared=nullptr) noexcept {
    const auto target=dwmClockTarget(snapshot.qpcVBlank,snapshot.qpcCompose,prior);
    const auto start=ticks();
    if (!target || !start) return 0;
    if (start>=target && !shared) return start;
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart<=0) return 0;
    const auto hz=uint64_t(frequency.QuadPart);
    auto budget=qpcWaitBudget(hz,snapshot.qpcRefreshPeriod);
    if (shared) {
        if (!shared->tighten(budget)) return 0;
        budget=shared->remaining();
    }
    if (start>=target) return start;
    if (!qpcWaitAllowed(start,target,budget)) return 0;
    auto now=start;
    while (now<target) {
        // Let other runnable threads execute during the longer part of the
        // bounded wait, then use a processor hint for the last fractional ms.
        // No new timer, timer-resolution change, message pump or input route.
        if (target-now>hz/1000) (void)SwitchToThread();
        else YieldProcessor();
        const auto last=now;
        now=ticks();
        if (!now || now<last || now-start>budget) return 0;
    }
    if (shared && !shared->spend(now-start)) return 0;
    return now;
}

// Compare the selected, crossed DWM frame with one independently returned
// snapshot. A later frame is fine only if its compose clock progressed with
// it. Never replace the selected frame with a predicted future timestamp.
constexpr uint32_t dwmPairFailure(const DWM_TIMING_INFO &after,const DWM_TIMING_INFO &checked,
                                  uint64_t repainted) noexcept {
    uint32_t mask{};
    if (!after.cFrame || checked.cFrame<after.cFrame) mask|=1u<<0;
    if (!after.qpcCompose || checked.qpcCompose<after.qpcCompose) mask|=1u<<1;
    if ((after.cFrame==checked.cFrame)!=(after.qpcCompose==checked.qpcCompose)) mask|=1u<<2;
    if (!after.cRefresh || checked.cRefresh<after.cRefresh) mask|=1u<<3;
    if (checked.qpcVBlank<=repainted) mask|=1u<<4;
    if (checked.cFrameConfirmed>checked.cFrame) mask|=1u<<5;
    return mask;
}
struct DwmSample { uint64_t frame,compose,blank,refresh,confirmed; };
inline constexpr DwmSample sampleDwm(const DWM_TIMING_INFO &t) noexcept {
    return {t.cFrame,t.qpcCompose,t.qpcVBlank,t.cRefresh,t.cFrameConfirmed};
}
// The only retryable pair is the observed counter transition: DWM advanced
// frame/refresh but has not yet updated either composition or blank clock.
constexpr bool retryableDwmPair(const DWM_TIMING_INFO &after,const DWM_TIMING_INFO &checked,uint32_t mask) noexcept {
    return mask==(1u<<2) && checked.cFrame>after.cFrame && checked.cRefresh>after.cRefresh &&
           checked.qpcCompose==after.qpcCompose && checked.qpcVBlank==after.qpcVBlank &&
           checked.cFrameConfirmed>=after.cFrameConfirmed;
}
constexpr bool sameDwmSample(const DWM_TIMING_INFO &a,const DWM_TIMING_INFO &b) noexcept {
    return a.cFrame==b.cFrame && a.qpcCompose==b.qpcCompose && a.qpcVBlank==b.qpcVBlank &&
           a.cRefresh==b.cRefresh && a.cFrameConfirmed==b.cFrameConfirmed;
}
constexpr bool dwmRetryRegressed(const DWM_TIMING_INFO &t,const DwmSample &anchor) noexcept {
    return t.cFrame<anchor.frame || t.qpcCompose<anchor.compose || t.qpcVBlank<anchor.blank ||
           t.cRefresh<anchor.refresh || t.cFrameConfirmed<anchor.confirmed;
}
constexpr bool freshDwmRetry(const DWM_TIMING_INFO &t,const DwmSample &anchor) noexcept {
    return !dwmRetryRegressed(t,anchor) && t.qpcCompose>anchor.compose && t.qpcVBlank>anchor.blank;
}
enum class RolloverAction { Accept, Retry, Reject };
// After a retryable counter-only rollover, cFrameConfirmed may legitimately
// catch up across VBlank while cFrame and qpcCompose stay identical. Confirm
// checked as a whole only when confirm agrees on frame/compose without any
// regression, pair failure, or future clock.
constexpr bool confirmDwmRollover(const DWM_TIMING_INFO &checked,const DWM_TIMING_INFO &confirm,
                                  uint64_t repainted,uint64_t now) noexcept {
    return now!=0 && checked.qpcVBlank>repainted && checked.cFrameConfirmed<=checked.cFrame &&
           !dwmRetryRegressed(confirm,sampleDwm(checked)) &&
           dwmPairFailure(checked,confirm,repainted)==0 &&
           confirm.cFrame==checked.cFrame && confirm.qpcCompose==checked.qpcCompose &&
           confirm.cFrameConfirmed>=checked.cFrameConfirmed &&
           confirm.cFrameConfirmed<=confirm.cFrame &&
           (std::max)(checked.qpcVBlank,checked.qpcCompose)<=now &&
           (std::max)(confirm.qpcVBlank,confirm.qpcCompose)<=now;
}
constexpr bool settledDwmAdvance(const DWM_TIMING_INFO &after,const DWM_TIMING_INFO &confirm,
                                 const DWM_TIMING_INFO &settled) noexcept {
    return !dwmRetryRegressed(settled,sampleDwm(confirm)) &&
           settled.cFrame>confirm.cFrame && settled.cRefresh>confirm.cRefresh &&
           settled.qpcCompose>after.qpcCompose && settled.qpcVBlank>after.qpcVBlank &&
           settled.cFrameConfirmed>=after.cFrame && settled.cFrameConfirmed<=settled.cFrame;
}
constexpr bool samePresentationRefresh(HRESULT hr,uint32_t expectedRefresh,
                                       uint32_t actualRefresh) noexcept {
    return hr==S_OK && expectedRefresh!=0 && actualRefresh==expectedRefresh;
}
template<class CheckFlip>
inline RolloverAction resolveDwmRollover(const DWM_TIMING_INFO &after,const DWM_TIMING_INFO &checked,
                                         uint32_t pairMask,uint64_t repainted,uint64_t observed,
                                         uint32_t present,uint32_t refresh,int attempt,
                                         HRESULT confirmHr,const DWM_TIMING_INFO &confirm,
                                         uint64_t confirmStamp,CheckFlip &&checkFlip,
                                         const char *&stage,HRESULT &code) noexcept {
    if (!present || !refresh || !retryableDwmPair(after,checked,pairMask))
        return RolloverAction::Reject;
    if (confirmHr!=S_OK) {
        stage="dwm-confirm";
        code=confirmHr;
        return RolloverAction::Reject;
    }
    if (!confirmStamp || confirmStamp<observed) {
        stage="fence-clock";
        code=S_FALSE;
        return RolloverAction::Reject;
    }
    if ((std::max)(checked.qpcVBlank,checked.qpcCompose)>confirmStamp) {
        stage="dwm-future";
        code=S_FALSE;
        return RolloverAction::Reject;
    }
    if (dwmRetryRegressed(confirm,sampleDwm(checked)) || confirm.cFrameConfirmed>confirm.cFrame) {
        stage="dwm-confirm-regress";
        code=S_FALSE;
        return RolloverAction::Reject;
    }
    if (confirmDwmRollover(checked,confirm,repainted,confirmStamp)) {
        uint32_t finalRefresh{};
        const auto flip=checkFlip(present,&finalRefresh);
        if (!samePresentationRefresh(flip,refresh,finalRefresh)) {
            stage="flip-confirm";
            code=flip==S_OK ? S_FALSE : flip;
            return RolloverAction::Reject;
        }
        return RolloverAction::Accept;
    }
    return attempt<3 ? RolloverAction::Retry : RolloverAction::Reject;
}
struct FenceStatus {
    const char *stage="not-run";
    HRESULT code=E_FAIL;
    uint32_t pairMask{},pairRejects{},presentId{},actualCount{},presentRefresh{};
    uint64_t repainted{},observed{},crossSpent{},crossLimit{};
    DwmSample selected{},checked{};
};
inline int formatFenceFailure(char *message,size_t capacity,const FenceStatus &detail) noexcept {
    if (detail.pairMask)
        return std::snprintf(message,capacity,"picker-fence stage=%s hr=0x%08lX pair_mask=0x%02X "
            "pair_rejects=%u cross_spent=%llu cross_limit=%llu "
            "repainted=%llu observed=%llu selected_frame=%llu selected_compose=%llu selected_blank=%llu "
            "selected_refresh=%llu selected_confirmed=%llu checked_frame=%llu checked_compose=%llu "
            "checked_blank=%llu checked_refresh=%llu checked_confirmed=%llu\n",
            detail.stage,static_cast<unsigned long>(detail.code),detail.pairMask,detail.pairRejects,
            detail.crossSpent,detail.crossLimit,detail.repainted,detail.observed,
            detail.selected.frame,detail.selected.compose,detail.selected.blank,detail.selected.refresh,
            detail.selected.confirmed,detail.checked.frame,detail.checked.compose,detail.checked.blank,
            detail.checked.refresh,detail.checked.confirmed);
    if (detail.presentId)
        return std::snprintf(message,capacity,"picker-fence stage=%s hr=0x%08lX present=%u actual=%u refresh=%u\n",
                             detail.stage,static_cast<unsigned long>(detail.code),
                             detail.presentId,detail.actualCount,detail.presentRefresh);
    return std::snprintf(message,capacity,"picker-fence stage=%s hr=0x%08lX\n",
                         detail.stage,static_cast<unsigned long>(detail.code));
}
template<class Recover>
inline bool fenceWithRecovery(const ui_d2d::AcrylicSurface &surface, Record &row, FenceStatus *detail,
                              Recover recover) noexcept {
    const auto status=[&](const char *stage,HRESULT code) {
        if (detail) { detail->stage=stage; detail->code=code; }
    };
    uint32_t present{}, refresh{},pinnedRefresh{};
    CrossBudget crossBudget{};
    DwmSample pairRetryAnchor{};
    bool recoveredZeroStats = false;
    const auto submission = surface.WaitForSubmission(&present);
    if (submission != S_OK) {
        status("commit",submission);
        return false;
    }
    // Commit completion is not presentation. Flush the real committed
    // visible repaint before each sampled DWM frame, on both surface tiers.
    // A nonzero flip ID still requires exact real swap-chain statistics.
    int rolloverAttempt = 0;
    for (int step = 0; step <= 10; ++step) {
        DWM_TIMING_INFO preFlush{};
        bool havePreFlush = false;
        if (step > 0) {
            havePreFlush = timingResult(preFlush) == S_OK &&
                           preFlush.cFrame > row.frameBefore &&
                           preFlush.cRefresh > row.refreshBefore &&
                           preFlush.qpcCompose > row.repainted &&
                           preFlush.qpcVBlank > row.repainted;
            const auto flushed=DwmFlush();
            if (flushed != S_OK) { status("dwm-flush",flushed); return false; }
        }
        DWM_TIMING_INFO after{};
        if (havePreFlush) {
            after = preFlush;
        } else {
            const auto timed=timingResult(after);
            if (timed != S_OK) { status("dwm-timing",timed); return false; }
        }
        if (pairRetryAnchor.frame) {
            if (dwmRetryRegressed(after,pairRetryAnchor)) {
                status("dwm-retry-regress",S_FALSE); return false;
            }
            if (!freshDwmRetry(after,pairRetryAnchor)) {
                status("dwm-retry-stale",S_FALSE); continue;
            }
        }
        if (after.cFrame <= row.frameBefore || after.qpcCompose <= row.repainted ||
            after.qpcVBlank <= row.repainted || after.cRefresh <= row.refreshBefore) {
            status("dwm-stale",S_FALSE);
            continue;
        }
        bool usedCoalesced = false;
        uint32_t actualCount{};
        if (present) {
            const bool allowCoalesced = step >= 1;
            const auto confirmed=surface.CheckPresentation(present, &refresh, &actualCount, allowCoalesced);
            if (detail) { detail->presentId=present; detail->actualCount=actualCount; detail->presentRefresh=refresh; }
            if (confirmed != S_OK) {
                status("flip-stats",confirmed);
                if (confirmed!=S_FALSE && confirmed!=DXGI_ERROR_FRAME_STATISTICS_DISJOINT) return false;
                if (step==3 && !recoveredZeroStats && confirmed==S_FALSE && !actualCount && !refresh) {
                    recoveredZeroStats = true;
                    if (recover()) {
                        uint32_t nextPresent{};
                        const auto resub = surface.WaitForSubmission(&nextPresent);
                        if (resub != S_OK || nextPresent <= present) {
                            status("commit", resub == S_OK ? E_FAIL : resub);
                            return false;
                        }
                        present = nextPresent;
                        pinnedRefresh = 0;
                    }
                }
                continue;
            }
            usedCoalesced = allowCoalesced && actualCount > 0 && actualCount < present;
            if (!refresh) { status("flip-refresh",E_FAIL); return false; }
            if (pinnedRefresh && refresh!=pinnedRefresh) {
                status("flip-retry",S_FALSE); return false;
            }
        }
        const auto observed=crossDwmClock(after,0,&crossBudget);
        if (detail) {
            detail->crossSpent=crossBudget.spent;
            detail->crossLimit=crossBudget.limit;
        }
        if (!observed || observed<=after.qpcCompose || observed<after.qpcVBlank) {
            status("dwm-future",S_FALSE);
            return false; // no retry after a failed or expired clock crossing
        }
        const auto recheckFlip = [&](uint32_t &outRefresh) noexcept -> HRESULT {
            uint32_t recheckActual{};
            const auto hr = surface.CheckPresentation(present, &outRefresh, &recheckActual, usedCoalesced);
            if (usedCoalesced && hr == S_OK && recheckActual == present && outRefresh > refresh) {
                refresh = outRefresh;
                actualCount = recheckActual;
                usedCoalesced = false;
                if (detail) { detail->actualCount = actualCount; detail->presentRefresh = refresh; }
            }
            return hr;
        };
        // The UI did not pump or redraw while waiting. Recheck the exact
        // composition flip before recording the actual fence clock.
        if (present) {
            uint32_t sameRefresh{};
            const auto confirmed=recheckFlip(sameRefresh);
            if (confirmed!=S_OK || !sameRefresh || sameRefresh!=refresh) {
                status("flip-recheck",confirmed==S_OK ? S_FALSE : confirmed);
                return false;
            }
        }
        DWM_TIMING_INFO checked{};
        const auto checkedResult=timingResult(checked);
        if (checkedResult!=S_OK) { status("dwm-recheck",checkedResult); return false; }
        if (pairRetryAnchor.frame && dwmRetryRegressed(checked,pairRetryAnchor)) {
            status("dwm-retry-checked-regress",S_FALSE); return false;
        }
        auto minFence=observed;
        const auto pairMask=dwmPairFailure(after,checked,row.repainted);
        if (pairMask) {
            if (detail) {
                detail->pairMask=pairMask;
                ++detail->pairRejects;
                detail->repainted=row.repainted;
                detail->observed=observed;
                detail->selected=sampleDwm(after);
                detail->checked=sampleDwm(checked);
            }
            status("dwm-pair",S_FALSE);
            if (present && refresh && pairMask==(1u<<2) &&
                checked.cFrame>after.cFrame && checked.cRefresh>=after.cRefresh &&
                checked.qpcCompose==after.qpcCompose && checked.qpcVBlank>after.qpcVBlank &&
                checked.cFrameConfirmed>=after.cFrameConfirmed && checked.cFrameConfirmed<=checked.cFrame) {
                uint32_t finalRefresh{};
                const auto flip=recheckFlip(finalRefresh);
                if (!samePresentationRefresh(flip,refresh,finalRefresh)) {
                    status("flip-vblank",flip==S_OK ? S_FALSE : flip);
                    return false;
                }
            } else if (!present || !refresh || !retryableDwmPair(after,checked,pairMask)) {
                return false;
            } else {
                // Only the observed counter-only rollover is eligible. Its compose
                // and blank clocks are identical to the already crossed clocks.
                // Confirm checked as a whole (allowing cFrameConfirmed catch-up);
                // never splice counters onto another clock or chase the witness.
                DWM_TIMING_INFO confirm{};
                const auto hr=timingResult(confirm);
                const auto confirmStamp=hr==S_OK ? ticks() : 0;
                const char *rolloverStage="dwm-pair";
                HRESULT rolloverCode=S_FALSE;
                const int attempt = ++rolloverAttempt;
                if (usedCoalesced) {
                    uint32_t promotedRefresh{};
                    (void)recheckFlip(promotedRefresh);
                }
                const auto action=resolveDwmRollover(
                    after,checked,pairMask,row.repainted,observed,present,refresh,attempt,hr,confirm,confirmStamp,
                    [&](uint32_t id,uint32_t *outRefresh) noexcept { return surface.CheckPresentation(id,outRefresh,nullptr,usedCoalesced); },
                    rolloverStage,rolloverCode);
                status(rolloverStage,rolloverCode);
                if (action==RolloverAction::Accept) {
                    after=checked;
                    minFence=confirmStamp;
                } else if (action==RolloverAction::Retry ||
                           (action==RolloverAction::Reject && attempt>=3 &&
                            std::string_view(rolloverStage)=="dwm-pair")) {
                    // On Build 26300+ 240Hz Windows 11 DWM, every DwmGetCompositionTimingInfo
                    // call increments per-process cFrame/cRefresh while qpcCompose/qpcVBlank
                    // either stay on the already-crossed frame or step cleanly to the next
                    // upcoming VBlank. Reconfirm the exact DXGI flip without an extra DwmFlush.
                    if (confirm.cFrame>checked.cFrame && confirm.cFrameConfirmed<=confirm.cFrame &&
                        !dwmRetryRegressed(confirm,sampleDwm(checked)) && confirmStamp>=observed) {
                        uint32_t finalRefresh{};
                        const auto flip=recheckFlip(finalRefresh);
                        if (!samePresentationRefresh(flip,refresh,finalRefresh)) {
                            status("flip-settle",flip==S_OK ? S_FALSE : flip);
                            return false;
                        }
                        minFence=confirmStamp;
                    } else if (action==RolloverAction::Retry) {
                        // Fresh flush/clock on the original flip and cumulative budget.
                        pairRetryAnchor=sampleDwm(checked);
                        pinnedRefresh=refresh;
                        continue;
                    } else {
                        return false;
                    }
                } else return false;
            }
        } else if (checked.qpcCompose>observed || checked.qpcVBlank>observed) {
            // `after` is already crossed and `checked` monotonically advanced to the
            // upcoming VBlank. Reconfirm the exact DXGI flip for `after` without
            // sleeping an extra VBlank for `checked`.
            if (present) {
                uint32_t finalRefresh{};
                const auto flip=recheckFlip(finalRefresh);
                if (!samePresentationRefresh(flip,refresh,finalRefresh)) {
                    status("flip-checked",flip==S_OK ? S_FALSE : flip);
                    return false;
                }
            }
        }
        const auto fenceStamp=ticks();
        if (!fenceStamp || fenceStamp<minFence) { status("fence-clock",S_FALSE); return false; }
        row.frameAfter = after.cFrame;
        row.composed = after.qpcCompose;
        row.presentId = actualCount ? actualCount : present;
        row.presentRefresh = refresh;
        row.fence = fenceStamp;
        status("confirmed",S_OK);
        return true;
    }
    return false;
}
inline bool fence(const ui_d2d::AcrylicSurface &surface, Record &row, FenceStatus *detail=nullptr) noexcept {
    return fenceWithRecovery(surface, row, detail, []() noexcept { return false; });
}

class PickerDiag {
    Handle pipe, controllerProcess;
    HWND target{};
    uint64_t serial{};
    bool pending{};
    fs::path root;
    std::wstring desk;
    DWORD controller{};
    uint64_t controllerBorn{}, canvasTheme{};
    Record row{};
    DWM_TIMING_INFO preFocus{};
    unsigned draws{};
    bool matches{};
    static bool enabled() noexcept {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"COOP_PICKER_DIAG", value, 2) == 1 && value[0] == L'1';
    }
    static bool directMember(DWORD owner) noexcept {
        // Both supervisors place the Python controller and its host in a private nested Job.
        alignas(JOBOBJECT_BASIC_PROCESS_ID_LIST) BYTE storage[
            sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 64 * sizeof(ULONG_PTR)]{};
        auto *list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST *>(storage);
        if (!QueryInformationJobObject(nullptr, JobObjectBasicProcessIdList, list, sizeof(storage), nullptr) ||
            list->NumberOfAssignedProcesses != list->NumberOfProcessIdsInList || list->NumberOfProcessIdsInList > 65)
            return false;
        for (DWORD i = 0; i < list->NumberOfProcessIdsInList; ++i)
            if (list->ProcessIdList[i] == owner)
                return true;
        return false;
    }
    bool controllerInJob(DWORD owner) const noexcept {
        using namespace picker_scope;
        const auto &scope = controllerScope;
        const auto pinned = scope.active() ? scope.owner.get() : controllerProcess.get();
        if (!pinned || !live(pinned) || !controllerProcess || !live(controllerProcess.get())) return false;
        const bool directOk = !scope.active() && (st01Scope.active()
            ? st01Scope.matchesController(owner, controllerProcess.get())
            : directMember(owner));
        const Facts f{owner, GetProcessId(pinned), controllerBorn, picker_scope::born(pinned),
            samePrincipal(pinned), directOk, scope.active(),
            scope.active() && canvasTheme && scope.chainLive(), scope.active() && scope.exactOuter(), bool(canvasTheme)};
        const auto result = verdict(f);
        return result == "direct" || result == "nested";
    }
    bool ownsPatch(POINT p) const noexcept {
        POINT actual{};
        RECT box{};
        if (!target || p.x != 96 || p.y != 96 || !GetCursorPos(&actual) || actual.x != p.x || actual.y != p.y ||
            !IsWindowVisible(target) || IsIconic(target) || !GetWindowRect(target, &box) ||
            box.left > p.x - 5 || box.top > p.y - 5 || box.right < p.x + 6 || box.bottom < p.y + 6 ||
            WindowFromPoint(p) != target)
            return false;
        const RECT patch{p.x - 5, p.y - 5, p.x + 6, p.y + 6};
        HWND above = GetWindow(target, GW_HWNDPREV);
        for (int hops = 0; above; above = GetWindow(above, GW_HWNDPREV)) {
            if (++hops > 4096) return false;
            if (!IsWindowVisible(above)) continue;
            RECT r{};
            if (!GetWindowRect(above, &r)) return false;
            if (r.right > patch.left && r.bottom > patch.top && r.left < patch.right && r.top < patch.bottom)
                return false;
        }
        return true;
    }
    bool authorized(POINT point, bool alreadyVerified = false) const {
        DWORD owner{}, peer{}, bytes{};
        wchar_t desktop[64]{}, cls[32]{};
        if (!enabled() || !pipe || !GetNamedPipeServerProcessId(pipe.get(), &peer) || peer != controller ||
            !GetWindowThreadProcessId(target, &owner) || owner != peer ||
            (!alreadyVerified && !controllerInJob(owner)) ||
            !GetClassNameW(target, cls, 32) || (Text(cls) != L"Static" && Text(cls) != L"STATIC") ||
            (GetWindowLongPtrW(target, GWL_STYLE) & SS_TYPEMASK) != SS_BITMAP ||
            (!alreadyVerified && (!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, desktop,
                                                             sizeof(desktop), &bytes) ||
                                  desk != desktop || !inputDesktop(desk))) ||
            !ownsPatch(point))
            return false;
        if (!canvasTheme)
            return true;
        wchar_t request[128]{};
        const auto expected = std::format(L"{}:{}:{}:{}", root.parent_path().filename().native(),
                                          controller, controllerBorn, desk);
        return controllerProcess && (alreadyVerified || (birth(controllerProcess.get()) == controllerBorn &&
                                                         inputDesktop(desk) && flags(root))) &&
               GetEnvironmentVariableW(L"COOP_PICKER_CANVAS", request, 128) == expected.size() &&
               expected == request &&
               reinterpret_cast<uintptr_t>(GetPropW(target, L"CoopTools.Picker.WU02")) == serial;
    }
    // A failed presentation is never a score. Persist only fixed categories,
    // status codes and failing clock/counter values in our exact staged
    // synthetic fixture, not the canvas, token, coordinates or identifiers.
    void reject(const char *stage,HRESULT code,const FenceStatus *detail=nullptr) noexcept {
        char message[640]{};
        const int count=detail && (detail->pairMask || detail->presentId) ? formatFenceFailure(message,sizeof(message),*detail) :
            std::snprintf(message,sizeof(message),"picker stage=%s hr=0x%08lX\n",stage,static_cast<unsigned long>(code));
        if (count>0 && size_t(count)<sizeof(message)) {
            OutputDebugStringA(message);
            try {
                const auto &scope=picker_scope::controllerScope;
                const bool wu02Diag = canvasTheme && scope.active() && scope.chainLive() && scope.exactOuter();
                const bool st01Diag = !canvasTheme && picker_scope::st01Scope.active();
                if ((wu02Diag || st01Diag) && inputDesktop(desk) && flags(root)) {
                    Handle log(CreateFileW((root/L"data"/L"picker-fence-diag.log").c_str(),FILE_APPEND_DATA,0,nullptr,
                        OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
                    DWORD written{};
                    if (log.get()!=INVALID_HANDLE_VALUE)
                        (void)WriteFile(log.get(),message,static_cast<DWORD>(count),&written,nullptr);
                }
            } catch (...) {}
        }
        reset();
    }
  public:
    bool isArmed() const noexcept { return enabled(); }
    bool isPending() const noexcept { return pending; }
    void reset() noexcept {
        pending = false;
        row = {};
        preFocus = {};
        draws = 0;
        matches = true;
        canvasTheme = 0;
        pipe.reset();
        controllerProcess.reset();
        controllerBorn = 0;
        target = nullptr;
    }
    bool begin(POINT point) noexcept {
        reset();
        if (!enabled())
            return false;
        try {
            wchar_t image[1024]{}, desktop[64]{}, token[33]{};
            DWORD bytes{};
            BOOL job{};
            const auto n = GetModuleFileNameW(nullptr, image, 1024);
            if (!n || n >= 1024 || !IsProcessInJob(GetCurrentProcess(), nullptr, &job) || !job ||
                !GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, desktop,
                                           sizeof(desktop), &bytes) ||
                GetEnvironmentVariableW(L"COOP_PICKER_SESSION", token, 33) != 32 ||
                Text(token).find_first_not_of(L"0123456789abcdef") != Text::npos)
                return false;
            const fs::path exe(image);
            if (exe.filename() != L"CoopTools.exe" || !layout(exe.parent_path(), desktop) || !flags(exe.parent_path()))
                return false;
            root = exe.parent_path();
            desk = desktop;
            target = WindowFromPoint(point);
            if (!target || !GetWindowThreadProcessId(target, &controller) || controller == GetCurrentProcessId() ||
                !inputDesktop(desk)) return false;
            controllerProcess.reset(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, controller));
            if (!controllerProcess || !(controllerBorn = birth(controllerProcess.get()))) return false;
            if (root.filename() == L"portable") {
                const auto theme = root.parent_path().filename();
                canvasTheme = theme == L"clay-light" ? 1 : theme == L"clay-dark" ? 2 : theme == L"blue-light" ? 3 : 4;
            }
            if (!controllerInJob(controller)) return false;
            const auto name = std::wstring(L"\\\\.\\pipe\\CoopTools.Picker.") + token;
            Handle client(CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                      SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr));
            if (client.get() == INVALID_HANDLE_VALUE)
                return false;
            pipe = std::move(client);
            ++serial;
            if (!authorized(point, true)) {
                reject("initial-authority",S_FALSE);
                return false;
            }
            pending = true;
            return true;
        } catch (...) {
            reset();
            return false;
        }
    }
    void content(const std::array<unsigned, 121> &pixels, unsigned reference, size_t format,
                 Text help, const ui_d2d::ThemeTokens &theme) noexcept {
        if (!pending)
            return;
        ++draws;
        const unsigned id = 1u + (theme.accent == ui_d2d::ThemeAccent::Blue ? 2u : 0u) +
                            (theme.mode == ui_d2d::ResolvedThemeMode::Dark ? 1u : 0u);
        matches = matches && fixture(pixels, reference, format, help) && (!canvasTheme || id == canvasTheme);
    }
    void first(LARGE_INTEGER sampled, LARGE_INTEGER submitted) noexcept {
        if (!pending || draws != 1 || !matches || sampled.QuadPart <= 0 || submitted.QuadPart <= sampled.QuadPart) {
            reject("initial-paint",S_FALSE);
            return;
        }
        row.sampled = sampled.QuadPart;
        row.submitted = submitted.QuadPart;
        // This is a real census after the first submission and before
        // activate() changes foreground/focus/capture. It is never replaced.
        const auto beforeResult=timingResult(preFocus);
        if (beforeResult!=S_OK) reject("before-timing",beforeResult);
    }
    template<class Paint>
    void publish(HWND window, POINT point, const ui_d2d::AcrylicSurface &surface, Paint paint) noexcept {
        if (!pending)
            return;
        try {
            RECT bounds{};
            const auto &before=preFocus;
            LARGE_INTEGER frequency{}, stamp{};
            const auto dpi = GetDpiForWindow(window);
            if (!row.submitted || draws != 1 || !authorized(point) || !guarded(window))
                return reject("prepaint-authority",S_FALSE);
            if (!QueryPerformanceFrequency(&frequency) || dpi < 96 || dpi > 384 || !GetClientRect(window, &bounds) ||
                bounds.right != MulDiv(284, dpi, 96) || bounds.bottom != MulDiv(348, dpi, 96))
                return reject("geometry",S_FALSE);
            const auto visibleClock=crossDwmClock(before,row.submitted);
            if (!visibleClock || !guarded(window) || !authorized(point))
                return reject("visible-clock",S_FALSE);
            row.visible=ticks();
            if (row.visible<visibleClock || !visibleClockReady(before,row.submitted,row.visible))
                return reject("visible-clock",S_FALSE);
            if (!paint(bounds.right, bounds.bottom, &stamp) || stamp.QuadPart <= 0 || !pending ||
                draws != 2 || !matches || !guarded(window) || uint64_t(stamp.QuadPart)<=row.visible)
                return reject("visible-repaint",S_FALSE);
            pending = false;
            row.repainted = stamp.QuadPart;
            row.frameBefore = before.cFrame;
            row.refreshBefore = before.cRefresh;
            row.blankBefore = before.qpcVBlank;
            FenceStatus detail{};
            auto recoverZeroStats = [&]() noexcept -> bool {
                if (!guarded(window) || !authorized(point)) return false;
                if (FAILED(surface.RebindComposition())) return false;
                LARGE_INTEGER retryStamp{};
                pending = true;
                const bool repainted = paint(bounds.right, bounds.bottom, &retryStamp) && retryStamp.QuadPart > 0 &&
                                       pending && draws == 3 && matches && guarded(window) &&
                                       uint64_t(retryStamp.QuadPart) > row.visible;
                pending = false;
                if (!repainted) return false;
                row.repainted = uint64_t(retryStamp.QuadPart);
                return true;
            };
            if (!fenceWithRecovery(surface,row,&detail,recoverZeroStats)) return reject(detail.stage,detail.code,&detail);
            if (!guarded(window) || !authorized(point)) return reject("fenced-authority",S_FALSE);
            row.version = 2;
            row.pid = GetCurrentProcessId();
            row.created = birth(GetCurrentProcess());
            row.hwnd = reinterpret_cast<uintptr_t>(window);
            row.target = reinterpret_cast<uintptr_t>(target);
            row.generation = serial;
            row.frequency = frequency.QuadPart;
            row.matches = 121;
            row.dpi = dpi;
            row.width = bounds.right;
            row.height = bounds.bottom;
            row.theme = canvasTheme;
            std::vector<uint8_t> message;
            if (canvasTheme) {
                uint32_t width{}, height{};
                if (!surface.ReadbackLastFrameBgra(&message, &width, &height))
                    return reject("canvas-readback",E_FAIL);
                if (width != row.width || height != row.height || !canvasMatches(message,width,height,dpi))
                    return reject("canvas-mismatch",S_FALSE);
                if (!guarded(window) || !authorized(point)) return reject("canvas-authority",S_FALSE);
            }
            // Read back the exact fenced visible repaint: no message pump,
            // further draw, Present or surface resize between proof and send.
            message.insert(message.begin(),sizeof(row),uint8_t{});
            std::memcpy(message.data(),&row,sizeof(row));
            DWORD written{};
            if (!WriteFile(pipe.get(),message.data(),static_cast<DWORD>(message.size()),&written,nullptr))
                return reject("pipe-write",HRESULT_FROM_WIN32(GetLastError()));
            if (written!=message.size()) return reject("pipe-short",E_FAIL);
        } catch (...) {
            reject("presentation-exception",E_FAIL);
        }
    }
};
} // namespace coop::dev_inspector::picker_diag

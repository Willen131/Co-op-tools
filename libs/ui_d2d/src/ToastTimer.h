// Purpose: Own the timer that posts an Acrylic Toast animation deadline.
// Entry: ToastTimer::Open, Arm, CancelAndDrain, Close.
// Layer: L2 libs/ui_d2d.
// Thread: Owner HWND thread controls lifetime; one callback posts to that HWND.
// Ownership: RAII timer with cancel/drain before releasing callback context.
// License: GPL-3.0
#pragma once
#include <windows.h>

namespace coop::ui_d2d::detail {
class ToastTimer final {
    // Posting a deadline can convert a worker into a GUI thread. Never do this
    // on an arbitrary process-pool thread. One private pool owns one worker;
    // callbacks are serialized and the pool is released together with the HUD.
    PTP_POOL pool_{};
    TP_CALLBACK_ENVIRON environment_{};
    PTP_TIMER timer_{};
public:
    ToastTimer() = default;
    ToastTimer(const ToastTimer&) = delete;
    ToastTimer& operator=(const ToastTimer&) = delete;
    ~ToastTimer() { Close(); }
    explicit operator bool() const noexcept { return timer_ != nullptr; }
    bool Open(PTP_TIMER_CALLBACK callback, void* context) noexcept {
        Close();
        pool_ = CreateThreadpool(nullptr);
        if (!pool_) return false;
        InitializeThreadpoolEnvironment(&environment_);
        SetThreadpoolThreadMaximum(pool_, 1);
        if (!SetThreadpoolThreadMinimum(pool_, 1)) { Close(); return false; }
        SetThreadpoolCallbackPool(&environment_, pool_);
        timer_ = CreateThreadpoolTimer(callback, context, &environment_);
        if (!timer_) { Close(); return false; }
        return true;
    }
    void Arm(FILETIME due) noexcept { SetThreadpoolTimer(timer_, &due, 0, 0); }
    void CancelAndDrain() noexcept {
        if (!timer_) return;
        SetThreadpoolTimer(timer_, nullptr, 0, 0);
        WaitForThreadpoolTimerCallbacks(timer_, TRUE);
    }
    void Close() noexcept {
        if (timer_) { CancelAndDrain(); CloseThreadpoolTimer(timer_); timer_ = nullptr; }
        if (pool_) {
            DestroyThreadpoolEnvironment(&environment_);
            CloseThreadpool(pool_);
            pool_ = nullptr;
        }
    }
};
} // namespace coop::ui_d2d::detail

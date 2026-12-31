// Purpose: Testable power lifetime and transactional audio updates
// Entry: expired, applyEndpoints
// Layer: L4 dev_inspector
// Thread: UI owns state. Thread pool callbacks only post tagged messages.
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#pragma once
#include "internal.h"
#include <atomic>
namespace coop::dev_inspector {
inline bool expired(ULONGLONG now, ULONGLONG deadline, HANDLE process) noexcept {
    return (deadline && now >= deadline) || (process && WaitForSingleObject(process, 0) != WAIT_TIMEOUT);
}
class AwakeExpiry final {
    inline static std::atomic<WPARAM> serial{};
    HWND owner{};
    WPARAM token{};
    ULONGLONG deadline{};
    Handle bound;
    PTP_WAIT exitWait{};
    PTP_TIMER timer{};

    static void post(void *context) noexcept {
        const auto &self = *static_cast<AwakeExpiry *>(context);
        PostMessageW(self.owner, signal, self.token, 0);
    }
    static void CALLBACK exited(PTP_CALLBACK_INSTANCE, void *context, PTP_WAIT, TP_WAIT_RESULT) noexcept {
        post(context);
    }
    static void CALLBACK elapsed(PTP_CALLBACK_INSTANCE, void *context, PTP_TIMER) noexcept {
        post(context);
    }
    void schedule(ULONGLONG ms) noexcept {
        LARGE_INTEGER delay{};
        delay.QuadPart = -static_cast<LONGLONG>(ms) * 10000;
        FILETIME due{delay.LowPart, static_cast<DWORD>(delay.HighPart)};
        SetThreadpoolTimer(timer, &due, 0, 0);
    }
  public:
    static constexpr UINT signal = WM_APP + 488;
    ~AwakeExpiry() { cancel(); }
    void cancel() noexcept {
        // Keep the HWND, token and process alive until both callback paths are drained.
        if (timer) {
            SetThreadpoolTimer(timer, nullptr, 0, 0);
            WaitForThreadpoolTimerCallbacks(timer, TRUE);
            CloseThreadpoolTimer(timer);
            timer = nullptr;
        }
        if (exitWait) {
            SetThreadpoolWait(exitWait, nullptr, nullptr);
            WaitForThreadpoolWaitCallbacks(exitWait, TRUE);
            CloseThreadpoolWait(exitWait);
            exitWait = nullptr;
        }
        owner = nullptr;
        bound.reset();
        deadline = 0;
    }
    bool arm(HWND target, DWORD ms, Handle process = {}) noexcept {
        cancel();
        if (!target || (!process && !ms))
            return false;
        owner = target;
        token = ++serial;
        if (process) {
            bound = std::move(process);
            exitWait = CreateThreadpoolWait(exited, this, nullptr);
            if (!exitWait || WaitForSingleObject(bound.get(), 0) != WAIT_TIMEOUT) {
                cancel();
                return false;
            }
            SetThreadpoolWait(exitWait, bound.get(), nullptr);
        } else {
            timer = CreateThreadpoolTimer(elapsed, this, nullptr);
            if (!timer) {
                cancel();
                return false;
            }
            deadline = GetTickCount64() + ms;
            schedule(ms);
        }
        return true;
    }
    bool active() const noexcept {
        return owner && !expired(GetTickCount64(), deadline, bound.get());
    }
    bool processBound() const noexcept { return bound != nullptr; }
    bool consume(WPARAM generation) noexcept {
        if (!owner || generation != token)
            return false;
        const auto now = GetTickCount64();
        if (!expired(now, deadline, bound.get())) {
            if (timer)
                schedule(deadline - now);
            return false;
        }
        cancel();
        return true;
    }
};
inline BYTE shadeAlpha(unsigned percent) noexcept {
    return static_cast<BYTE>((percent * 255 + 50) / 100);
}
inline unsigned shadePercent(int x) noexcept {
    return 1 + static_cast<unsigned>(MulDiv(std::clamp(x - 20, 0, 224), 94, 224));
}
enum class PasteChord { ControlV, ControlShiftV, ShiftInsert };
inline PasteChord pasteChord(std::wstring_view name) noexcept {
    if (name == L"CASCADIA_HOSTING_WINDOW_CLASS" || name == L"org.wezfurlong.wezterm" ||
        name == L"Alacritty" || name == L"VirtualConsoleClass")
        return PasteChord::ControlShiftV;
    if (name == L"mintty" || name == L"PuTTY" || name == L"KiTTY")
        return PasteChord::ShiftInsert;
    return PasteChord::ControlV;
}
inline bool pasteKey(DWORD key) noexcept {
    return key == 'V' || key == VK_LWIN || key == VK_RWIN ||
           (key >= VK_LSHIFT && key <= VK_RMENU) || (key >= VK_SHIFT && key <= VK_MENU);
}
inline bool pasteCancelKey(UINT msg, DWORD key) noexcept {
    return key == VK_ESCAPE && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
}
class ConfirmGate {
    bool active_{};
    uint64_t generation_{};

  public:
    struct Scope {
        ConfirmGate *gate{};
        uint64_t ticket{};
        Scope() = default;
        Scope(ConfirmGate *g, uint64_t t) noexcept : gate(g), ticket(t) {}
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;
        ~Scope() {
            if (gate)
                gate->active_ = false;
        }
        [[nodiscard]] explicit operator bool() const noexcept { return gate != nullptr; }
        [[nodiscard]] bool valid() const noexcept { return gate && gate->generation_ == ticket; }
    };
    [[nodiscard]] bool busy() const noexcept { return active_; }
    [[nodiscard]] uint64_t generation() const noexcept { return generation_; }
    void invalidate() noexcept { ++generation_; }
    [[nodiscard]] Scope enter() noexcept {
        if (active_)
            return {};
        active_ = true;
        return Scope{this, generation_};
    }
};
enum class PasteAction { Cancel, Wait, Commit };
inline PasteAction onPasteRelease(bool focused, bool timedOut, bool held) noexcept {
    if (!focused || timedOut)
        return PasteAction::Cancel;
    return held ? PasteAction::Wait : PasteAction::Commit;
}
inline Status micStatus(UINT count, bool anyUnmuted) noexcept {
    if (!count)
        return fail;
    return anyUnmuted ? Status::Unsupported : ok;
}
inline bool available(bool mic, UINT n) noexcept { return n >= (mic ? 1U : 2U); }
// Snapshot all old values first. A failed endpoint must not leave prior successful changes behind.
template <class Apply, class Restore> Status applyEndpoints(UINT count, Apply apply, Restore restore) {
    if (!count)
        return Status::Unsupported;
    for (UINT i = 0; i < count; ++i) {
        if (FAILED(apply(i))) {
            while (i)
                restore(--i);
            return fail;
        }
    }
    return ok;
}
} // namespace coop::dev_inspector

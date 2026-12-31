// Purpose: Coalesce transient window closures and bound retained IPC storage
// Entry: Desktop pump and Kernel::run
// Layer: L5
// Thread: Deadline on UI, buffer on pipe worker after UI handoff
// Ownership: No timer handles or background tasks
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <optional>
#include <vector>

namespace coop::host {
// Only request a completion notification if the UI actually encountered a
// partial request or outstanding reply while returning to the tray.
class TransferActivity {
    enum class State { Idle, Busy, Notify };
    std::atomic<State> state_{State::Idle};
public:
    void begin() noexcept { state_.store(State::Busy); }
    bool defer() noexcept {
        State expected = State::Busy;
        return state_.compare_exchange_strong(expected, State::Notify) || expected == State::Notify;
    }
    bool end() noexcept { return state_.exchange(State::Idle) == State::Notify; }
};

class IdleReturn {
    static constexpr ULONGLONG delay = 2500;
    std::optional<ULONGLONG> deadline_;
    ULONGLONG quietAfter_{};
    bool trayPending_{};
public:
    void trayStarted(ULONGLONG now) noexcept {
        trayPending_ = true;
        request(now);
    }
    void request(ULONGLONG now) noexcept { deadline_ = now + delay; }
    void activity(ULONGLONG now) noexcept {
        quietAfter_ = now + delay;
        if (deadline_ || trayPending_) deadline_ = quietAfter_;
    }
    void shellClosed(ULONGLONG now) noexcept {
        trayPending_ = true;
        // A joined shell needs no destruction grace period. Drain queued input first.
        deadline_ = now < quietAfter_ ? quietAfter_ : now;
    }
    void shellOpened() noexcept {
        if (trayPending_) deadline_.reset();
        trayPending_ = false;
    }
    bool trayPending() const noexcept { return trayPending_; }
    bool takeTrayReturn() noexcept {
        // Nested dispatch can reopen the shell or schedule more work during OnTrimMemory.
        if (!trayPending_ || deadline_) return false;
        trayPending_ = false;
        return true;
    }
    DWORD timeout(ULONGLONG now) const noexcept {
        if (!deadline_) return INFINITE;
        if (now >= *deadline_) return 0;
        const auto remaining = *deadline_ - now;
        return remaining >= INFINITE ? INFINITE - 1 : static_cast<DWORD>(remaining);
    }
    bool consume(ULONGLONG now) noexcept {
        if (timeout(now) != 0) return false;
        deadline_.reset();
        return true;
    }
};

inline void releaseLargeFrame(std::vector<std::uint8_t>& frame) noexcept {
    if (frame.capacity() > 64 * 1024) std::vector<std::uint8_t>{}.swap(frame);
}

inline bool reclaimFreeBlocks() noexcept {
    HEAP_OPTIMIZE_RESOURCES_INFORMATION info{HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION, 0};
    if (HeapSetInformation(nullptr, HeapOptimizeResources, &info, sizeof(info)) != FALSE) {
        return true;
    }
    return HeapSetInformation(GetProcessHeap(), HeapOptimizeResources, &info, sizeof(info)) != FALSE;
}

inline bool trimTrayWorkingSet() noexcept {
    constexpr SIZE_T trim = static_cast<SIZE_T>(-1);
    const HANDLE process = GetCurrentProcess();
    using SetWsExFn = BOOL(WINAPI*)(HANDLE, SIZE_T, SIZE_T, DWORD);
    static const auto setWsEx = []() noexcept -> SetWsExFn {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        return k32 ? reinterpret_cast<SetWsExFn>(GetProcAddress(k32, "SetProcessWorkingSetSizeEx"))
                   : nullptr;
    }();
    if (setWsEx && setWsEx(process, trim, trim, 0) != FALSE) return true;
    using EmptyWorkingSetFn = BOOL(WINAPI*)(HANDLE);
    static const auto emptyWorkingSet = []() noexcept -> EmptyWorkingSetFn {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        return k32 ? reinterpret_cast<EmptyWorkingSetFn>(GetProcAddress(k32, "K32EmptyWorkingSet"))
                   : nullptr;
    }();
    if (emptyWorkingSet && emptyWorkingSet(process) != FALSE) return true;
    return SetProcessWorkingSetSize(process, trim, trim) != FALSE;
}

inline bool setTrayEcoQoS(bool enable) noexcept {
    using SetProcessInfoFn = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
    static const auto setProcessInfo = []() noexcept -> SetProcessInfoFn {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        return k32 ? reinterpret_cast<SetProcessInfoFn>(GetProcAddress(k32, "SetProcessInformation"))
                   : nullptr;
    }();
    if (!setProcessInfo) return false;
    const HANDLE process = GetCurrentProcess();
    constexpr ULONG kIgnoreTimerResolution = 0x4u;
    if (enable) {
        PROCESS_POWER_THROTTLING_STATE full{
            PROCESS_POWER_THROTTLING_CURRENT_VERSION,
            PROCESS_POWER_THROTTLING_EXECUTION_SPEED | kIgnoreTimerResolution,
            PROCESS_POWER_THROTTLING_EXECUTION_SPEED | kIgnoreTimerResolution
        };
        if (setProcessInfo(process, ProcessPowerThrottling, &full,
                           static_cast<DWORD>(sizeof(full))) != FALSE) {
            return true;
        }
        PROCESS_POWER_THROTTLING_STATE exec{
            PROCESS_POWER_THROTTLING_CURRENT_VERSION,
            PROCESS_POWER_THROTTLING_EXECUTION_SPEED,
            PROCESS_POWER_THROTTLING_EXECUTION_SPEED
        };
        return setProcessInfo(process, ProcessPowerThrottling, &exec,
                              static_cast<DWORD>(sizeof(exec))) != FALSE;
    }
    PROCESS_POWER_THROTTLING_STATE normal{PROCESS_POWER_THROTTLING_CURRENT_VERSION, 0, 0};
    return setProcessInfo(process, ProcessPowerThrottling, &normal,
                          static_cast<DWORD>(sizeof(normal))) != FALSE;
}
}

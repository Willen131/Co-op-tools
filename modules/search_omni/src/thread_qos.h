// Purpose: Dynamic EcoQoS helper for background indexing threads
// Entry: enableThreadEcoQoS
// Layer: L4 search
// Thread: Background indexing workers only (never interactive query or priority threads)
// Ownership: Stateless dynamic kernel32 lookup
// License: GPL-3.0
#pragma once
#include "search.h"

namespace coop::search_omni {

// Enable CPU EcoQoS via dynamic kernel32 lookup (zero new static PE imports)
// without lowering disk IO priority to VeryLow, preventing cold-crawl starvation
// and writer-lock priority inversion.
inline void enableThreadEcoQoS() noexcept {
    (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    using SetThreadInfoFn = BOOL(WINAPI*)(HANDLE, THREAD_INFORMATION_CLASS, LPVOID, DWORD);
    static const SetThreadInfoFn setInfo = []() noexcept -> SetThreadInfoFn {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        return k32 ? reinterpret_cast<SetThreadInfoFn>(GetProcAddress(k32, "SetThreadInformation"))
                   : nullptr;
    }();
    if (!setInfo) return;
    THREAD_POWER_THROTTLING_STATE state{};
    state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    (void)setInfo(GetCurrentThread(), ThreadPowerThrottling,
                  &state, static_cast<DWORD>(sizeof(state)));
}

}

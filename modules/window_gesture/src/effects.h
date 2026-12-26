// Purpose: Track only injected downs and compensate incomplete batches
// Entry: src/effects.h
// Layer: L4 window_gesture
// Thread: UI-Thread
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#pragma once
#include "input.h"
#include "guard.h"

namespace coop::window_gesture {
using Sender=UINT (WINAPI*)(UINT,LPINPUT,int);
struct Injector {
    Sender send=SendInput;
    ExitGuard* observer{};
    Source source=Source::Injection;
    bool sync() noexcept { return !observer || observer->publish(pendingMask(outstanding.data(),n),source); }
    std::array<INPUT,10> outstanding{};
    UINT n{};
    bool reset() noexcept;
    bool perform(Action,DWORD physicallyDown) noexcept;
};
struct HeldKeys {
    platform_win::HeldKeyLedger ledger;
    KeyMask pending{};
    bool sync(const Filter&,ExitGuard*) noexcept;
    bool drain(Filter&,ExitGuard*,Sender send=SendInput) noexcept;
};
bool windowAction(HWND,Op) noexcept;
int brightness(HMONITOR,bool up) noexcept;
int volume(DWORD pid,bool up) noexcept;
}

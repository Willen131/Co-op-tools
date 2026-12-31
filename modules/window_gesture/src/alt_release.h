// Purpose: Post a single delayed notification to a gesture window
// Entry: GestureWake::arm, consume and cancel
// Layer: L4 window_gesture
// Thread: UI owns state, pool callback only posts a ticket
// Ownership: one outstanding wake per instance, drained before HWND teardown
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <bit>

namespace coop::window_gesture {
template<UINT Message>
class GestureWake {
    PTP_TIMER timer{};
    HWND receiver{};
    WPARAM ticket{};

    static void CALLBACK notify(PTP_CALLBACK_INSTANCE,void* context,PTP_TIMER) noexcept {
        auto& pending=*static_cast<GestureWake*>(context);
        if(!PostMessageW(pending.receiver,message,pending.ticket,0))
            OutputDebugStringW(L"CoopTools: gesture notification failed\n");
    }
public:
    static constexpr UINT message=Message;
    GestureWake()=default;
    GestureWake(const GestureWake&)=delete;
    GestureWake& operator=(const GestureWake&)=delete;
    ~GestureWake() {cancel();}

    void cancel() noexcept {
        if(!timer) return;
        SetThreadpoolTimer(timer,nullptr,0,0);
        WaitForThreadpoolTimerCallbacks(timer,TRUE);
        CloseThreadpoolTimer(timer);
        timer=nullptr;
    }
    bool arm(HWND ui,DWORD delayMs) noexcept {
        cancel();
        if(!ui || !delayMs) return false;
        // A cancelled callback may already have posted to the UI queue.
        static thread_local WPARAM sequence{};
        ticket=++sequence;
        receiver=ui;
        timer=CreateThreadpoolTimer(notify,this,nullptr);
        if(!timer) return false;
        // Relative time in 100 ns units. Zero period means one wake per arm.
        auto due=std::bit_cast<FILETIME>(-10000LL * delayMs);
        SetThreadpoolTimer(timer,&due,0,0);
        return true;
    }
    bool consume(WPARAM received) noexcept {
        if(!timer || received!=ticket) return false;
        cancel();
        return true;
    }
};
struct AltRelease : GestureWake<WM_APP+30> {
    bool arm(HWND ui) noexcept {return GestureWake::arm(ui,10);}
};
using SwitchWake=GestureWake<WM_APP+36>;
using VerifyWake=GestureWake<WM_APP+37>;
using FadeWake=GestureWake<WM_APP+38>;
using CornerWake=GestureWake<WM_APP+39>;
} // namespace coop::window_gesture

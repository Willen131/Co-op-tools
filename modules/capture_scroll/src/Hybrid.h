// Purpose: Adaptive wheel pacing and manual takeover for hybrid scroll capture.
// Entry: Hybrid::observe.
// Thread: Host UI observes pointer input, capture worker schedules frames.
// Ownership: Module instance.
// Layer: L4 capture_scroll, Win32 and C++20.
// Failure: propagate errors at the module boundary.
#pragma once
#include "Stitch.h"
#include <algorithm>
#include <atomic>
#include <string_view>
namespace coop::capture_scroll {
struct Hybrid {
    static bool physicalWheel(RECT region,const MSLLHOOKSTRUCT& event) noexcept {
        return !(event.flags&LLMHF_INJECTED) && PtInRect(&region,event.pt);
    }
    static bool physicalDragHit(RECT region,HWND toolbarWindow,const MSLLHOOKSTRUCT& event) noexcept {
        if((event.flags&LLMHF_INJECTED) || IsRectEmpty(&region)) return false;
        RECT expanded{region.left-8,region.top-8,region.right+56,region.bottom+56};
        if(!PtInRect(&expanded,event.pt)) return false;
        RECT bar{};
        return !toolbarWindow || !GetWindowRect(toolbarWindow,&bar) || !PtInRect(&bar,event.pt);
    }
    int notches=1;
    int quiet{};
    bool issued{},started{};
    ULONGLONG hold{};
    enum class Decision { Observe, Wheel, Pause };
    Decision observe(Match m,int height,ULONGLONG now) {
        const bool response=issued;
        issued=false;
        if(m.motion==Motion::Limit || m.motion==Motion::Uncertain ||
           m.motion==Motion::Backward || m.motion==Motion::Error) {
            quiet=0;
            return Decision::Pause;
        }
        if(m.motion==Motion::Added) {
            quiet=0;
            if(!response && started) hold=now+900;
            if(response && m.delta>0) {
                const int body=height-m.top-m.bottom;
                notches=std::clamp(int(0.38*body*notches/m.delta+0.5),1,5);
            }
            started=true;
        } else if(response && ++quiet>=3) {
            quiet=0;
            return Decision::Pause;
        }
        return !response && now>=hold?Decision::Wheel:Decision::Observe;
    }
};

// The worker may have only one wheel message outstanding. Start the response
// window after the UI dispatches it, even when the UI pump was stalled.
class WheelDelivery {
    static constexpr ULONGLONG pending=~ULONGLONG{};
    std::atomic<ULONGLONG> ready{};
public:
    void reset() noexcept {ready=0;}
    void posted() noexcept {ready=pending;}
    void dispatched(ULONGLONG now) noexcept {ready=now+260;}
    DWORD wait(ULONGLONG now) const noexcept {
        const auto due=ready.load();
        if(due==pending) return 150;
        return due>now?static_cast<DWORD>(due-now):0;
    }
};

// Only critical memory pressure suspends sampling. Pause stops wheel injection.
class CaptureControl {
    enum class Mode { Manual, Automatic, Suspended };
    std::atomic<Mode> mode{Mode::Manual};
    std::atomic<bool> pointerDragging{};
    DWORD lastDragWake{}; // Hook thread only. DWORD subtraction handles tick wrap.
public:
    bool automatic() const noexcept {return mode.load()==Mode::Automatic;}
    bool suspended() const noexcept {return mode.load()==Mode::Suspended;}
    void suspend() noexcept {
        mode=Mode::Suspended;
        releasePointer();
    }
    void releasePointer() noexcept {pointerDragging=false;}
    void setAutomatic(bool enabled) noexcept {
        mode=enabled && !pointerDragging.load()?Mode::Automatic:Mode::Manual;
    }
    void begin(std::string_view arg) noexcept {
        releasePointer();
        setAutomatic(arg=="auto");
    }
    bool stopAutomatic() noexcept {
        auto expected=Mode::Automatic;
        return mode.compare_exchange_strong(expected,Mode::Manual);
    }
    bool onMouse(WPARAM message,RECT capture,HWND toolbar,const MSLLHOOKSTRUCT& event) noexcept {
        if((event.flags&LLMHF_INJECTED) || suspended()) return false;
        switch(message) {
        case WM_MOUSEWHEEL:
            if(!Hybrid::physicalWheel(capture,event)) return false;
            break;
        case WM_LBUTTONDOWN:
            if(!Hybrid::physicalDragHit(capture,toolbar,event)) return false;
            pointerDragging=true;
            lastDragWake=event.time;
            break;
        case WM_MOUSEMOVE:
            if(!pointerDragging.load() || event.time-lastDragWake<45) return false;
            lastDragWake=event.time;
            break;
        case WM_LBUTTONUP:
            if(!pointerDragging.exchange(false)) return false;
            break;
        default: return false;
        }
        stopAutomatic();
        return true;
    }
    DWORD manualInterval(DWORD previous,Motion motion,bool input) const noexcept {
        if(input || pointerDragging.load() || motion==Motion::Added || motion==Motion::Backward ||
           motion==Motion::Uncertain) return 75;
        return std::min<DWORD>(previous*2,600);
    }
};
}

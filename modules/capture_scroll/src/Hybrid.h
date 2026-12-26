// Purpose: Adaptive wheel pacing and manual takeover for hybrid scroll capture.
// Entry: Hybrid::observe.
// Thread: Capture worker.
// Ownership: Module instance.
// Dependencies: Win32, C++20.
// Failure: propagate errors at the module boundary.
#pragma once
#include "Stitch.h"
#include <algorithm>
namespace coop::capture_scroll {
struct Hybrid {
    static bool physicalWheel(RECT region,const MSLLHOOKSTRUCT& event) noexcept {
        return !(event.flags&LLMHF_INJECTED) && PtInRect(&region,event.pt);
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
}

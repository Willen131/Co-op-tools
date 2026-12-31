// Purpose: Owner-thread location event subscription for the gesture pump
// Entry: LocationWatch::updateTarget, accepts and clear
// Layer: L4 window_gesture
// Thread: dedicated hook pump (subscribe and unhook on the same thread)
// Ownership: domain private
// License: GPL-3.0
#pragma once
#include <windows.h>

namespace coop::window_gesture {
inline HWINEVENTHOOK subscribeLocation(DWORD thread,WINEVENTPROC callback) noexcept {
    return SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE,EVENT_OBJECT_LOCATIONCHANGE,nullptr,
                           callback,0,thread,WINEVENT_OUTOFCONTEXT);
}
inline void unsubscribeLocation(HWINEVENTHOOK hook) noexcept { (void)UnhookWinEvent(hook); }

class LocationWatch {
    HWND front_{};
    HWINEVENTHOOK hook_{};
    DWORD thread_{};
public:
    template<class Install,class Remove>
    bool updateTarget(HWND front,DWORD thread,Install install,Remove remove) noexcept {
        if(!front || !thread) {
            clear(remove);
            return !front;
        }
        front_=front; // Same thread can own multiple foreground windows.
        if(hook_ && thread_==thread) return true;

        // Keep accepting current-window changes across rebinding. Scope the
        // subscription itself; callback filtering alone still wakes the pump.
        auto next=install(thread);
        if(!next) {
            // Windows can reject a scoped hook. Retain a working global
            // fallback or acquire one before retiring the old subscription.
            if(hook_ && !thread_) return true;
            next=install(0);
            if(!next) {
                clear(remove);
                return false; // Caller must bypass gestures until a later foreground event.
            }
            thread=0;
        }
        const auto prior=hook_;
        hook_=next;
        thread_=thread;
        if(prior) remove(prior);
        return true;
    }
    bool accepts(HWINEVENTHOOK hook,HWND window,LONG object) const noexcept {
        return hook && hook==hook_ && window && window==front_ && object==OBJID_WINDOW;
    }
    template<class Remove>
    void clear(Remove remove) noexcept {
        const auto prior=hook_;
        hook_=nullptr;
        thread_=0;
        front_=nullptr;
        if(prior) remove(prior);
    }
};
}

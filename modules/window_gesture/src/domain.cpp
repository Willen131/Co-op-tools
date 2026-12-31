// Purpose: Six command endpoints, hook pump and lifecycle
// Entry: src/domain.cpp
// Layer: L4 window_gesture
// Thread: UI-Thread and dedicated hook pump
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#include "../register.h"
#include <coop/PhysicalInput.h>
#include "alt_release.h"
#include "effects.h"
#include "layout.h"
#include "location_watch.h"
#include <wtsapi32.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

namespace coop::window_gesture {
static std::atomic<SuperPanelLauncher> panelLauncher{};
void SetSuperPanelLauncher(SuperPanelLauncher fn) noexcept { panelLauncher.store(fn); }
namespace {
constexpr UINT deliver=WM_APP+27;
constexpr UINT flush=WM_APP+28;
constexpr UINT dragging=WM_APP+29;
constexpr UINT drainKeys=WM_APP+32;
constexpr UINT trimHooks=WM_APP+36;
constexpr UINT lostFocus=WM_APP+33;
constexpr UINT cornerChange=WM_APP+35;
int screenCorner(POINT p,RECT& bounds) noexcept {
    if(!PtInRect(&bounds,p)) {
        MONITORINFO info{sizeof(info)};
        if(!GetMonitorInfoW(MonitorFromPoint(p,MONITOR_DEFAULTTONULL),&info)) return -1;
        bounds=info.rcMonitor;
    }
    const bool left=p.x<bounds.left+3,top=p.y<bounds.top+3;
    if((!left && p.x<bounds.right-3) || (!top && p.y<bounds.bottom-3)) return -1;
    const LONG x=left?bounds.left-1:bounds.right,y=top?bounds.top-1:bounds.bottom;
    if(MonitorFromPoint({x,p.y},MONITOR_DEFAULTTONULL) || MonitorFromPoint({p.x,y},MONITOR_DEFAULTTONULL) ||
       MonitorFromPoint({x,y},MONITOR_DEFAULTTONULL)) return -1;
    return (left?0:1)+(top?0:2);
}
bool down(int vk) noexcept {return (GetAsyncKeyState(vk)&0x8000)!=0;}
DWORD modifiers() noexcept {
    return (down(VK_CONTROL)?MOD_CONTROL:0)|(down(VK_SHIFT)?MOD_SHIFT:0)|
           (down(VK_MENU)?MOD_ALT:0)|((down(VK_LWIN)||down(VK_RWIN))?MOD_WIN:0);
}
Scope scopeOf(HWND w) noexcept {
    DWORD pid{};
    if(!w || !GetWindowThreadProcessId(w,&pid) || pid==GetCurrentProcessId()) return {true};
    wchar_t name[2048]{},cls[128]{};
    GetClassNameW(w,cls,128);
    std::wstring_view type(cls);
    if(type==L"Progman" || type==L"WorkerW" || type==L"Shell_TrayWnd" || type==L"#32768" ||
       type==L"Shell_SecondaryTrayWnd" || type.starts_with(L"CoopTools.") || nativeSwitcher(type)) return {true};
    auto h=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!h) return {true};
    DWORD size=2048;
    BOOL known=QueryFullProcessImageNameW(h,0,name,&size);
    CloseHandle(h);
    if(!known) return {true};
    RECT r{};
    MONITORINFO mi{sizeof(mi)};
    if(!GetWindowRect(w,&r) || !GetMonitorInfoW(MonitorFromWindow(w,MONITOR_DEFAULTTONEAREST),&mi)) return {true};
    auto m=mi.rcMonitor;
    bool full=!IsZoomed(w) && r.left<=m.left && r.top<=m.top && r.right>=m.right && r.bottom>=m.bottom;
    std::wstring_view path(name);
    const auto app=path.substr(path.find_last_of(L"\\/")+1);
    const bool productivity=type.starts_with(L"Chrome_WidgetWin_") || type.starts_with(L"Qt") ||
        type==L"CASCADIA_HOSTING_WINDOW_CLASS" || !_wcsicmp(app.data(),L"Code.exe") ||
        !_wcsicmp(app.data(),L"WindowsTerminal.exe") || !_wcsicmp(app.data(),L"chrome.exe") ||
        !_wcsicmp(app.data(),L"msedge.exe") || !_wcsicmp(app.data(),L"electron.exe");
    auto s=classify(app,full && !productivity);
    s.dpi=GetDpiForWindow(w);
    if(!s.dpi) s.dpi=96;
    s.monitor=m;
    return s;
}

// L1 start() always calls the next hook. Use its SPSC queue with synchronous
// producers so a decision can suppress the original before the callback returns.
// Queue records carry action, reset generation, modifiers, key, point and HWND.
struct Pump {
    platform_win::HookBus queue;
    std::thread worker;
    std::atomic<DWORD> generation{};
    std::atomic<bool> inDrag{};
    std::atomic<bool> paused{};
    HWND receiver{},foreground{};
    RECT foregroundBounds{};
    LocationWatch location;
    std::atomic<DWORD> tid{};
    DWORD epoch{},lastTrail{};
    std::atomic<unsigned> modes{};
    foundation::UniqueHandle stopEvent{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    static constexpr DWORD holdMs=380;
    DWORD holdStart{};
    bool armedHold{}, swallowRelease{};
    POINT origin{};
    double radius{};
    bool stationary(POINT p) const noexcept {
        const double dx=double(p.x)-origin.x,dy=double(p.y)-origin.y;
        return dx*dx+dy*dy<radius*radius;
    }
    DWORD holdWait() noexcept {
        if(!armedHold) return INFINITE;
        const DWORD elapsed=GetTickCount()-holdStart;
        if(elapsed<holdMs) return holdMs-elapsed;
        armedHold=false;
        POINT p{};
        if(!(modes&(Keys|Switch)) && (GetAsyncKeyState(VK_ESCAPE)&0x8001)) {
            filter.cancelled=true;
            (void)enqueue({Op::TrailEnd},{});
            return INFINITE;
        }
        if(epoch==generation && !paused && !inDrag && !scope.bypass && foreground==GetForegroundWindow() &&
           GetCursorPos(&p) && stationary(p) && !down(VK_ESCAPE) && panelLauncher.load()) {
            filter.cancelled=true;
            swallowRelease=true;
            (void)enqueue({Op::Panel},{WM_RBUTTONDOWN,GetTickCount(),0,0,0,0,p,0});
        }
        return INFINITE;
    }
    std::atomic<bool> ready{};
    std::atomic<bool> stopRequested{};
    DWORD foregroundPid{};
    SRWLOCK recentLock=SRWLOCK_INIT;
    Recent history;
    void remember(HWND w,DWORD timestamp) noexcept {
        DWORD pid{};
        if(!w || !GetWindowThreadProcessId(w,&pid) || pid==GetCurrentProcessId()) return;
        wchar_t cls[128]{};
        if(!GetClassNameW(w,cls,128) || nativeSwitcher(cls)) return;
        const auto now=GetTickCount64();
        const auto elapsed=static_cast<DWORD>(now)-timestamp;
        AcquireSRWLockExclusive(&recentLock);
        history.record(w,pid,now-elapsed);
        ReleaseSRWLockExclusive(&recentLock);
    }
    Recent recent() noexcept {
        AcquireSRWLockShared(&recentLock);
        auto copy=history;
        ReleaseSRWLockShared(&recentLock);
        return copy;
    }
    Filter filter;
    RECT cornerMonitor{};
    int corner=-1;
    std::atomic<bool> corners{};
    ExitGuard& observer;
    HeldKeys held;
    Injector menuMask;
    struct DrainTicket {
        foundation::UniqueHandle event{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    };
    std::mutex drainMutex;
    std::shared_ptr<DrainTicket> pendingDrain;
    std::atomic<bool> drained{true};
    bool draining{};
    explicit Pump(ExitGuard& guard):observer(guard),menuMask{SendInput,&guard,Source::Menu} {}
    void completePendingDrain() noexcept {
        std::shared_ptr<DrainTicket> ticket;
        {
            std::lock_guard lock(drainMutex);
            ticket=std::move(pendingDrain);
        }
        if(ticket && ticket->event) SetEvent(ticket->event.get());
    }
    bool drain() noexcept {
        draining=true;
        armedHold=false;
        corner=-1;
        bool menu=menuMask.reset();
        drained=held.drain(filter,&observer) && menu;
        epoch=generation.load();
        draining=false;
        return drained;
    }
    bool reset() noexcept {
        generation.fetch_add(1);
        if(!worker.joinable()) return drain();
        // Drain on the owning thread with bounded wait and shared_ptr ticket ownership (zero handle UAF).
        std::shared_ptr<DrainTicket> ticket;
        try { ticket=std::make_shared<DrainTicket>(); } catch(...) { stop(); return false; }
        if(!ticket->event) { stop(); return false; }
        {
            std::lock_guard lock(drainMutex);
            pendingDrain=ticket;
        }
        const DWORD workerTid=tid.load(std::memory_order_acquire);
        if(!workerTid || !PostThreadMessageW(workerTid,drainKeys,0,0)) {
            completePendingDrain();
            stop();
            return false;
        }
        HANDLE waits[2]{ticket->event.get(),worker.native_handle()};
        const DWORD waitCount=waits[1]?2u:1u;
        const DWORD waitResult=WaitForMultipleObjects(waitCount,waits,FALSE,300);
        if(waitResult==WAIT_OBJECT_0) return drained.load();
        if(waitResult==WAIT_OBJECT_0+1) {
            completePendingDrain();
            stop();
            return drain();
        }
        if(waits[1]) (void)CancelSynchronousIo(waits[1]);
        return false;
    }
    Scope scope{true};
    inline static thread_local Pump* active=nullptr;

    bool refresh(HWND w,bool rebind=true) noexcept {
        const bool watching=!rebind || location.updateTarget(w,w?GetWindowThreadProcessId(w,nullptr):0,
            [](DWORD thread) noexcept {return subscribeLocation(thread,foregroundEvent);},unsubscribeLocation);
        if(foreground && foreground!=w && !draining) {
            generation.fetch_add(1);
            drain();
            PostMessageW(receiver,lostFocus,0,0);
        }
        foreground=w;
        foregroundPid=0;
        if(w) GetWindowThreadProcessId(w,&foregroundPid);
        scope=watching?scopeOf(w):Scope{true};
        if (!watching || !w || !GetWindowRect(w,&foregroundBounds)) SetRectEmpty(&foregroundBounds);
        return watching;
    }
    static void CALLBACK foregroundEvent(HWINEVENTHOOK hook,DWORD event,HWND w,LONG object,LONG,DWORD,DWORD time) noexcept {
        if(!active) return;
        if(event==EVENT_SYSTEM_FOREGROUND) {
            active->remember(w,time);
            active->refresh(GetForegroundWindow());
        } else if(event==EVENT_OBJECT_LOCATIONCHANGE && active->location.accepts(hook,w,object)) {
            const auto front=GetForegroundWindow();
            active->refresh(front,front!=active->foreground);
        }
    }
    bool enqueue(Action a,const InputEvent& e) noexcept {
        if(queue.publish({static_cast<DWORD>(a.op),epoch,a.mods,a.key,foregroundPid,e.time,e.point,
                          reinterpret_cast<ULONG_PTR>(foreground)}) && PostMessageW(receiver,deliver,0,0))
            return true;
        generation.fetch_add(1);
        drain();
        PostMessageW(receiver,flush,0,0);
        return false;
    }
    bool route(InputEvent e) noexcept {
        if(draining || (e.flags&((e.message>=WM_KEYFIRST && e.message<=WM_KEYLAST)?
                LLKHF_INJECTED:LLMHF_INJECTED))) return false;
        if(generation.load()!=epoch) drain();
        if(e.message==WM_RBUTTONUP && swallowRelease) {
            swallowRelease=false;
            if(filter.trigger==WM_RBUTTONDOWN) filter.trigger=0;
            return true;
        }
        if(e.message==WM_RBUTTONDOWN) swallowRelease=false;
        if(paused.load()) return false;
        auto s=scope;
        s.dragging=inDrag.load();
        if(e.message!=WM_MOUSEMOVE) {
            DWORD pid{};
            if(foreground!=GetForegroundWindow() || !GetWindowThreadProcessId(foreground,&pid) ||
                pid!=foregroundPid) s.bypass=true;
        }
        if(!s.dragging && (e.message==WM_RBUTTONDOWN || e.message==WM_MBUTTONDOWN) &&
           !PtInRect(&foregroundBounds,e.point)) s.bypass=true;
        if(e.message==WM_MOUSEWHEEL) {
            if(s.dragging) filter.shift=down(VK_SHIFT);
            MONITORINFO info{sizeof(info)};
            if(GetMonitorInfoW(MonitorFromPoint(e.point,MONITOR_DEFAULTTONEAREST),&info)) s.monitor=info.rcMonitor;
        }
        if(corners && (modes&Mouse) && e.message==WM_MOUSEMOVE) {
            auto prior=cornerMonitor;
            int hit=s.bypass || s.dragging || filter.trigger || filter.left?-1:screenCorner(e.point,cornerMonitor);
            if(hit!=corner || !EqualRect(&prior,&cornerMonitor)) {
                corner=hit;
                PostMessageW(receiver,cornerChange,static_cast<WPARAM>(hit+1),reinterpret_cast<LPARAM>(foreground));
            }
        }
        if(!(modes&(Keys|Switch))) {
            if(!filter.trigger && (e.message==WM_RBUTTONDOWN || e.message==WM_MBUTTONDOWN))
                (void)GetAsyncKeyState(VK_ESCAPE);
            else if(filter.trigger && (e.message==WM_MOUSEMOVE || e.message==WM_RBUTTONUP || e.message==WM_MBUTTONUP) &&
                    (down(VK_ESCAPE) || (GetAsyncKeyState(VK_ESCAPE)&0x0001)))
                filter.cancelled=true;
        }
        const bool wasStroke=filter.trigger!=0 && !filter.chord && !filter.cancelled;
        if(armedHold && (e.message==WM_MOUSEMOVE || e.message==WM_RBUTTONUP) && !stationary(e.point))
            armedHold=false;
        const bool releasedHold=armedHold && e.message==WM_RBUTTONUP && e.time-holdStart>=holdMs;
        auto result=filter.feed(e,s,modes);
        if(e.message==WM_RBUTTONUP && down(VK_ESCAPE) && result.action.op==Op::Replay)
            result.action={};
        if(releasedHold && result.action.op==Op::Replay && panelLauncher.load()) result.action={Op::Panel};
        if(filter.trigger!=WM_RBUTTONDOWN || filter.cancelled || filter.chord || filter.path || s.dragging)
            armedHold=false;
        else if(e.message==WM_RBUTTONDOWN && result.eat && panelLauncher.load()) {
            armedHold=true;
            origin=e.point;
            holdStart=e.time;
            radius=8.0*(s.dpi?s.dpi:96u)/96.0;
        }
        // Windows otherwise interprets the intercepted chord as a bare Alt tap.
        // VK 0xE8 is unassigned. Its paired injected edges bypass this filter.
        if(result.maskAltMenu && !menuMask.perform(tap(0xE8),0)) {
            filter.switching=filter.tab=false;
            return false; // let the native switcher handle the complete chord
        }
        if(e.message>=WM_KEYFIRST && e.message<=WM_KEYLAST && result.eat &&
           !held.sync(filter,&observer)) {
            drain();
            return false;
        }
        auto a=result.action;
        const bool drawing=filter.trigger!=0 && !filter.chord && !filter.cancelled;
        if(wasStroke && !drawing && a.op!=Op::Stroke && !enqueue({Op::TrailEnd},e)) return false;
        if(!a && drawing && (!wasStroke || (e.message==WM_MOUSEMOVE && e.time-lastTrail>=9))) {
            lastTrail=e.time;
            a={Op::Trail,filter.path,filter.trigger};
        }
        if(a && !enqueue(a,e)) return false;
        return result.eat;
    }
    static LRESULT CALLBACK mouse(int n,WPARAM msg,LPARAM lp) noexcept {
        if(n==HC_ACTION && active) {
            auto& e=*reinterpret_cast<MSLLHOOKSTRUCT*>(lp);
            if(physical_input::mouse(physical_input::Consumer::Gesture,e,msg) &&
               active->route({static_cast<DWORD>(msg),e.time,e.flags&~DWORD(LLMHF_INJECTED),0,0,e.mouseData,e.pt,e.dwExtraInfo})) return 1;
        }
        return CallNextHookEx(nullptr,n,msg,lp);
    }
    static LRESULT CALLBACK keyboard(int n,WPARAM msg,LPARAM lp) noexcept {
        if(n==HC_ACTION && active) {
            auto& e=*reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
            if(physical_input::keyboard(physical_input::Consumer::Gesture,e) &&
               active->route({static_cast<DWORD>(msg),e.time,e.flags&~DWORD(LLKHF_INJECTED),e.vkCode,e.scanCode,0,{},e.dwExtraInfo})) return 1;
        }
        return CallNextHookEx(nullptr,n,msg,lp);
    }
    void run(std::shared_ptr<DrainTicket> startSignal) noexcept {
        active=this;
        MSG m{};
        PeekMessageW(&m,nullptr,0,0,PM_NOREMOVE);
        // Publish tid with seq_cst after queue creation so stop() and run() cannot both miss each other.
        tid.store(GetCurrentThreadId(),std::memory_order_seq_cst);
        if(stopRequested.load(std::memory_order_seq_cst)) {
            ready.store(false,std::memory_order_release);
            if(startSignal && startSignal->event) SetEvent(startSignal->event.get());
            completePendingDrain();
            tid.store(0,std::memory_order_release);
            active=nullptr;
            return;
        }
        auto fg=SetWinEventHook(EVENT_SYSTEM_FOREGROUND,EVENT_SYSTEM_FOREGROUND,nullptr,foregroundEvent,0,0,WINEVENT_OUTOFCONTEXT);
        const bool watching=refresh(GetForegroundWindow());
        remember(foreground,GetTickCount());
        auto module=GetModuleHandleW(nullptr);
        const bool needKey=(modes&(Keys|Switch))!=0;
        const bool needMouse=(modes&(Mouse|Snap|Switch))!=0;
        auto k=needKey?SetWindowsHookExW(WH_KEYBOARD_LL,keyboard,module,0):nullptr;
        auto p=needMouse?SetWindowsHookExW(WH_MOUSE_LL,mouse,module,0):nullptr;
        const bool ok=fg && watching && (!needKey||k) && (!needMouse||p) &&
            !stopRequested.load(std::memory_order_acquire);
        ready.store(ok,std::memory_order_release);
        if(startSignal && startSignal->event) SetEvent(startSignal->event.get());
        HANDLE wake=stopEvent.get();
        while(ok && !stopRequested.load(std::memory_order_acquire)) {
            // Peek also dispatches sent low-level hooks. Recompute the hold deadline
            // after dispatch even when no posted message was returned.
            const bool got=PeekMessageW(&m,nullptr,0,0,PM_REMOVE)!=FALSE;
            if(stopRequested.load() || (got && m.message==WM_QUIT)) break;
            if(got && !m.hwnd && (m.message==drainKeys || m.message==trimHooks)) {
                if(m.message==drainKeys || epoch!=generation) drain();
                if(k && !(modes&(Keys|Switch))) { UnhookWindowsHookEx(k); k=nullptr; }
                if(p && !(modes&(Mouse|Switch|Snap))) { UnhookWindowsHookEx(p); p=nullptr; }
                if(m.message==drainKeys) completePendingDrain();
            } else if(got) DispatchMessageW(&m);
            const DWORD wait=holdWait();
            if(!got && MsgWaitForMultipleObjectsEx(1,&wake,wait,QS_ALLINPUT,MWMO_INPUTAVAILABLE)==WAIT_FAILED)
                break;
        }
        drain();
        completePendingDrain();
        if(p) UnhookWindowsHookEx(p);
        if(k) UnhookWindowsHookEx(k);
        if(fg) UnhookWinEvent(fg);
        location.clear(unsubscribeLocation);
        tid.store(0,std::memory_order_release);
        active=nullptr;
    }
    void stop() noexcept {
        stopRequested.store(true,std::memory_order_seq_cst);
        if(worker.joinable()) {
            if(stopEvent) SetEvent(stopEvent.get());
            worker.join();
        }
        tid.store(0,std::memory_order_release);
        ready.store(false,std::memory_order_release);
        modes=0;
        foreground=nullptr;
        generation.fetch_add(1);
    }
    bool start(HWND ui,unsigned wanted) noexcept {
        if(wanted==modes) return true;
        if(wanted && !(wanted&~modes.load()) && worker.joinable()) {
            // Revoke queued actions immediately. The worker can coalesce successive
            // removals and the final stop drains once even if it overtakes this post.
            modes=wanted;
            generation.fetch_add(1);
            const DWORD workerTid=tid.load();
            if(workerTid && PostThreadMessageW(workerTid,trimHooks,0,0)) return true;
            return reset();
        }
        stop();
        if(!wanted) return true;
        if(!stopEvent || !ResetEvent(stopEvent.get())) return false;
        if(wanted&(Keys|Switch)) {
            if(!observer.prepare()) return false;
            // Validate startup availability without holding an empty crash
            // watcher until the separate host-wide memory trim. A pending
            // source mask keeps its watcher; the next real injection re-arms.
            // Wait briefly for the idle child to finish exiting so cold tray
            // startup exposes a strictly host-only Job before accepting IPC.
            (void)observer.retireIfIdle(500);
        }
        epoch=generation.load();
        std::shared_ptr<DrainTicket> signal;
        try { signal=std::make_shared<DrainTicket>(); } catch(...) { return false; }
        if(!signal->event) return false;
        modes=wanted;
        receiver=ui;
        ready.store(false,std::memory_order_release);
        stopRequested.store(false,std::memory_order_release);
        tid.store(0,std::memory_order_release);
        try {worker=std::thread([this,signal]{run(signal);});}
        catch(...) {modes=0; return false;}
        HANDLE waits[2]{signal->event.get(),worker.native_handle()};
        const DWORD waitCount=waits[1]?2u:1u;
        (void)WaitForMultipleObjects(waitCount,waits,FALSE,1500);
        const bool started=ready.load(std::memory_order_acquire);
        if(!started) stop();
        return started;
    }
    ~Pump() {stop();}
};

std::filesystem::path storage(char slot) {
    wchar_t exe[32768]{};
    auto len=GetModuleFileNameW(nullptr,exe,32768);
    if(!len || len>=32768) return {};
    auto dir=std::filesystem::path(exe).parent_path();
    if(std::filesystem::exists(dir/L"portable.flag")) dir/=L"data";
    else {
        wchar_t appdata[MAX_PATH]{};
        if(FAILED(SHGetFolderPathW(nullptr,CSIDL_APPDATA,nullptr,0,appdata))) return {};
        dir=std::filesystem::path(appdata)/L"CoopTools";
    }
    return dir/L"workspaces"/(std::string("slot-")+slot+".cws");
}
unsigned bit(ToolId id) {
    if(id==ToolId::MouseGesture) return Mouse;
    if(id==ToolId::KeyboardRemap) return Keys;
    if(id==ToolId::AltTab) return Switch;
    return 0;
}
struct Domain {
    CommandBus& bus;
    HWND ui{};
    ExitGuard observer;
    Pump pump{observer};
    Injector inject{SendInput,&observer};
    Overlay overlay;
    AltRelease release;
    SwitchWake switchWake;
    VerifyWake verifyWake;
    CornerWake cornerWake;
    InputEvent pendingAccept{};
    Workspace spaces;
    std::array<std::string,4> hotCorners;
    int armed=-1;
    HWND cornerTarget{};
    std::vector<std::pair<DWORD,std::string>> bindings;
    HWINEVENTHOOK moves{},locations{};
    inline static thread_local Domain* snap=nullptr;
    HWINEVENTHOOK workspaceMoves{},workspaceCloses{};
    inline static thread_local Domain* restoring=nullptr;
    std::jthread lights;
    std::atomic<bool> changing{};
    bool suspended{},locked{};
    explicit Domain(CommandBus& b):bus(b){}
    ~Domain() {
        release.cancel();
        switchWake.cancel();
        cancelWorkspace();
        cornerWake.cancel();
        inject.reset();
        pump.stop();
        (void)observer.retireIfIdle(200);
        unhook();
        if(lights.joinable()) lights.join();
        if(ui) {
            WTSUnRegisterSessionNotification(ui);
            DestroyWindow(ui);
        }
    }
    bool reset() noexcept {
        const bool injected=inject.reset();
        const bool released=pump.reset();
        pump.inDrag=false;
        overlay.trailEnd();
        overlay.cancel();
        cancelWorkspace();
        release.cancel();
        switchWake.cancel();
        cornerWake.cancel();
        return released && injected;
    }
    void power(bool sleep) noexcept {
        suspended=sleep;
        pump.paused=true;
        reset();
        pump.paused=suspended||locked;
    }
    void unhook() noexcept {
        if(locations) {UnhookWinEvent(locations); locations=nullptr;}
        if(moves) {UnhookWinEvent(moves); moves=nullptr; snap=nullptr;}
        if(overlay.moving) overlay.cancel();
        pump.inDrag=false;
    }
    void cancelWorkspace() noexcept {
        if(restoring==this) restoring=nullptr;
        if(workspaceMoves) {UnhookWinEvent(workspaceMoves); workspaceMoves=nullptr;}
        if(workspaceCloses) {UnhookWinEvent(workspaceCloses); workspaceCloses=nullptr;}
        verifyWake.cancel();
        spaces.cancel();
    }
    static void CALLBACK workspaceEvent(HWINEVENTHOOK hook,DWORD event,HWND w,LONG object,LONG child,DWORD,DWORD) noexcept {
        auto d=restoring;
        if(!d || !w) return;
        const bool moving=hook==d->workspaceMoves && event==EVENT_SYSTEM_MOVESIZESTART;
        if(!moving && (hook!=d->workspaceCloses || event!=EVENT_OBJECT_DESTROY ||
                       object!=OBJID_WINDOW || child!=CHILDID_SELF)) return;
        if(d->spaces.abandon(w,moving)) d->cancelWorkspace();
    }
    bool watchWorkspace() noexcept {
        if(restoring) return false;
        // Independent of SnapZones and its foreground, style and bypass filters.
        workspaceMoves=SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART,EVENT_SYSTEM_MOVESIZESTART,
            nullptr,workspaceEvent,0,0,WINEVENT_OUTOFCONTEXT);
        workspaceCloses=SetWinEventHook(EVENT_OBJECT_DESTROY,EVENT_OBJECT_DESTROY,
            nullptr,workspaceEvent,0,0,WINEVENT_OUTOFCONTEXT);
        if(!workspaceMoves || !workspaceCloses) {cancelWorkspace(); return false;}
        restoring=this;
        return true;
    }
    bool armWorkspace() noexcept {
        const auto delay=spaces.nextDelay();
        if(delay && verifyWake.arm(ui,delay)) return true;
        cancelWorkspace();
        return !delay;
    }
    static void CALLBACK moveEvent(HWINEVENTHOOK,DWORD event,HWND w,LONG object,LONG,DWORD,DWORD) noexcept {
        if(!snap || !w || snap->pump.paused) return;
        if(event==EVENT_OBJECT_LOCATIONCHANGE) {
            if(object==OBJID_WINDOW && w==snap->overlay.moving && snap->pump.inDrag)
                snap->track();
            return;
        }
        if(event==EVENT_SYSTEM_MOVESIZESTART) {
            if(!snap->overlay.list.empty() || w!=GetForegroundWindow() || scopeOf(w).bypass ||
               !(GetWindowLongPtrW(w,GWL_STYLE)&WS_THICKFRAME)) return;
            (void)GetAsyncKeyState(VK_ESCAPE);
            snap->overlay.moving=w;
            snap->overlay.dragStart={};
            GetWindowRect(w,&snap->overlay.dragStart);
            snap->pump.inDrag=true;
            snap->track();
        } else if(w==snap->overlay.moving) {
            snap->track();
            snap->pump.inDrag=false;
            PostMessageW(snap->ui,dragging,0,0);
        }
    }
    void track() noexcept {
        POINT p{};
        if(GetCursorPos(&p) && overlay.moving==GetForegroundWindow() && IsWindow(overlay.moving) && !down(VK_ESCAPE))
            overlay.drag(p,down(VK_SHIFT),down(VK_CONTROL),down(VK_LWIN)||down(VK_RWIN)||down(VK_MENU));
        else { overlay.cancel(); pump.inDrag=false; }
    }
    bool init() {
        if(ui) return true;
        WNDCLASSW wc{};
        wc.lpfnWndProc=proc;
        wc.lpszClassName=L"CoopTools.Gesture.Router";
        wc.hInstance=GetModuleHandleW(nullptr);
        if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
        ui=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,wc.lpszClassName,L"",WS_POPUP,
            0,0,0,0,nullptr,nullptr,wc.hInstance,this);
        if(ui && !WTSRegisterSessionNotification(ui,NOTIFY_FOR_THIS_SESSION)) {
            DestroyWindow(ui);
            ui=nullptr;
        }
        return ui!=nullptr;
    }
    bool script(std::string_view text,bool execute) {
        Script result;
        if(!sandbox(text,result)) return false;
        if(!execute) return true;
        auto target=GetForegroundWindow();
        if(result.count && (scopeOf(target).bypass || pump.paused)) return false;
        for(size_t i=0;i<result.count;++i) {
            if(GetForegroundWindow()!=target || scopeOf(target).bypass || pump.paused) return false;
            auto a=result.steps[i];
            if(a.op==Op::Text) {
                for(DWORD j=0;j<a.mods;++j)
                    if(GetForegroundWindow()!=target ||
                       !inject.perform({Op::Text,result.text[a.key+j]},0)) return false;
            } else if(a.op==Op::Tap) {
                if(!inject.perform(a,modifiers())) return false;
            } else if(!windowAction(target,a.op)) return false;
        }
        return true;
    }
    static bool percentage(const wchar_t* label,int value) noexcept {
        if(value<0) return false;
        wchar_t text[32]{};
        swprintf_s(text,L"%s  %d%%",label,value);
        (void)ui_d2d::GlobalToastHud().Show(text,{ui_d2d::ToastTone::Accent,650,150,45});
        return true;
    }
    bool perform(InputEvent e,bool afterRelease=false) {
        if(e.time!=pump.generation || pump.paused) return true;
        Action a{static_cast<Op>(e.message),e.vk,e.flags};
        HWND w=reinterpret_cast<HWND>(e.extra);
        if(a.op==Op::TrailEnd) {overlay.trailEnd(true); return true;}
        if(a.op==Op::Trail) {
            if (!a.key && GetAncestor(WindowFromPoint(e.point),GA_ROOT)!=w) {
                pump.generation.fetch_add(1);
                overlay.trailEnd();
                return true;
            }
            overlay.middleStroke=a.mods==WM_MBUTTONDOWN;
            overlay.scriptStroke=!overlay.middleStroke && std::ranges::any_of(bindings,
                [&](const auto& item){return item.first==a.key;});
            overlay.trailPoint(e.point, a.key);
            return true;
        }
        if(a.op==Op::Next || a.op==Op::Prev || a.op==Op::Cancel) release.cancel();
        if(a.op==Op::Cancel || a.op==Op::Accept) switchWake.cancel();
        if(a.op==Op::Cancel) {
            pump.inDrag=false;
            overlay.trailEnd();
            overlay.cancel();
            return true;
        }
        DWORD owner{};
        if(!w || w!=GetForegroundWindow() || !GetWindowThreadProcessId(w,&owner) || owner!=e.scan) {
            overlay.trailEnd();
            if(!overlay.list.empty()) overlay.cancel();
            return false;
        }
        if(a.op==Op::Accept) {
            // The low-level callback runs before the original foreground queue
            // receives Alt-up. Do not transfer focus from inside that callback.
            if(!afterRelease) {
                pendingAccept=e;
                if(release.arm(ui)) return true;
            } else if(!down(VK_MENU)) return overlay.accept();
            overlay.cancel();
            return false;
        }
        if(a.op==Op::Stroke) {
            overlay.middleStroke=false;
            overlay.scriptStroke=std::ranges::any_of(bindings,[&](const auto& item){return item.first==a.key;});
            overlay.trailPoint(e.point,a.key);
            overlay.trailEnd(true);
            for(auto& [path,source]:bindings) if(path==a.key) return script(source,true);
            a=stroke(a.key);
            if(!a) {
                (void)ui_d2d::ShowGlobalToastKey("toast.gesture.unmatched", {ui_d2d::ToastTone::Warning});
                return false;
            }
        }
        if(a.op==Op::Replay) overlay.trailEnd();
        switch(a.op) {
        case Op::Panel:
            overlay.trailEnd();
            if(auto launch=panelLauncher.load(); launch && launch()) return true;
            return GetForegroundWindow()==w && inject.perform({Op::Replay,WM_RBUTTONDOWN},modifiers());
        case Op::PageNext: case Op::PagePrev:
            return overlay.page(a.op==Op::PageNext?1:-1);
        case Op::Layout:
            if(overlay.moving==w && pump.inDrag) {
                overlay.setLayout(overlay.layout+static_cast<int>(a.key));
                track();
            }
            return true;
        case Op::DeleteWindow: return overlay.closeSelected();
        case Op::Next: case Op::Prev: {
            const bool first=overlay.list.empty();
            if(first) overlay.recent=pump.recent();
            if(!overlay.cycle(a.op==Op::Next?1:-1,true)) return false;
            if(!first || !down(VK_MENU)) return true;
            const DWORD elapsed=GetTickCount()-e.mouse_data;
            if(elapsed<120 && switchWake.arm(ui,120-elapsed)) return true;
            return overlay.showChoices();
        }
        case Op::Tap: case Op::Replay: return inject.perform(a,modifiers());
        case Op::Maximize: case Op::Minimize: case Op::Close: case Op::Topmost: case Op::Opacity:
            return windowAction(w,a.op);
        case Op::Light: {
            if(changing.exchange(true)) return false;
            auto monitor=MonitorFromPoint(e.point,MONITOR_DEFAULTTONEAREST);
            try {
                lights=std::jthread([this,monitor,up=a.key!=0] {
                    if(!percentage(L"☀",brightness(monitor,up)))
                        (void)ui_d2d::ShowGlobalToastKey("common.failed", {ui_d2d::ToastTone::Info});
                    changing=false;
                });
            } catch(...) {changing=false; throw;}
            return true;
        }
        case Op::MasterVolume: case Op::AppVolume: {
            auto hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
            const bool master=a.op==Op::MasterVolume;
            int level=volume(master?0:owner,a.key!=0);
            if(SUCCEEDED(hr)) CoUninitialize();
            return percentage(master?L"♫":L"♪",level);
        }
        case Op::Snip: return bus.Dispatch(Summon{ToolId::Snip})==Status::Ok;
        case Op::Translate: return bus.Dispatch(Summon{ToolId::Translate})==Status::Ok;
        default: return false;
        }
    }
    static LRESULT CALLBACK proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) noexcept {
        if(msg==WM_NCCREATE) SetWindowLongPtrW(hwnd,GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto d=reinterpret_cast<Domain*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if(!d) return DefWindowProcW(hwnd,msg,wp,lp);
        try {
            if(msg==deliver || msg==flush) {
                if(msg==flush) d->reset();
                InputEvent e;
                while(d->pump.queue.read(e)) {
                    if(!d->perform(e) && static_cast<Op>(e.message)!=Op::Stroke)
                        (void)ui_d2d::ShowGlobalToastKey("common.failed", {ui_d2d::ToastTone::Warning});
                }
                return 0;
            }
            if(msg==SwitchWake::message) {
                if(d->switchWake.consume(wp) && down(VK_MENU) && !d->pump.paused && !d->overlay.list.empty())
                    d->overlay.showChoices();
                return 0;
            }
            if(msg==cornerChange && wp<=4) {
                d->cornerWake.cancel();
                d->armed=static_cast<int>(wp)-1;
                d->cornerTarget=reinterpret_cast<HWND>(lp);
                if(wp && !d->pump.paused && (d->pump.modes&Mouse) && !d->hotCorners[wp-1].empty())
                    d->cornerWake.arm(hwnd,450);
                return 0;
            }
            if(msg==CornerWake::message) {
                if(!d->cornerWake.consume(wp)) return 0;
                RECT bounds{};
                POINT p{};
                if(d->armed>=0 && (d->pump.modes&Mouse) && !d->pump.paused && !d->pump.inDrag &&
                   GetForegroundWindow()==d->cornerTarget && !modifiers() && !down(VK_LBUTTON) &&
                   !down(VK_RBUTTON) && !down(VK_MBUTTON) && GetCursorPos(&p) && screenCorner(p,bounds)==d->armed)
                    d->script(d->hotCorners[d->armed],true);
                return 0;
            }
            if(msg==lostFocus) {
                d->switchWake.cancel();
                d->cornerWake.cancel();
                d->inject.reset();
                d->overlay.trailEnd();
                d->release.cancel();
                if(!d->overlay.list.empty() || d->overlay.moving) {
                    d->overlay.cancel();
                    d->pump.inDrag=false;
                }
                return 0;
            }
            if(msg==WM_WTSSESSION_CHANGE) {
                if(wp==WTS_SESSION_LOCK || wp==WTS_REMOTE_DISCONNECT || wp==WTS_CONSOLE_DISCONNECT) d->locked=true;
                if(wp==WTS_SESSION_UNLOCK || wp==WTS_REMOTE_CONNECT || wp==WTS_CONSOLE_CONNECT) d->locked=false;
                d->power(d->suspended);
                if((d->pump.modes&Keys) && d->bus.Contains(ToolId::DialogJump))
                    (void)d->bus.Dispatch(Summon{ToolId::DialogJump,"remote_reconcile"});
            }
            if(msg==WM_POWERBROADCAST && (wp==PBT_APMSUSPEND || wp==PBT_APMRESUMEAUTOMATIC || wp==PBT_APMRESUMESUSPEND))
                d->power(wp==PBT_APMSUSPEND);
            if(msg==WM_ENDSESSION && wp) d->reset();
            if(msg==dragging && d->moves && d->overlay.moving && !d->pump.inDrag) {
                if(d->overlay.moving==GetForegroundWindow() && !down(VK_LWIN) && !down(VK_RWIN) &&
                   !down(VK_ESCAPE) && !(GetAsyncKeyState(VK_ESCAPE)&0x0001)) d->overlay.drop();
                else d->overlay.cancel();
            }
            if(msg==AltRelease::message) {
                if(d->release.consume(wp)) d->perform(d->pendingAccept,true);
                return 0;
            }
            if(msg==VerifyWake::message) {
                if(!d->verifyWake.consume(wp)) return 0;
                const auto request=d->spaces.generation;
                bool ok=d->spaces.verify(d->overlay.moving);
                if(request!=d->spaces.generation) return 0;
                if(!d->armWorkspace()) ok=false;
                if(!ok)
                    (void)ui_d2d::ShowGlobalToastKey("common.failed", {ui_d2d::ToastTone::Warning});
                return 0;
            }
        } catch(...) {d->reset();}
        return DefWindowProcW(hwnd,msg,wp,lp);
    }

    void dismiss(ToolId id) noexcept {
        if(auto mask=bit(id)) {
            if(pump.modes&mask) {
                inject.reset();
                pump.start(ui,pump.modes&~mask);
            }
            if(id==ToolId::AltTab) {
                release.cancel();
                switchWake.cancel();
                if(!overlay.list.empty()) overlay.cancel();
            }
            if(id==ToolId::MouseGesture) overlay.trailEnd();
        }
        if(id==ToolId::SnapZones) {
            unhook();
            if(pump.modes&Snap) pump.start(ui,pump.modes&~Snap);
        }
        if(id==ToolId::Workspaces) {
            cancelWorkspace();
        }
        if(id==ToolId::LuaAutomation) {
            bindings.clear();
            pump.corners=false;
            hotCorners={};
        }
        if(id==ToolId::MouseGesture || id==ToolId::LuaAutomation) cornerWake.cancel();
        if(!pump.modes && !overlay.moving) {
            (void)inject.reset();
            (void)observer.retireIfIdle(100);
        }
    }
    Status command(ToolId id,std::string_view p) {
        constexpr auto bad=Status::InvalidArgument,fail=Status::Failed,ok=Status::Ok;
        if(p.find('\0')!=p.npos) return bad;
        if(p=="off") {dismiss(id); return ok;}
        if((id==ToolId::SnapZones || id==ToolId::AltTab) && p.starts_with("theme "))
            return overlay.theme(p.substr(6))?ok:bad;
        if(id==ToolId::KeyboardRemap && p=="reset") return reset()?ok:fail;
        if(id==ToolId::KeyboardRemap && p=="bindings") return capsBindings().empty()?fail:ok;
        if(id==ToolId::KeyboardRemap && (p=="remote_reset" || p=="remote_flush_dry")) {
            if(p=="remote_reset" && !reset()) return fail;
            return bus.Dispatch(Summon{ToolId::DialogJump,p});
        }
        if(auto mask=bit(id); mask && (p=="on" || p.empty() || p=="show")) {
            auto prior=pump.modes.load();
            if(!init()) {
                (void)ui_d2d::ShowGlobalToastKey("toast.hotkey.unavailable", {ui_d2d::ToastTone::Warning});
                return fail;
            }
            if(pump.start(ui,prior|mask)) return ok;
            pump.start(ui,prior);
            (void)ui_d2d::ShowGlobalToastKey("toast.hotkey.unavailable", {ui_d2d::ToastTone::Warning});
            return fail;
        }
        if(id==ToolId::LuaAutomation) {
            if(p.starts_with("check ")) return script(p.substr(6),false)?ok:bad;
            if(p.starts_with("run ")) {
                const bool okRun = script(p.substr(4),true);
                if(!okRun) (void)ui_d2d::ShowGlobalToastKey("common.failed", {ui_d2d::ToastTone::Warning});
                return okRun?ok:fail;
            }
            if(p.starts_with("corner ") && p.size()>10 && p[9]==' ') {
                const auto name=p.substr(7,2),source=p.substr(10);
                int i=0;
                for(auto label:{"TL","TR","BL","BR"}) {
                    if(name==label) {
                        if(source!="off" && !script(source,false)) return bad;
                        if(armed==i) cornerWake.cancel();
                        hotCorners[i]=source=="off"?std::string_view{}:source;
                        pump.corners=std::ranges::any_of(hotCorners,[](auto& v){return !v.empty();});
                        return ok;
                    }
                    ++i;
                }
                return bad;
            }
            if(p.starts_with("bind ")) {
                auto split=p.find(' ',5);
                if(split==p.npos) return bad;
                auto path=code(p.substr(5,split-5));
                auto source=p.substr(split+1);
                if(!path || !script(source,false)) return bad;
                for(auto& b:bindings) if(b.first==path) {b.second=source; return ok;}
                if(bindings.size()>=64) return Status::Busy;
                bindings.emplace_back(path,source);
                return ok;
            }
        }
        if(id==ToolId::AltTab) {
            if(p=="next" || p=="prev" || p=="accept" || p=="cancel") {
                release.cancel();
                switchWake.cancel();
            }
            if(p=="next" || p=="prev") {
                if(overlay.list.empty()) overlay.recent=pump.recent();
                return overlay.cycle(p=="next"?1:-1)?ok:fail;
            }
            if(p=="accept") return overlay.accept()?ok:fail;
            if(p=="cancel") {if(!overlay.list.empty()) overlay.cancel(); return ok;}
        }
        if(id==ToolId::SnapZones) {
            if(p=="on" || p.empty() || p=="show" || p=="halves" || p=="thirds" || p=="wide" || p=="grid") {
                if(!init()) return fail;
                if(snap && snap!=this) return Status::Busy;
                if(!moves) moves=SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART,EVENT_SYSTEM_MOVESIZEEND,nullptr,
                    moveEvent,0,0,WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS);
                if(!locations) locations=SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE,EVENT_OBJECT_LOCATIONCHANGE,nullptr,
                    moveEvent,0,0,WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS);
                auto prior=pump.modes.load();
                if(!moves || !locations || !pump.start(ui,prior|Snap)) {
                    unhook();
                    pump.start(ui,prior);
                    return fail;
                }
                snap=this;
                overlay.setLayout(p=="thirds"?1:p=="wide"?2:p=="grid"?3:0);
                return ok;
            }
            if(p.size()==6 && p.starts_with("snap ") && p[5]>='1' && p[5]<='9') {
                auto w=GetForegroundWindow();
                if(snap && overlay.moving) {
                    (void)ui_d2d::ShowGlobalToastKey("common.busy", {ui_d2d::ToastTone::Info});
                    return Status::Busy;
                }
                if(scopeOf(w).bypass || down(VK_LWIN) || down(VK_RWIN) || !(GetWindowLongPtrW(w,GWL_STYLE)&WS_THICKFRAME)) {
                    (void)ui_d2d::ShowGlobalToastKey("toast.snap.unavailable", {ui_d2d::ToastTone::Info});
                    return Status::Unsupported;
                }
                RECT r=zone(workArea(MonitorFromWindow(w,MONITOR_DEFAULTTONEAREST)),overlay.columns,overlay.rows,p[5]-'1',overlay.wide);
                if(IsRectEmpty(&r)) return bad;
                const bool placed = overlay.snapTo(w,r);
                (void)ui_d2d::ShowGlobalToastKey(
                    placed ? "toast.snap.applied" : "toast.snap.unavailable",
                    {placed ? ui_d2d::ToastTone::Success : ui_d2d::ToastTone::Warning});
                return placed?ok:fail;
            }
        }
        if(id==ToolId::Workspaces) {
            bool launchMissing=p.starts_with("restore ") && p.ends_with(" launch");
            if(launchMissing) p.remove_suffix(7);
            if(!(p.size()==6 && p.starts_with("save ")) && !(p.size()==9 && p.starts_with("restore "))) return bad;
            if(p.back()<'1' || p.back()>'9') return bad;
            if(overlay.moving) {
                (void)ui_d2d::ShowGlobalToastKey("common.busy", {ui_d2d::ToastTone::Info});
                return Status::Busy;
            }
            auto file=storage(p.back());
            if(file.empty()) {
                (void)ui_d2d::ShowGlobalToastKey("common.failed", {ui_d2d::ToastTone::Error});
                return fail;
            }
            if(p.starts_with("save ")) {
                const bool saved = spaces.save(file,candidates());
                (void)ui_d2d::ShowGlobalToastKey(
                    saved ? "toast.workspace.saved" : "common.failed",
                    {saved ? ui_d2d::ToastTone::Success : ui_d2d::ToastTone::Warning});
                return saved?ok:fail;
            }
            if(!init() || !std::filesystem::exists(file)) {
                (void)ui_d2d::ShowGlobalToastKey("toast.workspace.empty", {ui_d2d::ToastTone::Info});
                return fail;
            }
            cancelWorkspace();
            const auto request=spaces.generation;
            auto windows=candidates();
            if(request!=spaces.generation) return fail;
            if(!watchWorkspace()) return fail;
            bool restored=false;
            try {restored=spaces.restore(file,windows,launchMissing);}
            catch(...) {
                if(request+1==spaces.generation) cancelWorkspace();
                throw;
            }
            if(request+1!=spaces.generation) return fail;
            if(!armWorkspace()) {
                (void)ui_d2d::ShowGlobalToastKey("common.failed", {ui_d2d::ToastTone::Warning});
                return fail;
            }
            (void)ui_d2d::ShowGlobalToastKey(
                restored ? "toast.workspace.restored" : "common.failed",
                {restored ? ui_d2d::ToastTone::Success : ui_d2d::ToastTone::Warning});
            return restored?ok:fail;
        }
        return bad;
    }
};
struct Module final: IToolModule {
    std::shared_ptr<Domain> domain;
    ToolId id;
    Module(std::shared_ptr<Domain> d,ToolId tool):domain(std::move(d)),id(tool){}
    Status OnSummon(const Summon& s) noexcept override {
        try {return domain->command(id,s.payload);} catch(...) {return Status::Failed;}
    }
    void OnUnhook() noexcept override {
        domain->unhook();
        domain->pump.stop();
    }
    void OnDismiss() noexcept override {domain->dismiss(id);}
    void OnTrimMemory(TrimLevel level) noexcept override {
        auto& view=domain->overlay;
        if(level==TrimLevel::Critical && view.list.empty()) {
            std::vector<Target>().swap(view.list);
            if(view.trail.empty() && view.trailBitmap) {
                DeleteObject(view.trailBitmap);
                view.trailBitmap=nullptr;
                view.capacityX=view.capacityY=0;
            }
        }
        // Resident hooks alone do not own held keys. The guard checks all source
        // masks under its lock and re-arms before the next guarded input.
        if(!domain->overlay.moving) (void)domain->observer.retireIfIdle(100);
    }
    void OnPowerStateChange(PowerState state) noexcept override {
        if(state==PowerState::Suspend || state==PowerState::Resume) domain->power(state==PowerState::Suspend);
    }
};
}
Status Register(CommandBus& bus) noexcept {
    constexpr ToolId ids[]{ToolId::MouseGesture,ToolId::LuaAutomation,ToolId::KeyboardRemap,
        ToolId::SnapZones,ToolId::Workspaces,ToolId::AltTab};
    size_t count=0;
    Status status=Status::Failed;
    try {
        auto domain=std::make_shared<Domain>(bus);
        for(auto id:ids) {
            status=bus.Register(id,std::make_unique<Module>(domain,id));
            if(status!=Status::Ok) break;
            ++count;
        }
    } catch(...) {status=Status::Failed;}
    if(status!=Status::Ok) while(count) (void)bus.Unregister(ids[--count]);
    return status;
}
} // namespace coop::window_gesture

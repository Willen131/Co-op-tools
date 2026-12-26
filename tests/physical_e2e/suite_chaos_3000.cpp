// Purpose: exercise real hotkeys, PID-authenticated search IPC and dismissal.
// Entry: suite_c, only via explicitly opted-in verifier.
// Scope: 3000 timed operations followed by 100 rounds of GPUI verification.
// Thread: foreground controller and a high-resolution one-shot timer.
// Ownership: only close windows owned by the launched shell.
// Failure: no observed effect, excessive delay or growth fails.
#include "chaos_health.h"
#include "suite_b.h"
#include "clipboard_guard.h"
#include <dwmapi.h>
#include <random>
#include <thread>
#include <iostream>

namespace physical::chaos {
void pages(Context&,Monitor&,bool diagnostic=false);
namespace {
using J=nlohmann::json;
using Clock=std::chrono::steady_clock;
HWND timeline(Context& c) {
    for (HWND w=nullptr;(w=FindWindowExW(nullptr,w,L"Zed::Window",nullptr));) {
        if (!first::belongs(w,c.shell_pid) || !IsWindowVisible(w)) continue;
        wchar_t title[256]{};
        GetWindowTextW(w,title,256);
        if (wcsstr(title,L"剪贴板") || wcsstr(title,L"Clipboard")) return w;
    }
    return nullptr;
}
void pace(HANDLE timer,Clock::time_point start,int delay) {
    auto due=start+std::chrono::milliseconds(delay);
    auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(due-Clock::now()).count();
    if (ns<=0) return;
    LARGE_INTEGER interval{};
    interval.QuadPart=-std::max<long long>(1,ns/100);
    require(SetWaitableTimer(timer,&interval,0,nullptr,nullptr,FALSE)!=FALSE,"burst timer setup");
    // SW_HIDE hands activation back to the fixture asynchronously. Dispatch
    // its activation messages while waiting for the original absolute deadline.
    for(;;) {
        auto ready=MsgWaitForMultipleObjectsEx(1,&timer,1000,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        if(ready==WAIT_OBJECT_0) return;
        require(ready==WAIT_OBJECT_0+1,"burst timing");
        pump(0);
    }
}
bool burst(Context& c,Monitor& watch) {
    auto timer=take(CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS));
    std::mt19937 generator(std::random_device{}());
    // Leave scheduling headroom at both ends. Gate the measured start-to-start
    // intervals including IPC time, retaining all samples for p99 and maximum.
    std::uniform_int_distribution<int> delay(12,18);
    const auto expected=utf8((c.release/L"CoopTools.exe").native());
    // Exercise the combined path: opening the drawer starts its own IPC
    // and renderer work, which a standalone search never initializes.
    for(int i=0;i<3;++i) {
        require(!timeline(c) && GetForegroundWindow()==c.target && clipboard::unchanged() &&
                chord({VK_MENU,'V'}),"drawer warmup");
        HWND drawer{};
        require(first::until(1500,[&]{return (drawer=timeline(c))!=nullptr;}),"drawer warmup show");
        auto rows=first::search(c,{{"op","files"},{"query","CoopTools.exe"},{"limit",200}});
        require(rows.is_array() && std::any_of(rows.begin(),rows.end(),[&](const J& row){
            auto path=row.value("path","");return path==expected || path=="\\\\?\\"+expected;
        }),"search warmup failed");
        first::close_window(drawer,c.shell_pid);
        require(!IsWindowVisible(drawer) && input_desktop() && clipboard::unchanged(),"drawer warmup close");
        pump(100);
        if(!GetForegroundWindow()) SetForegroundWindow(c.target);
        require(first::until(500,[&]{return GetForegroundWindow()==c.target;}),"drawer warmup focus");
    }
    unsigned sent{}, shown{}, hidden{}, hits{}, missed{};
    J times=J::array();
    std::vector<double> searches;
    searches.reserve(1000);
    auto last=Clock::now();
    HWND pending{};
    Sample baseline{};
    HandleTypes initialTypes,finalTypes;
    // A system-handle table lookup can itself exceed the dispatch budget.
    // Capture the same 600th-operation sample off the timing thread.
    std::exception_ptr sample_error;
    std::jthread sampler;
    for (int i=0;i<3000;++i) {
        if (i) pace(timer.get(),last,delay(generator));
        auto now=Clock::now();
        if (i) {
            auto ms=std::chrono::duration<double,std::milli>(now-last).count();
            missed+=ms<5 || ms>30;
            times.push_back(ms);
        }
        last=now;
        require(input_desktop(),"burst desktop changed");
        require(clipboard::unchanged(),"burst clipboard changed");
        if(i%3==0 && pending) {
            while(IsWindowVisible(pending) && Clock::now()-now<std::chrono::milliseconds(8)) {
                pump(0);
                SwitchToThread();
            }
        }
        auto fg=GetForegroundWindow();
        if(!fg && pending && !IsWindowVisible(pending)) {
            // There is no Explorer on this desktop. Only reclaim an empty
            // foreground after our own observed close; never displace a peer.
            require(first::belongs(pending,c.shell_pid) && first::belongs(c.target,GetCurrentProcessId()) &&
                IsWindowVisible(c.target) && !GetForegroundWindow(),"burst close owner changed");
            SetForegroundWindow(c.target);
            pump(0);
            fg=GetForegroundWindow();
        }
        if(!fg || (fg!=c.target && !first::belongs(fg,c.host_pid) && !first::belongs(fg,c.shell_pid))) {
            std::cerr<<"burst op="<<i+1<<" shown="<<shown<<" hidden="<<hidden<<std::endl;
            throw std::runtime_error(fg?"burst foreign foreground":"burst foreground empty");
        }
        // Observe each close before the same resident HWND can be shown
        // again. Any wait is inside the original start-to-start interval.
        auto w=timeline(c);
        if(i%3==2 && !w) {
            while(!w && Clock::now()-now<std::chrono::milliseconds(8)) {
                pump(0);
                SwitchToThread();
                w=timeline(c);
            }
        }
        if (pending && !IsWindowVisible(pending)) { ++hidden; pending=nullptr; }
        if (i%3==1) {
            const auto start=Clock::now();
            auto rows=first::search(c,{{"op","files"},{"query","CoopTools.exe"},{"limit",200}});
            searches.push_back(std::chrono::duration<double,std::milli>(Clock::now()-start).count());
            require(rows.is_array(),"search request failed");
            for (auto& row:rows) {
                auto path=row.value("path","");
                if (path==expected || path=="\\\\?\\"+expected) { ++hits; break; }
            }
        } else if (i%3==2) {
            require(w && !pending,"drawer show missing");
            require(first::belongs(w,c.shell_pid) && PostMessageW(w,WM_CLOSE,0,0),"timeline close");
            if (w!=pending) ++shown;
            pending=w;
        } else {
            require(!pending,"Alt+V previous close pending");
            require(!w,"Alt+V drawer still visible");
            require(clipboard::unchanged(),"Alt+V clipboard changed");
            require(GetForegroundWindow()==c.target,"Alt+V foreground not restored");
            require(chord({VK_MENU,'V'}),"Alt+V dispatch");
            ++sent;
        }
        pump(0);
        if (i==599) sampler=std::jthread([&]{
            try { baseline=handle_sample(c.host_pid,c.shell_pid,&initialTypes); }
            catch(...) { sample_error=std::current_exception(); }
        });
    }
    sampler.join();
    if(sample_error) std::rethrow_exception(sample_error);
    pump(250);
    if (auto w=timeline(c)) first::close_window(w,c.shell_pid);
    pump(350);
    // The last close may be acknowledged after operation 3000.
    if (pending && !IsWindowVisible(pending)) ++hidden;
    watch.health(c);
    auto after=handle_sample(c.host_pid,c.shell_pid,&finalTypes);
    auto sorted=times.get<std::vector<double>>();
    std::sort(sorted.begin(),sorted.end());
    const auto p99=sorted.at((99*sorted.size()+99)/100-1);
    bool ok=sent==1000 && shown==1000 && hidden==1000 && hits==1000 && !timeline(c) &&
        sorted.size()==2999 && sorted.front()>=5 && p99<=30 && sorted.back()<=50;
    for (size_t i=0;i<after.size();++i) ok&=after[i]<=baseline[i];
    std::cerr<<"burst pass="<<ok<<" hits="<<hits<<" shown="<<shown<<" hidden="<<hidden
             <<" outside="<<missed<<" baseline="<<J(baseline)<<" after="<<J(after)<<std::endl;
    c.record("C.burst",ok,J{{"operations",3000},{"alt_v",sent},{"search_hits",hits},
        {"timeline_shown",shown},{"timeline_hidden",hidden},{"outside_5_30_ms",missed},
        {"baseline",baseline},{"after",after},{"initial_types",initialTypes},{"final_types",finalTypes},
        {"search_ms",searches},{"interval_ms",times},{"p99_ms",p99},{"max_ms",sorted.back()}}.dump());
    return ok;
}
}
}

namespace physical {
void suite_pages(Context& c) {
    require(clipboard::unchanged() && input_desktop(),"unsafe page session");
    // Session::start returns when the shell process exists. The first
    // health snapshot also requires the hidden warm home HWND to be ready.
    require(first::until(10000,[&]{
        return first::belongs(FindWindowW(L"Zed::Window",L"Co-op Tools"),c.shell_pid);
    }),"warm GPUI window unavailable");
    pump(800);
    ShowWindow(c.target,SW_HIDE);
    chaos::Monitor watch;
    watch.health(c);
    chaos::pages(c,watch);
    c.record("pages.health",watch.checks==101+chaos::warmMinutes && !watch.listeners && clipboard::unchanged(),
        nlohmann::json{{"health_checks",watch.checks},{"warmup_checks",chaos::warmMinutes},{"job_pids",watch.ids},
            {"endpoint_hits",watch.listeners},{"rounds",100},{"pages",5600}}.dump());
}
void suite_c(Context& c,bool diagnostic) {
    chaos::Monitor watch;
    require(clipboard::unchanged() && input_desktop(),"unsafe chaos session");
    first::Fixtures fixtures{c};
    first::await_search(fixtures,true);
    SetForegroundWindow(c.target);
    pump(100);
    auto home=FindWindowW(L"Zed::Window",L"Co-op Tools");
    require(first::belongs(home,c.shell_pid),"invalid initial home");
    const bool wasHidden=!IsWindowVisible(home);
    // The first visible Home creates renderer resources that standby retains.
    // Exercise that same public open/close cycle before comparing hidden states.
    if(wasHidden) {
        auto host=FindWindowW(L"CoopTools.Host.v1",nullptr);
        require(first::belongs(host,c.host_pid) && PostMessageW(host,WM_APP+11,0,0) &&
            first::until(5000,[&]{return IsWindowVisible(home) && GetForegroundWindow()==home;}),"home warmup");
        pump(1000);
        require(first::belongs(home,c.shell_pid) && GetForegroundWindow()==home && SUCCEEDED(DwmFlush()) &&
            PostMessageW(home,WM_CLOSE,0,0) && first::until(3000,[&]{return !IsWindowVisible(home);}),"home warm standby");
        SetForegroundWindow(c.target);
        pump(500);
    }
    require(first::until(500,[&]{return GetForegroundWindow()==c.target && IsWindowVisible(c.target);}),
            "burst initial fixture focus");
    watch.health(c);
    auto before=watch.counts;
    std::exception_ptr probe_error;
    chaos::Monitor during=watch;
    std::jthread observer([&](std::stop_token stop) {
        try {
            while (!stop.stop_requested()) {
                during.health(c);
                Sleep(250);
            }
        } catch (...) { probe_error=std::current_exception(); }
    });
    bool ok=chaos::burst(c,watch);
    observer.request_stop();
    observer.join();
    if (probe_error) std::rethrow_exception(probe_error);
    c.record("C.burst.health",during.checks>1 && !during.listeners,
        nlohmann::json{{"additional_checks",during.checks-1},{"endpoint_hits",during.listeners}}.dump());
    ok&=during.checks>1 && !during.listeners;
    ShowWindow(c.target,SW_HIDE);
    chaos::pages(c,watch,diagnostic);
    if(diagnostic) return;
    for (auto& e:c.events) if (e.id.starts_with("C.pages.")) ok&=e.pass;
    // Compare the same visibility and restore the foreground test fixture.
    // Keep the independent visible-page 20/100 measurements unchanged.
    if (wasHidden) {
        require(first::belongs(home,c.shell_pid) && PostMessageW(home,WM_CLOSE,0,0) &&
                first::until(3000,[&]{return !IsWindowVisible(home);}),"home standby");
    }
    ShowWindow(c.target,SW_SHOW);
    SetForegroundWindow(c.target);
    pump(500);
    watch.health(c);
    for (auto [pid,count]:before) ok&=watch.counts.at(pid)<=count;
    c.record("C",ok && !watch.listeners && watch.checks==103+chaos::warmMinutes && clipboard::unchanged(),
        nlohmann::json{{"health_checks",watch.checks},{"warmup_checks",chaos::warmMinutes},{"job_pids",watch.ids},{"endpoint_hits",watch.listeners},
            {"initial_handles",before},{"final_handles",watch.counts},{"rounds",100},{"pages",5600}}.dump());
}
}

// Purpose: Exercise the real Alt-up wake and cancellation on a private HWND
// Entry: wmain, standalone C++20 test linked with user32
// Layer: L4 window_gesture
// Thread: UI message queue and the production threadpool callback
// Ownership: portable test process, no hooks or foreground changes
// License: GPL-3.0
#include "../src/alt_release.h"
#include <cstdio>
#include <filesystem>
#include <stdexcept>

using coop::window_gesture::AltRelease;
#define CHECK(expr) do { if(!(expr)) { std::printf("FAIL line %d: %s\n",__LINE__,#expr); return 1; } } while(false)

namespace {
bool receive(HWND ui,MSG& msg,DWORD timeout,UINT expected=AltRelease::message) {
    const auto deadline=GetTickCount64()+timeout;
    for(;;) {
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            if(msg.hwnd==ui && msg.message==expected) return true;
            DispatchMessageW(&msg);
        }
        const auto now=GetTickCount64();
        if(now>=deadline) return false;
        const auto result=MsgWaitForMultipleObjectsEx(0,nullptr,static_cast<DWORD>(deadline-now),
                                                       QS_POSTMESSAGE,MWMO_INPUTAVAILABLE);
        if(result==WAIT_TIMEOUT) return false;
        if(result!=WAIT_OBJECT_0) throw std::runtime_error("message wait failed");
    }
}
template<class Wake>
bool singleWake(HWND ui) {
    MSG first{},second{};
    Wake wake;
    if(wake.arm(ui,0) || !wake.arm(ui,16) || !receive(ui,first,2000,Wake::message))
        return false;
    if(receive(ui,second,70,Wake::message)) return false;
    return wake.arm(ui,1) && !wake.consume(first.wParam) &&
           receive(ui,second,2000,Wake::message) && wake.consume(second.wParam);
}
}

int wmain() {
    wchar_t exe[32768]{};
    CHECK(GetModuleFileNameW(nullptr,exe,32768));
    CHECK(std::filesystem::exists(std::filesystem::path(exe).parent_path()/L"portable.flag"));
    auto ui=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
    CHECK(ui && !IsWindowVisible(ui));
    CHECK(singleWake<coop::window_gesture::SwitchWake>(ui));
    CHECK(singleWake<coop::window_gesture::VerifyWake>(ui));
    CHECK(singleWake<coop::window_gesture::FadeWake>(ui));
    CHECK(singleWake<coop::window_gesture::CornerWake>(ui));
    MSG first{},second{};
    AltRelease release;
    CHECK(!release.arm(nullptr));
    CHECK(release.arm(ui) && receive(ui,first,2000));
    // Hold off consuming the notification to expose a periodic implementation.
    CHECK(!receive(ui,second,100));
    CHECK(release.consume(first.wParam) && !release.consume(first.wParam));

    CHECK(release.arm(ui) && receive(ui,first,2000));
    CHECK(release.arm(ui) && !release.consume(first.wParam));
    CHECK(receive(ui,second,2000) && release.consume(second.wParam));
    CHECK(release.arm(ui) && receive(ui,first,2000));
    release.cancel();
    CHECK(!release.consume(first.wParam));
    {
        AltRelease pending;
        CHECK(pending.arm(ui));
    }
    CHECK(DestroyWindow(ui));
    std::puts("PASS: one Alt-up wake, stale ticket rejected, cancel and teardown");
}

// Purpose: Isolated Win32 regression tests with owned HWND fixtures and brief F23/F24 injection
// Entry: tests.cpp
// Layer: L4 window_gesture
// Thread: Test process
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#include "register.h"
#include "src/layout.h"
#include "src/effects.h"
#include "src/location_watch.h"
#include <cstdio>
#include <wtsapi32.h>
#include <mutex>
#include <algorithm>
#include <chrono>
#include <coop/KernelIpc.hpp>
#include <fstream>
#include <cstdlib>
#include <new>
#include <thread>
#include <atomic>

using namespace coop;
using namespace coop::window_gesture;
namespace {
size_t allocations{};
}
void* operator new(size_t size) {
    ++allocations;
    if(auto p=std::malloc(size?size:1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept {std::free(p);}
void operator delete(void* p,size_t) noexcept {std::free(p);}

namespace {
#define CHECK(c) do { if(!(c)){std::fprintf(stderr,"failed line %d: %s\n",__LINE__,#c);std::exit(1);} } while(false)
// Exercise the production subscription state machine without touching the desktop.
// The fake replaces only SetWinEventHook/UnhookWinEvent, including rejected installs.
void locationWatch() {
    LocationWatch watch;
    unsigned attempts=0,removed=0,serial=0,sequence=0,lastInstall=0,lastRemove=0;
    DWORD lastThread=0;
    bool rejectScoped=false,rejectGlobal=false;
    HWINEVENTHOOK installed{},released{};
    auto subscribe=[&](DWORD thread) noexcept -> HWINEVENTHOOK {
        ++attempts;
        lastInstall=++sequence;
        lastThread=thread;
        if(thread?rejectScoped:rejectGlobal) return nullptr;
        installed=reinterpret_cast<HWINEVENTHOOK>(static_cast<ULONG_PTR>(++serial));
        return installed;
    };
    auto unsubscribe=[&](HWINEVENTHOOK hook) noexcept {++removed; released=hook; lastRemove=++sequence;};
    auto updateTarget=[&](HWND window,DWORD tid){return watch.updateTarget(window,tid,subscribe,unsubscribe);};
    const auto a=reinterpret_cast<HWND>(ULONG_PTR{101});
    const auto b=reinterpret_cast<HWND>(ULONG_PTR{102});
    const auto c=reinterpret_cast<HWND>(ULONG_PTR{103});
    CHECK(updateTarget(a,81) && attempts==1 && lastThread==81 && removed==0);
    const auto first=installed;
    CHECK(watch.accepts(first,a,OBJID_WINDOW) && !watch.accepts(first,b,OBJID_WINDOW));
    CHECK(!watch.accepts(first,a,OBJID_CARET));
    CHECK(updateTarget(b,81) && attempts==1 && removed==0);
    CHECK(!watch.accepts(first,a,OBJID_WINDOW) && watch.accepts(first,b,OBJID_WINDOW));
    CHECK(updateTarget(c,82) && attempts==2 && lastThread==82 && removed==1 && released==first);
    CHECK(lastRemove>lastInstall);
    const auto second=installed;
    CHECK(!watch.accepts(first,c,OBJID_WINDOW) && watch.accepts(second,c,OBJID_WINDOW));

    rejectScoped=true;
    CHECK(updateTarget(a,81) && attempts==4 && lastThread==0 && removed==2 && released==second);
    CHECK(lastRemove>lastInstall);
    const auto fallback=installed;
    CHECK(watch.accepts(fallback,a,OBJID_WINDOW) && !watch.accepts(fallback,c,OBJID_WINDOW));
    CHECK(updateTarget(b,83) && attempts==5 && removed==2 && installed==fallback);
    CHECK(watch.accepts(fallback,b,OBJID_WINDOW) && !watch.accepts(fallback,a,OBJID_WINDOW));
    rejectScoped=false;
    CHECK(updateTarget(c,82) && attempts==6 && lastThread==82 && removed==3 && released==fallback);
    CHECK(lastRemove>lastInstall);
    const auto recovered=installed;
    CHECK(!watch.accepts(fallback,c,OBJID_WINDOW) && watch.accepts(recovered,c,OBJID_WINDOW));

    rejectScoped=rejectGlobal=true;
    CHECK(!updateTarget(a,81) && attempts==8 && removed==4 && released==recovered);
    CHECK(!watch.accepts(recovered,c,OBJID_WINDOW) && !watch.accepts(recovered,a,OBJID_WINDOW));
    rejectScoped=rejectGlobal=false;
    CHECK(updateTarget(a,81) && attempts==9 && lastThread==81);
    auto prior=installed;
    CHECK(updateTarget(nullptr,0) && attempts==9 && removed==5 && released==prior);
    CHECK(!watch.accepts(prior,a,OBJID_WINDOW));
    CHECK(updateTarget(b,81) && attempts==10);
    prior=installed;
    CHECK(!updateTarget(c,0) && attempts==10 && removed==6 && released==prior);
    CHECK(!watch.accepts(prior,b,OBJID_WINDOW));
    CHECK(updateTarget(a,81) && attempts==11);
    prior=installed;
    watch.clear(unsubscribe);
    watch.clear(unsubscribe);
    CHECK(removed==7 && released==prior && !watch.accepts(prior,a,OBJID_WINDOW));
}

// Count raw OS deliveries, not our callback's early returns. Both HWNDs are
// hidden, test-owned, and notify only from their own threads; no input or focus.
struct LocationCapture {
    HWND a{},b{};
    unsigned fromA{},fromB{},accepted{};
    LocationWatch watch;
    inline static thread_local LocationCapture* active{};
    static void CALLBACK receive(HWINEVENTHOOK hook,DWORD event,HWND window,LONG object,LONG child,
                                  DWORD,DWORD) noexcept {
        auto* self=active;
        if(!self || event!=EVENT_OBJECT_LOCATIONCHANGE || object!=OBJID_WINDOW || child!=CHILDID_SELF) return;
        if(window==self->a) ++self->fromA;
        else if(window==self->b) ++self->fromB;
        else return;
        if(self->watch.accepts(hook,window,object)) ++self->accepted;
    }
};
void scopedLocationDelivery() {
    auto hidden=[](){return CreateWindowExW(0,L"Static",L"",WS_POPUP,0,0,1,1,nullptr,nullptr,
                                            GetModuleHandleW(nullptr),nullptr);};
    LocationCapture capture;
    capture.a=hidden();
    CHECK(capture.a);
    foundation::UniqueHandle created{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    foundation::UniqueHandle request{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    foundation::UniqueHandle sent{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    foundation::UniqueHandle done{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    CHECK(created && request && sent && done);
    std::atomic<HWND> peer{};
    std::thread worker([&]{
        const auto w=hidden();
        CHECK(w);
        peer.store(w);
        CHECK(SetEvent(created.get()));
        for(int i=0;i<2;++i) {
            CHECK(WaitForSingleObject(request.get(),5000)==WAIT_OBJECT_0);
            NotifyWinEvent(EVENT_OBJECT_LOCATIONCHANGE,w,OBJID_WINDOW,CHILDID_SELF);
            CHECK(SetEvent(sent.get()));
        }
        CHECK(WaitForSingleObject(done.get(),5000)==WAIT_OBJECT_0);
        CHECK(DestroyWindow(w));
    });
    CHECK(WaitForSingleObject(created.get(),5000)==WAIT_OBJECT_0);
    capture.b=peer.load();
    CHECK(capture.b);
    LocationCapture::active=&capture;
    auto updateTarget=[&](HWND w){return capture.watch.updateTarget(w,GetWindowThreadProcessId(w,nullptr),
        [](DWORD thread) noexcept {return subscribeLocation(thread,LocationCapture::receive);},unsubscribeLocation);};
    auto notifyPeer=[&]{
        CHECK(SetEvent(request.get()));
        CHECK(WaitForSingleObject(sent.get(),5000)==WAIT_OBJECT_0);
    };
    auto waitDelivery=[&](const unsigned& marker) {
        const auto deadline=GetTickCount64()+2500;
        do {
            MSG msg{};
            while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
            if(marker) break;
            const auto now=GetTickCount64();
            CHECK(now<deadline);
            CHECK(MsgWaitForMultipleObjectsEx(0,nullptr,static_cast<DWORD>(deadline-now),
                  QS_ALLINPUT,MWMO_INPUTAVAILABLE)!=WAIT_FAILED);
        } while(!marker);
    };
    CHECK(updateTarget(capture.a));
    notifyPeer();
    NotifyWinEvent(EVENT_OBJECT_LOCATIONCHANGE,capture.a,OBJID_WINDOW,CHILDID_SELF);
    waitDelivery(capture.fromA);
    CHECK(capture.fromB==0 && capture.accepted>0);

    CHECK(updateTarget(capture.b));
    capture.fromA=capture.fromB=capture.accepted=0;
    NotifyWinEvent(EVENT_OBJECT_LOCATIONCHANGE,capture.a,OBJID_WINDOW,CHILDID_SELF);
    notifyPeer();
    waitDelivery(capture.fromB);
    CHECK(capture.fromA==0 && capture.accepted>0);
    capture.watch.clear(unsubscribeLocation);
    LocationCapture::active=nullptr;
    CHECK(SetEvent(done.get()));
    worker.join();
    CHECK(DestroyWindow(capture.a));
}

void gestures() {
    Filter f;
    Scope s;
    s.monitor={-1920,0,0,1080};
    auto event=[&](DWORD msg,LONG x=0,LONG y=0,int delta=0,DWORD ms=0){
        return f.feed({msg,ms,0,0,0,static_cast<DWORD>(delta)<<16,{x,y}},s,Mouse);
    };
    constexpr std::wstring_view names[]{
        L"ACAD.exe",L"zwcad.exe",L"gcad.exe",L"CAXA2026.ExE",L"ugraf.exe",L"sldworks.exe",
        L"cnext.exe",L"xtop.exe",L"inventor.exe",L"fusion360.exe",L"rhino.exe",L"revit.exe",
        L"sketchup.exe",L"microstation.exe",L"mastercam.exe",L"x2.exe",L"lceda-pro.exe",
        L"pcbnew.exe",L"eeschema.exe",L"kicad.exe",L"allegro.exe",L"powerpcb.exe",L"blender.exe",
        L"maya.exe",L"3dsmax.exe",L"Cinema 4D.exe",L"houdini.exe",L"houdinifx.exe",
        L"zbrush.exe",L"unrealeditor.exe",L"ue4editor.exe",L"unity.exe",L"Adobe Substance 3D Painter.exe"
    };
    static_assert(std::size(names)==33);
    for(auto name:names) {
        Scope pro=classify(name,false);
        CHECK(pro.professional && !pro.bypass);
        CHECK(!f.feed({WM_RBUTTONDOWN},pro,Mouse).eat);
        CHECK(!f.feed({WM_RBUTTONUP},pro,Mouse).eat);
        CHECK(f.feed({WM_MBUTTONDOWN},pro,Mouse).eat);
        CHECK(f.feed({WM_MBUTTONUP},pro,Mouse).action.op==Op::Replay);
    }
    CHECK(!professional(L"acad.exe.tmp") && !professional(L"caxa.com"));
    CHECK(nativeSwitcher(L"MultitaskingViewFrame") && nativeSwitcher(L"TaskSwitcherWnd"));
    CHECK(!nativeSwitcher(L"ApplicationFrameWindow"));
    Scope blocked=s;
    blocked.dragging=true;
    CHECK(!f.feed({WM_RBUTTONDOWN},blocked,Mouse).eat);
    CHECK(!f.feed({WM_RBUTTONDOWN},classify(L"other.exe",true),Mouse).eat);
    CHECK(!f.feed({WM_RBUTTONDOWN,0,LLMHF_INJECTED},s,Mouse).eat);
    CHECK(event(WM_RBUTTONDOWN).eat);
    CHECK(event(WM_LBUTTONDOWN).action.key==VK_LEFT);
    CHECK(event(WM_LBUTTONUP).eat);
    CHECK(event(WM_MBUTTONDOWN).action.key=='W');
    CHECK(event(WM_MBUTTONUP).eat);
    CHECK(!event(WM_RBUTTONUP).action);
    CHECK(!event(WM_LBUTTONDOWN).eat);
    CHECK(event(WM_RBUTTONDOWN).action.key==VK_RIGHT);
    CHECK(event(WM_RBUTTONUP).eat);
    CHECK(event(WM_MBUTTONDOWN).action.key=='T');
    CHECK(event(WM_MBUTTONUP).eat);
    event(WM_MOUSEMOVE,6);
    CHECK(!event(WM_RBUTTONDOWN,6).eat);
    CHECK(!event(WM_RBUTTONUP).eat);
    CHECK(!event(WM_LBUTTONUP).eat);
    event(WM_RBUTTONDOWN);
    event(WM_MOUSEMOVE,2,1);
    CHECK(event(WM_RBUTTONUP).action.op==Op::Replay);
    event(WM_RBUTTONDOWN);
    event(WM_MOUSEMOVE,0,35);
    event(WM_MOUSEMOVE,20,55);
    event(WM_MOUSEMOVE,60,55);
    auto result=event(WM_RBUTTONUP);
    CHECK(result.action.op==Op::Stroke && result.action.key==code("DR"));
    CHECK(stroke(result.action.key).key=='W');
    event(WM_RBUTTONDOWN);
    event(WM_MOUSEMOVE,100);
    CHECK(!event(WM_RBUTTONUP,100,0,0,701).action);
    CHECK(event(WM_MOUSEWHEEL,-1920,500,120).action.op==Op::Light);
    CHECK(event(WM_MOUSEWHEEL,-1,500,-120).action.op==Op::AppVolume);
    CHECK(event(WM_MOUSEWHEEL,-20,0,120).action.mods==(MOD_CONTROL|MOD_SHIFT));
    CHECK(!event(WM_MOUSEWHEEL,-20,1079,-60).action);
    auto audio=event(WM_MOUSEWHEEL,-20,1079,-60).action;
    CHECK(audio.op==Op::MasterVolume && !audio.key);
    CHECK(classify(L"AnyDesk.exe",false).bypass && nativeSwitcher(L"NotifyIconOverflowWindow"));
    CHECK(stroke(code("URD")).op==Op::Topmost && stroke(code("ULD")).op==Op::Opacity);
    for(int dx:{74,-74}) {
        event(WM_RBUTTONDOWN);
        event(WM_MOUSEMOVE,0,-96);
        event(WM_MOUSEMOVE,dx,-96);
        event(WM_MOUSEMOVE,dx,0);
        auto turn=event(WM_RBUTTONUP,dx,0);
        CHECK(turn.action.op==Op::Stroke && turn.action.key==code(dx>0?"URD":"ULD"));
    }
    s.dpi=192;
    event(WM_RBUTTONDOWN);
    event(WM_MOUSEMOVE,24);
    CHECK(!f.path);
    event(WM_MOUSEMOVE,40);
    event(WM_MOUSEMOVE,80,20);
    CHECK(event(WM_RBUTTONUP).action.key==code("R"));
    CHECK(!event(WM_MOUSEWHEEL,-20,500,120).eat);
    event(WM_RBUTTONDOWN);
    CHECK(event(WM_MOUSEWHEEL,0,0,120).action.mods==(MOD_CONTROL|MOD_WIN));
    CHECK(!event(WM_RBUTTONUP).action);
}
void keyboard() {
    Filter f;
    auto k=[&](DWORD vk,bool down){return f.feed({static_cast<DWORD>(down?WM_KEYDOWN:WM_KEYUP),0,0,vk},{},Keys|Switch);};
    for(auto [letter,arrow]:{std::pair{'I',VK_UP},std::pair{'J',VK_LEFT},std::pair{'K',VK_DOWN},std::pair{'L',VK_RIGHT}}) {
        CHECK(k(VK_CAPITAL,true).eat);
        CHECK(k(letter,true).action.key==static_cast<DWORD>(arrow));
        CHECK(!k(VK_CAPITAL,false).action);
        auto repeat=k(letter,true);
        CHECK(repeat.eat && !repeat.action);
        CHECK(k(letter,false).eat);
    }
    CHECK(k(VK_CAPITAL,true).eat);
    CHECK(k(VK_CAPITAL,false).action.key==VK_CAPITAL);
    CHECK(!f.feed({WM_KEYDOWN,0,LLKHF_INJECTED,VK_CAPITAL},{},Keys).eat);
    CHECK(!f.feed({WM_KEYDOWN,0,0,VK_CAPITAL},classify(L"mstsc.exe",false),Keys).eat);
    CHECK(!k(VK_LMENU,true).eat && !k(VK_LMENU,false).eat);
    CHECK(!k(VK_LMENU,true).eat && !k('F',true).eat && !k('F',false).eat);
    CHECK(!k(VK_LMENU,false).eat);
    CHECK(!k(VK_LMENU,true).eat);
    auto first=k(VK_TAB,true);
    CHECK(first.eat && first.maskAltMenu && first.action.op==Op::Next && k(VK_TAB,false).eat);
    k(VK_SHIFT,true);
    auto second=k(VK_TAB,true);
    CHECK(second.action.op==Op::Prev && !second.maskAltMenu);
    CHECK(!k(VK_RMENU,true).eat && !k(VK_RMENU,false).action);
    auto release=k(VK_LMENU,false);
    CHECK(!release.eat && release.action.op==Op::Accept && k(VK_TAB,false).eat);
    k(VK_LMENU,true); k(VK_TAB,true);
    CHECK(k(VK_ESCAPE,true).action.op==Op::Cancel);
    CHECK(!k(VK_LMENU,false).action);
    CHECK(k(VK_TAB,false).eat && k(VK_ESCAPE,false).eat);
    k(VK_SHIFT,false);
    // Holding both Shifts and releasing one must preserve Shift state; generic VK_MENU up clears Alt.
    k(VK_LSHIFT,true); k(VK_RSHIFT,true);
    k(VK_LSHIFT,false);
    CHECK(k(VK_RMENU,true).eat==false);
    CHECK(k(VK_TAB,true).action.op==Op::Prev);
    k(VK_RSHIFT,false);
    CHECK(k(VK_TAB,true).action.op==Op::Next);
    auto genericAltUp=k(VK_MENU,false);
    CHECK(!genericAltUp.eat && genericAltUp.action.op==Op::Accept && !f.switching && f.altMask==0);
    f={};
    CHECK(!k('I',true).eat && !k(VK_TAB,true).eat);
}
int sendCalls{};
bool failReset{};
INPUT captured[10]{};
UINT WINAPI fake(UINT n,INPUT* batch,int size) {
    CHECK(size==sizeof(INPUT));
    if(++sendCalls==1) {CHECK(n==6);std::copy_n(batch,n,captured);return 2;}
    CHECK(n==1 && batch[0].ki.dwFlags&KEYEVENTF_KEYUP);
    if(failReset) return 0;
    CHECK(batch[0].ki.wVk==(sendCalls==4?VK_LSHIFT:VK_LCONTROL));
    return 1;
}
void partialSend() {
    Injector guard{fake};
    failReset=true;
    CHECK(!guard.perform(tap('T',MOD_CONTROL|MOD_SHIFT),0) && guard.n==2);
    CHECK(captured[0].ki.wVk==VK_LCONTROL && captured[1].ki.wVk==VK_LSHIFT);
    failReset=false;
    CHECK(guard.reset() && sendCalls==5 && !guard.n);
    CHECK(guard.reset() && sendCalls==5);
}
KeyMask flushed;
UINT WINAPI interrupted(UINT n,INPUT* events,int size) {
    CHECK(size==sizeof(INPUT) && n);
    for(UINT i=0;i<n;i++) {
        CHECK(events[i].type==INPUT_KEYBOARD && (events[i].ki.dwFlags&KEYEVENTF_KEYUP));
        flushed.set(events[i].ki.wVk);
    }
    return n-1;
}
bool isDown(int key) {return (GetAsyncKeyState(key)&0x8000)!=0;}
void liveRelease() {
    Filter f;
    HeldKeys capturedKeys;
    ExitGuard guard;
    CHECK(f.feed({WM_KEYDOWN,0,0,VK_CAPITAL},{},Keys).eat);
    CHECK(f.feed({WM_KEYDOWN,0,0,'I'},{},Keys).eat);
    CHECK(f.feed({WM_KEYDOWN,0,0,'J'},{},Keys).eat);
    CHECK(capturedKeys.sync(f,&guard));
    CHECK(guard.mask.has('I') && guard.mask.has(VK_UP) && guard.mask.has('J') && guard.mask.has(VK_LEFT));
    KeyMask modifiers;
    modifiers.set(VK_LSHIFT);
    CHECK(guard.publish(modifiers) && guard.mask.has(VK_UP) && guard.mask.has(VK_LSHIFT));
    CHECK(!capturedKeys.drain(f,&guard,interrupted));
    CHECK(!f.caps && !f.held['I'] && flushed.has('I') && flushed.has(VK_UP) && flushed.has(VK_CAPITAL));
    CHECK(capturedKeys.ledger.IsHeld('J') && guard.mask.has('J') && guard.mask.has(VK_LSHIFT));
    CHECK(capturedKeys.drain(f,&guard,[](UINT n,INPUT*,int)->UINT{return n;}));
    CHECK(guard.mask==modifiers && guard.publish({}));
    CHECK(!isDown(VK_F23) && !isDown(VK_F24));
    for(bool crash:{false,true}) {
        f.held[VK_F23]=true;
        f.targets[VK_F23]=VK_F24;
        CHECK(capturedKeys.sync(f,&guard));
        INPUT batch[2]{};
        batch[0].type=batch[1].type=INPUT_KEYBOARD;
        batch[0].ki.wVk=VK_F23;
        batch[1].ki.wVk=VK_F24;
        BOOL inputDesktopActive=FALSE;
        DWORD desktopBytes{};
        const BOOL desktopKnown=GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),
            UOI_IO,&inputDesktopActive,sizeof(inputDesktopActive),&desktopBytes);
        DWORD foregroundPid{};
        if(HWND foreground=GetForegroundWindow()) GetWindowThreadProcessId(foreground,&foregroundPid);
        SetLastError(ERROR_SUCCESS);
        UINT sent=SendInput(2,batch,sizeof(INPUT));
        const DWORD sendError=GetLastError();
        for(int i=0;i<100 && !(isDown(VK_F23) && isDown(VK_F24));++i) Sleep(2);
        const bool down23=isDown(VK_F23), down24=isDown(VK_F24);
        bool pressed=down23 && down24;
        bool success=false;
        DWORD waitResult=WAIT_FAILED, status=STILL_ACTIVE;
        BOOL statusKnown=FALSE;
        if(crash) {
            CHECK(CloseHandle(guard.writer));
            guard.writer=nullptr;
            waitResult=WaitForSingleObject(guard.process,5000);
            if(waitResult==WAIT_OBJECT_0) statusKnown=GetExitCodeProcess(guard.process,&status);
            success=waitResult==WAIT_OBJECT_0 && statusKnown && !status;
        } else success=capturedKeys.drain(f,&guard);
        for(int i=0;i<100 && (isDown(VK_F23) || isDown(VK_F24));++i) Sleep(2);
        const bool stuck23=isDown(VK_F23), stuck24=isDown(VK_F24);
        bool stuck=stuck23 || stuck24;
        if(stuck) {
            batch[0].ki.dwFlags=batch[1].ki.dwFlags=KEYEVENTF_KEYUP;
            SendInput(2,batch,sizeof(INPUT));
        }
        if(!(sent==2 && pressed && success && !stuck)) {
            if(crash && !statusKnown && waitResult!=WAIT_OBJECT_0)
                statusKnown=GetExitCodeProcess(guard.process,&status);
            std::fprintf(stderr,"liveRelease mode=%s sent=%u send_error=%lu down_F23=%d down_F24=%d "
                "success=%d stuck_F23=%d stuck_F24=%d wait=%lu exit_known=%d exit_code=%lu "
                "input_desktop_known=%d input_desktop_active=%d foreground_pid=%lu\n",
                crash?"pipe-loss":"in-process",sent,sendError,down23,down24,success,stuck23,stuck24,
                waitResult,statusKnown,status,desktopKnown,inputDesktopActive,foregroundPid);
        }
        CHECK(sent==2 && pressed && success && !stuck);
    }
    std::puts("PASS: real F23/F24 GetAsyncKeyState down then zero after reset and KeyGuard pipe loss");
}
void scripts() {
    Script s;
    CHECK(sandbox("for i=1,4 do coop.action('up') end",s) && s.count==4);
    CHECK(s.steps[0].key==VK_UP);
    CHECK(sandbox("coop.action('topmost') coop.action('opacity') coop.action('maximize') "
        "coop.action('minimize') coop.action('close') coop.action('text','你好') coop.action('shortcut','ctrl+shift+f')",s));
    CHECK(s.count==7 && s.steps[0].op==Op::Topmost && s.steps[4].op==Op::Close && s.used==2);
    CHECK(s.text[1]==L'好' && s.steps[6].key=='F' && s.steps[6].mods==(MOD_CONTROL|MOD_SHIFT));
    CHECK(!sandbox("coop.action('shortcut','win+r')",s));
    CHECK(!sandbox("coop.action('text','x'..'\\0')",s));
    for(auto deny:{"os.execute('')","io.open('')","require('ffi')","load('')","debug.getinfo(1)",
        "coop.action('up') error('stop')","coop.action('shell')","while true do end",
        "for i=1,17 do coop.action('up') end","local s='x' for i=1,24 do s=s..s end",
        "pcall(function() while true do end end)","\x1bLua"}) CHECK(!sandbox(deny,s) && !s.count);
    CHECK(sandbox("assert(package==nil and coroutine==nil and io==nil and os==nil and debug==nil)",s));
}

constexpr auto fixtureFlag=L"COOP_W2_M05_FIXTURE";
int workspaceChild() {
    wchar_t mode[16]{};
    GetEnvironmentVariableW(fixtureFlag,mode,16);
    if(!wcscmp(mode,L"exit")) return 0;
    if(!wcscmp(mode,L"hidden")) {Sleep(750); return 0;}
    if(!wcscmp(mode,L"late")) Sleep(1400);
    auto w=CreateWindowExW(WS_EX_APPWINDOW,L"STATIC",L"M05 workspace fixture",WS_POPUP,
        0,0,50,50,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    if(!w) return 2;
    ShowWindow(w,SW_SHOWNOACTIVATE);
    auto deadline=GetTickCount64()+8000;
    while(IsWindow(w) && GetTickCount64()<deadline) {
        MSG m{};
        while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&m);
        MsgWaitForMultipleObjects(0,nullptr,FALSE,10,QS_ALLINPUT);
    }
    return 0;
}
void checkPosition(HWND w,const RECT& expected) {
    RECT actual{};
    for(int i=0;i<100;++i) {
        CHECK(GetWindowRect(w,&actual));
        if(EqualRect(&actual,&expected)) return;
        Sleep(5);
    }
    CHECK(EqualRect(&actual,&expected));
}
void waitForVerify(HWND receiver,DWORD delay) {
    VerifyWake timer;
    CHECK(timer.arm(receiver,delay));
    MSG m{};
    const auto until=GetTickCount64()+3000;
    while(!PeekMessageW(&m,receiver,VerifyWake::message,VerifyWake::message,PM_REMOVE)) {
        const auto now=GetTickCount64();
        CHECK(now<until);
        CHECK(MsgWaitForMultipleObjects(0,nullptr,FALSE,static_cast<DWORD>(until-now),QS_POSTMESSAGE)==WAIT_OBJECT_0);
    }
    CHECK(timer.consume(m.wParam) && !timer.consume(m.wParam));
}
void workspaceRouter(const std::filesystem::path& dir) {
    CommandBus bus;
    CHECK(Register(bus)==Status::Ok);
    auto work=workArea(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY));
    auto cls=L"GestureWorkspaceTest"+std::to_wstring(GetCurrentProcessId());
    WNDCLASSW wc{};
    wc.lpfnWndProc=DefWindowProcW;
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpszClassName=cls.c_str();
    CHECK(RegisterClassW(&wc));
    auto create=[&](const wchar_t* title,int offset) {
        HWND w=CreateWindowExW(WS_EX_APPWINDOW,cls.c_str(),title,WS_POPUP,
            work.left+offset,work.top+16,120,90,nullptr,nullptr,wc.hInstance,nullptr);
        CHECK(w && !(GetWindowLongPtrW(w,GWL_STYLE)&WS_THICKFRAME));
        ShowWindow(w,SW_SHOWNOACTIVATE);
        return inspect(w);
    };
    auto dragged=create(L"Moved",12),other=create(L"Other",150);
    RECT intended{},original{};
    CHECK(GetWindowRect(dragged.hwnd,&intended) && GetWindowRect(other.hwnd,&original));
    OffsetRect(&intended,50,40);
    auto file=dir/L"data"/L"workspaces"/L"slot-9.cws";
    CHECK(!std::filesystem::exists(file));
    CHECK(Workspace{}.save(file,{dragged,other}));
    auto restore=bus.Dispatch(Summon{ToolId::Workspaces,"restore 9"});
    CHECK(std::filesystem::remove(file));
    CHECK(restore==Status::Ok);
    auto dispatchWake=[] {
        auto deadline=GetTickCount64()+3000;
        for(;;) {
            MSG msg{};
            while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                DispatchMessageW(&msg);
                if(msg.message==VerifyWake::message) return;
            }
            auto now=GetTickCount64();
            CHECK(now<deadline);
            CHECK(MsgWaitForMultipleObjects(0,nullptr,FALSE,static_cast<DWORD>(deadline-now),QS_ALLINPUT)==WAIT_OBJECT_0);
        }
    };
    dispatchWake();
    NotifyWinEvent(EVENT_SYSTEM_MOVESIZESTART,dragged.hwnd,OBJID_WINDOW,CHILDID_SELF);
    CHECK(place(dragged,intended,SW_SHOWNORMAL));
    NotifyWinEvent(EVENT_SYSTEM_MOVESIZEEND,dragged.hwnd,OBJID_WINDOW,CHILDID_SELF);
    CHECK(place(other,intended,SW_SHOWNORMAL));
    dispatchWake();
    RECT actual{};
    CHECK(GetWindowRect(dragged.hwnd,&actual) && EqualRect(&actual,&intended));
    checkPosition(other.hwnd,original);
    CHECK(bus.Dispatch(Summon{ToolId::Workspaces,"off"})==Status::Ok);
    CHECK(DestroyWindow(other.hwnd) && DestroyWindow(dragged.hwnd));
    CHECK(UnregisterClassW(cls.c_str(),wc.hInstance));
    std::puts("PASS: Workspaces alone respects a completed move between router wakes, other window corrected");
}
void missingWindow(Workspace&,const std::filesystem::path&,RECT,HWND,bool closeEarly=false);
void workspaceLaunch(const std::filesystem::path& dir) {
    auto work=workArea(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY));
    auto fixture=[&](const wchar_t* title,int offset) {
        auto w=CreateWindowExW(WS_EX_TOOLWINDOW,L"STATIC",title,WS_POPUP,
            work.left+offset,work.top+12,120,90,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        CHECK(w && !IsWindowVisible(w));
        return inspect(w);
    };
    auto early=fixture(L"Early",10),late=fixture(L"Late",150);
    RECT expected{},moved{};
    CHECK(GetWindowRect(late.hwnd,&expected) && GetWindowRect(early.hwnd,&moved));
    OffsetRect(&moved,50,30);
    Workspace ws;
    auto root=dir/(L"workspace-test-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    CHECK(std::filesystem::create_directory(root));
    auto file=root/L"fixture.cws";
    CHECK(ws.save(file,{early,late}) && DestroyWindow(late.hwnd));
    CHECK(SetEnvironmentVariableW(fixtureFlag,L"late"));
    CHECK(ws.restore(file,{early},true));
    CHECK(SetEnvironmentVariableW(fixtureFlag,nullptr));
    CHECK(ws.pending.size()==2 && ws.pending[1].launched);
    auto pid=ws.pending[1].launched;
    auto process=OpenProcess(SYNCHRONIZE,FALSE,pid);
    CHECK(process);
    auto wake=[&](DWORD delay) {
        CHECK(ws.nextDelay()==delay);
        waitForVerify(early.hwnd,delay);
    };
    wake(350);
    CHECK(ws.verify(nullptr));
    wake(500);
    CHECK(ws.verify(nullptr) && ws.pending.size()==1 && ws.pending.front().launched==pid);
    CHECK(place(early,moved,SW_SHOWNORMAL));
    for(int i=0;i<10 && ws.pending.front().launched;++i) {
        wake(500);
        CHECK(ws.verify(nullptr) && ws.pending.size()==1);
    }
    auto child=ws.pending.front().target;
    CHECK(!ws.pending.front().process);
    CHECK(child.valid() && child.pid==pid);
    checkPosition(child.hwnd,expected);
    for(int i=0;i<2;++i) {
        CHECK(place(child,moved,SW_SHOWNORMAL));
        checkPosition(child.hwnd,moved);
        wake(i==0?350:500);
        CHECK(ws.verify(nullptr));
        checkPosition(child.hwnd,expected);
        checkPosition(early.hwnd,moved);
    }
    CHECK(ws.pending.empty() && ws.nextDelay()==0);
    CHECK(PostMessageW(child.hwnd,WM_CLOSE,0,0));
    CHECK(WaitForSingleObject(process,5000)==WAIT_OBJECT_0 && CloseHandle(process));
    CHECK(ws.save(file,{early}));
    for(auto mode:{L"exit",L"hidden"}) {
        CHECK(SetEnvironmentVariableW(fixtureFlag,mode));
        auto start=GetTickCount64();
        CHECK(ws.restore(file,{},true));
        CHECK(SetEnvironmentVariableW(fixtureFlag,nullptr));
        CHECK(ws.pending.size()==1 && ws.pending.front().process && ws.nextDelay()==500);
        auto& slot=ws.pending.front();
        foundation::UniqueHandle childProcess(OpenProcess(SYNCHRONIZE,FALSE,slot.launched));
        CHECK(childProcess);
        CHECK(slot.deadline>=start+15000 && slot.deadline<=GetTickCount64()+15000);
        if(!wcscmp(mode,L"exit")) {
            CHECK(WaitForSingleObject(slot.process.get(),5000)==WAIT_OBJECT_0);
        } else {
            CHECK(WaitForSingleObject(slot.process.get(),0)==WAIT_TIMEOUT);
            slot.deadline=GetTickCount64(); // Simulate timeout while the child is still alive.
        }
        CHECK(!ws.verify(nullptr) && ws.pending.empty() && !ws.nextDelay());
        CHECK(WaitForSingleObject(childProcess.get(),5000)==WAIT_OBJECT_0);
    }
    CHECK(ws.restore(file,{early}) && place(early,expected,SW_SHOWNORMAL));
    CHECK(ws.verify(early.hwnd) && !ws.nextDelay());
    checkPosition(early.hwnd,expected);
    CHECK(ws.restore(file,{early}) && place(early,expected,SW_SHOWNORMAL));
    ws.cancel();
    CHECK(ws.verify(nullptr) && !ws.nextDelay());
    checkPosition(early.hwnd,expected);
    CHECK(ws.restore(file,{early}) && place(early,expected,SW_SHOWNORMAL));
    ws.pending.front().target.cls=L"MismatchedClass";
    CHECK(!ws.verify(nullptr) && !ws.nextDelay());
    checkPosition(early.hwnd,expected);
    CHECK(ws.restore(file,{early}) && place(early,expected,SW_SHOWNORMAL));
    ws.pending.front().created.dwLowDateTime=1; // PID reused by another process.
    CHECK(!ws.verify(nullptr) && !ws.nextDelay());
    checkPosition(early.hwnd,expected);
    missingWindow(ws,file,moved,early.hwnd);
    missingWindow(ws,file,moved,early.hwnd,true);
    std::ofstream(file,std::ios::binary|std::ios::app).put('!');
    CHECK(!ws.restore(file,{early}) && !ws.nextDelay());
    checkPosition(early.hwnd,expected);
    CHECK(DestroyWindow(early.hwnd));
    CHECK(std::filesystem::remove(file) && std::filesystem::remove(root));
    std::puts("PASS: mixed early and late workspace windows, two drift checks, exit, timeout, drag, cancel, identity");
}
void missingWindow(Workspace& ws,const std::filesystem::path& path,RECT expected,HWND receiver,bool closeEarly) {
    CHECK(!ws.restore(path,{}) && ws.pending.empty());
    CHECK(SetEnvironmentVariableW(fixtureFlag,L"1"));
    bool launched=ws.restore(path,{},true);
    CHECK(SetEnvironmentVariableW(fixtureFlag,nullptr));
    CHECK(launched && ws.pending.size()==1 && ws.pending[0].launched);
    auto pid=ws.pending[0].launched;
    auto process=OpenProcess(SYNCHRONIZE,FALSE,pid);
    CHECK(process);
    Target found;
    const auto deadline=GetTickCount64()+17000;
    while(auto delay=ws.nextDelay()) {
        CHECK(GetTickCount64()<deadline);
        waitForVerify(receiver,delay);
        CHECK(ws.verify(nullptr));
        if(!ws.pending.empty()) found=ws.pending.front().target;
        if(closeEarly && found.hwnd) {
            CHECK(found.valid() && found.pid==pid && !ws.pending.front().process);
            checkPosition(found.hwnd,expected);
            CHECK(PostMessageW(found.hwnd,WM_CLOSE,0,0));
            CHECK(WaitForSingleObject(process,5000)==WAIT_OBJECT_0 && CloseHandle(process));
            CHECK(ws.verify(nullptr) && !ws.nextDelay());
            std::puts("PASS: a matched child closed before recheck retires without failure");
            return;
        }
    }
    CHECK(!closeEarly);
    CHECK(found.valid() && found.pid==pid);
    checkPosition(found.hwnd,expected);
    CHECK(PostMessageW(found.hwnd,WM_CLOSE,0,0));
    CHECK(WaitForSingleObject(process,5000)==WAIT_OBJECT_0);
    CloseHandle(process);
    std::puts("PASS: opt-in workspace relaunch, PID/class matching and actual placement");
}
void layouts(const std::filesystem::path& dir) {
    RECT r{-1921,0,0,1080};
    auto first=zone(r,3,1,0),last=zone(r,3,1,2);
    CHECK(first.left==-1921 && last.right==0 && last.left==zone(r,3,1,1).right);
    CHECK(zone(r,2,2,3).top==540);
    int anchor=-1;
    auto single=snapSelection(r,2,2,{-1700,100},true,anchor,6);
    CHECK(anchor==0 && single.bottom==540);
    auto merged=snapSelection(r,2,2,{-10,1000},true,anchor,6);
    CHECK(EqualRect(&merged,&r));
    auto seam=snapSelection(r,2,1,{-960,100},false,anchor,6);
    CHECK(anchor==-1 && EqualRect(&seam,&r));
    CHECK(!correct(r,1,{-1913,0,0,1080},1,false));
    CHECK(correct(r,1,{-1912,0,0,1080},1,false));
    CHECK(!correct(r,1,{},3,true) && correct(r,3,{},1,false));
    auto work=workArea(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY));
    CHECK(!IsRectEmpty(&work));
    auto w=CreateWindowExW(WS_EX_TOOLWINDOW,L"STATIC",L"Owned test fixture",WS_POPUP,
        work.left+10,work.top+12,120,90,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    CHECK(w && !IsWindowVisible(w));
    auto target=inspect(w);
    CHECK(target.valid());
    RECT expected{};
    CHECK(GetWindowRect(w,&expected));
    Workspace ws;
    auto file=dir/L"data"/L"isolated.cws";
    CHECK(ws.save(file,{target}));
    missingWindow(ws,file,expected,w);
    auto moved=expected;
    OffsetRect(&moved,80,40);
    CHECK(place(target,moved,SW_SHOWNORMAL));
    CHECK(ws.restore(file,{target}));
    RECT actual{};
    CHECK(GetWindowRect(w,&actual) && EqualRect(&actual,&expected));
    for(int i=0;i<2;i++) {
        CHECK(place(target,moved,SW_SHOWNORMAL));
        CHECK(ws.verify(nullptr));
        CHECK(GetWindowRect(w,&actual) && EqualRect(&actual,&expected));
    }
    CHECK(ws.pending.empty() && !IsWindowVisible(w));
    for(int i=0;i<1000;++i) {
        const auto& destination=(i%2)?expected:moved;
        CHECK(place(target,destination,SW_SHOWNORMAL));
        CHECK(GetWindowRect(w,&actual) && EqualRect(&actual,&destination));
    }
    CHECK(ws.restore(file,{target}));
    CHECK(place(target,moved,SW_SHOWNORMAL) && ws.verify(w) && ws.verify(nullptr));
    CHECK(GetWindowRect(w,&actual) && EqualRect(&actual,&moved));
    std::ofstream(file,std::ios::binary|std::ios::app).put('!');
    CHECK(!ws.restore(file,{target}));
    CHECK(GetWindowRect(w,&actual) && EqualRect(&actual,&moved));
    Overlay overlay;
    overlay.setLayout(-1);
    CHECK(overlay.layout==3 && overlay.columns==2 && overlay.rows==2);
    overlay.setLayout(0);
    ShowWindow(w,SW_SHOWNOACTIVATE);
    CHECK(windowAction(w,Op::Topmost));
    CHECK(GetWindowLongPtrW(w,GWL_EXSTYLE)&WS_EX_TOPMOST);
    CHECK(windowAction(w,Op::Topmost) && !(GetWindowLongPtrW(w,GWL_EXSTYLE)&WS_EX_TOPMOST));
    CHECK(windowAction(w,Op::Opacity) && (GetWindowLongPtrW(w,GWL_EXSTYLE)&WS_EX_LAYERED));
    CHECK(windowAction(w,Op::Opacity) && !(GetWindowLongPtrW(w,GWL_EXSTYLE)&WS_EX_LAYERED));
    POINT center{(work.left+work.right)/2,(work.top+work.bottom)/2};
    overlay.trailPoint(center);
    overlay.trailPoint({center.x+48,center.y+12},code("R"));
    RECT trailBounds{};
    CHECK(overlay.trailPanel && GetWindowRect(overlay.trailPanel,&trailBounds));
    CHECK(trailBounds.right-trailBounds.left>48 && trailBounds.bottom-trailBounds.top>12);
    CHECK(trailBounds.right-trailBounds.left<work.right-work.left ||
          trailBounds.bottom-trailBounds.top<work.bottom-work.top);
    overlay.trailEnd(true);
    overlay.fadeStart=GetTickCount()-80;
    overlay.fadeTick();
    CHECK(overlay.trailAlpha>0 && overlay.trailAlpha<255);
    overlay.fadeStart=GetTickCount()-170;
    overlay.fadeTick();
    CHECK(!IsWindowVisible(overlay.trailPanel));
    Filter snap;
    Scope drag;
    drag.dragging=true;
    snap.feed({WM_KEYDOWN,0,0,VK_LSHIFT},drag,Snap);
    for(int j=1;j<=4;++j) {
        InputEvent wheel{WM_MOUSEWHEEL,0,0,0,0,60u<<16};
        CHECK(!snap.feed(wheel,drag,Snap).action);
        auto turn=snap.feed(wheel,drag,Snap);
        CHECK(turn.eat && turn.action.op==Op::Layout && turn.action.key==1);
        overlay.setLayout(overlay.layout+static_cast<int>(turn.action.key));
        CHECK(overlay.layout==j%4);
        RECT cell=zone(work,overlay.columns,overlay.rows,0,overlay.wide);
        auto width=work.right-work.left;
        auto height=work.bottom-work.top;
        CHECK(cell.right-work.left==(j==1?width/3:j==2?width*2/3:width/2));
        CHECK(cell.bottom-work.top==(j==3?height/2:height));
        overlay.moving=w;
        overlay.drag({cell.left+40,cell.top+40},true,false,false);
        CHECK(overlay.visible && EqualRect(&cell,&overlay.preview));
        CHECK(overlay.drop());
        CHECK(GetWindowRect(w,&actual) && EqualRect(&cell,&actual));
    }
    CHECK(snap.feed({WM_RBUTTONDOWN},drag,Snap).action.op==Op::Cancel);
    CHECK(snap.feed({WM_RBUTTONUP},{},Snap).eat);
    CHECK(snap.feed({WM_KEYDOWN,0,0,VK_ESCAPE},drag,Snap).action.op==Op::Cancel);
    CHECK(snap.feed({WM_KEYUP,0,0,VK_ESCAPE},{},Snap).eat);
    ui_d2d::GlobalToastHud().Shutdown();
    if(overlay.panel) {
        overlay.appearanceSub.Reset();
        DestroyWindow(overlay.panel);
        overlay.panel=nullptr;
    }
    auto next=CreateWindowExW(WS_EX_TOOLWINDOW,L"STATIC",L"Alt fixture",WS_POPUP,
        0,0,120,80,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    CHECK(next);
    ShowWindow(next,SW_SHOWNOACTIVATE);
    overlay.list={target,inspect(next)};
    CHECK(overlay.cycle(1,true) && overlay.selected==1 && !overlay.visible && !overlay.panel);
    overlay.panel=w;
    overlay.visible=true;
    overlay.hover({20,12});
    CHECK(overlay.selected==0);
    overlay.hover({20,12+MulDiv(48,static_cast<int>(GetDpiForWindow(w)),96)});
    CHECK(overlay.selected==1);
    overlay.panel=nullptr;
    overlay.visible=false;
    CHECK(overlay.closeSelected() && overlay.list.size()==1);
    MSG close{};
    CHECK(PeekMessageW(&close,next,WM_CLOSE,WM_CLOSE,PM_REMOVE));
    DispatchMessageW(&close);
    CHECK(!IsWindow(next));
    overlay.cancel();
    CHECK(windowAction(w,Op::Minimize));
    MSG msg{};
    for(int i=0;i<100 && !IsIconic(w);++i) {
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
        Sleep(1);
    }
    CHECK(IsIconic(w));
    ShowWindow(w,SW_MAXIMIZE);
    CHECK(IsZoomed(w) && ws.save(file,{target}));
    ShowWindow(w,SW_RESTORE);
    CHECK(ws.restore(file,{target}));
    CHECK(ws.pending.size()==1 && ws.pending[0].target.image==target.image &&
          ws.pending[0].show==SW_SHOWMAXIMIZED);
    for(int phase=0;phase<2;++phase) {
        ShowWindow(w,SW_RESTORE);
        CHECK(ws.verify(nullptr));
        for(int i=0;i<100 && !IsZoomed(w);++i) {
            while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
            Sleep(1);
        }
        CHECK(IsZoomed(w));
    }
    CHECK(ws.pending.empty());
    ShowWindow(w,SW_HIDE);
    std::puts("PASS: HWND topmost, alpha, minimize and four snap layout GetWindowRect checks");
    overlay.list.push_back(target);
    CHECK(DestroyWindow(w) && !target.valid());
    CHECK(!overlay.accept() && !place(target,expected,1));
    CHECK(std::filesystem::remove(file));
}
struct DryRemote final:IToolModule {
    Status OnSummon(const Summon& cmd) noexcept override {
        return cmd.payload=="remote_flush_dry"?Status::Ok:Status::Unsupported;
    }
    void OnDismiss() noexcept override {}
    void OnTrimMemory(TrimLevel) noexcept override {}
    void OnPowerStateChange(PowerState) noexcept override {}
};
// Hold the handle returned by the real CreateProcessW, before startup
// closes the pipe. No snapshots, PID reopens or foreign processes.
ULONGLONG guardProbeBirth(HANDLE process);
struct GuardLaunchWatch {
    std::mutex mutex;
    bool armed{};
    std::filesystem::path expected;
    foundation::UniqueHandle child;
    DWORD pid{};
    ULONGLONG birth{};
} launchWatch;

std::filesystem::path stagedGuard() {
    wchar_t module[32768]{};
    const DWORD n=GetModuleFileNameW(nullptr,module,static_cast<DWORD>(std::size(module)));
    CHECK(n && n<std::size(module));
    return std::filesystem::path(module).parent_path()/L"CoopTools_KeyGuard.exe";
}
bool sameGuardBytes(const std::filesystem::path& left,const std::filesystem::path& right) {
    std::ifstream a(left,std::ios::binary),b(right,std::ios::binary);
    if(!a || !b) return false;
    std::array<char,8192> x{},y{};
    for(;;) {
        a.read(x.data(),x.size()); b.read(y.data(),y.size());
        if(a.bad() || b.bad() || a.gcount()!=b.gcount() ||
           !std::equal(x.begin(),x.begin()+static_cast<ptrdiff_t>(a.gcount()),y.begin())) return false;
        if(a.eof() || b.eof()) return a.eof() && b.eof();
        if(!a || !b) return false;
    }
}
void armGuardWatch() {
    std::lock_guard lock(launchWatch.mutex);
    CHECK(!launchWatch.armed && !launchWatch.child);
    launchWatch.expected=stagedGuard();
    launchWatch.armed=true;
}
enum class GuardImage { exact, mismatch, unknown };
GuardImage inspectGuardImage(HANDLE handle,const wchar_t* expected,wchar_t (&image)[32768],DWORD& error) {
    DWORD size=static_cast<DWORD>(std::size(image));
    if(!QueryFullProcessImageNameW(handle,0,image,&size)) { error=GetLastError(); return GuardImage::unknown; }
    const int cmp=CompareStringOrdinal(image,static_cast<int>(size),expected,-1,TRUE);
    if(!cmp) { error=GetLastError(); return GuardImage::unknown; }
    return cmp==CSTR_EQUAL?GuardImage::exact:GuardImage::mismatch;
}
void recordGuardLaunch(HANDLE handle,DWORD pid) {
    std::lock_guard lock(launchWatch.mutex);
    if(!launchWatch.armed) return;
    CHECK(!launchWatch.child); // Includes a restart even if it already retired.
    HANDLE raw{};
    CHECK(DuplicateHandle(GetCurrentProcess(),handle,GetCurrentProcess(),&raw,
                          PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,0));
    launchWatch.child.reset(raw);
    CHECK(pid && GetProcessId(raw)==pid);
    launchWatch.pid=pid;
    launchWatch.birth=guardProbeBirth(raw);
    CHECK(launchWatch.birth>=guardProbeBirth(GetCurrentProcess()));
    wchar_t image[32768]{};
    DWORD error{};
    const auto identity=inspectGuardImage(raw,launchWatch.expected.c_str(),image,error);
    if(identity!=GuardImage::exact)
        std::fprintf(stderr,"KeyGuard identity pid=%lu creation=%llu error=%lu expected=%ls actual=%ls\n",
                     pid,launchWatch.birth,error,launchWatch.expected.c_str(),image);
    CHECK(identity==GuardImage::exact);
}

enum class GuardExit { clean, nonzero, timeout, unknown };
GuardExit inspectGuardExit(HANDLE child,DWORD pid,ULONGLONG birth,DWORD timeout,DWORD& code) {
    if(!child || !pid || GetProcessId(child)!=pid || guardProbeBirth(child)!=birth) return GuardExit::unknown;
    const auto wait=WaitForSingleObject(child,timeout);
    if(wait==WAIT_TIMEOUT) return GuardExit::timeout;
    if(wait!=WAIT_OBJECT_0 || !GetExitCodeProcess(child,&code)) return GuardExit::unknown;
    return code==0?GuardExit::clean:GuardExit::nonzero;
}
void requireGuardExit() {
    std::lock_guard lock(launchWatch.mutex);
    DWORD code=MAXDWORD;
    const auto state=inspectGuardExit(launchWatch.child.get(),launchWatch.pid,launchWatch.birth,2000,code);
    if(state!=GuardExit::clean)
        std::fprintf(stderr,"KeyGuard retirement pid=%lu creation=%llu state=%d code=%lu\n",
                     launchWatch.pid,launchWatch.birth,static_cast<int>(state),code);
    CHECK(state==GuardExit::clean);
}
void disarmGuardWatch() {
    std::lock_guard lock(launchWatch.mutex);
    CHECK(launchWatch.armed && launchWatch.child);
    launchWatch.armed=false;
    launchWatch.child.reset();
    launchWatch.pid=0;
    launchWatch.birth=0;
}

void guardIdleWhileEnabled(CommandBus& bus,ToolId resident) {
    armGuardWatch();
    CHECK(bus.Dispatch(Summon{resident,"on"})==Status::Ok);
    requireGuardExit(); // Same startup child, zero exit, before any TrimMemory.
    CHECK(bus.Dispatch(TrimMemory{TrimLevel::Idle})==Status::Ok);
    CHECK(bus.Dispatch(Summon{resident,"on"})==Status::Ok);
    disarmGuardWatch(); // An additional launch while armed is a hard failure.
}

void guardRetirementProof() {
    armGuardWatch();
    ExitGuard guard;
    CHECK(guard.prepare());
    const auto path=stagedGuard();
    wchar_t image[32768]{};
    DWORD error{},code{};
    CHECK(inspectGuardImage(guard.process,path.c_str(),image,error)==GuardImage::exact);
    CHECK(inspectGuardImage(guard.process,L"wrong-path",image,error)==GuardImage::mismatch);
    CHECK(inspectGuardImage(nullptr,path.c_str(),image,error)==GuardImage::unknown);
    // Force the old observer's blind window: the child has already exited
    // before verification, and the launcher's original handle is closed.
    HANDLE raw{};
    CHECK(DuplicateHandle(GetCurrentProcess(),guard.process,GetCurrentProcess(),&raw,SYNCHRONIZE,FALSE,0));
    foundation::UniqueHandle control(raw);
    CHECK(guard.retireIfIdle(0) && WaitForSingleObject(control.get(),2000)==WAIT_OBJECT_0);
    requireGuardExit();
    disarmGuardWatch();

    // Malformed private invocation exits 2 without reading a pipe or sending input.
    STARTUPINFOW si{}; si.cb=sizeof(si);
    PROCESS_INFORMATION pi{};
    wchar_t cmd[]=L"CoopTools_KeyGuard.exe --test-invalid";
    CHECK(CreateProcessW(path.c_str(),cmd,nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi));
    foundation::UniqueHandle child(pi.hProcess),thread(pi.hThread);
    const auto born=guardProbeBirth(child.get());
    CHECK(inspectGuardExit(child.get(),pi.dwProcessId,born,2000,code)==GuardExit::nonzero && code==2);
    CHECK(inspectGuardExit(child.get(),pi.dwProcessId,born+1,0,code)==GuardExit::unknown);
    std::puts("PASS: retained startup identity after retirement; wrong path, unknown identity/birth and nonzero exit rejected");
}

ExitGuard* guardForFakeSend{};
bool fakeSendArmed{};
UINT WINAPI fakeGuardedSend(UINT count,INPUT* inputs,int size) {
    fakeSendArmed=guardForFakeSend && count==2 && size==sizeof(INPUT) &&
        inputs[0].type==INPUT_KEYBOARD && inputs[0].ki.wVk==VK_F23 &&
        guardForFakeSend->mask.has(VK_F23) && guardForFakeSend->process &&
        WaitForSingleObject(guardForFakeSend->process,0)==WAIT_TIMEOUT;
    return count; // Never call SendInput.
}

void guardRetirementAndRearm(const wchar_t* fakeWatcher) {
    ExitGuard guard;
    KeyMask keys;
    keys.set(VK_F23);
    CHECK(guard.launch(fakeWatcher) && guard.publish(keys));
    CHECK(!guard.retireIfIdle(0) && guard.mask==keys && guard.writer && guard.process);
    HANDLE duplicate{};
    CHECK(DuplicateHandle(GetCurrentProcess(),guard.process,GetCurrentProcess(),&duplicate,
                          SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,0));
    foundation::UniqueHandle old(duplicate);
    CHECK(guard.publish({}) && guard.retireIfIdle(2000) && !guard.writer && !guard.process);
    DWORD status{};
    CHECK(WaitForSingleObject(old.get(),2000)==WAIT_OBJECT_0 &&
          GetExitCodeProcess(old.get(),&status) && status==0);

    // The real lazy prepare path must arm a new guard before fictional
    // injection, even though idle cleanup closed the old pipe and handle.
    guardForFakeSend=&guard;
    fakeSendArmed=false;
    Injector injector{fakeGuardedSend,&guard};
    const bool delivered=injector.perform(tap(VK_F23),0);
    guardForFakeSend=nullptr;
    const bool cleared=guard.publish({});
    const bool retired=guard.retireIfIdle(2000);
    CHECK(delivered && fakeSendArmed && cleared && retired && !guard.writer && !guard.process);
}

void requireNonInputGuardDesktop() {
    wchar_t current[128]{}, input[128]{};
    DWORD needed{};
    CHECK(GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,
                                    current,sizeof(current),&needed));
    CHECK(std::wstring_view(current).starts_with(L"CoopGuardIdle-"));
    HDESK actual=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    CHECK(actual);
    const bool got=GetUserObjectInformationW(actual,UOI_NAME,input,sizeof(input),&needed)!=FALSE;
    CHECK(CloseDesktop(actual));
    CHECK(got && _wcsicmp(current,input)!=0);
}
void guardIdleOnly(const wchar_t* fakeWatcher) {
    requireNonInputGuardDesktop();
    guardRetirementAndRearm(fakeWatcher);
    CommandBus bus;
    CHECK(Register(bus)==Status::Ok);
    guardIdleWhileEnabled(bus,ToolId::AltTab);
    CHECK(bus.Dispatch(Summon{ToolId::AltTab,"off"})==Status::Ok);
    std::puts("PASS: resident switch hooks remain enabled without idle KeyGuard; mask rearm before injection");
}

// Diagnostic only: exercise the KeyGuard startup lifetime on an inactive
// desktop, while measuring the real co-located KeyGuard process. No input,
// shell launch, clipboard access, or official ST-01 pass is implied.
struct GuardProbeMembers {
    std::array<DWORD,16> ids{};
    DWORD count{};
};
GuardProbeMembers guardProbeMembers(HANDLE job) {
    alignas(ULONG_PTR) BYTE buffer[2048]{};
    auto* list=reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buffer);
    CHECK(QueryInformationJobObject(job,JobObjectBasicProcessIdList,buffer,sizeof(buffer),nullptr));
    CHECK(list->NumberOfAssignedProcesses==list->NumberOfProcessIdsInList);
    GuardProbeMembers result;
    CHECK(list->NumberOfProcessIdsInList>0 && list->NumberOfProcessIdsInList<=result.ids.size());
    for(DWORD i=0;i<list->NumberOfProcessIdsInList;++i) {
        CHECK(list->ProcessIdList[i]>0 && list->ProcessIdList[i]<=MAXDWORD);
        result.ids[result.count++]=static_cast<DWORD>(list->ProcessIdList[i]);
    }
    return result;
}
ULONGLONG guardProbeBirth(HANDLE process) {
    FILETIME creation{},exit{},kernel{},user{};
    CHECK(GetProcessTimes(process,&creation,&exit,&kernel,&user));
    const auto time=(ULONGLONG(creation.dwHighDateTime)<<32)|creation.dwLowDateTime;
    CHECK(time>0);
    return time;
}
foundation::UniqueHandle guardProbeChild(HANDLE job) {
    const auto members=guardProbeMembers(job);
    CHECK(members.count==2);
    DWORD pid{};
    bool me=false;
    for(DWORD i=0;i<members.count;++i) {
        if(members.ids[i]==GetCurrentProcessId()) me=true;
        else pid=members.ids[i];
    }
    CHECK(me && pid);
    foundation::UniqueHandle guard(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid));
    CHECK(guard);
    BOOL member{};
    CHECK(GetProcessId(guard.get())==pid && IsProcessInJob(guard.get(),job,&member) && member &&
          WaitForSingleObject(guard.get(),0)==WAIT_TIMEOUT);
    const auto born=guardProbeBirth(guard.get());
    CHECK(born>=guardProbeBirth(GetCurrentProcess()));
    wchar_t module[32768]{},name[32768]{};
    CHECK(GetModuleFileNameW(nullptr,module,static_cast<DWORD>(std::size(module))));
    const auto expected=std::filesystem::path(module).parent_path()/L"CoopTools_KeyGuard.exe";
    DWORD length=static_cast<DWORD>(std::size(name));
    CHECK(QueryFullProcessImageNameW(guard.get(),0,name,&length) &&
          CompareStringOrdinal(name,-1,expected.c_str(),-1,TRUE)==CSTR_EQUAL);
    struct ProcessBasicInfo {
        LONG exitStatus;
        PVOID peb;
        ULONG_PTR affinity;
        LONG priority;
        ULONG_PTR uniquePid,parentPid;
    } info{};
    using Query=LONG(NTAPI*)(HANDLE,ULONG,PVOID,ULONG,PULONG);
    const auto query=reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
                                                             "NtQueryInformationProcess"));
    CHECK(query && query(guard.get(),0,&info,sizeof(info),nullptr)==0 &&
          info.uniquePid==pid && info.parentPid==GetCurrentProcessId());
    std::printf("guard exact_job=1 pid=%lu parent=%lu creation_100ns=%llu image=%ls\n",
                static_cast<unsigned long>(pid),static_cast<unsigned long>(GetCurrentProcessId()),
                static_cast<unsigned long long>(born),name);
    return guard;
}
void guardSourceUnion(const wchar_t* fakeWatcher) {
    // All sources share one crash watcher. Retiring the startup watcher is
    // allowed only if every source is empty, never while one remains held.
    ExitGuard guard;
    KeyMask injection,filter,menu,all,remaining;
    injection.set(VK_F23);
    filter.set(VK_F24);
    menu.set(VK_LMENU);
    all.set(VK_F23);all.set(VK_F24);all.set(VK_LMENU);
    remaining.set(VK_F24);remaining.set(VK_LMENU);
    CHECK(guard.launch(fakeWatcher));
    CHECK(guard.publish(injection,Source::Injection) &&
          guard.publish(filter,Source::Filter) && guard.publish(menu,Source::Menu));
    CHECK(guard.mask==all && !guard.retireIfIdle(0) && guard.writer && guard.process);
    CHECK(guard.publish({},Source::Injection) && guard.mask==remaining &&
          !guard.retireIfIdle(0) && guard.writer && guard.process);
    CHECK(guard.publish({},Source::Filter) && guard.mask==menu &&
          !guard.retireIfIdle(0) && guard.writer && guard.process);
    HANDLE duplicate{};
    CHECK(DuplicateHandle(GetCurrentProcess(),guard.process,GetCurrentProcess(),&duplicate,
                          SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,0));
    foundation::UniqueHandle old(duplicate);
    CHECK(guard.publish({},Source::Menu) && guard.mask==KeyMask{} &&
          guard.retireIfIdle(2000) && !guard.writer && !guard.process);
    DWORD code{};
    CHECK(WaitForSingleObject(old.get(),2000)==WAIT_OBJECT_0 &&
          GetExitCodeProcess(old.get(),&code) && code==0);
}
void guardQuietProbe(const wchar_t* fakeWatcher) {
    requireNonInputGuardDesktop();
    // Preserve existing direct nonempty/trim/lazy-rearm tests and cover all
    // three crash-protection sources before the real resident startup case.
    guardRetirementAndRearm(fakeWatcher);
    guardSourceUnion(fakeWatcher);
    // The launcher owns its outer KillOnClose job. This inner job is a query
    // boundary for this process and the guard only, not a process-table scan.
    foundation::UniqueHandle job(CreateJobObjectW(nullptr,nullptr));
    CHECK(job && AssignProcessToJobObject(job.get(),GetCurrentProcess()));
    CommandBus bus;
    CHECK(Register(bus)==Status::Ok);
    auto soleMember=[&] {
        const auto members=guardProbeMembers(job.get());
        return members.count==1 && members.ids[0]==GetCurrentProcessId();
    };
    CHECK(soleMember());
    auto probe=[&](ToolId resident) {
        requireNonInputGuardDesktop();
        CHECK(bus.Dispatch(Summon{resident,"on"})==Status::Ok);
        const auto started=GetTickCount64();

        // Exactly the existing ST-01 post-exit grace, without dispatching
        // any TrimMemory. Host-wide idle policy is tested in the host layer.
        while(GetTickCount64()<started+2000) Sleep(1);
        const bool drained=soleMember();
        std::printf("startup idle mode=%u elapsed_ms=%llu no_guard=%d\n",
                    static_cast<unsigned>(resident),
                    static_cast<unsigned long long>(GetTickCount64()-started),drained?1:0);
        if(!drained) {
            // Only on the failing path, identify the actual extra Job member.
            auto guard=guardProbeChild(job.get());
            CHECK(WaitForSingleObject(guard.get(),0)==WAIT_TIMEOUT);
            std::puts("FAIL: empty startup guard persists past the two-second boundary");
        }
        CHECK(drained);
        CHECK(bus.Dispatch(Summon{resident,"on"})==Status::Ok && soleMember());
        requireNonInputGuardDesktop();
        CHECK(bus.Dispatch(TrimMemory{TrimLevel::Idle})==Status::Ok && soleMember());
        CHECK(bus.Dispatch(Summon{resident,"on"})==Status::Ok && soleMember());
        CHECK(bus.Dispatch(Summon{resident,"off"})==Status::Ok && soleMember());
    };
    probe(ToolId::AltTab);
    probe(ToolId::KeyboardRemap);
    requireNonInputGuardDesktop();
    std::puts("PASS: inactive startup no empty watcher, real source-union, trim and lazy-rearm checks; not ST-01 acceptance");
}


void commands() {
    CommandBus bus;
    CHECK(Register(bus)==Status::Ok);
    CHECK(Register(bus)==Status::AlreadyRegistered);
    constexpr ToolId ids[]{ToolId::MouseGesture,ToolId::LuaAutomation,ToolId::KeyboardRemap,
        ToolId::SnapZones,ToolId::Workspaces,ToolId::AltTab};
    for(auto id:ids) {
        CHECK(bus.Contains(id));
        CHECK(bus.Dispatch(Summon{id,"invalid"})==Status::InvalidArgument);
    }
    auto frame=[&](std::string_view p,Status desired) {
        std::array<std::uint8_t,512> wire{};
        std::array<std::uint8_t,20> reply{};
        auto n=EncodeCommand({42,Summon{ToolId::LuaAutomation,p}},wire);
        CHECK(n && coop_dispatch_frame_v1(&bus,wire.data(),n,reply.data(),reply.size())==20);
        CHECK(reply[10]==static_cast<std::uint8_t>(desired) && reply[12]==42);
    };
    frame("check coop.action('home')",Status::Ok);
    frame("check io.open('x')",Status::InvalidArgument);
    frame("run assert(1+1==2)",Status::Ok);
    frame("corner TL coop.action('topmost')",Status::Ok);
    frame("corner TL off",Status::Ok);
    frame("corner XX coop.action('up')",Status::InvalidArgument);
    frame("bind U9 coop.action('left')",Status::Ok);
    CHECK(bus.Dispatch(Summon{ToolId::SnapZones,"theme clay light"})==Status::Ok);
    CHECK(bus.Dispatch(Summon{ToolId::AltTab,"theme blue dark"})==Status::Ok);
    CHECK(bus.Dispatch(Summon{ToolId::AltTab,"theme clay system"})==Status::Ok);
    CHECK(bus.Dispatch(Summon{ToolId::AltTab,"theme black dark"})==Status::InvalidArgument);
    CHECK(bus.Dispatch(Summon{ToolId::KeyboardRemap,"reset"})==Status::Ok);
    CHECK(bus.Dispatch(Summon{ToolId::KeyboardRemap,"bindings"})==Status::Ok);
    guardIdleWhileEnabled(bus,ToolId::KeyboardRemap);
    HWND router{};
    EnumThreadWindows(GetCurrentThreadId(),[](HWND hwnd,LPARAM param)->BOOL {
        wchar_t cls[80]{};
        if(GetClassNameW(hwnd,cls,80) && !wcscmp(cls,L"CoopTools.Gesture.Router"))
            *reinterpret_cast<HWND*>(param)=hwnd;
        return TRUE;
    },reinterpret_cast<LPARAM>(&router));
    CHECK(router);
    SendMessageW(router,WM_WTSSESSION_CHANGE,WTS_SESSION_LOCK,0);
    CHECK(bus.Dispatch(Summon{ToolId::KeyboardRemap,"reset"})==Status::Ok);
    SendMessageW(router,WM_WTSSESSION_CHANGE,WTS_SESSION_UNLOCK,0);
    CHECK(bus.Dispatch(Summon{ToolId::KeyboardRemap,"off"})==Status::Ok);
    std::puts("PASS: live pump reset with synthetic lock/unlock notifications and no input");
    CHECK(!capsBindings().empty());
    CHECK(bus.Dispatch(Summon{ToolId::KeyboardRemap,"remote_flush_dry"})==Status::NotRegistered);
    CHECK(bus.Register(ToolId::DialogJump,std::make_unique<DryRemote>())==Status::Ok);
    CHECK(bus.Dispatch(Summon{ToolId::KeyboardRemap,"remote_flush_dry"})==Status::Ok);
    CHECK(bus.Dispatch(Summon{ToolId::KeyboardRemap,"remote_reset"})==Status::Unsupported);
    CHECK(bus.Dispatch(PowerStateChange{PowerState::Suspend})==Status::Ok);
    CHECK(bus.Dispatch(PowerStateChange{PowerState::Resume})==Status::Ok);
    CHECK(bus.Dispatch(TrimMemory{TrimLevel::Critical})==Status::Ok);
    for(auto id:ids) CHECK(bus.Dispatch(Dismiss{id})==Status::Ok);
    for(auto id:ids) if(id!=ToolId::Workspaces) CHECK(bus.Unregister(id)==Status::Ok);
    CHECK(Register(bus)==Status::AlreadyRegistered);
    for(auto id:ids) CHECK(bus.Contains(id)==(id==ToolId::Workspaces));
}
void ordering() {
    Recent recent;
    std::vector<Target> v;
    for(ULONG_PTR i=1;i<=70;++i) {
        auto hwnd=reinterpret_cast<HWND>(i);
        recent.record(hwnd,42,i);
        v.push_back({hwnd,42});
    }
    recent.record(v[20].hwnd,42,90);
    recent.sort(v);
    CHECK(v.size()==64 && v[0].hwnd==reinterpret_cast<HWND>(21) && v[1].hwnd==reinterpret_cast<HWND>(70));
    Filter f;
    f.feed({WM_SYSKEYDOWN,0,0,VK_LMENU},{},Switch);
    CHECK(f.feed({WM_SYSKEYDOWN,0,0,VK_TAB},{},Switch).action.op==Op::Next);
    CHECK(f.feed({WM_SYSKEYDOWN,0,0,VK_DELETE},{},Switch).action.op==Op::DeleteWindow);
    CHECK(!f.feed({WM_SYSKEYDOWN,0,0,VK_DELETE},{},Switch).action);
    CHECK(f.feed({WM_SYSKEYUP,0,0,VK_DELETE},{},Switch).eat);
}
void benchmark() {
    using Clock=std::chrono::steady_clock;
    auto bus=std::make_unique<platform_win::HookBus>();
    Filter f;
    Scope s;
    CHECK(f.feed({WM_RBUTTONDOWN},s,Mouse).eat);
    std::array<double,100000> us{};
    size_t before=allocations;
    for(DWORD i=0;i<us.size();i++) {
        InputEvent e{WM_MOUSEMOVE,i+1,0,0,0,0,{static_cast<LONG>(i),0}};
        auto start=Clock::now();
        CHECK(bus->publish(e) && bus->read(e));
        auto result=f.feed(e,s,Mouse);
        us[i]=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
        CHECK(!result.eat);
    }
    CHECK(allocations==before && bus->dropped()==0 && f.path==code("R") && !f.cancelled);
    std::sort(us.begin(),us.end());
    std::printf("100000 synthetic moves at 1ms event timestamps: p50 %.3f us, p99 %.3f us, max %.3f us, C++ allocations 0\n",
                us[50000],us[99000],us.back());
    CHECK(us[99000]<150.0);
    // A one-second test source with absolute deadlines avoids cumulative
    // scheduler drift. Track late slots separately from processing time.
    std::array<double,1000> paced{};
    unsigned late=0;
    auto begin=Clock::now();
    for(DWORD i=0;i<paced.size();++i) {
        auto deadline=begin+std::chrono::milliseconds(i+1);
        while(Clock::now()<deadline) YieldProcessor();
        auto start=Clock::now();
        if(start-deadline>=std::chrono::milliseconds(1)) ++late;
        InputEvent move{WM_MOUSEMOVE,100001+i,0,0,0,0,{100000+static_cast<LONG>(i),0}};
        CHECK(bus->publish(move) && bus->read(move) && !f.feed(move,s,Mouse).eat);
        paced[i]=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
    }
    const double elapsed=std::chrono::duration<double>(Clock::now()-begin).count();
    std::sort(paced.begin(),paced.end());
    std::printf("1000 paced moves: %.1f Hz average, %u late slots, p99 %.3f us, max %.3f us, 1000 hidden HWND placements checked\n",
        1000.0/elapsed,late,paced[990],paced.back());
    CHECK(paced[990]<150.0 && !f.cancelled && bus->dropped()==0);
}
}
void coopTestObserveKeyGuardLaunch(HANDLE child,DWORD pid) noexcept {
    recordGuardLaunch(child,pid);
}
int wmain(int argc,wchar_t** argv) {
    if(argc==2 && !wcscmp(argv[1],L"--guard-retirement-proof")) { guardRetirementProof(); return 0; }
    if(argc==2 && !wcscmp(argv[1],L"--location-watch-only")) {
        locationWatch();
        std::puts("PASS: foreground location watch");
        return 0;
    }
    if(argc==2 && !wcscmp(argv[1],L"--location-watch-native")) {
        scopedLocationDelivery();
        std::puts("PASS: thread-scoped WinEvent delivery");
        return 0;
    }
    // Match the host manifest so GetWindowRect and DWM frame bounds both use physical pixels.
    CHECK(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2));
    if(argc==3 && !wcscmp(argv[1],L"--watch")) {
        BYTE released=0;
        int errors=observe(reinterpret_cast<HANDLE>(wcstoull(argv[2],nullptr,10)),[&](WORD vk) {
            if(vk==VK_LCONTROL) released|=1;
            else if(vk==VK_LSHIFT) released|=2;
            else released|=4;
            return true;
        });
        return errors?100:released;
    }
    if(GetEnvironmentVariableW(fixtureFlag,nullptr,0)) return workspaceChild();
    wchar_t name[32768]{};
    CHECK(GetModuleFileNameW(nullptr,name,32768));
    auto dir=std::filesystem::path(name).parent_path();
    CHECK(std::filesystem::exists(dir/L"portable.flag"));
    if(argc==2 && !wcscmp(argv[1],L"--guard-idle-only")) {
        guardIdleOnly(name);
        return 0;
    }
    if(argc==2 && !wcscmp(argv[1],L"--guard-quiet-probe")) {
        guardQuietProbe(name);
        return 0;
    }
    if(argc==2 && !wcscmp(argv[1],L"--workspace-only")) {
        workspaceRouter(dir);
        workspaceLaunch(dir);
        return 0;
    }
    if(argc==3 && !wcscmp(argv[1],L"--ctest-keyguard")) {
        CHECK(sameGuardBytes(stagedGuard(),argv[2]));
    } else CHECK(argc==1);
    guardRetirementProof();
    for(BYTE finalMask:{BYTE{0},BYTE{3}}) {
        ExitGuard guard;
        KeyMask keys;
        keys.set(VK_LSHIFT);
        keys.set(VK_LCONTROL);
        CHECK(guard.launch(name) && guard.publish(keys) && guard.publish(finalMask?keys:KeyMask{}));
        CHECK(CloseHandle(guard.writer));
        guard.writer=nullptr;
        CHECK(WaitForSingleObject(guard.process,5000)==WAIT_OBJECT_0);
        DWORD status{};
        CHECK(GetExitCodeProcess(guard.process,&status) && status==finalMask);
    }
    locationWatch(); gestures(); keyboard(); partialSend(); guardRetirementAndRearm(name); liveRelease(); scripts(); commands(); layouts(dir); workspaceLaunch(dir); ordering(); benchmark();
    std::puts("PASS: 33 pro apps, rockers, edges, Caps, Alt release, partial-send recovery, Lua quotas, bus/IPC, hidden HWND workspace");
}

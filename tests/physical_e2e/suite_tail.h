// Purpose: shared live evidence helpers for B16 to B32.
// Entry: physical::suite_b_tail and the two private child fixtures.
// Scope: verifier windows, disposable workspace and PID-bound release only.
// Thread: main GUI thread except for processes launched explicitly.
// Ownership: every temporary window and child has a scoped owner.
// Failure: unavailable evidence leaves that case red.
#pragma once
#include "suite_b.h"
#include "clipboard_guard.h"
#include <format>
#include <dwmapi.h>
#include <array>

namespace physical::tail {
using namespace first;
inline bool foreground(HWND h) {
    return input_desktop() && IsWindowVisible(h) && !IsIconic(h) && GetForegroundWindow()==h;
}
inline bool activate(HWND h) {
    if(!h || !input_desktop()) return false;
    SetForegroundWindow(h);
    if(!until(500,[&]{return foreground(h);})) return false;
    // ShowWindow/SetForegroundWindow can both return before the compositor
    // exposes a hit-testable HWND. Keep all subsequent input checks intact.
    pump(80);
    return SUCCEEDED(DwmFlush()) && foreground(h);
}
inline bool released() {
    int held{};
    for(int i=0;i<256;++i) held+=!!(GetAsyncKeyState(i)&0x8000);
    return held==0 && input_desktop();
}
struct Off {
    Context& c;
    WORD id;
    const char* command="off";
    ~Off() { try { summon(c,id,command); } catch(...) {} }
};
struct Window {
    HWND h{}, edit{}, secret{}, button{}, lastFocus{};
    int clicks{}, left{}, right{};
    Window(Context&,int offset=0);
    ~Window() { if(h) DestroyWindow(h); }
    Window(const Window&)=delete;
    Window& operator=(const Window&)=delete;
    bool focus(HWND child) const {
        if(!child || !activate(h)) return false;
        SetFocus(child);
        auto quiet=Clock::now();
        return until(800,[&]{
            if(!focused(child) || !released()) quiet=Clock::now();
            return elapsed(quiet)>=120;
        });
    }
    bool focused(HWND child) const { return foreground(h) && child && GetFocus()==child; }
    bool text(const wchar_t* expected) const {
        wchar_t buf[512]{};
        return edit && GetWindowTextW(edit,buf,512)>0 && wcscmp(buf,expected)==0;
    }
};
struct Screen {
    HDC dc=GetDC(nullptr);
    ~Screen() { if(dc) ReleaseDC(nullptr,dc); }
    COLORREF at(HWND h,int x,int y) const {
        return dc && h && WindowFromPoint({x,y})==h ? GetPixel(dc,x,y) : CLR_INVALID;
    }
};
struct Child {
    Handle process=own(nullptr);
    DWORD pid{};
    bool start(Context&,const fs::path&,std::wstring,const fs::path&,HANDLE in=nullptr,HANDLE out=nullptr);
    bool exited() const { return process && WaitForSingleObject(process.get(),0)==WAIT_OBJECT_0; }
    ~Child() {
        if(process && WaitForSingleObject(process.get(),0)==WAIT_TIMEOUT) {
            TerminateProcess(process.get(),ERROR_CANCELLED);
            WaitForSingleObject(process.get(),2000);
        }
    }
};
Result spotlight(Context&);
Result keycast(Context&);
Result gesture(Context&);
Result lua(Context&);
Result history(Context&);
Result expand(Context&);
Result remap(Context&);
Result snap(Context&);
Result workspace(Context&);
Result switcher(Context&);
Result viewer(Context&);
Result locksmith(Context&);
Result todo(Context&);
Result picker(Context&);
Result port(Context&);
Result shade(Context&);
Result clean(Context&);
}

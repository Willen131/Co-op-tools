// Purpose: measure actual zoom, clicked button and keycast suppression.
// Entry: spotlight and keycast.
// Scope: only fixture controls and the host's own overlay.
// Thread: controller GUI thread.
// Ownership: temporary presentation modes are dismissed on scope exit.
// Failure: unavailable transforms and unobservable pixels fail the case.
#include "suite_tail.h"
#include <magnification.h>
#include <cmath>
#pragma comment(lib,"Magnification.lib")

namespace physical::tail {
Result spotlight(Context& c) {
    Window w(c);
    RECT button{};
    if(!activate(w.h) || !w.button || !GetWindowRect(w.button,&button) || !MagInitialize())
        return {false,"button or magnification API unavailable"};
    struct End { ~End(){MagUninitialize();} } end;
    float factor{};
    int x{},y{};
    auto identity=[&]{return MagGetFullscreenTransform(&factor,&x,&y) && factor==1.f && x==0 && y==0;};
    POINT p{(button.left+button.right)/2,(button.top+button.bottom)/2};
    if(!identity()) return {false,"nonidentity transform"};
    if(!until(750,[&]{return foreground(w.h) && WindowFromPoint(p)==w.button;}) ||
       !SetCursorPos(p.x,p.y)) return {false,"covered button"};
    Off cleanup{c,16,"hide"};
    bool zoom=summon(c,16,"zoom 2.2") && summon(c,16,"zoom") && until(1800,[&]{
        return MagGetFullscreenTransform(&factor,&x,&y) && std::abs(factor-2.2f)<0.01f;
    });
    auto observed=factor;
    bool hit=zoom && foreground(w.h) && WindowFromPoint(p)==w.button && click(p.x,p.y) &&
        until(500,[&]{return w.clicks==1;}) && MagGetFullscreenTransform(&factor,&x,&y) &&
        std::abs(factor-2.2f)<0.01f;
    bool reset=zoom && foreground(w.h) && key(VK_ESCAPE) && until(2000,identity);
    return {hit && reset,std::format("zoom={} BN_CLICKED={} Esc identity={} final={}",observed,w.clicks,reset,factor)};
}

Result keycast(Context& c) {
    Window w(c);
    RECT area{};
    if(!w.h || !SystemParametersInfoW(SPI_GETWORKAREA,0,&area,0) ||
       !SetWindowPos(w.h,HWND_TOPMOST,(area.left+area.right)/2-260,area.bottom-500,520,500,SWP_SHOWWINDOW))
        return {false,"keycast backdrop unavailable"};
    Off cleanup{c,17,"hide"};
    auto overlay=[&]{return visible(c.host_pid,L"CoopTools.KeycastOverlay");};
    if(overlay() || !w.focus(w.edit) || !summon(c,17,"mode all_keys") ||
       !summon(c,17,"pos bottom_center") || !summon(c,17,"show") || !w.focus(w.edit) || !key('K'))
        return {false,"ordinary key unavailable"};
    int count{};
    // A separate rendering probe cannot satisfy the hook assertion.
    bool observed=until(300,[&]{return overlay()!=nullptr;});
    bool pushed=!observed && w.focused(w.edit) && summon(c,17,"push K");
    bool drawn=until(1000,[&]{
        HWND layer=overlay();
        RECT box{},bounds{};
        if(!topmost(layer) || !GetWindowRect(layer,&box) || !GetWindowRect(w.h,&bounds) ||
           box.left<bounds.left || box.right>bounds.right || box.top<bounds.top+250 ||
           box.bottom>bounds.bottom || IsRectEmpty(&box)) return false;
        Screen screen;
        count=0;
        for(int y=box.top+4;y<box.bottom-4;y+=4) for(int x=box.left+4;x<box.right-4;x+=4) {
            auto rgb=screen.at(w.h,x,y);
            if(rgb!=CLR_INVALID && rgb!=GetSysColor(COLOR_WINDOW)) ++count;
        }
        return count>12;
    });
    auto started=Clock::now();
    // The backdrop is already active. Switch child focus directly so that
    // the measured interval covers the actual transition and key delivery.
    bool passwordKey=w.secret && (GetWindowLongPtrW(w.secret,GWL_STYLE)&ES_PASSWORD) &&
        w.focused(w.edit) && SetFocus(w.secret)==w.edit && w.focused(w.secret) && key('Z');
    bool hidden=passwordKey && until(100,[&]{return !overlay();});
    double ms=elapsed(started);
    for(int i=0;hidden && i<30;++i) {
        pump(5);
        hidden=w.focused(w.secret) && !overlay();
    }
    bool delivered=passwordKey && GetWindowTextLengthW(w.secret)==1;
    HWND plain=CreateWindowExW(WS_EX_TOPMOST,L"STATIC",L"",WS_POPUP|WS_VISIBLE,
        area.left+40,area.top+40,260,120,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    bool top=false;
    if(plain) {
        SetForegroundWindow(plain);
        SetFocus(plain);
        top=until(500,[&]{return GetForegroundWindow()==plain && GetFocus()==plain && !overlay();}) &&
            key('K') && until(500,[&]{return GetForegroundWindow()==plain && overlay();});
        DestroyWindow(plain);
    }
    return {observed && drawn && delivered && hidden && ms<150 && top,
        std::format("keyboard_hook={} push_render={} pixels={} password input={} hidden={} latency_ms={:.1f} static={}",
                    observed,pushed && drawn,count,delivered,hidden,ms,top)};
}
}

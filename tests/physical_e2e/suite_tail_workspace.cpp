// Purpose: gate desktop-wide actions to an isolated pair of targets.
// Entry: workspace and switcher.
// Scope: two verifier windows and an unused portable slot.
// Thread: foreground controller.
// Ownership: temporary layouts remain inside the verifier data directory.
// Failure: any additional switchable window stops the action.
#include "suite_tail.h"
#include <dwmapi.h>

namespace physical::tail {
namespace {
bool pairOnly(HWND a,HWND b) {
    if(!a || !b || a==b || !IsWindowVisible(a) || !IsWindowVisible(b)) return false;
    HWND pair[]{a,b};
    return !!EnumWindows([](HWND h,LPARAM p)->BOOL {
        auto targets=reinterpret_cast<HWND*>(p);
        if(h==targets[0] || h==targets[1] || !IsWindowVisible(h) || h==GetShellWindow()) return TRUE;
        auto flags=GetWindowLongPtrW(h,GWL_EXSTYLE);
        if((flags&WS_EX_NOACTIVATE) || (!(flags&WS_EX_APPWINDOW) &&
           ((flags&WS_EX_TOOLWINDOW) || GetWindow(h,GW_OWNER)))) return TRUE;
        DWORD hidden{};
        if(SUCCEEDED(DwmGetWindowAttribute(h,DWMWA_CLOAKED,&hidden,sizeof(hidden))) && hidden) return TRUE;
        wchar_t cls[256]{};
        if(!GetClassNameW(h,cls,256)) return FALSE;
        std::wstring_view name(cls);
        return name==L"WorkerW" || name==L"Progman" || name==L"Shell_TrayWnd" ||
               name==L"Shell_SecondaryTrayWnd";
    },reinterpret_cast<LPARAM>(pair));
}
}
Result workspace(Context& c) {
    Window a(c),b(c,64);
    auto slot=c.release/L"data/workspaces/slot-9.cws";
    RECT ra{},rb{},xa{},xb{};
    if(!pairOnly(a.h,b.h) || fs::exists(slot) || !fs::is_regular_file(c.release/L"portable.flag") ||
       !GetWindowRect(a.h,&ra) || !GetWindowRect(b.h,&rb)) return {false,"requires isolated pair and free slot 9"};
    if(!summon(c,24,"save 9") || !fs::is_regular_file(slot) || !fs::file_size(slot))
        return {false,"no portable slot on disk"};
    auto move=[](HWND h,RECT& r,int delta) {
        return SetWindowPos(h,nullptr,r.left+delta,r.top+delta,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    };
    bool moved=move(a.h,ra,88) && move(b.h,rb,-88) && GetWindowRect(a.h,&xa) &&
        GetWindowRect(b.h,&xb) && !EqualRect(&ra,&xa) && !EqualRect(&rb,&xb);
    bool back=moved && pairOnly(a.h,b.h) && summon(c,24,"restore 9") &&
        until(2500,[&]{return GetWindowRect(a.h,&xa) && GetWindowRect(b.h,&xb) &&
                             EqualRect(&ra,&xa) && EqualRect(&rb,&xb);});
    return {back,std::format("moved={} restored={} A={},{} B={},{}",moved,back,xa.left,xa.top,xb.left,xb.top)};
}
Result switcher(Context& c) {
    Window a(c),b(c,64);
    Off cleanup{c,25};
    if(!pairOnly(a.h,b.h) || !summon(c,25,"on") || !activate(b.h) || !activate(a.h) ||
       !pairOnly(a.h,b.h) || !released()) return {false,"requires two isolated foreground targets"};
    INPUT alt{},up{};
    alt.type=INPUT_KEYBOARD;
    alt.ki.wVk=VK_MENU;
    up=alt;
    up.ki.dwFlags=KEYEVENTF_KEYUP;
    if(!foreground(a.h) || sendFixtureInput(1,&alt,sizeof(INPUT))!=1) return {false,"Alt unavailable"};
    bool panel{};
    try {
        panel=foreground(a.h) && key(VK_TAB) &&
            until(600,[&]{return visible(c.host_pid,L"CoopTools.Gesture.Panel")!=nullptr;});
    } catch(...) { sendFixtureInput(1,&up,sizeof(INPUT)); throw; }
    bool changed=sendFixtureInput(1,&up,sizeof(INPUT))==1 && until(1250,[&]{return foreground(b.h);});
    bool clear=until(400,released);
    return {panel && changed && clear,std::format("host panel={} second foreground={} all 256 released={}",
        panel,changed,clear)};
}
}

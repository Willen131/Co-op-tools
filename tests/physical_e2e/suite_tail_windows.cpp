// Purpose: observe actual input and window geometry for B18, B19, B22 and B23.
// Entry: gesture, lua, remap and snap.
// Scope: disposable overlapped verifier windows only.
// Thread: release drags from a helper during the modal move loop.
// Ownership: the controller owns all fixture windows.
// Failure: filtered input or unchanged state fails the observation.
#include "suite_tail.h"
#include <thread>

namespace physical::tail {
namespace {
INPUT moveTo(POINT point) {
    INPUT event{};
    event.mi.dwFlags=MOUSEEVENTF_MOVE|MOUSEEVENTF_ABSOLUTE|MOUSEEVENTF_VIRTUALDESK|MOUSEEVENTF_MOVE_NOCOALESCE;
    event.mi.dx=MulDiv(point.x-GetSystemMetrics(SM_XVIRTUALSCREEN),65535,GetSystemMetrics(SM_CXVIRTUALSCREEN)-1);
    event.mi.dy=MulDiv(point.y-GetSystemMetrics(SM_YVIRTUALSCREEN),65535,GetSystemMetrics(SM_CYVIRTUALSCREEN)-1);
    return event;
}
bool trace(HWND h,std::initializer_list<POINT> points) {
    auto start=*points.begin();
    if(!foreground(h) || WindowFromPoint(start)!=h || !SetCursorPos(start.x,start.y) || !released()) return false;
    INPUT down{};
    down.mi.dwFlags=MOUSEEVENTF_RIGHTDOWN;
    std::vector<INPUT> batch;
    for(auto p:points) {
        if(WindowFromPoint(p)!=h) return false;
        batch.push_back(moveTo(p));
    }
    INPUT up{};
    up.mi.dwFlags=MOUSEEVENTF_RIGHTUP;
    batch.push_back(up);
    // Wait for the button-down receipt before sending the first movement.
    // Some mouse stacks defer a right press until the next pointer sample.
    if(sendFixtureInput(1,&down,sizeof(INPUT))!=1) return false;
    auto n=foreground(h)?sendFixtureInput(UINT(batch.size()),batch.data(),sizeof(INPUT)):0;
    if(n<batch.size() && input_desktop() && sendFixtureInput(1,&up,sizeof(INPUT))!=1)
        SendInput(1,&up,sizeof(INPUT));
    return n==batch.size();
}
}
Result gesture(Context& c) {
    Window w(c);
    Off cleanup{c,18};
    POINT p{46,190};
    if(!activate(w.h) || !ClientToScreen(w.h,&p) || !summon(c,18,"on")) return {false,"gesture setup"};
    bool down=trace(w.h,{{p.x,p.y-96},p}) && until(800,[&]{return IsIconic(w.h);});
    if(down) ShowWindow(w.h,SW_RESTORE);
    bool pin=activate(w.h) && !topmost(w.h) && trace(w.h,{p,{p.x,p.y-96},{p.x+74,p.y-96},{p.x+74,p.y}})
        && until(800,[&]{return topmost(w.h);});
    return {down && pin,std::format("minimized={} topmost={}",down,pin)};
}
Result lua(Context& c) {
    Window w(c);
    bool raised=activate(w.h) && !topmost(w.h) && foreground(w.h) &&
        summon(c,19,"run coop.action('topmost')") && until(1000,[&]{return topmost(w.h);});
    return {raised,std::format("WS_EX_TOPMOST false -> {}",raised)};
}
Result remap(Context& c) {
    Window w(c);
    Off cleanup{c,22};
    int before=GetKeyState(VK_CAPITAL)&1;
    if(!w.focus(w.h) || !summon(c,22,"on")) return {false,"remap setup"};
    bool a=w.focused(w.h) && chord({VK_CAPITAL,'J'}) && until(400,[&]{return w.left>0;});
    bool b=w.focused(w.h) && chord({VK_CAPITAL,'L'}) && until(400,[&]{return w.right>0;});
    pump(60);
    bool preserved=(GetKeyState(VK_CAPITAL)&1)==before;
    if(!preserved && w.focused(w.h) && released()) {
        // Restore a native toggle if the product filtered only one injected
        // chord. A repaired toggle must not turn the original test green.
        summon(c,22,"off");
        if(w.focused(w.h) && released()) key(VK_CAPITAL);
        pump(60);
    }
    return {a && b && w.left==1 && w.right==1 && preserved,
        std::format("VK_LEFT={} VK_RIGHT={} Caps unchanged={} restored={}",w.left,w.right,
                    preserved,(GetKeyState(VK_CAPITAL)&1)==before)};
}
Result snap(Context& c) {
    Window w(c);
    Off cleanup{c,23};
    RECT r{},area{};
    if(!activate(w.h) || !GetWindowRect(w.h,&r) || !SystemParametersInfoW(SPI_GETWORKAREA,0,&area,0) ||
       !summon(c,23,"halves")) return {false,"snap setup"};
    POINT client{},start{};
    if(!ClientToScreen(w.h,&client)) return {false,"missing snap client"};
    bool found=until(800,[&]{
        for(int y=client.y-6;y>r.top;y-=4) {
            POINT p{r.left+100,y};
            if(WindowFromPoint(p)==w.h &&
               SendMessageW(w.h,WM_NCHITTEST,0,MAKELPARAM(p.x,p.y))==HTCAPTION) {
                start=p;
                return true;
            }
        }
        return false;
    });
    if(!found || !foreground(w.h) || !SetCursorPos(start.x,start.y) || !released())
        return {false,"caption inaccessible"};
    area.right=area.left+(area.right-area.left)/2;
    POINT finish{(area.left+area.right)/2,(area.top+area.bottom)/2};
    INPUT begin[2]{},end[2]{};
    begin[0].type=INPUT_KEYBOARD;
    begin[0].ki.wVk=VK_SHIFT;
    begin[1].mi.dwFlags=MOUSEEVENTF_LEFTDOWN;
    end[0].mi.dwFlags=MOUSEEVENTF_LEFTUP;
    end[1]=begin[0];
    end[1].ki.dwFlags=KEYEVENTF_KEYUP;
    bool sent=false;
    std::jthread drag([&,window=w.h]{
        if(!foreground(window) || WindowFromPoint(start)!=window) return;
        auto n=sendFixtureInput(2,begin,sizeof(INPUT));
        if(!n) return;
        if(n==2) {
            Sleep(100);
            // Cross the drag threshold before moving to the chosen zone.
            auto move=moveTo({start.x-24,start.y+16});
            sent=foreground(window) && sendFixtureInput(1,&move,sizeof(INPUT))==1;
            Sleep(140);
            move=moveTo(finish);
            sent=sent && foreground(window) && sendFixtureInput(1,&move,sizeof(INPUT))==1;
            Sleep(320);
        }
        // EVENT_SYSTEM_MOVESIZEEND is asynchronous. Keep Shift held through
        // the drop, as a user does when releasing the mouse first.
        if(n==2) {
            if(sendFixtureInput(1,end,sizeof(INPUT))!=1) { sent=false; SendInput(1,end,sizeof(INPUT)); }
            Sleep(120);
        }
        if(sendFixtureInput(1,end+1,sizeof(INPUT))!=1) { sent=false; SendInput(1,end+1,sizeof(INPUT)); }
    });
    pump(750);
    drag.join();
    bool matched=sent && until(1000,[&]{return GetWindowRect(w.h,&r) && EqualRect(&r,&area);});
    return {matched,std::format("left half={} rect={},{},{},{}",matched,r.left,r.top,r.right,r.bottom)};
}
}

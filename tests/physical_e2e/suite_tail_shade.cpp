// Purpose: verify B31 with an OS execution state and four captured colors.
// Entry: shade.
// Scope: screen reads limited to identified checkerboard points.
// Thread: foreground verifier controller.
// Ownership: power and shade requests expire or are dismissed on exit.
// Failure: preexisting simultaneous power requirements are inconclusive.
#include "suite_tail.h"
#include <powrprof.h>
#include <dwmapi.h>
#pragma comment(lib,"PowrProf.lib")

namespace physical::tail {
namespace {
HWND dimmer(DWORD host) {
    struct Match { DWORD pid; HWND window; } state{host,nullptr};
    EnumWindows([](HWND h,LPARAM ptr)->BOOL {
        auto& m=*reinterpret_cast<Match*>(ptr);
        constexpr LONG mask=WS_EX_LAYERED|WS_EX_TOPMOST|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE;
        wchar_t cls[128]{};
        if(!belongs(h,m.pid) || !IsWindowVisible(h) || (GetWindowLongPtrW(h,GWL_EXSTYLE)&mask)!=mask ||
           !GetClassNameW(h,cls,128) || wcscmp(cls,L"CoopTools.DevInspector.v1")) return TRUE;
        RECT r{};
        if(!GetWindowRect(h,&r) || r.right-r.left!=GetSystemMetrics(SM_CXVIRTUALSCREEN) ||
           r.bottom-r.top!=GetSystemMetrics(SM_CYVIRTUALSCREEN)) return TRUE;
        m.window=h;
        return FALSE;
    },reinterpret_cast<LPARAM>(&state));
    return state.window;
}
int matched(Context& c) {
    Screen screen;
    if(!screen.dc || FAILED(DwmFlush())) return -1;
    auto dc=CreateCompatibleDC(screen.dc);
    auto pixel=CreateCompatibleBitmap(screen.dc,1,1);
    auto old=dc && pixel?SelectObject(dc,pixel):nullptr;
    int count{};
    if(old) {
        for(int i=0;i<4;++i) {
            int x=c.rect.left+target_w*(1+2*(i%2))/4;
            int y=c.rect.top+target_h*(1+2*(i/2))/4;
            if(WindowFromPoint({x,y})==c.target && BitBlt(dc,0,0,1,1,screen.dc,x,y,SRCCOPY|CAPTUREBLT) &&
               GetPixel(dc,0,0)==colors[i]) ++count;
        }
        SelectObject(dc,old);
    }
    if(pixel) DeleteObject(pixel);
    if(dc) DeleteDC(dc);
    return count;
}
int power() {
    EXECUTION_STATE state{};
    if(CallNtPowerInformation(SystemExecutionState,nullptr,0,&state,sizeof(state))!=0) return -1;
    return int(state&(ES_DISPLAY_REQUIRED|ES_SYSTEM_REQUIRED));
}
}
Result shade(Context& c) {
    if(!activate(c.target) || dimmer(c.host_pid) ||
       !until(1200,[&]{return foreground(c.target) && matched(c)==4;}))
        return {false,"checker unavailable"};
    int before=power(),during=-1;
    Off off{c,31};
    bool awake=summon(c,31,"awake 1") && until(800,[&]{return (during=power())==3;});
    HWND shadeWindow{};
    BYTE alpha{};
    DWORD flags{},affinity{};
    bool layer=summon(c,31,"dim 45") && until(1000,[&]{
        shadeWindow=dimmer(c.host_pid);
        return shadeWindow && GetWindowDisplayAffinity(shadeWindow,&affinity) &&
            affinity==WDA_EXCLUDEFROMCAPTURE && GetLayeredWindowAttributes(shadeWindow,nullptr,&alpha,&flags) &&
            (flags&LWA_ALPHA) && alpha==115;
    });
    int exact=layer?matched(c):0;
    bool clear=summon(c,31,"off") && until(1500,[&]{return !dimmer(c.host_pid) && power()==before;});
    return {before>=0 && before!=3 && awake && exact==4 && clear,
        std::format("power={}->{} alpha={} WDA={} exact={}/4 reset={}",before,during,alpha,affinity,exact,clear)};
}
}

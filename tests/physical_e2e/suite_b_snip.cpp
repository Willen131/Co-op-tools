// Purpose: evaluate marked and undone CF_DIB crops independently.
// Entry: snip, annotation.
// Scope: 448x288 crop inside the verifier's checkerboard only.
// Thread: foreground controller.
// Ownership: adopt only fixture clipboard output.
// Failure: fail on foreign focus, unrelated pixels or missing undo.
#include "suite_b.h"
#include "checkerboard.h"
#include "clipboard_guard.h"
namespace physical::first {
namespace {
struct Marks {
    int box{},arrow{},wrong{},changed{};
    bool copied{};
    bool marked() const {return copied && box>=300 && arrow>=180 && !wrong;}
    J values() const {return {{"dib",copied},{"rectangle",box},{"arrow",arrow},{"unrelated",wrong},{"changed",changed}};}
};
bool drag(HWND h,POINT a,POINT b) {
    if(!input_desktop() || GetForegroundWindow()!=h || GetSystemMetrics(SM_SWAPBUTTON) ||
       GetAsyncKeyState(VK_LBUTTON)<0 || WindowFromPoint(a)!=h || WindowFromPoint(b)!=h ||
       !SetCursorPos(a.x,a.y)) return false;
    pump(30);
    INPUT input{};
    input.mi.dwFlags=MOUSEEVENTF_LEFTDOWN;
    if(GetForegroundWindow()!=h || SendInput(1,&input,sizeof(input))!=1) return false;
    Sleep(30);
    bool moved=SetCursorPos(b.x,b.y)!=FALSE;
    Sleep(45);
    input.mi.dwFlags=MOUSEEVENTF_LEFTUP;
    bool released=SendInput(1,&input,sizeof(input))==1;
    pump(90);
    return moved && released && GetForegroundWindow()==h;
}
Marks inspect(HWND h) {
    Marks m;
    if(!OpenClipboard(nullptr)) return m;
    auto owner=GetClipboardOwner();
    auto dib=(!owner || owner==h)?GetClipboardData(CF_DIB):nullptr;
    auto bytes=dib?static_cast<const BYTE*>(GlobalLock(dib)):nullptr;
    if(bytes) {
        auto decoded=checker::decode(bytes,GlobalSize(dib));
        if(decoded.checked) {
            for(int y=0;y<checker::height;++y) for(int x=0;x<checker::width;++x) {
                auto p=bytes+sizeof(BITMAPINFOHEADER)+4*((checker::height-1-y)*checker::width+x);
                auto rgb=RGB(p[2],p[1],p[0]);
                if(rgb==colors[(x>=224)+2*(y>=144)]) continue;
                ++m.changed;
                bool red=rgb==RGB(229,70,57);
                if(x>=250 && x<=400 && y>=20 && y<=120 &&
                   std::min({abs(x-260),abs(x-390),abs(y-30),abs(y-110)})<=6) m.box+=red;
                else if(x>=35 && x<=410 && y>=180 && y<=260) m.arrow+=red;
                else ++m.wrong;
            }
            if(!m.wrong || owner==h) m.copied=adopt_clipboard(h);
        }
        GlobalUnlock(dib);
    }
    if(!CloseClipboard()) m.copied=false;
    return m;
}
Marks capture(Context& c,bool undo) {
    if(visible(c.host_pid,L"CoopTools.CaptureSnip")) return {};
    SetForegroundWindow(c.target);
    pump(100);
    if(!checker::screen(c.rect,c.target).ok() || !uncovered(c.target,c.rect) ||
       GetForegroundWindow()!=c.target || !clipboard::unchanged() || !key(VK_F1)) return {};
    HWND h{};
    if(!until(4000,[&]{h=visible(c.host_pid,L"CoopTools.CaptureSnip");return h && GetForegroundWindow()==h;}))
        return {};
    auto at=[&](int x,int y){return POINT{c.rect.left+checker::margin+x,c.rect.top+checker::margin+y};};
    auto press=[&](WORD vk){bool sent=GetForegroundWindow()==h && key(vk);pump(50);return sent;};
    auto ctrl=[&](WORD vk){bool sent=GetForegroundWindow()==h && chord({VK_CONTROL,vk});pump(80);return sent;};
    Marks result;
    if(drag(h,at(0,0),at(checker::width-1,checker::height-1)) && checker::screen(c.rect,h).ok() &&
        press('1') && press(VK_TAB) && press(VK_RETURN) && drag(h,at(260,30),at(390,110)) &&
        press(VK_TAB) && press(VK_TAB) && press(VK_RETURN) && drag(h,at(50,220),at(380,220)) &&
        (!undo || (ctrl('Z') && ctrl('Z'))) && clipboard::unchanged() && ctrl('C') &&
        until(4500,[&]{return GetClipboardSequenceNumber()!=clipboard::sequence && !IsWindow(h);}))
        result=inspect(h);
    if(IsWindowVisible(h)) close_window(h,c.host_pid);
    pump(120);
    return result;
}
}
Result snip(Fixtures& f) {
    auto result=capture(f.c,false);
    return {result.marked(),result.values().dump()};
}
Result annotation(Fixtures& f) {
    auto marked=capture(f.c,false);
    if(!marked.marked()) return {false,marked.values().dump()};
    auto undone=capture(f.c,true);
    return {undone.copied && !undone.changed,
            J{{"before",marked.values()},{"after",undone.values()}}.dump()};
}
}

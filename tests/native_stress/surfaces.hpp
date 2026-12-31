// Purpose: Locate product windows and exercise focus transitions.
// Entry: coop_stress_runner --self-test or --run MODE.
// Scope: canonical portable build on an isolated desktop.
// Thread: controller thread owns each session.
// Ownership: session lifetime bounds all product processes and handles.
// Failure: reject missing evidence or an unsafe target.
#pragma once
#include "protocol.hpp"

enum class View { Home,Search,Clipboard,Ocr,Snip,Picker,Pin,QuickLook,Tray };
constexpr auto tools=std::array{View::Home,View::Search,View::Clipboard,View::Ocr,View::Snip,View::Picker,View::Pin};
const char* label(View v) {
    return std::array{"home","search","alt_v","ocr","snip","picker","pin_file","quicklook","tray"}[static_cast<size_t>(v)];
}
Target target(const Session& s,View v) {
    switch(v) {
    case View::Home:      return {s.uid,L"Zed::Window",L"Co-op Tools"};
    case View::Search:    return {s.uid,L"Zed::Window",L"Co-op Tools · 全局秒搜"};
    case View::Clipboard: return {s.uid,L"Zed::Window",L"Co-op Tools · 剪贴板时间轴"};
    case View::Ocr:       return {s.uid,L"Zed::Window",L"Co-op Tools · 识字工作台"};
    case View::QuickLook: return {s.uid,L"Zed::Window",L"Co-op Tools · 空格极速预览"};
    case View::Snip:      return {s.pid,L"CoopTools.CaptureSnip"};
    case View::Picker:    return {s.pid,L"CoopTools.DevInspector.v1"};
    case View::Pin:       return {s.pid,L"CoopTools.Pin"};
    case View::Tray:      return {s.pid,L"CoopTools.TrayMenu"};
    }
    throw Failure{"unknown surface"};
}
void press(const Session& s,HWND hwnd,UINT vk) {
    require(vk==VK_DOWN || vk==VK_SPACE || vk==VK_ESCAPE,"invalid navigation");
    LPARAM lp=1|(MapVirtualKeyW(vk,MAPVK_VK_TO_VSC)<<16);
    if(vk==VK_DOWN) lp|=1<<24;
    s.post(hwnd,WM_KEYDOWN,vk,lp);
    s.post(hwnd,WM_KEYUP,vk,lp|0xc0000000);
}
void requestView(const Session& s,View v) {
    switch(v) {
    case View::Home: s.post(s.control,WM_APP+11); break;
    case View::Search: s.post(s.control,WM_APP+4,3); break; // Alt+Space hook delivery
    case View::Clipboard: s.post(s.control,WM_HOTKEY,4,MAKELPARAM(MOD_ALT,'V')); break;
    case View::Ocr: s.post(s.control,WM_HOTKEY,10,MAKELPARAM(MOD_ALT,'X')); break;
    case View::Snip: s.post(s.control,WM_HOTKEY,1,MAKELPARAM(0,VK_F1)); break;
    case View::Picker: s.post(s.control,WM_HOTKEY,7,MAKELPARAM(MOD_WIN|MOD_SHIFT,'C')); break;
    case View::Pin: summonPin(s); break;
    case View::Tray: s.post(s.control,WM_APP+10,0,MAKELPARAM(WM_CONTEXTMENU,1)); break;
    default: throw Failure{"direct open unavailable"};
    }
}
HWND waitShown(const Session& s,View v,DWORD ms=3500) {
    auto t=target(s,v);
    if(!until(ms,[&] { s.alive(); return t.find(s.desk)!=nullptr; })) return nullptr;
    s.validate(t.found);
    return t.found;
}
void dismiss(const Session& s,View v) {
    auto t=target(s,v);
    if(auto h=t.find(s.desk)) {
        s.post(h,WM_CLOSE);
        require(until(2500,[&] { s.alive(); return !t.find(s.desk); }),"failed to dismiss");
    }
}
HWND openView(const Session& s,View v) {
    dismiss(s,v);
    if(v==View::QuickLook) {
        auto searchWindow=openView(s,View::Search);
        if(!searchWindow) return nullptr;
        Sleep(200);
        s.send(searchWindow,WM_SETFOCUS);
        for(auto letter:std::wstring_view(L"stprobe")) {
            s.post(searchWindow,WM_CHAR,letter,1);
            Sleep(20);
        }
        Sleep(600);
        press(s,searchWindow,VK_DOWN);
        Sleep(60);
        press(s,searchWindow,VK_SPACE);
    } else requestView(s,v);
    return waitShown(s,v);
}
void click(const Session& s,HWND h,int x,int y) {
    const LPARAM p=MAKELPARAM(x,y);
    s.post(h,WM_MOUSEMOVE,0,p);
    s.post(h,WM_LBUTTONDOWN,MK_LBUTTON,p);
    s.post(h,WM_LBUTTONUP,0,p);
}
// Observe the palette's shaded backdrop only. Discard all pixels in memory.
double brightness(const Session& s,HWND h) {
    s.validate(h);
    s.send(h,WM_NULL);
    RECT r{};
    require(GetClientRect(h,&r) && r.right>=600 && r.bottom>=350 && r.right<=8192 && r.bottom<=8192,"home bounds");
    BITMAPINFO bi{};
    auto& info=bi.bmiHeader;
    info.biSize=sizeof(info);
    info.biWidth=r.right;
    info.biHeight=-r.bottom;
    info.biPlanes=1;
    info.biBitCount=32;
    HDC dc=CreateCompatibleDC(nullptr);
    require(dc!=nullptr,"memory DC");
    void* bits{};
    auto bitmap=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&bits,nullptr,0);
    if(!bitmap) {DeleteDC(dc); throw Failure{"memory bitmap"};}
    auto previous=SelectObject(dc,bitmap);
    auto pixels=static_cast<DWORD*>(bits);
    std::fill_n(pixels,r.right*r.bottom,0u);
    const bool ok=previous && PrintWindow(h,dc,PW_CLIENTONLY|PW_RENDERFULLCONTENT) && GdiFlush();
    double sum=0,count=0;
    for(int y=r.bottom/4;y<r.bottom*3/4;y+=7)
        for(int x=10;x<r.right/10;x+=5) {
            DWORD p=pixels[y*r.right+x];
            sum+=GetRValue(p)+GetGValue(p)+GetBValue(p);
            count+=3;
        }
    SelectObject(dc,previous);
    DeleteObject(bitmap);
    DeleteDC(dc);
    require(ok && count>0 && sum>0,"palette pixels unavailable");
    return sum/count;
}
// Switch active windows only within the private desktop. Posted activation
// messages do not change the queue's actual focus or leave a modal menu.
using TestWindow=std::unique_ptr<std::remove_pointer_t<HWND>,decltype(&DestroyWindow)>;
TestWindow testWindow(const Session& s) {
    checkDesktop(s.desk,s.desktop);
    TestWindow window(CreateWindowExW(WS_EX_TOOLWINDOW,L"STATIC",L"Stress focus",WS_POPUP,
                                     0,0,32,32,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr),DestroyWindow);
    require(window!=nullptr,"focus window creation");
    ShowWindow(window.get(),SW_SHOWNOACTIVATE);
    return window;
}
void activate(HWND h) {
    SetActiveWindow(h);
    SetFocus(h);
    require(GetActiveWindow()==h && GetFocus()==h,"private focus unavailable");
}
struct FocusProbe {
    const Session& s;
    TestWindow sink=testWindow(s);
    DWORD attached{};
    ~FocusProbe() {
        if(attached) AttachThreadInput(GetCurrentThreadId(),attached,FALSE);
    }
    void prepare(HWND h,View v) {
        s.send(h,WM_NULL);
        if(v==View::Clipboard) return; // WS_EX_NOACTIVATE, never force it to take focus.
        const auto tid=GetWindowThreadProcessId(h,nullptr);
        require(tid && AttachThreadInput(GetCurrentThreadId(),tid,TRUE),"private queue attachment");
        attached=tid;
        s.validate(h);
        activate(h);
    }
    Clock::time_point transfer(HWND h,View v,J& row) const {
        s.validate(h);
        require(IsWindowVisible(h),"target hidden before switch");
        if(v==View::Tray) {
            GUITHREADINFO info{sizeof(info)};
            require(GetGUIThreadInfo(attached,&info) && info.hwndActive==h &&
                    info.hwndFocus==h,"tray popup inactive before switch");
            row["menu_active"]=info.hwndFocus==h;
            row["owner_active"]=info.hwndActive==h;
        } else if(v==View::Clipboard) {
            require(GetActiveWindow()!=sink.get() && GetFocus()!=h,"clipboard took focus");
        } else {
            require(GetActiveWindow()==h && GetFocus()==h,"target lost focus before switch");
        }
        const auto started=Clock::now();
        activate(sink.get());
        row["focus_transferred"]=true;
        row["sink_foreground"]=GetForegroundWindow()==sink.get();
        return started;
    }
};
void paletteCase(Session& s,bool outside) {
    auto& row=s.report["focus"][outside?"palette_backdrop":"palette_deactivate"];
    row={{"observed",false},{"hidden_250ms",false},{"entry","titlebar click, Ctrl+K palette"}};
    HWND h=openView(s,View::Home);
    require(h!=nullptr,"home unavailable");
    FocusProbe probe{s};
    if(!outside) probe.prepare(h,View::Home);
    Sleep(400);
    RECT r{};
    require(GetClientRect(h,&r)!=0,"home client bounds");
    const double before=brightness(s,h);
    click(s,h,r.right/2,MulDiv(23,static_cast<int>(GetDpiForWindow(h)),96));
    require(until(1300,[&]{return brightness(s,h)<before*0.88;}),"palette not visible");
    row["observed"]=true;
    const auto started=outside?Clock::now():probe.transfer(h,View::Home,row);
    if(outside) click(s,h,16,r.bottom/2);
    const bool hidden=until(250,[&] {return brightness(s,h)>before*0.95;});
    const double ms=elapsed(started);
    row["elapsed_ms"]=ms;
    row["hidden_250ms"]=hidden && ms<=250;
    if(!hidden || ms>250) s.failure("palette hide deadline");
    if(!hidden) press(s,h,VK_ESCAPE);
}
void focus(Session& s) {
    s.report["focus_protocol"]="private desktop active window switch and palette backdrop click";
    for(const auto v:{View::Search,View::QuickLook,View::Clipboard,View::Tray}) {
        auto& row=s.report["focus"][label(v)];
        row={{"observed",false},{"hidden_250ms",false}};
        try {
            FocusProbe probe{s};
            TestWindow source{nullptr,DestroyWindow};
            if(v==View::Clipboard) {
                source=testWindow(s);
                activate(source.get());
            }
            auto h=openView(s,v);
            require(h!=nullptr,"no visible target");
            probe.prepare(h,v);
            Sleep(180);
            auto t=target(s,v);
            require(t.find(s.desk)==h,"target already hidden");
            row["observed"]=true;
            if(source) require(GetActiveWindow()==source.get() && GetFocus()==source.get(),"source lost focus");
            const auto started=probe.transfer(h,v,row);
            const bool hidden=until(250,[&] {s.alive(); return !t.find(s.desk);});
            const double ms=elapsed(started);
            row["elapsed_ms"]=ms;
            row["hidden_250ms"]=hidden && ms<=250;
            if(!hidden || ms>250) s.failure("deactivation hide deadline");
        } catch(const Failure& e) {row["error"]=e.reason; s.failure(label(v));}
        s.save();
        dismiss(s,v);
        if(v==View::QuickLook) dismiss(s,View::Search);
    }
    for(bool outside:{true,false}) {
        try {paletteCase(s,outside);}
        catch(const Failure& e) {s.failure(e.reason);}
        dismiss(s,View::Home);
    }
}

// Purpose: drive real studio setup, bounded capture and MP4 export.
// Entry: recorder, zoom.
// Scope: opaque test monitor with inner 448x288 moving marker.
// Thread: foreground controller, no background desktop or audio input.
// Ownership: fresh studio window per recording and workspace-only files.
// Failure: refuse capture if selection, monitor coverage or focus is lost.
#include "suite_b.h"
#include <dwmapi.h>
namespace physical::first {
Result verify_video(const fs::path&);
namespace {
constexpr auto studio=L"CoopTools.CaptureStudio";
struct Motion {
    RECT region{};
    int dx{};
    static LRESULT CALLBACK paint(HWND h,UINT msg,WPARAM wp,LPARAM lp) {
        if(msg==WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if(msg==WM_NCCREATE)
            SetWindowLongPtrW(h,GWLP_USERDATA,LONG_PTR(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto s=reinterpret_cast<Motion*>(GetWindowLongPtrW(h,GWLP_USERDATA));
        if(!s || msg!=WM_PAINT) return DefWindowProcW(h,msg,wp,lp);
        PAINTSTRUCT ps{};
        auto dc=BeginPaint(h,&ps);
        SetDCBrushColor(dc,RGB(19,137,155));
        FillRect(dc,&ps.rcPaint,HBRUSH(GetStockObject(DC_BRUSH)));
        auto x=s->region.left+s->dx,y=s->region.top+115;
        RECT block{x,y,x+55,y+55};
        SetDCBrushColor(dc,RGB(247,10,218));
        FillRect(dc,&block,HBRUSH(GetStockObject(DC_BRUSH)));
        EndPaint(h,&ps);
        return 0;
    }
};
struct CloseStudio {
    Context& c;
    HWND h{};
    ~CloseStudio() {
        try {
            for(int n=0;n<4 && IsWindowVisible(h);++n) close_window(h,c.host_pid);
        } catch(...) {}
    }
    bool active() const {
        return belongs(h,c.host_pid) && input_desktop() && GetForegroundWindow()==h && IsWindowVisible(h);
    }
    bool send(UINT msg,WPARAM wp,LPARAM lp=0) const {
        DWORD_PTR result{};
        return active() && SendMessageTimeoutW(h,msg,wp,lp,SMTO_ABORTIFHUNG|SMTO_BLOCK,1200,&result);
    }
    bool press(WORD vk) const {
        if(!active() || !key(vk)) return false;
        pump(65);
        return active();
    }
    bool select(RECT monitor,RECT r) const {
        if(!press(VK_TAB) || !active() || !key(VK_RETURN)) return false;
        HWND selector{};
        if (!until(1200,[&] {
            selector=visible(c.host_pid,L"CoopTools.CaptureStudio.RegionSelector");
            return selector && GetForegroundWindow()==selector && !IsWindowVisible(h);
        })) return false;
        int vx=GetSystemMetrics(SM_XVIRTUALSCREEN),vy=GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw=GetSystemMetrics(SM_CXVIRTUALSCREEN),vh=GetSystemMetrics(SM_CYVIRTUALSCREEN);
        RECT vscreen=vw>0 && vh>0 ? RECT{vx,vy,vx+vw,vy+vh} : monitor;
        RECT got{};
        if(!(GetWindowLongPtrW(selector,GWL_EXSTYLE)&WS_EX_LAYERED) ||
           (GetWindowLongPtrW(h,GWL_EXSTYLE)&WS_EX_LAYERED) ||
           !GetWindowRect(selector,&got) || !EqualRect(&vscreen,&got)) return false;
        INPUT mouse{};
        mouse.type=INPUT_MOUSE;
        mouse.mi.dwFlags=MOUSEEVENTF_LEFTDOWN;
        if (!SetCursorPos(monitor.left+r.left,monitor.top+r.top) || !input_desktop() ||
            GetForegroundWindow()!=selector || SendInput(1,&mouse,sizeof(mouse))!=1) return false;
        pump(60);
        bool moved=GetForegroundWindow()==selector && SetCursorPos(monitor.left+r.right,monitor.top+r.bottom);
        pump(60);
        mouse.mi.dwFlags=MOUSEEVENTF_LEFTUP;
        if (SendInput(1,&mouse,sizeof(mouse))!=1 || !moved) return false;
        pump(100);
        if (!IsWindow(selector) || GetForegroundWindow()!=selector || !key(VK_RETURN)) return false;
        pump(250);
        return !IsWindow(selector) && active() && !(GetWindowLongPtrW(h,GWL_EXSTYLE)&WS_EX_LAYERED) &&
               GetWindowRect(h,&got) && !EqualRect(&monitor,&got) && chord({VK_SHIFT,VK_TAB});
    }
};
Result record_clip(Context& c,WORD tool) {
    auto path=c.work/(tool==14?L"record.mp4":L"autozoom.mp4");
    MONITORINFO info{};
    info.cbSize=sizeof(info);
    if(visible(c.host_pid,studio) || fs::exists(path) ||
       !GetMonitorInfoW(MonitorFromWindow(c.target,MONITOR_DEFAULTTONEAREST),&info))
        return {false,"recording precondition"};
    auto full=info.rcMonitor;
    RECT crop=c.rect,inside{};
    InflateRect(&crop,-16,-16);
    if(!IntersectRect(&inside,&crop,&full) || !EqualRect(&inside,&crop)) return {false,"monitor coverage"};
    Motion motion{crop};
    OffsetRect(&motion.region,-full.left,-full.top);
    WNDCLASSW wc{};
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpfnWndProc=Motion::paint;
    wc.lpszClassName=L"Coop.Physical.Motion";
    if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return {false,"motion class"};
    HWND cover=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,wc.lpszClassName,L"",WS_VISIBLE|WS_POPUP,
        full.left,full.top,full.right-full.left,full.bottom-full.top,nullptr,nullptr,wc.hInstance,&motion);
    std::unique_ptr<HWND__,decltype(&DestroyWindow)> guard(cover,DestroyWindow);
    CloseStudio panel{c};
    if(!cover || !SetCursorPos(crop.left+80,crop.top+100)) return {false,"no test surface"};
    SetForegroundWindow(cover);
    UpdateWindow(cover);
    pump(180);
    RECT seen{};
    if(!GetWindowRect(cover,&seen) || !EqualRect(&full,&seen) || !uncovered(cover,full) ||
       FAILED(DwmFlush()) || !summon(c,tool,"show") ||
       !until(3000,[&]{panel.h=visible(c.host_pid,studio);return panel.active();}) ||
       !panel.select(full,motion.region)) return {false,"safe recording crop unavailable"};
    pump(550);
    if(!uncovered(cover,crop) || !panel.press(VK_RETURN)) return {false,"blocked recording start"};
    auto start=Clock::now();
    int clicks=0;
    bool safe=true;
    while(elapsed(start)<1500) {
        if(!uncovered(cover,crop) || !panel.active()) {safe=false;break;}
        motion.dx=8+int(elapsed(start)*0.24);
        InvalidateRect(cover,&motion.region,FALSE);
        UpdateWindow(cover);
        int x=crop.left+motion.dx+24,y=crop.top+137;
        if(tool==15 && clicks<2 && elapsed(start)>270+clicks*660) {
            if(WindowFromPoint({x,y})!=cover || !click(x,y)) {safe=false;break;}
            ++clicks;
            SetForegroundWindow(panel.h);
        } else SetCursorPos(x,y);
        pump(19);
    }
    bool stopped=summon(c,tool,"stop");
    auto editor=[&]{
        wchar_t title[180]{};
        GetWindowTextW(panel.h,title,180);
        RECT r{};
        return panel.active() && wcslen(title)>6 && GetWindowRect(panel.h,&r)
            && r.bottom-r.top>MulDiv(360,GetDpiForWindow(panel.h),96);
    };
    if(!safe || !stopped || (tool==15 && clicks!=2) || !until(10000,editor))
        return {false,"recording integrity or editor activation failed"};
    pump(500);
    for(int n=0;n<10;++n) if(!panel.press(VK_TAB)) return {false,"MP4 action unavailable"};
    if(!panel.press(VK_RETURN)) return {false,"no export dialog"};
    RECT files{};
    if(!GetWindowRect(panel.h,&files) ||
       abs(files.bottom-files.top-MulDiv(350,GetDpiForWindow(panel.h),96))>2)
        return {false,"export dialog dimensions"};
    for(wchar_t ch:path.native()) if(!panel.send(WM_CHAR,ch,1)) return {false,"export filename"};
    if(!panel.press(VK_RETURN) || !until(25000,[&]{return editor() && fs::is_regular_file(path);}))
        return {false,"export timed out"};
    return verify_video(path);
}
}
Result recorder(Fixtures& f) {return record_clip(f.c,14);}
Result zoom(Fixtures& f) {return record_clip(f.c,15);}
}

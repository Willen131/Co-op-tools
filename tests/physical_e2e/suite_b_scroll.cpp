// Purpose: verify automatic scroll and stitched screen output.
// Entry: scroll.
// Scope: 480x320 opaque list inside the checkerboard bounds.
// Thread: foreground controller paints on product wheel input.
// Ownership: destroy the list and cancel on every unsuccessful export.
// Failure: bad band order, black gaps and short captures fail.
#include "suite_b.h"
namespace physical::first {
namespace {
constexpr int step=32,extent=step*36;
constexpr DWORD strips[]{0xe63946,0x2a9d8f,0xe9c46a};
struct List {int offset{},wheel{};};
LRESULT CALLBACK paint(HWND h,UINT msg,WPARAM wp,LPARAM lp) {
    if(msg==WM_NCCREATE)
        SetWindowLongPtrW(h,GWLP_USERDATA,LONG_PTR(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto s=reinterpret_cast<List*>(GetWindowLongPtrW(h,GWLP_USERDATA));
    if(s && msg==WM_MOUSEWHEEL) {
        ++s->wheel;
        s->offset=std::clamp(s->offset-step*GET_WHEEL_DELTA_WPARAM(wp)/WHEEL_DELTA,0,extent-target_h);
        InvalidateRect(h,nullptr,FALSE);
        UpdateWindow(h);
        return 0;
    }
    if(s && msg==WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC dc=BeginPaint(h,&ps);
        SetBkMode(dc,TRANSPARENT);
        SetTextColor(dc,RGB(255,255,255));
        for(int i=0;i<extent/step;++i) {
            int y=i*step-s->offset;
            RECT row{0,y,target_w,y+step};
            SetDCBrushColor(dc,colors[i%3]);
            FillRect(dc,&row,HBRUSH(GetStockObject(DC_BRUSH)));
            wchar_t label[48]{};
            int n=swprintf_s(label,L"Row %04d   physical scroll test",i);
            TextOutW(dc,16,y+6,label,n);
            for(int j=0;j<6;++j) if((i>>j)&1) {
                RECT marker{284+j*18,y+4,295+j*18,y+28};
                FillRect(dc,&marker,HBRUSH(GetStockObject(WHITE_BRUSH)));
            }
        }
        EndPaint(h,&ps);
        return 0;
    }
    return DefWindowProcW(h,msg,wp,lp);
}
}
Result scroll(Fixtures& f) {
    auto& c=f.c;
    WNDCLASSW wc{};
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpfnWndProc=paint;
    wc.lpszClassName=L"Coop.Physical.Scroll";
    if(!RegisterClassW(&wc)) return {false,"scroll fixture registration"};
    List list;
    auto r=c.rect;
    HWND h=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,wc.lpszClassName,L"",WS_POPUP|WS_VISIBLE,
                           r.left,r.top,target_w,target_h,nullptr,nullptr,wc.hInstance,&list);
    std::unique_ptr<HWND__,decltype(&DestroyWindow)> guard(h,DestroyWindow);
    if(!h) return {false,"scroll fixture creation"};
    SetForegroundWindow(h);
    UpdateWindow(h);
    pump(100);
    auto file=c.work/("scroll-"+f.token+".png");
    auto args="auto "+std::to_string(r.left)+" "+std::to_string(r.top)+" 480 320";
    if(!uncovered(h,r) || GetForegroundWindow()!=h || !summon(c,9,args))
        return {false,"scroll region unavailable"};
    auto safe=[&]{return WindowFromPoint({r.left+240,r.top+160})==h && uncovered(h,r);};
    bool moved=until(12500,[&]{return list.offset>=extent-target_h || !safe();});
    pump(450);
    bool saved=moved && list.offset==extent-target_h && safe() && summon(c,9,"save "+name(file)) &&
        until(6500,[&]{return fs::is_regular_file(file) && !visible(c.host_pid,L"CoopTools.Scroll");});
    if(!saved) summon(c,9,"cancel");
    auto image=saved?read_png(file):Raster{};
    int bad=0;
    if(image.w==target_w && image.h<=extent) {
        for(UINT y=0;y<image.h;++y) {
            for(UINT x:{5u,408u,470u}) bad+=image.at(x,y)!=strips[(y/step)%3];
            for(int j=0;j<6;++j) if(y%step==15)
                bad+=image.at(289+j*18,y)!=(((y/step)>>j)&1?0xffffff:strips[(y/step)%3]);
            for(UINT x=0;x<image.w;++x) bad+=image.at(x,y)==0;
        }
    } else ++bad;
    return {saved && list.wheel && list.offset==extent-target_h && image.h>2*target_h && !bad,
        J{{"wheel",list.wheel},{"offset",list.offset},{"height",image.h},{"wrong",bad}}.dump()};
}
}

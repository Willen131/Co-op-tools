// Purpose: measure PhotoViewer zoom using known color transitions.
// Entry: viewer.
// Scope: one generated image in a new directory and its own viewer PID.
// Thread: controller waits for the viewer render loop.
// Ownership: child process is held until its window closes.
// Failure: absent color transitions or unchanged width fail the measurement.
#include "suite_tail.h"

namespace physical::tail {
namespace {
struct Band {
    int left{},right{},y{};
    int width() const { return right-left; }
};
bool sample(HWND window,Band& band) {
    RECT r{};
    POINT origin{};
    if(!foreground(window) || !GetClientRect(window,&r) || !ClientToScreen(window,&origin)) return false;
    int mid=origin.x+r.right/2,y=origin.y+r.bottom/2;
    Screen screen;
    if(screen.at(window,mid,y)!=colors[3]) return false;
    int edges[2]{};
    for(int side=0;side<2;++side) {
        int step=side?1:-1;
        int low=0,high=r.right/2-2;
        while(low+1<high) {
            int d=(low+high)/2;
            auto rgb=screen.at(window,mid+step*d,y);
            if(rgb==CLR_INVALID) return false;
            if(rgb==colors[3]) low=d;
            else high=d;
        }
        edges[side]=mid+step*low;
        if(screen.at(window,edges[side]+step*12,y)!=colors[side]) return false;
    }
    band={edges[0],edges[1],y};
    return band.width()>48;
}
}
Result viewer(Context& c) {
    auto dir=c.work/L"viewer";
    auto path=dir/L"bands.png";
    Raster input{800,480,{}};
    for(UINT y=0;y<input.h;++y) for(UINT x=0;x<input.w;++x)
        input.pixels.push_back(x<300?0xe63946:x<500?0x2385c1:0x2a9d8f);
    Child child;
    if(!fs::create_directory(dir) || !save_png(path,input) ||
       !child.start(c,c.release/L"CoopTools_PhotoViewer.exe",L"\""+path.native()+L"\" --windowed",dir))
        return {false,"viewer launch failed"};
    HWND h{};
    Band before{},after{};
    bool shown=until(6000,[&]{return (h=visible(child.pid,L"CoopTools.PhotoViewer.Wnd"))!=nullptr;});
    bool focused=shown && activate(h);
    bool loaded=focused && until(3000,[&]{return sample(h,before);});
    bool zoom{};
    if(loaded) {
        POINT at{before.right-before.width()/6,before.y};
        INPUT wheel{};
        wheel.mi.dwFlags=MOUSEEVENTF_WHEEL;
        wheel.mi.mouseData=2*WHEEL_DELTA;
        if(SetCursorPos(at.x,at.y) && foreground(h) && WindowFromPoint(at)==h &&
           SendInput(1,&wheel,sizeof(INPUT))==1) {
            zoom=until(1800,[&]{
                if(!sample(h,after) || after.width()*10<before.width()*11) return false;
                double ratio=double(after.width())/before.width();
                double anchor=after.left+(at.x-before.left)*ratio;
                return std::abs(anchor-at.x)<5 && after.left<before.left;
            });
        }
    }
    RECT bounds{};
    GetWindowRect(h,&bounds);
    auto center=WindowFromPoint({(bounds.left+bounds.right)/2,(bounds.top+bounds.bottom)/2});
    close_window(h,child.pid);
    bool closed=until(2500,[&]{return child.exited();});
    return {loaded && zoom && closed,std::format("shown={} focused={} uncovered={} matched RGB={} band width={}->{} anchor fixed={} closed={}",
        shown,focused,shown && center==h,loaded,before.width(),after.width(),zoom,closed)};
}
}

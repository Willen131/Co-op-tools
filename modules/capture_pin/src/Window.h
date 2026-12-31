// Purpose: Layered BGRA rendering, anchored eight-way resize and 120 Hz wheel easing.
// Entry: PinWindow.
// Thread: Host UI, wake-only timer worker.
// Ownership: Module instance.
// Dependencies: Win32, C++20.
// Failure: propagate errors at the module boundary.
#pragma once
#include "Image.h"
#include <coop/ui_d2d/Acrylic.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <thread>
#include <cmath>

namespace coop::capture_pin {
constexpr UINT zoomTick=WM_APP+620;
constexpr UINT frameDue=WM_APP+621;
constexpr UINT coldDue=WM_APP+625;
constexpr UINT coldDone=WM_APP+626;
constexpr wchar_t pinClass[]=L"CoopTools.Pin";
inline UINT monitorDpi(HMONITOR mon,HWND fallback=nullptr) noexcept {
    using Fn=HRESULT(WINAPI*)(HMONITOR,int,UINT*,UINT*);
    static const auto fn=[]() noexcept -> Fn {
        HMODULE mod=GetModuleHandleW(L"shcore.dll");
        if(!mod) mod=LoadLibraryExW(L"shcore.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        return mod?reinterpret_cast<Fn>(GetProcAddress(mod,"GetDpiForMonitor")):nullptr;
    }();
    UINT dx=0,dy=0;
    if(mon && fn && SUCCEEDED(fn(mon,0,&dx,&dy)) && dx>0) return dx;
    const UINT wdpi=fallback?GetDpiForWindow(fallback):0;
    return wdpi?wdpi:96u;
}
inline int hit(RECT r,POINT p,int border) {
    const int col=p.x<r.left+border?0:p.x>=r.right-border?2:1;
    const int row=p.y<r.top+border?0:p.y>=r.bottom-border?2:1;
    constexpr int hits[3][3]={{HTTOPLEFT,HTTOP,HTTOPRIGHT},{HTLEFT,HTCAPTION,HTRIGHT},
                              {HTBOTTOMLEFT,HTBOTTOM,HTBOTTOMRIGHT}};
    return hits[row][col];
}
inline void resize(RECT& r,UINT edge,double aspect,UINT dpi=96) {
    if(!(aspect>0.0) || !std::isfinite(aspect)) return;
    const bool side=edge==WMSZ_LEFT || edge==WMSZ_RIGHT;
    const bool vertical=edge==WMSZ_TOP || edge==WMSZ_BOTTOM;
    double w=std::max(1.0,double(r.right-r.left)),h=std::max(1.0,double(r.bottom-r.top));
    if(vertical || (!side && w/h<aspect)) w=h*aspect;
    const double minBase=std::max(48.0,48.0*double(dpi?dpi:96u)/96.0);
    w=std::clamp(w,std::min(minBase,minBase*aspect),std::min(8192.0,8192.0*aspect));
    w=std::min(w,std::sqrt(16.0*1024*1024*aspect));
    h=w/aspect;
    const LONG width=std::max(1L,std::lround(w)),height=std::max(1L,std::lround(h));
    if(edge==WMSZ_LEFT || edge==WMSZ_TOPLEFT || edge==WMSZ_BOTTOMLEFT) r.left=r.right-width;
    else r.right=r.left+width;
    if(edge==WMSZ_TOP || edge==WMSZ_TOPLEFT || edge==WMSZ_TOPRIGHT) r.top=r.bottom-height;
    else r.bottom=r.top+height;
}
class ZoomClock {
    std::jthread worker;
    std::atomic<bool> pending{},running{};
public:
    void stop() {
        if(worker.joinable()) {worker.request_stop();worker.join();}
        pending=false;
        running=false;
    }
    void start(HWND w) {
        if(running.load()) return;
        if(worker.joinable()) worker.join();
        pending=false;
        running=true;
        worker=std::jthread([this,w](std::stop_token token) {
            HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
            using namespace std::chrono;
            auto due=steady_clock::now();
            while(!token.stop_requested()) {
                due+=nanoseconds(1000000000/120);
                auto now=steady_clock::now();
                if(now>due) due=now;
                LARGE_INTEGER delay{};
                delay.QuadPart=-std::max<LONGLONG>(1,duration_cast<nanoseconds>(due-now).count()/100);
                if(timer && SetWaitableTimer(timer,&delay,0,nullptr,nullptr,FALSE)) WaitForSingleObject(timer,20);
                else std::this_thread::sleep_until(due);
                if(!token.stop_requested() && !pending.exchange(true) && !PostMessageW(w,zoomTick,0,0)) break;
            }
            if(timer) CloseHandle(timer);
            running=false;
        });
    }
    void acknowledge() {pending=false;}
    ~ZoomClock(){stop();}
};
class LayerBuffer {
    HBITMAP dib{};
    HGDIOBJ old{};
    int width{},height{};
public:
    HDC dc{};
    DWORD* pixels{};
    LayerBuffer()=default;
    LayerBuffer(const LayerBuffer&)=delete;
    LayerBuffer& operator=(const LayerBuffer&)=delete;
    ~LayerBuffer(){reset();}
    void reset() noexcept {
        if(old) SelectObject(dc,old);
        if(dc) DeleteDC(dc);
        if(dib) DeleteObject(dib);
        dc=nullptr;old=nullptr;dib=nullptr;pixels=nullptr;width=0;height=0;
    }
    bool ensure(int w,int h) {
        if(w<=0 || h<=0) return false;
        if(pixels && width==w && height==h) return true;
        reset();
        BITMAPINFO bi{};
        bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth=w;bi.bmiHeader.biHeight=-h;
        bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;
        dc=CreateCompatibleDC(nullptr);
        if(!dc) return false;
        void* raw{};
        dib=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&raw,nullptr,0);
        auto previous=dib?SelectObject(dc,dib):nullptr;
        if(!previous || previous==HGDI_ERROR || !raw) {reset();return false;}
        old=previous;
        pixels=static_cast<DWORD*>(raw);
        width=w;height=h;
        return true;
    }
};
class PinWindow {
    ZoomClock clock;
    RECT origin{},target{};
    using Clock=std::chrono::steady_clock;
    Clock::time_point began{};
    bool zooming{};
    UINT played{};
    PTP_TIMER coldTimer{};
    std::atomic<UINT_PTR> coldToken{};
    static void CALLBACK onCold(PTP_CALLBACK_INSTANCE,void* context,PTP_TIMER) noexcept {
        auto& pin=*static_cast<PinWindow*>(context);
        PostMessageW(pin.hwnd,coldDue,pin.coldToken.load(std::memory_order_acquire),0);
    }
    PTP_TIMER timer{};
    std::atomic<UINT_PTR> generation{};
    static void CALLBACK due(PTP_CALLBACK_INSTANCE,void* context,PTP_TIMER) noexcept {
        auto& pin=*static_cast<PinWindow*>(context);
        PostMessageW(pin.hwnd,frameDue,pin.generation.load(std::memory_order_acquire),0);
    }
public:
    HWND hwnd{};
    RECT bounds{};
    Image image;
    size_t index{};
    unsigned group{};
    int opacity=100;
    uint64_t imageEpoch{};
    bool cooling{};
    LayerBuffer layer;
    void cancelCold() noexcept {
        if(coldTimer) {
            SetThreadpoolTimer(coldTimer,nullptr,0,0);
            WaitForThreadpoolTimerCallbacks(coldTimer,TRUE);
            CloseThreadpoolTimer(coldTimer);
            coldTimer=nullptr;
        }
        coldToken.fetch_add(1,std::memory_order_acq_rel);
    }
    void scheduleCold(bool hidden=false) {
        cancelCold();
        if(!hidden && (zooming || (image.frames.size()>1 && !paused))) return;
        if(std::none_of(image.frames.begin(),image.frames.end(),[](const Surface& s){return !s.pixels.empty();})) return;
        coldTimer=CreateThreadpoolTimer(onCold,this,nullptr);
        if(!coldTimer) return;
        LARGE_INTEGER delay{};
        delay.QuadPart=-10000LL*(hidden?1000:30000);
        FILETIME time{delay.LowPart,static_cast<DWORD>(delay.HighPart)};
        SetThreadpoolTimer(coldTimer,&time,0,0);
    }
    bool takeCold(WPARAM token) {
        if(!coldTimer || token!=coldToken.load(std::memory_order_acquire)) return false;
        cancelCold();
        layer.reset();
        return true;
    }
    void cool() {
        cancelCold();
        layer.reset();
        ++imageEpoch;
        cooling=false;
        image.cool();
    }
    void coldTick(WPARAM token) {
        if(takeCold(token)) {
            ++imageEpoch;
            cooling=false;
            image.cool();
        }
    }
    bool ghost{},paused{};
    ~PinWindow(){destroy();}
    void destroy() {
        cancelCold();
        layer.reset();
        ++imageEpoch;
        cooling=false;
        stopAnimation();
        stopZoom();
        if(hwnd) DestroyWindow(hwnd);
        hwnd=nullptr;
    }
    void stopAnimation() noexcept {
        if(timer) {
            SetThreadpoolTimer(timer,nullptr,0,0);
            WaitForThreadpoolTimerCallbacks(timer,TRUE);
            CloseThreadpoolTimer(timer);
            timer=nullptr;
        }
        generation.fetch_add(1,std::memory_order_acq_rel);
    }
    void animate() {
        if(paused || image.frames.size()<2 || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
            stopAnimation();
            return;
        }
        if(timer) {
            SetThreadpoolTimer(timer,nullptr,0,0);
            WaitForThreadpoolTimerCallbacks(timer,TRUE);
        } else {
            timer=CreateThreadpoolTimer(due,this,nullptr);
            if(!timer) {paused=true;ui_d2d::ShowGlobalToast(L"动图播放已暂停，无法启动计时器");return;}
        }
        generation.fetch_add(1,std::memory_order_acq_rel);
        LARGE_INTEGER delay{};
        delay.QuadPart=-10000LL*image.frames[index].delay;
        FILETIME time{delay.LowPart,static_cast<DWORD>(delay.HighPart)};
        SetThreadpoolTimer(timer,&time,0,0);
    }
    bool tick(WPARAM token) {
        if(!timer || token!=generation.load(std::memory_order_acquire) || paused || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
        if(++index==image.frames.size()) {
            if(image.loops && ++played>image.loops) {
                index=image.frames.size()-1;
                paused=true;
            } else index=0;
        }
        animate();
        return true;
    }
    void zoom(int delta,POINT anchor) {
        if(!delta || !image.w || !image.h) return;
        GetWindowRect(hwnd,&origin);
        const double unit=zooming?target.right-target.left:origin.right-origin.left;
        const double factor=std::pow(1.12,std::clamp(delta/120.0,-8.0,8.0));
        target=origin;
        target.right=target.left+std::lround(unit*factor);
        resize(target,WMSZ_RIGHT,double(image.w)/image.h,GetDpiForWindow(hwnd));
        const double sx=1.0-double(target.right-target.left)/std::max(1L,origin.right-origin.left);
        const double sy=1.0-double(target.bottom-target.top)/std::max(1L,origin.bottom-origin.top);
        OffsetRect(&target,std::lround((anchor.x-origin.left)*sx),std::lround((anchor.y-origin.top)*sy));
        began=Clock::now();
        clock.start(hwnd);
        zooming=true;
    }
    void stopZoom() {clock.stop();zooming=false;}
    void step() {
        clock.acknowledge();
        if(!zooming) return;
        const double t=std::min(1.0,std::chrono::duration<double>(Clock::now()-began).count()/0.14);
        const double f=1-std::pow(1-t,3);
        auto mix=[&](LONG a,LONG b){return a+std::lround((b-a)*f);};
        RECT r{mix(origin.left,target.left),mix(origin.top,target.top),
               mix(origin.right,target.right),mix(origin.bottom,target.bottom)};
        SetWindowPos(hwnd,nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOACTIVATE|SWP_NOZORDER);
        if(t>=1) {stopZoom();scheduleCold();}
    }
    bool render(unsigned rgb) {
        if(!image.w || !image.h) return false;
        const bool wasCold=index<image.frames.size() && image.frames[index].pixels.empty();
        if(!image.warm(index)) return false;
        if(wasCold) {++imageEpoch;cooling=false;}
        const auto& data=image.frames[index].pixels;
        if(data.size()<size_t(image.w)*image.h) return false;
        RECT r{};
        GetWindowRect(hwnd,&r);
        int w=r.right-r.left,h=r.bottom-r.top;
        if(w<=0 || h<=0 || int64_t(w)*h>16*1024*1024) return false;
        if(!layer.ensure(w,h)) return false;
        DWORD* dest=layer.pixels;
        const int border=group?std::max(2,MulDiv(3,GetDpiForWindow(hwnd),96)):0;
        const uint64_t xStep=(uint64_t(image.w)<<32)/w;
        for(int y=0;y<h;++y) {
            const size_t row=(uint64_t(y)*image.h/h)*image.w;
            uint64_t sourceX=xStep/2;
            for(int x=0;x<w;++x,sourceX+=xStep) {
                DWORD pixel=data[row+(sourceX>>32)];
                DWORD a=pixel>>24;
                if(a!=255) {
                    const DWORD rb=((pixel&0xff00ff)*a>>8)&0xff00ff;
                    const DWORD g=((pixel&0xff00)*a>>8)&0xff00;
                    pixel=(std::max(1ul,a)<<24)|rb|g;
                }
                if(x<border || y<border || x>=w-border || y>=h-border) pixel=0xff000000|rgb;
                *dest++=pixel;
            }
        }
        SIZE size{w,h};
        POINT src{},dst{r.left,r.top};
        BLENDFUNCTION blend{AC_SRC_OVER,0,static_cast<BYTE>(MulDiv(ghost?130:255,opacity,100)),AC_SRC_ALPHA};
        return UpdateLayeredWindow(hwnd,nullptr,&dst,&size,layer.dc,&src,0,&blend,ULW_ALPHA)!=FALSE;
    }
};
}

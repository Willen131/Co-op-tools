// Purpose: compare visible samples and decoded DIB pixels to the fixture.
// Entry: screen, decode and capture_self_test.
// Scope: 32-bit BI_RGB with the exact requested crop dimensions.
// Thread: desktop test controller only.
// Ownership: no retained system bitmaps or screenshot files.
// Failure: fail on black, misaligned, cropped or malformed imagery.
#pragma once
#include "physical.h"
#include <array>
#include <cstring>
#include <dwmapi.h>

namespace physical::checker {
constexpr int margin=16, width=target_w-2*margin, height=target_h-2*margin;
struct Pixels {
    std::array<COLORREF,4> centers{};
    int checked{}, black{}, wrong{};
    bool ok() const { return checked && !wrong && !black; }
    void add(int quadrant,COLORREF pixel,bool center) {
        if (center) centers[quadrant]=pixel;
        ++checked;
        black+=pixel==0;
        wrong+=pixel!=colors[quadrant];
    }
};
inline Pixels screen(const RECT& r,HWND expected) {
    Pixels result{};
    if (!expected || FAILED(DwmFlush()) || FAILED(DwmFlush())) return result;
    auto dc=GetDC(nullptr);
    if (!dc) return result;
    HDC copy=CreateCompatibleDC(dc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth=target_w;
    bmi.bmiHeader.biHeight=-target_h;
    bmi.bmiHeader.biPlanes=1;
    bmi.bmiHeader.biBitCount=32;
    bmi.bmiHeader.biCompression=BI_RGB;
    BYTE* bits=nullptr;
    HBITMAP frame=copy ? CreateDIBSection(dc,&bmi,DIB_RGB_COLORS,reinterpret_cast<void**>(&bits),nullptr,0) : nullptr;
    HGDIOBJ old=frame ? SelectObject(copy,frame) : nullptr;
    const bool captured=old && bits &&
        BitBlt(copy,0,0,target_w,target_h,dc,r.left,r.top,SRCCOPY|CAPTUREBLT) && GdiFlush();
    for (int y:{-80,-1,0,80}) for (int x:{-120,-1,0,120}) {
        POINT p{r.left+target_w/2+x,r.top+target_h/2+y};
        int index=2*(y>=0)+(x>=0);
        COLORREF value=CLR_INVALID;
        if (captured && WindowFromPoint(p)==expected) {
            const BYTE* px=bits+4*((p.y-r.top)*target_w+(p.x-r.left));
            value=RGB(px[2],px[1],px[0]);
        }
        result.add(index,value,(x==-120 || x==120) && (y==-80 || y==80));
    }
    if (old) SelectObject(copy,old);
    if (frame) DeleteObject(frame);
    if (copy) DeleteDC(copy);
    ReleaseDC(nullptr,dc);
    return result;
}
inline Pixels decode(const BYTE* bytes,size_t size) {
    BITMAPINFOHEADER info{};
    if (!bytes || size<sizeof(info)+4*width*height) return {};
    std::memcpy(&info,bytes,sizeof(info));
    if (info.biSize!=sizeof(info) || info.biWidth!=width || info.biHeight!=height ||
        info.biBitCount!=32 || info.biPlanes!=1 || info.biCompression!=BI_RGB || info.biClrUsed) return {};
    Pixels result{};
    for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
        auto p=bytes+sizeof(info)+4*((height-1-y)*width+x);
        int index=(x>=width/2)+2*(y>=height/2);
        result.add(index,RGB(p[2],p[1],p[0]),x%(width/2)==width/4 && y%(height/2)==height/4);
    }
    return result;
}
inline Pixels read_bitmap() {
    auto bitmap=GetClipboardData(CF_DIB);
    if (!bitmap) return {};
    auto bytes=static_cast<const BYTE*>(GlobalLock(bitmap));
    if (!bytes) return {};
    auto result=decode(bytes,GlobalSize(bitmap));
    GlobalUnlock(bitmap);
    return result;
}
}

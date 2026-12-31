// Purpose: inspect the rendered GPUI sidebar and Settings controls in client DIPs.
// Entry: chaos::Frame::read and tap.
// Scope: foreground shell client and owned pixels only.
// Thread: verifier controller.
// Ownership: transient DIB surface and DC, no screenshot export.
// Failure: unknown layouts or covered click targets stop input.
#pragma once
#include "release_session.h"
#include <dwmapi.h>
#include <cmath>

namespace physical::chaos {
struct Frame {
    DWORD pid;
    HWND w;
    POINT origin{};
    int dpi{},width{},height{},stride{};
    std::vector<DWORD> pixels;
    Frame(DWORD owner,HWND window):pid(owner),w(window) {
        RECT r{};
        dpi=int(GetDpiForWindow(w));
        require(dpi>=96 && ClientToScreen(w,&origin) && GetClientRect(w,&r),"GPUI geometry");
        width=MulDiv(r.right,96,dpi);
        height=MulDiv(r.bottom,96,dpi);
        stride=r.right;
        require(width>=1000 && height>=650 && r.right<=8192 && r.bottom<=8192 &&
            origin.x>=0 && origin.y>=0 && origin.x+r.right<=GetSystemMetrics(SM_CXSCREEN) &&
            origin.y+r.bottom<=GetSystemMetrics(SM_CYSCREEN),"GPUI home must fit primary display");
        pixels.resize(size_t(stride)*size_t(r.bottom));
    }
    int scale(int dip) const { return MulDiv(dip, dpi,96); }
    void guard() const {
        DWORD owner{};
        POINT p{};
        RECT r{};
        require(input_desktop(),"page input desktop changed");
        const auto foreground=GetForegroundWindow();
        if(foreground!=w) {
            DWORD other{};
            GetWindowThreadProcessId(foreground,&other);
            throw std::runtime_error(!foreground?"page foreground lost":other==pid?
                "another GPUI window took focus":"page foreground changed process");
        }
        require(GetWindowThreadProcessId(w,&owner) && owner==pid && IsWindowVisible(w) &&
                !IsIconic(w),"GPUI home hidden or replaced");
        require(ClientToScreen(w,&p) && origin.x==p.x && origin.y==p.y,"GPUI origin changed");
        require(GetClientRect(w,&r) && r.right==stride && size_t(stride)*r.bottom==pixels.size(),
                "GPUI client size changed");
    }
    void tap(int x,int y) const {
        guard();
        POINT p{origin.x+scale(x),origin.y+scale(y)};
        require(x>0 && x<width && y>0 && y<height && WindowFromPoint(p)==w &&
                SetCursorPos(p.x,p.y),"occluded GPUI control");
        pump(38);
        guard();
        require(WindowFromPoint(p)==w,"GPUI control covered after hover");
        POINT cursor{};
        require(GetCursorPos(&cursor) && cursor.x==p.x && cursor.y==p.y,"GPUI pointer moved during hover");
        require(!(GetAsyncKeyState(VK_LBUTTON)&0x8000),"GPUI left button held");
        require(click(p.x,p.y),"GPUI click dispatch failed");
        pump(35);
        guard();
        // Park below the sidebar navigation list and clear of the 48-DIP drag titlebar.
        require(SetCursorPos(origin.x+scale(60),origin.y+scale(460))!=FALSE,"cursor parking");
    }
    void read() {
        guard();
        require(SUCCEEDED(DwmFlush()),"composition");
        HDC screen=GetDC(nullptr);
        require(screen!=nullptr,"desktop DC");
        HDC memory=CreateCompatibleDC(screen);
        BITMAPINFO bmi{};
        auto& info=bmi.bmiHeader;
        info.biSize=sizeof(info);
        info.biWidth=stride;
        info.biHeight=-LONG(pixels.size()/stride);
        info.biPlanes=1;
        info.biBitCount=32;
        void* bits{};
        auto dib=CreateDIBSection(screen,&bmi,DIB_RGB_COLORS,&bits,nullptr,0);
        auto old=memory && dib ? SelectObject(memory,dib) : nullptr;
        bool ok=old && BitBlt(memory,0,0,stride,-info.biHeight,screen,origin.x,origin.y,SRCCOPY) && GdiFlush();
        if (ok) std::memcpy(pixels.data(),bits,pixels.size()*4);
        if (old) SelectObject(memory,old);
        if (dib) DeleteObject(dib);
        if (memory) DeleteDC(memory);
        ReleaseDC(nullptr,screen);
        require(ok,"GPUI pixel capture");
        guard();
    }
    DWORD at(int x,int y) const { return pixels.at(size_t(scale(y))*stride+scale(x))&0xffffff; }
    unsigned long long digest(int left,int top,int right,int bottom) const {
        unsigned long long value=14695981039346656037ull;
        for (int y=top;y<bottom;++y) for (int x=left;x<right;++x)
            value=(value^at(x,y))*1099511628211ull;
        return value;
    }
};
}

// Purpose: Timed, explicit desktop recording without a studio window
// Entry: wmain
// Layer: L4 capture_studio
// Thread: Console main thread
// Ownership: Session-local recording and atomic output
// License: GPL-3.0
#include "media.h"
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <cerrno>

using namespace coop::capture_studio;
static int number(const wchar_t* text,int low,int high) {
    wchar_t* end=nullptr;
    errno=0;
    long value=wcstol(text,&end,10);
    if (errno || end==text || *end || value<low || value>high) throw std::invalid_argument("number");
    return int(value);
}
int wmain(int argc,wchar_t** argv) try {
    if (argc<3) {
        std::cerr<<"coop_studio_record OUTPUT.mp4|.gif|.webp SECONDS [--fps 30|60] "
                    "[--region X Y WIDTH HEIGHT] [--audio off|system|mic|both] [--no-cursor] [--zoom] [--gdi]\n";
        return 2;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto output=fs::absolute(argv[1]);
    if (fs::exists(output)) throw std::runtime_error("destination exists");
    auto ext=output.extension().wstring();
    Format format;
    if (!_wcsicmp(ext.c_str(),L".mp4")) format=Format::Mp4;
    else if (!_wcsicmp(ext.c_str(),L".gif")) format=Format::Gif;
    else if (!_wcsicmp(ext.c_str(),L".webp")) format=Format::WebP;
    else throw std::invalid_argument("extension");
    int seconds=number(argv[2],1,86400);
    RECT rect{0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};
    CaptureControl control;
    control.stage=[](const char* name) {
        std::cerr<<GetTickCount64()<<" ms  "<<name<<'\n';
    };
    Edit edit;
    edit.zoom=edit.canvas=false;
    Audio audio=Audio::Off;
    for (int i=3;i<argc;++i) {
        std::wstring_view arg=argv[i];
        if (arg==L"--fps" && i+1<argc) control.frameRate=number(argv[++i],30,60);
        else if (arg==L"--region" && i+4<argc) {
            rect.left=number(argv[++i],-100000,100000);
            rect.top=number(argv[++i],-100000,100000);
            rect.right=rect.left+number(argv[++i],16,16382);
            rect.bottom=rect.top+number(argv[++i],16,16382);
        } else if (arg==L"--no-cursor") control.cursor=false;
        else if (arg==L"--zoom") edit.zoom=edit.canvas=true;
        else if (arg==L"--gdi") control.gdiOnly=true;
        else if (arg==L"--audio" && i+1<argc) {
            std::wstring_view value=argv[++i];
            if (value==L"system") audio=Audio::Loopback;
            else if (value==L"mic") audio=Audio::Microphone;
            else if (value==L"both") audio=Audio::Both;
            else if (value==L"off") audio=Audio::Off;
            else throw std::invalid_argument("audio");
        } else throw std::invalid_argument("arguments");
    }
    if (audio!=Audio::Off && format!=Format::Mp4) throw std::invalid_argument("audio requires MP4");
    control.frameLimit=seconds*control.frameRate;
    std::atomic_int progress{};
    auto recording=recordMonitor({},output.parent_path(),rect,audio,progress,control);
    edit.frameRate=recording->frameRate;
    edit.trim(0,recording->count(),recording->count());
    exportClip({},*recording,edit,format,output,progress);
    std::cout<<"frames="<<recording->count()<<" dxgi="<<control.duplicated<<" gdi="<<control.fallback
             <<" rejected="<<control.rejected<<" late="<<control.late<<" blits="<<control.blits
             <<" gdi_avg_ms="<<(control.blits?control.blitTime/10000./control.blits:0.)
             <<" gdi_max_ms="<<control.worstBlit/10000.
             <<" pickup_max_ms="<<control.worstPickup/10000.<<"\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr<<"Recording failed: "<<e.what()<<'\n';
    return 1;
}

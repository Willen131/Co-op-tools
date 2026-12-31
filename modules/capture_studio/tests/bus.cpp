// Purpose: Host frame dispatch, registration rollback and toolbar lifetime
// Entry: main
// Layer: L4 tests
// Thread: UI test process, no recording
// Ownership: Test-owned windows only
// License: GPL-3.0
#include "../src/session.h"
#include <coop/KernelIpc.hpp>
#include <windows.h>
#include <dwmapi.h>
#include "memory.h"
#include <cmath>
#include <stdexcept>
#include <iostream>
#include <source_location>
using namespace coop;
using namespace coop::capture_studio;
[[noreturn]] static void fail(const char* expression,
                              std::source_location where=std::source_location::current()) {
    // The capture worker forwards errors to the UI as a generic status.
    std::cerr<<"bus.cpp:"<<where.line()<<" "<<where.function_name()<<": "<<expression<<'\n';
    throw std::runtime_error("studio bus assertion failed");
}
#define check(expr) do { if (!(expr)) fail(#expr); } while (false)
struct Occupied final:IToolModule {
    Status OnSummon(const Summon&) noexcept override { return Status::Failed; }
    void OnDismiss() noexcept override {}
    void OnTrimMemory(TrimLevel) noexcept override {}
    void OnPowerStateChange(PowerState) noexcept override {}
};
static HWND studioWindow() {
    HWND result=nullptr;
    EnumThreadWindows(GetCurrentThreadId(),[](HWND window,LPARAM arg)->BOOL {
        wchar_t name[64]{};
        GetClassNameW(window,name,64);
        if (std::wstring_view(name)==L"CoopTools.CaptureStudio") *reinterpret_cast<HWND*>(arg)=window;
        return TRUE;
    },reinterpret_cast<LPARAM>(&result));
    return result;
}
// Independent CTest invocations may share the same working directory.
static const fs::path editorCache=fs::path("editor-cache")/std::to_string(GetCurrentProcessId());
static std::unique_ptr<Recording> synthetic(std::stop_token,const fs::path&,RECT area,Audio audio,std::atomic_int&,CaptureControl&) {
    check(audio==Audio::Both);
    check(area.right-area.left==320 && area.bottom-area.top==180);
    auto clip=std::make_unique<Recording>(editorCache,320,180,true);
    std::vector<float> tone(2*samplesPerFrame);
    for (int i=0;i<60;++i) {
        Pixels pixels(320*180,0xff559966);
        for (int y=20;y<120;++y) pixels[y*320+i*4]=0xffffffff;
        clip->append(pixels.data(),i);
        for (int j=0;j<samplesPerFrame;++j) tone[2*j]=tone[2*j+1]=float(.2*sin(j*.07)*i/60);
        clip->sound(i*samplesPerFrame,tone);
    }
    clip->clicks.push_back({10,.2,.6});
    clip->finish();
    check(clip->count()==60);
    return clip;
}
static void drainMessages() {
    MSG msg{};
    while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
}
static void waitForTitle(HWND window,std::wstring_view value,
                         std::source_location where=std::source_location::current()) {
    auto until=GetTickCount64()+10000;
    wchar_t title[200]{};
    do {
        drainMessages();
        UpdateWindow(window);
        GetWindowTextW(window,title,200);
        if (std::wstring_view(title).find(value)!=std::wstring_view::npos) return;
        MsgWaitForMultipleObjects(0,nullptr,FALSE,20,QS_ALLINPUT);
    } while (GetTickCount64()<until);
    const auto message=L"expected ["+std::wstring(value)+L"] last title ["+title+L"]";
    char utf8[1024]{};
    WideCharToMultiByte(CP_UTF8,0,message.c_str(),-1,utf8,sizeof utf8,nullptr,nullptr);
    std::cerr<<utf8<<'\n';
    fail("editor title timeout",where);
}
static void editor() {
    const fs::path recordings="data/recordings";
    const auto countVideos=[&] {
        size_t n=0;
        if (fs::exists(recordings)) for (const auto& file:fs::directory_iterator(recordings))
            if (file.path().extension()==L".mp4" && file.file_size()>0) ++n;
        return n;
    };
    const auto prior=countVideos();
    check(fs::create_directories(editorCache));
    CommandBus testBus;
    check(registerSession(testBus,synthetic)==Status::Ok);
    check(testBus.Dispatch(Summon{ToolId::AutoZoom})==Status::Ok);
    auto window=studioWindow();
    check(window!=nullptr);
    SendMessageW(window,WM_KEYDOWN,VK_TAB,0);
    SendMessageW(window,WM_KEYDOWN,VK_RETURN,0);
    auto selector=FindWindowW(L"CoopTools.CaptureStudio.RegionSelector",nullptr);
    check(selector && selector!=window && IsWindowVisible(selector) && !IsWindowVisible(window));
    check((GetWindowLongPtrW(selector,GWL_EXSTYLE)&WS_EX_LAYERED)!=0);
    check(!(GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_LAYERED));
    SendMessageW(selector,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(330,190));
    SendMessageW(selector,WM_LBUTTONUP,0,MAKELPARAM(10,10));
    check(IsWindow(selector) && IsWindowVisible(selector));
    SendMessageW(selector,WM_KEYDOWN,VK_RETURN,0);
    SendMessageW(selector,WM_KEYUP,VK_RETURN,0);
    check(!IsWindow(selector) && IsWindowVisible(window));
    check(!(GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_LAYERED));
    SendMessageW(window,WM_KEYDOWN,VK_TAB,0);
    SendMessageW(window,WM_KEYDOWN,VK_RETURN,0);
    // Enable both sources and check the actual worker input after cancelling and restarting countdown.
    for (int i=0;i<3;++i) SendMessageW(window,WM_KEYDOWN,VK_TAB,0);
    SendMessageW(window,WM_KEYDOWN,VK_SPACE,0); // system audio
    SendMessageW(window,WM_KEYDOWN,VK_TAB,0);
    SendMessageW(window,WM_KEYDOWN,VK_SPACE,0); // microphone
    for (int i=0;i<3;++i) SendMessageW(window,WM_KEYDOWN,VK_TAB,0); // zoom, close, record
    SendMessageW(window,WM_KEYDOWN,VK_RETURN,0);
    SendMessageW(window,WM_KEYDOWN,VK_ESCAPE,0);
    check(studioWindow()==window);
    SendMessageW(window,WM_KEYDOWN,VK_RETURN,0);
    SendMessageW(window,WM_KEYDOWN,VK_RETURN,0);
    waitForTitle(window,L"00:00.00 – 00:02.00");
    RECT rect{};
    check(GetClientRect(window,&rect));
    double scale=GetDpiForWindow(window)/96.;
    int margin=int(std::round(18*scale)), y=rect.bottom-int(std::round(68*scale));
    int x=margin+(rect.right-2*margin)/4;
    SendMessageW(window,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(margin,y));
    SendMessageW(window,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(x,y));
    SendMessageW(window,WM_LBUTTONUP,0,MAKELPARAM(x,y));
    waitForTitle(window,L"00:00.50 – 00:02.00");
    for (int i=0;i<10;++i) SendMessageW(window,WM_KEYDOWN,VK_RIGHT,0);
    SendMessageW(window,WM_KEYDOWN,'S',0);
    for (int i=0;i<10;++i) SendMessageW(window,WM_KEYDOWN,VK_RIGHT,0);
    SendMessageW(window,WM_KEYDOWN,'S',0);
    SendMessageW(window,WM_KEYDOWN,VK_LEFT,0);
    SendMessageW(window,WM_KEYDOWN,VK_DELETE,0);
    waitForTitle(window,L"00:00.50 – 00:01.66");
    SendMessageW(window,WM_KEYDOWN,VK_SPACE,0);
    waitForTitle(window,L"00:01.63");
    check(testBus.Dispatch(Dismiss{ToolId::AutoZoom})==Status::Ok);
    check(!studioWindow());
    check(countVideos()>prior);
    check(fs::is_empty(editorCache));
    check(fs::remove(editorCache));
}
int main() try {
    check(GetFileAttributesW(L"portable.flag")!=INVALID_FILE_ATTRIBUTES);
    wchar_t image[32768]{};
    const auto imageLen=GetModuleFileNameW(nullptr,image,32768);
    check(imageLen && imageLen<32768 && fs::equivalent(fs::path(image).parent_path(),fs::current_path()));
    CommandBus bus;
    check(bus.Register(ToolId::AutoZoom,std::make_unique<Occupied>())==Status::Ok);
    check(capture_studio::Register(bus)==Status::AlreadyRegistered);
    check(!bus.Contains(ToolId::Recorder));
    check(bus.Unregister(ToolId::AutoZoom)==Status::Ok);
    check(capture_studio::Register(bus)==Status::Ok);
    auto send=[&](Command command,Status expected=Status::Ok,
                  std::source_location where=std::source_location::current()) {
        std::array<uint8_t,256> bytes{},ack{};
        auto count=EncodeCommand({1,command},bytes);
        auto size=coop_dispatch_frame_v1(&bus,bytes.data(),count,ack.data(),ack.size());
        if (size!=20 || ack[10]!=static_cast<uint8_t>(expected)) {
            std::cerr<<"ACK bytes="<<size<<" expected=20 status="<<int(ack[10])<<" expected="<<int(expected)<<'\n';
            fail("coop_dispatch_frame_v1",where);
        }
    };
    send(Summon{ToolId::Recorder,"start"},Status::InvalidArgument);
    send(Summon{ToolId::AutoZoom,"stop"},Status::Busy);
    check(bus.Unregister(ToolId::Recorder)==Status::Ok);
    check(bus.Unregister(ToolId::AutoZoom)==Status::Ok);
    check(registerSession(bus,synthetic)==Status::Ok);
    const auto before=videoMemory();
    editor();
    for (ToolId id:{ToolId::Recorder,ToolId::AutoZoom}) {
        send(Summon{id,"show"});
        HWND window=studioWindow();
        check(window);
        check(IsWindowVisible(window));
        for (const char* theme:{"theme blue dark","theme clay light","theme blue system"}) {
            send(Summon{id,theme});
            UpdateWindow(window);
            RECT box{};
            check(GetClientRect(window,&box));
            if (box.right<=250 || box.bottom<=50)
                std::cerr<<theme<<" client="<<box.right<<"x"<<box.bottom<<'\n';
            check(box.right>250 && box.bottom>50);
            send(TrimMemory{TrimLevel::Critical});
        }
        send(PowerStateChange{PowerState::Suspend});
        send(Dismiss{id});
        check(!studioWindow());
    }
    DWORD gdi=0,user=0;
    for (int i=0;i<100;++i) {
        send(Summon{ToolId::AutoZoom});
        UpdateWindow(studioWindow());
        send(Dismiss{ToolId::AutoZoom});
        check(!studioWindow());
        drainMessages();
        // A destroyed window can still count as a USER object until the
        // next composition. Synchronize both samples before comparing them.
        if (i==19 || i==99) {
            check(SUCCEEDED(DwmFlush()));
            drainMessages();
        }
        if (i==19) {
            gdi=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS);
            user=GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS);
        }
    }
    auto finalGdi=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS);
    auto finalUser=GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS);
    std::cout<<"GDI "<<gdi<<" -> "<<finalGdi<<" USER "<<user<<" -> "<<finalUser<<"\n";
    check(finalGdi<=gdi);
    check(finalUser<=user);
    const auto after=videoMemory();
    if (before==UINT64_MAX || after==UINT64_MAX) std::cout<<"No DXGI local memory probe\n";
    else {
        std::cout<<"DXGI local bytes before="<<before<<" after="<<after<<"\n";
        check(after<=before);
    }
    return 0;
} catch(const std::exception& e) { std::cerr<<e.what(); return 1; }

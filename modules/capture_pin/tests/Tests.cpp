// Purpose: Portable pin regression suite.
// Entry: main.
// Thread: Test UI.
// Ownership: Isolated sandbox.
// Dependencies: Kernel IPC.
// Failure: propagate errors at the module boundary.
#include "../register.h"
#include <coop/KernelIpc.hpp>
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
using namespace coop;
using namespace coop::capture_pin;
namespace fs=std::filesystem;
#define CHECK(x) do {if(!(x)){std::cerr<<"failed "<<__LINE__<<" "<<#x<<"\n"; std::exit(1);}}while(0)
Status send(CommandBus& bus, ToolId id, std::string_view text) {
    std::array<uint8_t,4096> bytes{};
    std::array<uint8_t,20> reply{};
    auto size=EncodeCommand({7,Summon{id,text}},bytes);
    CHECK(size && coop_dispatch_frame_v1(&bus,bytes.data(),size,reply.data(),reply.size())==20);
    return Status(reply[10]);
}
void sandbox() {
    wchar_t exe[32768]{};
    CHECK(GetModuleFileNameW(nullptr,exe,32768));
    auto dir=fs::path(exe).parent_path();
    CHECK(dir.filename()==L"sandbox");
    fs::current_path(dir);
    CHECK(std::ofstream("portable.flag").good());
}
#include "../src/Hover.h"
#include <set>
#include <string>
#include <thread>
template<class F> void privateClipboard(F test) {
    auto original=GetProcessWindowStation();
    auto station=CreateWindowStationW(nullptr,0,WINSTA_ALL_ACCESS,nullptr);
    CHECK(station && SetProcessWindowStation(station));
    auto desktop=CreateDesktopW(L"ClipboardTest",nullptr,nullptr,0,GENERIC_ALL,nullptr);
    CHECK(desktop);
    std::thread([&] {
        CHECK(SetThreadDesktop(desktop));
        auto owner=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
        CHECK(owner);
        test(owner);
        CHECK(DestroyWindow(owner));
    }).join();
    CHECK(SetProcessWindowStation(original));
    CHECK(CloseDesktop(desktop));
    CHECK(CloseWindowStation(station));
}
void cards() {
    privateClipboard([](HWND owner) {
        auto text=[owner](const wchar_t* value) {
            CHECK(OpenClipboard(owner) && EmptyClipboard());
            size_t bytes=(wcslen(value)+1)*sizeof(wchar_t);
            auto memory=GlobalAlloc(GHND,bytes);
            CHECK(memory);
            memcpy(GlobalLock(memory),value,bytes);
            GlobalUnlock(memory);
            CHECK(SetClipboardData(CF_UNICODETEXT,memory) && CloseClipboard());
            return Image::clipboard();
        };
        auto card=text(L"一张便签\nHello");
        CHECK(!card.frames.empty() && card.h>96 && card.frames[0].pixels[0]==0);
        auto swatch=text(L"#3B82F6");
        CHECK(swatch.w==336 && swatch.frames[0].pixels[50*swatch.w+100]==0xff3b82f6);
        auto ready=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        CHECK(ready);
        auto desktop=GetThreadDesktop(GetCurrentThreadId());
        std::thread reader([&] {
            CHECK(SetThreadDesktop(desktop) && OpenClipboard(nullptr));
            CHECK(SetEvent(ready));
            Sleep(5);
            CHECK(CloseClipboard());
        });
        CHECK(WaitForSingleObject(ready,1000)==WAIT_OBJECT_0);
        auto contended=Image::clipboard();
        reader.join();
        CloseHandle(ready);
        CHECK(contended.w==336 && !contended.frames.empty());
        CHECK(swatch.copy(0,owner));
        auto decoded=Image::clipboard();
        CHECK(decoded.frames[0].pixels==swatch.frames[0].pixels);
        CHECK(swatch.save(0,L"sample.png") && swatch.save(0,L"sample.jpg"));
        CHECK(Image::load(L"sample.png").frames[0].pixels==swatch.frames[0].pixels);
        CHECK(Image::load(L"sample.jpg").w==336);
        fs::remove("sample.png");
        fs::remove("sample.jpg");
    });
    Image data{3,2,{{{1,2,3,4,5,6},{},100}},0};
    CHECK(data.transform(Transform::Rotate) && data.w==2 && data.h==3);
    CHECK(data.frames[0].pixels==std::vector<DWORD>({4,1,5,2,6,3}));
    CHECK(data.transform(Transform::MirrorX) && data.transform(Transform::MirrorY));
    CHECK(data.frames[0].pixels==std::vector<DWORD>({3,6,2,5,1,4}));
}
void gif() {
    const unsigned char bytes[]={
        'G','I','F','8','9','a',2,0,1,0,0x80,0,0,255,0,0,0,255,0,
        0x21,0xf9,4,4,5,0,0,0,0x2c,0,0,0,0,2,0,1,0,0,2,2,4,10,0,
        0x21,0xf9,4,12,1,0,0,0,0x2c,1,0,0,0,1,0,1,0,0,2,2,0x4c,1,0,
        0x21,0xf9,4,8,3,0,0,0,0x2c,0,0,0,0,1,0,1,0,0,2,2,0x4c,1,0,0x3b};
    std::ofstream("test.gif",std::ios::binary).write(reinterpret_cast<const char*>(bytes),sizeof(bytes));
    auto animated=Image::load(L"test.gif");
    std::vector<BYTE> memory(std::begin(bytes),std::end(bytes));
    CHECK(Image::decode(memory).frames.size()==3);
    CHECK(animated.frames.size()==3 && animated.w==2 && animated.h==1);
    CHECK(animated.frames[0].delay==50 && animated.frames[1].delay==100);
    CHECK(animated.frames[1].pixels[0]==0xffff0000 && animated.frames[1].pixels[1]==0xff00ff00);
    CHECK(animated.frames[2].pixels[0]==0xff00ff00 && animated.frames[2].pixels[1]==0xffff0000);
}
void cold() {
    Image image{3840,2160,{},0};
    image.frames.emplace_back();
    auto& pixels=image.frames.front().pixels;
    pixels.resize(3840*2160);
    for(unsigned y=0;y<2160;++y) for(unsigned x=0;x<3840;++x)
        pixels[y*3840+x]=(x%320<6 || y%80<2)?0x903b82f6:((x%320>24 && y%80<25)?0xfffaf9f6:0xffcccccc);
    auto original=pixels;
    auto before=image.bytes();
    CHECK(image.cool());
    std::cout<<"4K hot "<<before<<" cold "<<image.bytes()<<" bytes\n";
    CHECK(image.bytes()*100<before*6 && pixels.empty());
    CHECK(image.warm(0) && original==pixels);
}
HWND ownWindow() {
    HWND found=nullptr;
    EnumThreadWindows(GetCurrentThreadId(),[](HWND w,LPARAM l)->BOOL{
        wchar_t cls[64]{};
        GetClassNameW(w,cls,64);
        if(std::wstring_view(cls)==pinClass) {*reinterpret_cast<HWND*>(l)=w;return FALSE;}
        return TRUE;
    },reinterpret_cast<LPARAM>(&found));
    return found;
}
void pump(int ms) {
    auto end=GetTickCount64()+ms;
    while(GetTickCount64()<end) {
        MSG message{};
        while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&message);
        Sleep(2);
    }
}
struct OcrProbe final:IToolModule {
    Status OnSummon(const Summon& request) noexcept override {
        try {
            auto path=fs::path(std::u8string(reinterpret_cast<const char8_t*>(request.payload.data()),request.payload.size()));
            auto img=Image::load(path);
            CHECK(path.is_absolute() && img.w==1 && img.h==2);
            CHECK(fs::remove(path));
            return Status::Ok;
        } catch(...) {return Status::Failed;}
    }
    void OnDismiss() noexcept override {}
    void OnTrimMemory(TrimLevel) noexcept override {}
    void OnPowerStateChange(PowerState) noexcept override {}
};
void groupChecks(const std::string& file) {
    fs::remove("data/pin_session.json");
    {
        CommandBus bus;
        CHECK(Register(bus)==Status::Ok);
        CHECK(bus.Register(ToolId::Ocr,std::make_unique<OcrProbe>())==Status::Ok);
        auto pin=[&](std::string_view a){return send(bus,ToolId::Pin,a);};
        auto groups=[&](std::string_view a){return send(bus,ToolId::PinGroups,a);};
        CHECK(pin(R"(\\?\UNC\host\share\a.png)")==Status::InvalidArgument);
        CHECK(pin(R"(\\?\)"+file)==Status::Ok && groups("assign 3")==Status::Ok);
        auto a=ownWindow();
        CHECK(pin(file)==Status::Ok && groups("assign 3")==Status::Ok);
        auto b=ownWindow();
        CHECK(a && b && a!=b);
        CHECK(pin("pause")==Status::Ok && pin("rotate")==Status::Ok && pin("ocr")==Status::Ok);
        CHECK(groups("tile current")==Status::Ok);
        RECT first{},second{},overlap{};
        CHECK(GetWindowRect(a,&first) && GetWindowRect(b,&second));
        CHECK(!IntersectRect(&overlap,&first,&second));
        MONITORINFO monitor{sizeof(monitor)};
        CHECK(GetMonitorInfoW(MonitorFromWindow(a,MONITOR_DEFAULTTONEAREST),&monitor));
        RECT moved{monitor.rcWork.left+1,monitor.rcWork.top+1,monitor.rcWork.left+101,monitor.rcWork.top+101};
        SendMessageW(a,WM_MOVING,0,reinterpret_cast<LPARAM>(&moved));
        CHECK(moved.top==monitor.rcWork.top && moved.left==monitor.rcWork.left);
        moved={second.left-103,second.top+3,second.left-3,second.top+103};
        SendMessageW(a,WM_MOVING,0,reinterpret_cast<LPARAM>(&moved));
        CHECK(moved.right==second.left && moved.top==second.top);
        CHECK(groups("collapse 3")==Status::Ok && !IsWindowVisible(a) && !IsWindowVisible(b));
        CHECK(groups("expand 3")==Status::Ok && IsWindowVisible(a) && IsWindowVisible(b));
        CHECK(groups("arrange all")==Status::Ok);
        SendMessageW(b,WM_MOUSEWHEEL,MAKEWPARAM(MK_CONTROL,-1200),0);
        CHECK(pin("ghost")==Status::Ok && groups("save-session")==Status::Ok);
        std::ifstream json("data/pin_session.json");
        std::string contents(std::istreambuf_iterator<char>{json},{});
        CHECK(contents.find(R"("opacity":10)")!=std::string::npos);
    }
    CHECK(!ownWindow());
    {
        CommandBus bus;
        CHECK(Register(bus)==Status::Ok && ownWindow());
        CHECK(send(bus,ToolId::PinGroups,"filter 2")==Status::Ok && !IsWindowVisible(ownWindow()));
        CHECK(send(bus,ToolId::PinGroups,"filter 3")==Status::Ok && IsWindowVisible(ownWindow()));
        CHECK(send(bus,ToolId::Pin,"close")==Status::Ok && ownWindow());
        CHECK(send(bus,ToolId::Pin,"close")==Status::Ok && !ownWindow());
    }
}
int main(int argc,char** argv) {
    sandbox();
    fs::remove("data/pin_session.json");
    cards();gif();cold();
    CHECK(std::set<unsigned>(palette+1,palette+33).size()==32);
    std::set<int> handles;
    for(int x:{1,50,99}) for(int y:{1,50,99}) handles.insert(hit({0,0,100,100},{x,y},6));
    CHECK(handles.size()==9);
    for(UINT i=1;i<=8;++i) {
        RECT r{0,0,240,100};
        resize(r,i,2);
        CHECK(r.right-r.left==2*(r.bottom-r.top));
    }
    {
        PinWindow p;
        p.hwnd=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_LAYERED,L"STATIC",L"",WS_POPUP,
            100,100,128,64,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        p.image=Image::load(L"test.gif");
        p.group=1;
        CHECK(p.hwnd && p.render(palette[1]));
        auto dib=p.layer.pixels;
        auto dc=p.layer.dc;
        CHECK(dib && p.render(palette[2]) && p.layer.pixels==dib && p.layer.dc==dc);
        p.scheduleCold(true);
        MSG coldMessage{};
        auto deadline=GetTickCount64()+2500;
        while(!PeekMessageW(&coldMessage,p.hwnd,coldDue,coldDue,PM_REMOVE) && GetTickCount64()<deadline) Sleep(10);
        CHECK(coldMessage.message==coldDue);
        p.coldTick(coldMessage.wParam);
        CHECK(!p.layer.dc);
        CHECK(p.render(palette[1]));
        p.coldTick(coldMessage.wParam);
        CHECK(p.layer.dc);
        Hover bar;
        std::array<unsigned,33> colors{};
        std::copy_n(palette,33,colors.data());
        int page=0;
        for(auto line:{"clay light zh","blue dark zh","blue light zh","clay dark zh"}) {
            ui_d2d::PublishAppearanceLine(line);
            CHECK(bar.open(p,page++,-1,colors,true,false));
            SendMessageW(bar.window(),WM_PAINT,0,0);
            CHECK(bar.ready() && !bar.visible() && !IsWindowVisible(p.hwnd));
        }
        bar.armLeave(300);
        bar.cancelLeave();
        bar.armLeave(10);
        MSG msg{};
        CHECK(MsgWaitForMultipleObjectsEx(0,nullptr,2000,QS_POSTMESSAGE,MWMO_INPUTAVAILABLE)==WAIT_OBJECT_0);
        auto until=GetTickCount64()+2000;
        while(!PeekMessageW(&msg,p.hwnd,leaveDue,leaveDue,PM_REMOVE) && GetTickCount64()<until)
            MsgWaitForMultipleObjects(0,nullptr,FALSE,50,QS_POSTMESSAGE);
        CHECK(msg.message==leaveDue && bar.due(msg.wParam));
        bar.cancelLeave();
        CHECK(!bar.due(msg.wParam));
    }
    if(argc==2 && std::string_view(argv[1])=="--synthetic-only") return 0;
    CommandBus bus;
    CHECK(Register(bus)==Status::Ok);
    CHECK(Register(bus)==Status::AlreadyRegistered);
    auto pin=[&](std::string_view arg){return send(bus,ToolId::Pin,arg);};
    auto groups=[&](std::string_view arg){return send(bus,ToolId::PinGroups,arg);};
    auto path=fs::absolute("test.gif").u8string();
    std::string file(reinterpret_cast<const char*>(path.data()),path.size());
    groupChecks(file);
    CHECK(pin(file)==Status::Ok);
    auto w=ownWindow();
    CHECK(w && IsWindowVisible(w));
    MSG frame{};
    auto nextFrame=[&] {
        auto end=GetTickCount64()+1500;
        while(GetTickCount64()<end) {
            if(PeekMessageW(&frame,w,frameDue,frameDue,PM_REMOVE)) return true;
            MsgWaitForMultipleObjectsEx(0,nullptr,50,QS_POSTMESSAGE,0);
        }
        return false;
    };
    CHECK(nextFrame());
    const auto first=frame;
    Sleep(130);
    CHECK(!PeekMessageW(&frame,w,frameDue,frameDue,PM_REMOVE));
    CHECK(pin("pause")==Status::Ok);
    DispatchMessageW(&first);
    Sleep(140);
    CHECK(!PeekMessageW(&frame,w,frameDue,frameDue,PM_REMOVE));
    CHECK(pin("play")==Status::Ok && nextFrame() && frame.wParam!=first.wParam);
    DispatchMessageW(&frame);
    CHECK(nextFrame());
    DispatchMessageW(&frame);
    CHECK(bus.Dispatch(PowerStateChange{PowerState::Suspend})==Status::Ok);
    Sleep(150);
    CHECK(!PeekMessageW(&frame,w,frameDue,frameDue,PM_REMOVE));
    CHECK(bus.Dispatch(PowerStateChange{PowerState::Resume})==Status::Ok && nextFrame());
    DispatchMessageW(&frame);
    CHECK(pin("ghost")==Status::Ok && (GetWindowLongPtrW(w,GWL_EXSTYLE)&WS_EX_TRANSPARENT));
    CHECK(pin("recover")==Status::Ok && !(GetWindowLongPtrW(w,GWL_EXSTYLE)&WS_EX_TRANSPARENT));
    RECT before{},after{};
    GetWindowRect(w,&before);
    const int anchorX=(before.left+before.right)/2,anchorY=(before.top+before.bottom)/2;
    SendMessageW(w,WM_MOUSEWHEEL,MAKEWPARAM(0,120),MAKELPARAM(anchorX,anchorY));
    pump(280);
    GetWindowRect(w,&after);
    CHECK(after.right-after.left>before.right-before.left);
    CHECK(std::abs(after.left+after.right-2*anchorX)<=1);
    CHECK(std::abs(after.top+after.bottom-2*anchorY)<=1);
    SendMessageW(w,WM_MOUSEWHEEL,MAKEWPARAM(MK_CONTROL,-120),MAKELPARAM(before.left,before.top));
    pump(180);
    RECT translucent{};
    CHECK(GetWindowRect(w,&translucent) && EqualRect(&after,&translucent));
    CHECK(pin("pause")==Status::Ok);
    for(int i=1;i<=32;++i) {
        auto n=std::to_string(i);
        CHECK(groups("assign "+n)==Status::Ok);
        CHECK(groups("color "+n+" "+std::to_string(33-i))==Status::Ok);
        CHECK(groups("filter 0")==Status::Ok && !IsWindowVisible(w));
        CHECK(groups("filter "+n)==Status::Ok && IsWindowVisible(w));
    }
    CHECK(groups("assign 33")==Status::InvalidArgument && groups("color 1 33")==Status::InvalidArgument);
    CHECK(pin("play")==Status::Ok);
    CHECK(pin("close")==Status::Ok && !ownWindow());
    CHECK(groups("undo")==Status::Ok && ownWindow());
    CHECK(groups("filter 32")==Status::Ok && IsWindowVisible(ownWindow()));
    CHECK(bus.Dispatch(PowerStateChange{PowerState::Suspend})==Status::Ok && !IsWindowVisible(ownWindow()));
    CHECK(bus.Dispatch(PowerStateChange{PowerState::Resume})==Status::Ok && IsWindowVisible(ownWindow()));
    CHECK(bus.Dispatch(Dismiss{ToolId::Pin})==Status::Ok && !ownWindow());
    CHECK(pin(file)==Status::Ok && DestroyWindow(ownWindow()));
    CHECK(pin("close")==Status::Failed);
    CHECK(pin("undo")==Status::Failed);
    for(int i=0;i<12;++i) {
        CHECK(pin(file)==Status::Ok && pin("close")==Status::Ok);
    }
    for(int i=0;i<10;++i) CHECK(pin("undo")==Status::Ok);
    CHECK(pin("undo")==Status::Failed);
    CHECK(bus.Dispatch(Dismiss{ToolId::Pin})==Status::Ok && !ownWindow());
    CHECK(bus.Unregister(ToolId::Pin)==Status::Ok);
    CHECK(Register(bus)==Status::AlreadyRegistered && !bus.Contains(ToolId::Pin));
    fs::remove("test.gif");
    std::cout<<"GIF, 8 edges, zoom, ghost, 32 groups, 32 colors, undo, power, IPC OK\n";
}

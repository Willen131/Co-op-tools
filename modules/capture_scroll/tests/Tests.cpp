// Purpose: Portable scroll regression suite.
// Entry: main.
// Thread: Test UI.
// Ownership: Isolated sandbox.
// Scope: L4 capture_scroll via Kernel IPC and isolated window fixtures.
// Failure: propagate errors at the module boundary.
#include "../register.h"
#include <coop/KernelIpc.hpp>
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
using namespace coop;
using namespace coop::capture_scroll;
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
#include "../src/Hybrid.h"
#include "../src/Toolbar.h"
#include <psapi.h>
#include <random>
Frame pattern(int offset,int width=300,int height=200) {
    Frame f{width,height,Pixels(size_t(width)*height)};
    for(int y=0;y<height;++y) {
        std::minstd_rand rng((y<20 || y>=height-16?100000+y:y+offset)+13);
        for(int x=0;x<width;++x) f.pixels[y*width+x]=x<90?0x202020:rng()&0xffffff;
    }
    return f;
}
void checkStorageBmp(Stitch& stitch,const fs::path& path,const Frame& expected) {
    fs::remove(path);
    CHECK(stitch.save(path));
    {
        std::ifstream in(path,std::ios::binary);
        BITMAPFILEHEADER file{};
        BITMAPINFOHEADER info{};
        CHECK(in.read(reinterpret_cast<char*>(&file),sizeof(file)));
        CHECK(in.read(reinterpret_cast<char*>(&info),sizeof(info)));
        CHECK(file.bfType==0x4d42 && file.bfOffBits==54);
        CHECK(info.biWidth==expected.w && info.biHeight==-expected.h && info.biBitCount==32);
        CHECK(fs::file_size(path)==54+expected.pixels.size()*sizeof(uint32_t));
        Pixels data(expected.pixels.size());
        CHECK(in.read(reinterpret_cast<char*>(data.data()),static_cast<std::streamsize>(data.size()*sizeof(uint32_t))));
        CHECK(data==expected.pixels);
    }
    CHECK(fs::remove(path));
}
void stitchStorageChecks() {
    // All files are dedicated synthetic fixtures inside the test sandbox.
    const fs::path storageStage="stitch-storage-fixture";
    fs::create_directories(storageStage);
    {
        Stitch tinyStitch(storageStage);
        auto first=pattern(0,32,32);
        CHECK(tinyStitch.append(first).motion==Motion::Added && !tinyStitch.spilled());
        // Capacity, not RSS: do not reserve the 32 MiB budget for 4 KiB of pixels.
        CHECK(tinyStitch.stagedCapacityPixels()>=1024 && tinyStitch.stagedCapacityPixels()<8192);
        std::cout<<"tiny staged pixels: "<<tinyStitch.stagedCapacityPixels()<<"\n";
        checkStorageBmp(tinyStitch,storageStage/"tiny.bmp",first);
    }
    {
        const auto largeFrame=pattern(0,1024,1024);
        const size_t bytes=largeFrame.pixels.size()*sizeof(uint32_t);
        {
            Stitch exactStitch(storageStage,bytes);
            CHECK(exactStitch.append(largeFrame).motion==Motion::Added && !exactStitch.spilled());
            CHECK(exactStitch.stagedCapacityPixels()>=largeFrame.pixels.size());
            std::cout<<"exact-budget staged pixels: "<<exactStitch.stagedCapacityPixels()<<"\n";
            checkStorageBmp(exactStitch,storageStage/"exact.bmp",largeFrame);
        }
        {
            Stitch overStitch(storageStage,bytes-1);
            CHECK(overStitch.append(largeFrame).motion==Motion::Added && overStitch.spilled());
            CHECK(overStitch.stagedCapacityPixels()==0);
            std::cout<<"first-frame spill staged pixels: "<<overStitch.stagedCapacityPixels()<<"\n";
            checkStorageBmp(overStitch,storageStage/"over.bmp",largeFrame);
        }
    }
    {
        // Growth must stop at this non-padded budget: two frames fit exactly,
        // while the next append rewrites overlap from a previously staged canvas.
        constexpr size_t limit=300u*259*sizeof(uint32_t);
        Stitch bounded(storageStage,limit);
        CHECK(bounded.append(pattern(0)).delta==200 && !bounded.spilled());
        CHECK(bounded.append(pattern(59)).delta==59 && !bounded.spilled());
        CHECK(bounded.rows()==259 && bounded.stagedCapacityPixels()<=limit/sizeof(uint32_t));
        std::cout<<"bounded growth staged pixels: "<<bounded.stagedCapacityPixels()<<"\n";
        auto beforeSpill=pattern(0,300,259);
        auto last=pattern(59);
        std::copy(last.pixels.end()-16*300,last.pixels.end(),beforeSpill.pixels.end()-16*300);
        checkStorageBmp(bounded,storageStage/"bounded.bmp",beforeSpill);
        CHECK(bounded.append(pattern(94)).delta==35 && bounded.spilled());
        CHECK(bounded.rows()==294 && bounded.stagedCapacityPixels()==0);
        std::cout<<"incremental spill staged pixels: "<<bounded.stagedCapacityPixels()<<"\n";
        auto afterSpill=pattern(0,300,294);
        last=pattern(94);
        std::copy(last.pixels.end()-16*300,last.pixels.end(),afterSpill.pixels.end()-16*300);
        checkStorageBmp(bounded,storageStage/"spilled.bmp",afterSpill);
    }
    {
        Stitch growing(storageStage);
        size_t previousCapacity=0;
        unsigned growths=0;
        for(int i=0;i<20;++i) {
            const auto m=growing.append(pattern(i*59));
            CHECK(m.motion==Motion::Added && m.delta==(i?59:200) && !growing.spilled());
            const size_t pixels=300u*(200+i*59);
            const size_t capacity=growing.stagedCapacityPixels();
            CHECK(capacity>=pixels && capacity<=2*pixels);
            CHECK(capacity<=size_t(32u<<20)/sizeof(uint32_t) && capacity>=previousCapacity);
            if(capacity>previousCapacity) ++growths;
            previousCapacity=capacity;
        }
        // Exact resize/reserve on every append would grow twenty times.
        CHECK(growths<=8);
        std::cout<<"20-frame capacity growths: "<<growths<<", staged pixels: "<<previousCapacity<<"\n";
    }
    CHECK(fs::is_empty(storageStage));
    CHECK(fs::remove(storageStage));
    std::cout<<"stitch storage: capacity, growth, budget and spill pixels OK\n";
}
#include "PrivateClipboard.h"
void exportChecks() {
    Frame black{64,64,Pixels(4096,0xff000000)};
    CHECK(!nonBlack(black));
    black.pixels[60*64+60]|=1;
    CHECK(nonBlack(black));
    Stitch stream("stage",1);
    for(int i=0;i<=10;++i) CHECK(stream.append(pattern(i*79)).motion==Motion::Added);
    CHECK(stream.rows()==990 && stream.spilled());
    fs::remove("stitched.png");
    CHECK(stream.save("stitched.png") && !stream.save("stitched.png"));
    ClipboardImage clip;
    CHECK(stream.prepareClipboard("stitched.png",clip));
    auto expected=pattern(0,300,990);
    auto last=pattern(790);
    std::copy(last.pixels.end()-16*300,last.pixels.end(),expected.pixels.end()-16*300);
    CHECK(scroll_clip_test::privateClipboard([&](scroll_clip_test::Fixture& fixture) {
        using scroll_clip_test::require;
        fixture.expect(clip);
        require(clip.publish(fixture.owner,&fixture),"publish");
        fixture.read([&] {
            auto png=fixture.dataLocked(RegisterClipboardFormatW(L"PNG"));
            require(png && GlobalSize(png)>=fs::file_size("stitched.png"),"png_size");
            auto pngBytes=GlobalLock(png);
            require(pngBytes!=nullptr,"png_lock");
            const bool pngOk=memcmp(pngBytes,"\x89PNG\r\n\x1a\n",8)==0;
            GlobalUnlock(png);
            require(pngOk,"png_signature");
            for(UINT fmt:{CF_DIBV5,CF_DIB}) {
                auto data=fixture.dataLocked(fmt);
                const SIZE_T header=fmt==CF_DIB?40u:124u;
                require(data && GlobalSize(data)>=header+expected.pixels.size()*sizeof(DWORD),"dib_size");
                auto h=static_cast<const BITMAPINFOHEADER*>(GlobalLock(data));
                require(h!=nullptr,"dib_lock");
                scroll_clip_test::OnExit unlock{[&]{GlobalUnlock(data);}};
                require(h->biWidth==300 && h->biHeight==-990 && h->biBitCount==32 && h->biSize==header,"dib_header");
                auto pixels=reinterpret_cast<const DWORD*>(reinterpret_cast<const BYTE*>(h)+h->biSize);
                for(size_t i=0;i<expected.pixels.size();++i)
                    require(pixels[i]==(expected.pixels[i]|0xff000000u),"dib_pixel");
            }
        });
    }));
    fs::remove("stitched.png");
}
void captureControlChecks() {
    WheelDelivery delivery;
    CHECK(delivery.wait(101)==0);
    delivery.posted();
    CHECK(delivery.wait(1500)>0 && delivery.wait(3000)>0);
    delivery.dispatched(3200);
    CHECK(delivery.wait(3200)==260 && delivery.wait(3459)==1 && delivery.wait(3460)==0);
    delivery.posted();
    delivery.reset();
    CHECK(delivery.wait(3500)==0);
    CaptureControl control;
    for(auto arg:{"","manual"}) {
        control.begin("auto");
        CHECK(control.automatic());
        control.begin(arg);
        CHECK(!control.automatic() && !control.suspended());
    }
    RECT region{-100,0,100,200};
    MSLLHOOKSTRUCT event{};
    event.pt={-50,20};
    CHECK(Hybrid::physicalDragHit(region,nullptr,event));
    CHECK(!Hybrid::physicalDragHit({},nullptr,event));
    event.pt={region.right+48,30};
    CHECK(Hybrid::physicalDragHit(region,nullptr,event));
    control.setAutomatic(true);
    event.flags=LLMHF_INJECTED;
    CHECK(!Hybrid::physicalDragHit(region,nullptr,event));
    CHECK(!control.onMouse(WM_LBUTTONDOWN,region,nullptr,event) && control.automatic());
    event.flags=0;
    event.time=MAXDWORD-24;
    CHECK(control.onMouse(WM_LBUTTONDOWN,region,nullptr,event) && !control.automatic());
    CHECK(control.manualInterval(600,Motion::Still,false)==75);
    control.setAutomatic(true);
    CHECK(!control.automatic()); // A resume request cannot interrupt a physical drag.
    event.pt={region.right+100,30};
    CHECK(!Hybrid::physicalDragHit(region,nullptr,event));
    event.time=19;
    CHECK(!control.onMouse(WM_MOUSEMOVE,region,nullptr,event));
    event.time=20;
    CHECK(control.onMouse(WM_MOUSEMOVE,region,nullptr,event));
    event.flags=LLMHF_INJECTED;
    CHECK(!control.onMouse(WM_LBUTTONUP,region,nullptr,event));
    event.flags=0;
    CHECK(control.onMouse(WM_LBUTTONUP,region,nullptr,event));
    CHECK(!control.onMouse(WM_LBUTTONUP,region,nullptr,event));
    CHECK(control.manualInterval(75,Motion::Still,false)==150);
    CHECK(control.manualInterval(600,Motion::Still,false)==600);
    CHECK(control.manualInterval(600,Motion::Added,false)==75);
    CHECK(control.manualInterval(600,Motion::Still,true)==75);

    auto bar=CreateWindowExW(WS_EX_TOOLWINDOW,L"STATIC",L"",WS_POPUP,10,10,60,40,
                             nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    RECT bounds{};
    CHECK(bar && GetWindowRect(bar,&bounds));
    event.pt={bounds.left+5,bounds.top+5};
    CHECK(Hybrid::physicalDragHit(bounds,nullptr,event));
    CHECK(!Hybrid::physicalDragHit(bounds,bar,event));
    control.setAutomatic(true);
    CHECK(!control.onMouse(WM_LBUTTONDOWN,bounds,bar,event) && control.automatic());
    CHECK(DestroyWindow(bar));
    CHECK(control.onMouse(WM_MOUSEWHEEL,bounds,nullptr,event) && !control.automatic());
    control.suspend();
    CHECK(!control.stopAutomatic() && control.suspended());
    CHECK(!control.onMouse(WM_LBUTTONDOWN,bounds,nullptr,event) && control.suspended());
    CHECK(!control.onMouse(WM_MOUSEWHEEL,bounds,nullptr,event) && control.suspended());
    for(int i=0;i<2;++i) {
        control.setAutomatic(true);
        CHECK(control.automatic() && !control.suspended());
        control.setAutomatic(false);
        CHECK(!control.automatic() && !control.suspended());
    }
}
void hybrid() {
    MSLLHOOKSTRUCT event{};
    RECT region{-100,0,100,200};
    event.pt={-50,20};
    CHECK(Hybrid::physicalWheel(region,event));
    event.flags=LLMHF_INJECTED;
    CHECK(!Hybrid::physicalWheel(region,event));
    event.flags=0;
    event.pt={100,0};
    CHECK(!Hybrid::physicalWheel(region,event));
    Hybrid state;
    using D=Hybrid::Decision;
    CHECK(state.observe({Motion::Added,400},400,0)==D::Wheel);
    state.issued=true;
    CHECK(state.observe({Motion::Added,50,20,16},400,260)==D::Observe);
    CHECK(state.notches==3);
    CHECK(state.observe({Motion::Added,24},400,410)==D::Observe);
    CHECK(state.observe({Motion::Still},400,900)==D::Observe);
    CHECK(state.observe({Motion::Still},400,1400)==D::Wheel);
    for(int i=1;i<=3;++i) {
        state.issued=true;
        CHECK(state.observe({Motion::Still},400,1400+i*300)==(i==3?D::Pause:D::Observe));
    }
    CHECK(state.observe({Motion::Backward},400,3000)==D::Pause);
}
Frame chat(int offset,bool blink) {
    Frame f{240,360,Pixels(240*360,0x14151a)};
    for(int y=0;y<360;++y) {
        auto row=f.pixels.begin()+240*y;
        if(y<40 || y>=290) {
            std::fill_n(row,240,y<40?0x353030u:0x484848u);
            if(blink && y>=310 && y<330) row[116]=0xffffff;
            continue;
        }
        const int line=y-40+offset,base=line-line%16;
        if(base%160==96 && line%16<12) std::fill_n(row+20,196,0x305240);
        else if(line%16>=2 && line%16<=10) {
            std::fill_n(row+22,50+base*37%150,RGB(70+base*13%160,85+base*29%150,95+base*43%145));
            if(line%16>=4) std::fill_n(row+22+base*7%60,24,RGB(220,base*19%255,base*53%255));
        }
    }
    return f;
}
void stickyChat() {
    Stitch chatStream("stage",1);
    for(int i=0;i<=4;++i) {
        auto m=chatStream.append(chat(i*140,i%2==1));
        CHECK(m.motion==Motion::Added && m.delta==(i?140:360));
    }
    CHECK(chatStream.append(chat(560,true)).motion==Motion::Still);
    CHECK(chatStream.rows()==920);
}
void scrollbarDragStitchAndBounds() {
    auto page=[](int offset) {
        constexpr int w=320,h=240;
        Frame f{w,h,Pixels(size_t(w)*h)};
        const int thumbTop=24+std::min(150,offset/4);
        for(int y=0;y<h;++y) {
            std::minstd_rand rng(uint32_t(y<24 || y>=220?900000+y:(y-24+offset))+31u);
            for(int x=0;x<w;++x) {
                if(x>=304) f.pixels[size_t(y)*w+x]=(y>=thumbTop && y<thumbTop+40)?0x7c8594u:0x1c1f26u;
                else if(y<24) f.pixels[size_t(y)*w+x]=0x22262eu;
                else if(y>=220) f.pixels[size_t(y)*w+x]=0x2a2e38u;
                else f.pixels[size_t(y)*w+x]=rng()&0xffffffu;
            }
        }
        return f;
    };
    Stitch drag("stage",64u<<10);
    const std::array<int,6> offsets{0,37,100,145,226,255};
    for(size_t i=0;i<offsets.size();++i) {
        const auto m=drag.append(page(offsets[i]));
        const int expectedDelta=i?offsets[i]-offsets[i-1]:240;
        CHECK(m.motion==Motion::Added && m.delta==expectedDelta);
    }
    CHECK(drag.rows()==240+offsets.back());
    fs::remove("drag-seamless.bmp");
    CHECK(drag.save("drag-seamless.bmp"));
    {
        std::ifstream in("drag-seamless.bmp",std::ios::binary);
        in.seekg(54);
        Pixels data(size_t(drag.rows())*320);
        CHECK(in.read(reinterpret_cast<char*>(data.data()),static_cast<std::streamsize>(data.size()*4)));
        for(int line=0;line<drag.rows()-44;++line) {
            std::minstd_rand rng(uint32_t(line)+31u);
            for(int x=0;x<304;++x)
                CHECK(data[size_t(line+24)*320+x]==(rng()&0xffffffu));
        }
    }
    CHECK(fs::remove("drag-seamless.bmp"));

    Stitch bounds("stage");
    CHECK(bounds.append(Frame{16,16,Pixels(256)}).motion==Motion::Error);
    CHECK(bounds.append(Frame{64,64,Pixels(10)}).motion==Motion::Error);
    CHECK(bounds.append(Frame{16385,64,{}}).motion==Motion::Error);
    for(int i=0;i<250;++i) {
        Frame tile{64,64,Pixels(64*64)};
        for(int y=0;y<64;++y) {
            std::minstd_rand rng(uint32_t(y+i*4)+7u);
            for(int x=0;x<64;++x) tile.pixels[size_t(y)*64+x]=rng()&0xffffffu;
        }
        CHECK(bounds.append(std::move(tile)).motion==Motion::Added);
    }
    Frame extra{64,64,Pixels(64*64)};
    for(int y=0;y<64;++y) {
        std::minstd_rand rng(uint32_t(y+250*4)+7u);
        for(int x=0;x<64;++x) extra.pixels[size_t(y)*64+x]=rng()&0xffffffu;
    }
    CHECK(bounds.append(std::move(extra)).motion==Motion::Limit);
}
void checkStageEmpty() {
    if(fs::is_empty("stage")) return;
    // Stitch names are bare GUIDs. A separate, short-lived *.tmp entry can
    // overlap enumeration. Never wait for a leaked spill or delete any entry.
    auto changed=FindFirstChangeNotificationW(L"stage",FALSE,FILE_NOTIFY_CHANGE_FILE_NAME);
    CHECK(changed!=INVALID_HANDLE_VALUE);
    const auto deadline=GetTickCount64()+100;
    while(!fs::is_empty("stage")) {
        for(const auto& entry:fs::directory_iterator("stage"))
            CHECK(entry.path().extension()==L".tmp");
        const auto now=GetTickCount64();
        const auto result=now>=deadline?WAIT_TIMEOUT:
            WaitForSingleObject(changed,static_cast<DWORD>(deadline-now));
        if(result==WAIT_TIMEOUT) {
            CHECK(fs::is_empty("stage"));
            break;
        }
        CHECK(result==WAIT_OBJECT_0 && FindNextChangeNotification(changed));
    }
    CHECK(FindCloseChangeNotification(changed));
}
void spillCleanup() {
    HANDLE observer{};
    DWORD flags{};
    {
        Stitch capture("stage",0);
        CHECK(capture.append(pattern(0)).motion==Motion::Added && capture.spilled());
        auto entry=fs::directory_iterator("stage");
        while(entry!=fs::directory_iterator{} && entry->path().extension()==L".tmp") ++entry;
        CHECK(entry!=fs::directory_iterator{});
        // A metadata query can outlive the capture even with exclusive data access.
        observer=CreateFileW(entry->path().c_str(),FILE_READ_ATTRIBUTES,
                             FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
        CHECK(observer!=INVALID_HANDLE_VALUE);
        CHECK(GetVolumeInformationByHandleW(observer,nullptr,0,nullptr,nullptr,&flags,nullptr,0));
    }
    if(flags&FILE_SUPPORTS_POSIX_UNLINK_RENAME) checkStageEmpty();
    CHECK(CloseHandle(observer));
    checkStageEmpty();
}
void stress() {
    fs::remove("long.bmp");
    Stitch large("stage");
    for(int i=0;i<92;++i) {
        auto f=pattern(i*170,1024,400);
        if(i%2) for(int y=385;y<399;++y) f.pixels[y*1024+500]=0xffffff;
        CHECK(large.append(std::move(f)).motion==Motion::Added);
    }
    CHECK(large.spilled() && large.rows()==400+91*170);
    CHECK(large.save("long.bmp"));
    auto bytes=fs::file_size("long.bmp");
    CHECK(bytes==54+size_t(large.rows())*4096);
    PROCESS_MEMORY_COUNTERS mem{};
    CHECK(GetProcessMemoryInfo(GetCurrentProcess(),&mem,sizeof(mem)));
    std::cout<<"streamed "<<bytes<<" bytes, process peak working set "<<mem.PeakWorkingSetSize<<" bytes\n";
    fs::remove("long.bmp");
}
void statusLayoutChecks() {
    using namespace ui_d2d;
    Microsoft::WRL::ComPtr<IDWriteFactory> write;
    CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),
          reinterpret_cast<IUnknown**>(write.ReleaseAndGetAddressOf()))));
    const auto& theme=GetThemeTokens(ThemeAccent::Clay,ThemeMode::Light,false);
    const PillStyle style{};
    auto checkLayout=[&](const char* label,std::wstring_view text,float inset,float workWidth,bool rtl,bool trimmed) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        float statusWidth{};
        CHECK(createToolbarStatusLayout(write,text,&theme,style,6.f,inset,workWidth,layout,statusWidth));
        DWRITE_TEXT_METRICS tm{};
        CHECK(SUCCEEDED(layout->GetMetrics(&tm)));
        CHECK(tm.lineCount==1 && tm.width>0 && statusWidth<=workWidth);
        if(rtl) CHECK(layout->GetReadingDirection()==DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);
        const float origin=inset+12.f; // Toolbar::draw status origin.
        std::cout<<label<<": status="<<statusWidth<<" left="<<tm.left<<" width="<<tm.width<<" layout="<<tm.layoutWidth<<std::endl;
        // Toolbar::layout guarantees barWidth >= statusWidth. Even when
        // the text dominates the toolbar width, its measured row must fit.
        CHECK(tm.left>=-0.5f && origin+tm.left+tm.width<=statusWidth-12.f+0.5f);
        CHECK(tm.layoutWidth<=std::max(1.f,statusWidth-24.f-inset)+0.5f);
        DWRITE_LINE_METRICS line{};
        UINT32 actual{};
        CHECK(SUCCEEDED(layout->GetLineMetrics(&line,1,&actual)) && actual==1);
        CHECK((line.isTrimmed!=FALSE)==trimmed);
        CHECK(trimmed?statusWidth==workWidth:statusWidth<workWidth);
    };
    const std::wstring shortArabic=L"\u062a\u0645 \u0627\u0644\u0627\u0644\u062a\u0642\u0627\u0637 1200 px";
    checkLayout("short Arabic",shortArabic,0,900,true,false);
    checkLayout("short Latin",L"1200 px Captured",0,900,false,false);
    checkLayout("Arabic preview",shortArabic,112,900,true,false);
    checkLayout("Latin preview",L"1200 px Captured",112,900,false,false);
    checkLayout("trimmed Arabic",std::wstring(100,L'\u0645'),112,300,true,true);
    checkLayout("trimmed Latin",std::wstring(100,L'W'),112,300,false,true);
    std::cout<<"toolbar status layouts fit, including RTL and trimming\n";
}
void toolbarChecks(CommandBus& bus) {
    using namespace ui_d2d;
    HWND window=CreateWindowExW(WS_EX_TOOLWINDOW,L"STATIC",L"1200 px · 请回滚至重叠区域",
                                WS_POPUP,0,0,1,1,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    CHECK(window);
    Toolbar toolbar;
    for(auto accent:{ThemeAccent::Clay,ThemeAccent::Blue}) for(auto mode:{ThemeMode::Light,ThemeMode::Dark}) {
        const auto command=std::string(accent==ThemeAccent::Clay?"theme clay ":"theme blue ")+
                           (mode==ThemeMode::Light?"light":"dark");
        CHECK(send(bus,ToolId::ScrollCapture,command)==Status::Ok);
        CHECK(toolbar.layout(window,{0,0,128,128},mode==ThemeMode::Dark,GetThemeTokens(accent,mode,false)));
        CHECK(toolbar.paint(window) && toolbar.paint(window) && toolbar.ready());
        toolbar.lost();
        CHECK(toolbar.paint(window) && toolbar.paint(window) && toolbar.ready());
        RECT r{};
        CHECK(GetClientRect(window,&r));
        std::array<int,6> widths{};
        for(LONG x=0;x<r.right;++x) ++widths[toolbar.hit({x,r.bottom*2/3})];
        CHECK(widths[Toggle]>0 && widths[Save]>0 && widths[SaveAs]>0 && widths[Pin]>0 && widths[Cancel]>widths[Save]);
        CHECK(toolbar.hit({0,0})==0);
        CHECK(toolbar.key(window,0)==0 && toolbar.key(window,VK_LEFT)==0);
        CHECK(toolbar.key(window,VK_RETURN)==Cancel);
        CHECK(toolbar.key(window,VK_RIGHT)==0 && toolbar.key(window,VK_SPACE)==Toggle);
        CHECK(toolbar.paint(window));
        CHECK(toolbar.key(window,0)==0);
        LONG x=0;
        while(x<r.right && toolbar.hit({x,r.bottom*2/3})!=Save) ++x;
        CHECK(x<r.right);
        const auto savePoint=MAKELPARAM(x,r.bottom*2/3);
        toolbar.pointer(window,WM_LBUTTONDOWN,savePoint);
        toolbar.key(window,0); // WM_KILLFOCUS before button release.
        CHECK(toolbar.pointer(window,WM_LBUTTONUP,savePoint)==0);
        CHECK(!IsWindowVisible(window));
        const std::wstring wideStatus = std::wstring(36,L'宽') + L" · 请回滚至重叠区域";
        CHECK(SetWindowTextW(window,wideStatus.c_str()));
        CHECK(toolbar.updateStatus(window,{0,0,128,128},mode==ThemeMode::Dark));
        RECT expanded{};
        CHECK(GetClientRect(window,&expanded) && expanded.right>=r.right);
        MONITORINFO monitor{sizeof(MONITORINFO)};
        CHECK(GetMonitorInfoW(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&monitor));
        const LONG available=monitor.rcWork.right-monitor.rcWork.left;
        CHECK(expanded.right>r.right || available<=r.right);
        CHECK(expanded.right<=available+1 && toolbar.paint(window));
        CHECK(SetWindowTextW(window,L"1200 px · 请回滚至重叠区域"));
    }
    CHECK(send(bus,ToolId::ScrollCapture,"theme blue unknown")==Status::InvalidArgument);
    toolbar.enablePreview();
    Stitch sample(".",0);
    for(int offset=0;offset<=1180;offset+=59) {
        CHECK(sample.append(pattern(offset)).motion==Motion::Added);
        const auto& thumb=sample.preview();
        CHECK(thumb.w==144 && thumb.h<=512 && thumb.pixels.size()==size_t(thumb.w*thumb.h));
        int step=1;
        while(sample.rows()>512*step) step*=2;
        CHECK(thumb.h==(sample.rows()+step-1)/step);
        auto expected=pattern(0,300,sample.rows());
        auto tail=pattern(offset);
        std::copy(tail.pixels.end()-16*300,tail.pixels.end(),expected.pixels.end()-16*300);
        for(int y=0;y<thumb.h;++y)
            CHECK(thumb.pixels[y*144+120]==(expected.pixels[y*step*300+250]|0xff000000u));
    }
    toolbar.updatePreview(sample.preview(),sample.rows());
    CHECK(toolbar.layout(window,{0,0,300,200},false,CurrentThemeTokens()));
    CHECK(toolbar.paint(window) && toolbar.ready() && !IsWindowVisible(window));
    CHECK(DestroyWindow(window));
}
HWND findScrollSelector();
// Explicit interactive test. The only wheel target is our foreground test surface.
namespace fixture {
int offset{},injected{};
LRESULT CALLBACK observe(int code,WPARAM wp,LPARAM lp) {
    if(code==HC_ACTION && wp==WM_MOUSEWHEEL && (reinterpret_cast<MSLLHOOKSTRUCT*>(lp)->flags&LLMHF_INJECTED))
        ++injected;
    return CallNextHookEx(nullptr,code,wp,lp);
}
LRESULT CALLBACK proc(HWND w,UINT msg,WPARAM wp,LPARAM lp) {
    if(msg==WM_MOUSEWHEEL && GET_WHEEL_DELTA_WPARAM(wp)<0) {
        std::cout<<"fixture wheel "<<GET_WHEEL_DELTA_WPARAM(wp)<<" at "<<GetTickCount64()
                 <<" offset "<<offset<<" injected "<<injected<<"\n";
        offset=std::min(790,offset+79);
        InvalidateRect(w,nullptr,FALSE);
        UpdateWindow(w);
        return 0;
    }
    if(msg==WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC dc=BeginPaint(w,&ps);
        auto frame=pattern(offset);
        BITMAPINFO info{};
        info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=300;info.bmiHeader.biHeight=-200;
        info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;
        SetDIBitsToDevice(dc,0,0,300,200,0,0,0,200,frame.pixels.data(),&info,DIB_RGB_COLORS);
        EndPaint(w,&ps);
        return 0;
    }
    return DefWindowProcW(w,msg,wp,lp);
}
void pump(int ms) {
    const auto end=GetTickCount64()+ms;
    do {
        MSG msg{};
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
        Sleep(5);
    } while(GetTickCount64()<end);
}
void manualCapture(CommandBus& bus,HWND surface) {
    CHECK(send(bus,ToolId::ScrollCapture,"manual 64 64 300 200")==Status::Ok);
    auto bar=findScrollSelector();
    CHECK(bar);
    auto waitRows=[&](std::wstring_view rows) {
        wchar_t text[128]{};
        for(int i=0;i<40;++i) {
            pump(50);
            if(GetWindowTextW(bar,text,128) && std::wstring_view(text).find(rows)!=std::wstring_view::npos)
                return true;
        }
        return false;
    };
    CHECK(waitRows(L"200") && !offset && !injected);
    // Pause immediately, before pumping any queued automatic wheel request.
    SendMessageW(bar,WM_COMMAND,Toggle,0);
    SendMessageW(bar,WM_COMMAND,Toggle,0);
    SendMessageW(surface,WM_MOUSEWHEEL,MAKEWPARAM(0,-WHEEL_DELTA),MAKELPARAM(214,164));
    CHECK(waitRows(L"279") && offset==79 && !injected);
    CHECK(send(bus,ToolId::ScrollCapture,"resume")==Status::Ok);
    CHECK(send(bus,ToolId::ScrollCapture,"pause")==Status::Ok);
    SendMessageW(surface,WM_MOUSEWHEEL,MAKEWPARAM(0,-WHEEL_DELTA),MAKELPARAM(214,164));
    CHECK(waitRows(L"358") && offset==158 && !injected);
    CHECK(send(bus,ToolId::ScrollCapture,"cancel")==Status::Ok);
    offset=0;
    InvalidateRect(surface,nullptr,FALSE);
    UpdateWindow(surface);
    SetForegroundWindow(surface);
    pump(200);
}
void capture(CommandBus& bus) {
    POINT saved{};
    CHECK(GetCursorPos(&saved));
    WNDCLASSW c{};
    c.hInstance=GetModuleHandleW(nullptr);
    c.lpszClassName=L"Coop.Scroll.TestFixture";
    c.lpfnWndProc=proc;
    CHECK(RegisterClassW(&c));
    auto w=CreateWindowExW(WS_EX_TOPMOST,c.lpszClassName,L"",WS_POPUP|WS_VISIBLE,64,64,300,200,
                            nullptr,nullptr,c.hInstance,nullptr);
    CHECK(w);
    SetForegroundWindow(w);
    pump(200);
    CHECK(WindowFromPoint({214,164})==w);
    auto hook=SetWindowsHookExW(WH_MOUSE_LL,observe,c.hInstance,0);
    CHECK(hook);
    manualCapture(bus,w);
    fs::remove("live scroll.png");
    CHECK(send(bus,ToolId::ScrollCapture,"auto 64 64 300 200")==Status::Ok);
    // A background test process cannot assume Windows grants foreground activation.
    auto foreground=GetForegroundWindow();
    const bool active=foreground==w || foreground==GetActiveWindow();
    for(int i=0;i<90 && offset<790;++i) pump(100);
    pump(1800);
    wchar_t statusText[128]{};
    GetWindowTextW(FindWindowW(L"CoopTools.Scroll",nullptr),statusText,128);
    char utf8[512]{};
    WideCharToMultiByte(CP_UTF8,0,statusText,-1,utf8,512,nullptr,nullptr);
    std::cout<<"scroll status "<<utf8<<" dpi "<<GetDpiForWindow(w)<<"\n";
    auto path=fs::absolute("live scroll.png").u8string();
    auto status=send(bus,ToolId::ScrollCapture,"export "+std::string(reinterpret_cast<const char*>(path.data()),path.size()));
    for(int i=0;i<40 && !fs::exists(path);++i) pump(100);
    pump(150);
    UnhookWindowsHookEx(hook);
    POINT pt{};
    if(GetCursorPos(&pt) && pt.x==214 && pt.y==164) SetCursorPos(saved.x,saved.y);
    DestroyWindow(w);
    std::cout<<"native events "<<injected<<", offset "<<offset<<", export "<<int(status)<<"\n";
    std::cout<<"foreground granted "<<active<<"\n";
    CHECK(status==Status::Ok && offset==790);
    if(active) CHECK(injected>0);
    std::ifstream file("live scroll.png",std::ios::binary);
    unsigned char header[24]{};
    CHECK(file.read(reinterpret_cast<char*>(header),24));
    CHECK(header[16]==0 && header[17]==0 && header[18]*256+header[19]==300);
    CHECK(header[20]==0 && header[21]==0 && header[22]*256+header[23]==990);
    file.close();
    CHECK(fs::remove("live scroll.png"));
}
}
HWND findScrollSelector() {
    auto isOwnScroll=[](HWND hwnd) {
        if(!hwnd) return false;
        wchar_t name[64]{};
        DWORD pid{};
        GetWindowThreadProcessId(hwnd,&pid);
        return pid==GetCurrentProcessId() && GetClassNameW(hwnd,name,64) && std::wstring_view(name)==L"CoopTools.Scroll";
    };
    if(auto w=GetActiveWindow(); isOwnScroll(w)) return w;
    for(HWND w=FindWindowExW(nullptr,nullptr,L"CoopTools.Scroll",nullptr); w;
        w=FindWindowExW(nullptr,w,L"CoopTools.Scroll",nullptr))
        if(isOwnScroll(w)) return w;
    return nullptr;
}
void selectionCaptureChecks(CommandBus& bus) {
    // An empty frame starts the same manual selector as the hotkey.
    CHECK(send(bus,ToolId::ScrollCapture,"")==Status::Ok);
    auto emptySelector=findScrollSelector();
    CHECK(emptySelector);
    SendMessageW(emptySelector,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(100,100));
    SendMessageW(emptySelector,WM_LBUTTONUP,0,MAKELPARAM(260,260));
    auto bar=findScrollSelector();
    CHECK(bar && bar!=emptySelector);
    SendMessageW(bar,WM_COMMAND,Toggle,0);
    SendMessageW(bar,WM_COMMAND,Toggle,0);
    CHECK(send(bus,ToolId::ScrollCapture,"resume")==Status::Ok);
    CHECK(send(bus,ToolId::ScrollCapture,"pause")==Status::Ok);
    CHECK(send(bus,ToolId::ScrollCapture,"pause")==Status::Ok);
    CHECK(bus.Dispatch(Summon{ToolId::ScrollCapture,std::string("export C:\\\xff\xfe\\bad.png")})==Status::InvalidArgument);
    CHECK(send(bus,ToolId::ScrollCapture,"cancel")==Status::Ok);
    CHECK(!IsWindow(bar));
    CHECK(send(bus,ToolId::ScrollCapture,"resume")==Status::Busy);
    CHECK(send(bus,ToolId::ScrollCapture,"automatic 0 0 128 128")==Status::InvalidArgument);

    // Regression 1: normal release preserves anchor across ReleaseCapture()->WM_CAPTURECHANGED.
    CHECK(send(bus,ToolId::ScrollCapture,"manual")==Status::Ok);
    auto selector=findScrollSelector();
    CHECK(selector);
    SendMessageW(selector,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(200,200));
    SendMessageW(selector,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(220,220));
    SendMessageW(selector,WM_LBUTTONUP,0,MAKELPARAM(220,220));
    CHECK(!IsWindow(selector) && GetCapture()!=selector);
    CHECK(send(bus,ToolId::ScrollCapture,"pause")==Status::Busy);

    // Valid drag commits cleanly and cancel dismisses it.
    CHECK(send(bus,ToolId::ScrollCapture,"manual")==Status::Ok);
    selector=findScrollSelector();
    CHECK(selector);
    SendMessageW(selector,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(100,100));
    SendMessageW(selector,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(260,260));
    SendMessageW(selector,WM_LBUTTONUP,0,MAKELPARAM(260,260));
    CHECK(!IsWindow(selector) && GetCapture()!=selector);
    CHECK(send(bus,ToolId::ScrollCapture,"pause")==Status::Ok);
    CHECK(send(bus,ToolId::ScrollCapture,"cancel")==Status::Ok);
    CHECK(send(bus,ToolId::ScrollCapture,"pause")==Status::Busy);

    // Regression 2: external WM_CAPTURECHANGED mid-drag aborts drag without freezing.
    CHECK(send(bus,ToolId::ScrollCapture,"manual")==Status::Ok);
    selector=findScrollSelector();
    CHECK(selector);
    SendMessageW(selector,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(20,20));
    SendMessageW(selector,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(220,220));
    SendMessageW(selector,WM_CAPTURECHANGED,0,0);
    if(GetCapture()==selector) ReleaseCapture();
    SendMessageW(selector,WM_MOUSEMOVE,0,MAKELPARAM(260,260));
    SendMessageW(selector,WM_LBUTTONUP,0,MAKELPARAM(260,260));
    CHECK(IsWindow(selector));
    CHECK(send(bus,ToolId::ScrollCapture,"pause")==Status::Busy);
    UpdateWindow(selector);
    SendMessageW(selector,WM_KEYDOWN,VK_ESCAPE,0);
    CHECK(!IsWindow(selector));

    // Fresh drag after mid-drag capture loss still commits and dismisses cleanly.
    CHECK(send(bus,ToolId::ScrollCapture,"manual")==Status::Ok);
    selector=findScrollSelector();
    CHECK(selector);
    SendMessageW(selector,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(20,20));
    SendMessageW(selector,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(220,220));
    SendMessageW(selector,WM_CAPTURECHANGED,0,0);
    if(GetCapture()==selector) ReleaseCapture();
    SendMessageW(selector,WM_MOUSEMOVE,0,MAKELPARAM(260,260));
    SendMessageW(selector,WM_LBUTTONUP,0,MAKELPARAM(260,260));
    CHECK(IsWindow(selector));
    SendMessageW(selector,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(100,100));
    SendMessageW(selector,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(260,260));
    SendMessageW(selector,WM_LBUTTONUP,0,MAKELPARAM(260,260));
    CHECK(!IsWindow(selector) && GetCapture()!=selector);
    CHECK(send(bus,ToolId::ScrollCapture,"pause")==Status::Ok);
    CHECK(send(bus,ToolId::ScrollCapture,"cancel")==Status::Ok);
    CHECK(send(bus,ToolId::ScrollCapture,"pause")==Status::Busy);
}
int main(int argc,char** argv) {
    if(argc==2 && std::string_view(argv[1])=="--status-layout-only") {
        statusLayoutChecks();
        return 0;
    }
    if(argc==2 && std::string_view(argv[1])=="--live-scroll")
        CHECK(SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2));
    sandbox();
    fs::create_directories("stage");
    if(argc==2 && std::string_view(argv[1])=="--stitch-storage-only") {
        stitchStorageChecks();
        return 0;
    }
    CommandBus bus;
    CHECK(Register(bus)==Status::Ok);
    CHECK(Register(bus)==Status::AlreadyRegistered);
    if(argc==2 && std::string_view(argv[1])=="--live-scroll") {
        fixture::capture(bus);
        return 0;
    }
    statusLayoutChecks();
    exportChecks();
    toolbarChecks(bus);
    if(argc==2 && std::string_view(argv[1])=="--hud-only") return 0;
    stitchStorageChecks();
    if(argc!=2 || std::string_view(argv[1])!="--synthetic-only") {
    CHECK(send(bus,ToolId::ScrollCapture,"manual 1 1 2 3")==Status::InvalidArgument);
    CHECK(send(bus,ToolId::ScrollCapture,"pause")==Status::Busy);
    CHECK(send(bus,ToolId::ScrollCapture,"manual")==Status::Ok);
    CHECK(send(bus,ToolId::ScrollCapture,"auto")==Status::Busy);
    auto selector=GetActiveWindow();
    wchar_t name[64]{};
    CHECK(selector && GetClassNameW(selector,name,64) && std::wstring_view(name)==L"CoopTools.Scroll");
    SendMessageW(selector,WM_KEYDOWN,VK_ESCAPE,0);
    CHECK(!IsWindow(selector));
    CHECK(send(bus,ToolId::ScrollCapture,"cancel")==Status::Ok);
    CHECK(send(bus,ToolId::ScrollCapture,"auto")==Status::Ok);
    CHECK(DestroyWindow(GetActiveWindow()));
    CHECK(send(bus,ToolId::ScrollCapture,"manual")==Status::Ok);
    CHECK(bus.Dispatch(PowerStateChange{PowerState::Suspend})==Status::Ok);
    selectionCaptureChecks(bus);
    }
    auto a=pattern(0),b=pattern(59);
    auto m=match(a,b);
    CHECK(m.delta==59 && m.top==20 && m.bottom==16);
    CHECK(match(b,a).motion==Motion::Backward);
    CHECK(match(a,a).motion==Motion::Still);
    CHECK(match(a,pattern(700)).motion==Motion::Uncertain);
    fs::create_directories("stage");
    captureControlChecks();
    hybrid();
    stickyChat();
    scrollbarDragStitchAndBounds();
    stress();
    checkStageEmpty();
    fs::remove("out.bmp");
    {
        Stitch s("stage",300*200*4);
        CHECK(s.append(a).delta==200 && !s.spilled());
        CHECK(s.append(b).delta==59 && s.spilled());
        CHECK(s.append(b).motion==Motion::Still);
        CHECK(s.append(a).motion==Motion::Backward);
        CHECK(s.append(pattern(94)).delta==35);
        CHECK(s.rows()==294 && s.save("out.bmp"));
        CHECK(!s.save("out.bmp"));
        std::ifstream in("out.bmp",std::ios::binary);
        in.seekg(54);
        Pixels data(294*300);
        CHECK(in.read(reinterpret_cast<char*>(data.data()),static_cast<std::streamsize>(data.size()*4)));
        auto expected=pattern(0,300,294);
        auto last=pattern(94);
        std::copy(last.pixels.end()-16*300,last.pixels.end(),expected.pixels.end()-16*300);
        CHECK(data==expected.pixels);
    }
    checkStageEmpty();
    spillCleanup();
    Stitch fail("missing/stage",0);
    CHECK(fail.append(a).motion==Motion::Error && !fail.save("bad.bmp"));
    Stitch recovered("stage");
    CHECK(recovered.append(a).motion==Motion::Added);
    fs::remove("out.bmp");
    std::cout<<"sticky, sidebar, reverse, duplicate, spill, disk failure, IPC OK\n";
}

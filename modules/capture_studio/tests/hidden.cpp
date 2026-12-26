// Purpose: Render the production workspace against a generated clip, without showing any window.
// Entry: coop_studio_hidden
// Layer: capture_studio tests
// Thread: Test UI and production preview/export workers.
// Ownership: Portable test directory only.
// Failure: Throw on failed frame, state or file invariant.
// Compile the private controller in this test TU to drive its stages without
// exposing test commands on the production bus or invoking the live source.
#include "../src/studio.cpp"
#include <chrono>
#include <iostream>
#include <source_location>
#include <semaphore>
#include <set>

using namespace coop::capture_studio;
using namespace coop::ui_d2d;
static void require(bool valid,std::source_location where=std::source_location::current()) {
    if(!valid) throw std::runtime_error("hidden.cpp:"+std::to_string(where.line()));
}
static void testRecordingClock() {
    using namespace std::chrono;
    CaptureControl control;
    require(control.elapsed100ns()==0);
    const auto origin=control.beginClock();
    auto previous=control.elapsed100ns();
    require(previous>=0);
    for(int cycle=0;cycle<2;++cycle) {
        const auto before=control.elapsed100ns();
        std::this_thread::sleep_for(milliseconds(12));
        const auto running=control.elapsed100ns();
        require(running>before && before>=previous);
        control.set(true);
        const auto frozen=control.elapsed100ns();
        require(frozen>=running && control.paused);
        for(int i=0;i<3;++i) {
            std::this_thread::sleep_for(milliseconds(8));
            require(control.elapsed100ns()==frozen);
        }
        control.set(true);
        require(control.elapsed100ns()==frozen);

        // Bound the first read by actual scheduling time, even if preempted on resume.
        const auto start=steady_clock::now();
        control.set(false);
        const auto resumed=control.elapsed100ns();
        const auto span=duration_cast<nanoseconds>(steady_clock::now()-start).count();
        const auto stamp=control.timing();
        require(!control.paused && stamp.resume-origin-stamp.excluded==frozen);
        require(resumed>=frozen && resumed-frozen<=span/100+2);
        std::this_thread::sleep_for(milliseconds(8));
        previous=control.elapsed100ns();
        require(previous>resumed);
    }
    control.set(true);
    control.beginClock();
    require(control.elapsed100ns()==0);
    control.set(false);
    require(timeLabelMs(-1)==L"00:00.00");
    require(timeLabelMs(59999)==L"00:59.99");
    require(timeLabelMs(60000)==L"01:00.00");
    require(timeLabelMs(125678)==L"02:05.67");
}
static void testMeterDecay() {
    ULONGLONG tick=1000;
    float level=1.f;
    for(int i=0;i<50;++i) {
        level=decayAudioLevel(level,0.f,tick,1000);
        require(level==1.f && tick==1000);
    }
    for(ULONGLONG now:{1033ULL,1066ULL,1099ULL})
        level=decayAudioLevel(level,0.f,tick,now);
    tick=1000;
    const float half=decayAudioLevel(1.f,0.f,tick,1050);
    const float full=decayAudioLevel(half,0.f,tick,1100);
    require(std::abs(half-0.82f)<1e-6f && std::abs(full-0.6724f)<1e-6f);
    require(std::abs(level-full)<0.003f);
    require(std::abs(level-std::pow(0.82f,99.f/50.f))<1e-6f);
}
static void render(Studio& studio) {
    studio.layout();
    studio.paint();
    require(!IsWindowVisible(studio.hwnd));
    require(studio.surface.IsInitialized());
    std::vector<uint8_t> pixels;
    uint32_t w{},h{};
    require(studio.surface.ReadbackLastFrameBgra(&pixels,&w,&h));
    require(w>200 && h>32 && pixels.size()==size_t(w)*h*4);
    size_t translucent=0;
    for(size_t i=3;i<pixels.size();i+=4) if(pixels[i]>0 && pixels[i]<255) ++translucent;
    require(translucent>pixels.size()/40);
    for(int i=0;i<int(studio.buttons.size());++i) {
        auto r=studio.buttons[i].box();
        require(r.left>=0 && r.right<=studio.width && r.bottom<=studio.height);
        require(studio.hit((r.left+r.right)/2,(r.top+r.bottom)/2)==i);
    }
}
int main() try {
    require(fs::exists("portable.flag"));
    testRecordingClock();
    testMeterDecay();
    Studio studio(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc=Studio::proc;
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpszClassName=windowClass;
    require(RegisterClassW(&wc)!=0);
    require(CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,windowClass,L"",WS_POPUP,
        0,0,1,1,nullptr,nullptr,wc.hInstance,&studio)!=nullptr);
    check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),
                              reinterpret_cast<IUnknown**>(studio.writer.GetAddressOf())));
    studio.clock.open(studio.hwnd);
    studio.subscription=SubscribeAppearanceWindow(studio.hwnd,appearance);
    studio.full=studio.monitor={0,0,320,180};
    studio.edit.zoom=studio.edit.canvas=true;
    studio.control=std::make_unique<CaptureControl>();
    std::set<std::vector<uint8_t>> setupFrames;
    for(auto line:{"blue light zh","clay dark zh","blue dark zh","clay light zh"}) {
        PublishAppearanceLine(line);
        MSG msg{};
        require(PeekMessageW(&msg,studio.hwnd,appearance,appearance,PM_REMOVE)!=FALSE);
        DispatchMessageW(&msg);
        for(auto state:{Stage::Setup,Stage::Countdown,Stage::Recording,Stage::Stopping,Stage::Export}) {
            studio.stage=state;
            studio.progress=47;
            render(studio);
            if(state==Stage::Setup) {
                std::vector<uint8_t> pixels;
                uint32_t w{},h{};
                require(studio.surface.ReadbackLastFrameBgra(&pixels,&w,&h));
                setupFrames.insert(std::move(pixels));
            }
        }
    }
    require(setupFrames.size()==4);
    std::cout<<"four distinct setup frames, compositor tier "<<int(studio.surface.ActiveTier())<<"\n";
    studio.trim();
    RECT size{};
    require(GetClientRect(studio.hwnd,&size)!=FALSE);
    check(studio.surface.Initialize(studio.hwnd,size.right,size.bottom,
        {CurrentAcrylicMaterial().mode,BackdropMode::Win10Fallback}));
    require(studio.surface.ActiveTier()!=WindowsBackdropTier::Win11DwmAcrylic);
    render(studio);
    std::cout<<"forced fallback tier "<<int(studio.surface.ActiveTier())<<"\n";
    studio.stage=Stage::Recording;
    studio.audio=Audio::Microphone;
    studio.level=0.75f;
    studio.lastMeterTick=1000;
    studio.control->peak=0.9f;
    studio.act(Action::Pause);
    require(studio.control->paused && studio.control->peak.load()==0.f);
    require(studio.level==0.f && studio.lastMeterTick==0);
    render(studio);
    require(studio.level==0.f && studio.lastMeterTick==0);
    studio.audio=Audio::Off;
    studio.act(Action::Pause);
    require(!studio.control->paused);
    studio.clock.cancel();
    fs::create_directories("cache");
    studio.incoming=std::make_unique<Recording>("cache",320,180,false);
    Pixels frame(320*180,0xff317384);
    for(int i=0;i<30;++i) {
        frame[320*52+i*7]=0xffffffff;
        studio.incoming->append(frame.data(),i);
    }
    studio.incoming->clicks.push_back({10,.4,.6});
    studio.incoming->finish();
    studio.stage=Stage::Editor;
    studio.clip=std::move(studio.incoming);
    studio.edit.trim(0,30,30);
    studio.requestPreview();
    studio.complete();
    require(!studio.failure && !studio.display.empty());
    render(studio);
    require(studio.preview!=nullptr);
    studio.playhead=12;
    studio.act(Action::Split);
    studio.complete();
    require(studio.edit.clips.size()==2);
    render(studio);
    studio.files.open(fs::current_path(),L".mp4",false);
    studio.stage=Stage::Files;
    studio.destination=Action::Mp4;
    render(studio);
    SendMessageW(studio.hwnd,WM_KEYDOWN,VK_ESCAPE,1LL<<30);
    require(studio.stage==Stage::Files);
    studio.hover=studio.pressed=0;
    SendMessageW(studio.hwnd,WM_KILLFOCUS,0,0);
    require(studio.hover==-1 && studio.pressed==-1);
    studio.files.set(L"portable.flag");
    require(studio.files.enter().empty() && !studio.files.error.empty());
    studio.files.set(L"synthetic-"+std::to_wstring(GetCurrentProcessId())+L".mp4");
    studio.accept();
    require(studio.stage==Stage::Export);
    render(studio);
    studio.complete();
    require(studio.stage==Stage::Editor && !studio.failure && studio.progress==100);
    require(fs::file_size(studio.exported)>0);
    render(studio);
    require(fs::remove(studio.exported));
    std::binary_semaphore running{0};
    bool cancelled=false;
    studio.start([&](std::stop_token stop) {
        std::binary_semaphore wake{0};
        std::stop_callback notify(stop,[&] { wake.release(); });
        running.release();
        cancelled=wake.try_acquire_for(std::chrono::seconds(3)) && stop.stop_requested();
    });
    const bool entered=running.try_acquire_for(std::chrono::seconds(2));
    studio.dismiss();
    require(entered && cancelled && !studio.worker.joinable());
    require(!studio.hwnd);
    require(!studio.surface.IsInitialized());
    require(fs::is_empty("cache"));
    std::cout<<"hidden acrylic x4, pause, preview, split, protected file, MP4 export and teardown OK\n";
    return 0;
} catch(const std::exception& ex) { std::cerr<<ex.what()<<'\n';return 1; }

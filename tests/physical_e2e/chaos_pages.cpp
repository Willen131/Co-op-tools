// Purpose: verify theme and locale changes through rendered GPUI controls.
// Entry: chaos::pages.
// Scope: four themes, English and Chinese, seven navigation destinations.
// Thread: foreground controller.
// Ownership: fresh profile and ephemeral client frames.
// Failure: stale markers, repeated pages or missed transitions fail.
#include "chaos_health.h"
#include "chaos_frame.h"
#include <iostream>
#include "suite_b.h"
#include "clipboard_guard.h"

namespace physical::chaos {
namespace {
using J=nlohmann::json;
constexpr DWORD accent[]{0xc96442,0x0067c0,0xdb8566,0x60b8f0};
constexpr const char* destinations[]{"home","capture","search","translate","input","window","settings"};
constexpr DWORD tile[]{0xf3f1ec,0xf3f3f3,0x383735,0x3e3e41};
constexpr DWORD surface[]{0xffffff,0xffffff,0x2e2d2b,0x353537};
constexpr int center(int route) { return 72+route*40+(route?38:0); }
bool near_rgb(DWORD value,DWORD expected,int tolerance) {
    for (int shift:{0,8,16})
        if (std::abs(int((value>>shift)&255)-int((expected>>shift)&255))>tolerance) return false;
    return true;
}
struct Bar { int x{},y{},second{}; };
struct Markers { Bar palette,mode,language; };
struct Shell {
    Frame frame;
    int theme{}, english{};
    Markers controls{};
    const char* missing{};
    bool selected(int route) const {
        const int mid=center(route);
        for (int dy=-11;dy<=11;++dy) {
            int hits{};
            for (int x=10;x<=17;++x)
                hits+=near_rgb(frame.at(x,mid+dy),accent[theme],10);
            if (dy>=-6 && dy<6 && (hits<2 || hits>4)) return false;
            if (std::abs(dy)>=10 && hits) return false; // still stretching
        }
        int neutral{};
        for (int x=177;x<201;++x) {
            DWORD base=frame.at(x,mid+20), target{};
            for (int s:{0,8,16}) {
                auto v=(base>>s)&255;
                target|=DWORD(std::lround(theme>=2?v*.94+15.3:v*.95))<<s;
            }
            for (int y=mid-17;y<=mid+17;++y) neutral+=near_rgb(frame.at(x,y),target,5);
        }
        return neutral>=24*35*85/100;
    }
    Bar segment(int expected,int active,int a,int b,int c=0) const {
        const int right=frame.width-61,left=right-a-b-c;
        for (int top=expected-40;top<=expected+4;++top) {
            int gutter{};
            // Include the active slider's shadow in the gutter only.
            for (int x=left+5;x<right-5;++x) gutter+=near_rgb(frame.at(x,top),tile[theme],14);
            if (gutter*10<(right-left-10)*9) continue;
            int correct{},slot{},start=left;
            for (int width:{a,b,c}) {
                if (!width) break;
                auto color=slot==active?surface[theme]:tile[theme];
                for (int y=top+5;y<=top+7;++y)
                    for (int x=start+9;x<start+width-9;++x) correct+=near_rgb(frame.at(x,y),color,3);
                ++slot;
                start+=width;
            }
            if (correct*10>=(right-left-slot*18)*27) return {left+20,top+17,left+a+20};
        }
        return {};
    }
    bool settings() {
        missing="sidebar";
        if (!selected(6)) return false;
        missing="palette";
        auto a=english ? segment(197,theme&1,92,115) : segment(197,theme&1,79,92);
        if (!a.x) return false;
        missing="mode";
        auto b=english ? segment(a.y+61,theme>>1,62,55,123) : segment(a.y+61,theme>>1,52,52,79);
        if (!b.x || std::abs(b.y-a.y-61)>5) return false;
        const int y=b.y+61;
        int label{},arrow{};
        for (int i=y-9;i<=y+9;++i) for (int x=frame.width-219;x<frame.width-63;++x)
            if (!near_rgb(frame.at(x,i),surface[theme],24)) {
                if (x<frame.width-94) ++label;
                else ++arrow;
            }
        missing=label<25?"language label":"language arrow";
        if (label<25 || arrow<4) return false;
        controls={a,b,{frame.width-119,y,0}};
        return true;
    }
    void ready() {
        if(!first::until(2200,[&]{ frame.read(); return settings(); })) {
            std::cerr<<"settings theme="<<theme<<" english="<<english<<" missing="<<missing
                     <<" client="<<frame.width<<'x'<<frame.height<<std::endl;
            throw std::runtime_error(missing);
        }
    }
    void appearance(int desired,int lang) {
        ready();
        if ((desired^theme)&1) {
            auto a=controls.palette;
            frame.tap(desired%2?a.second:a.x,a.y);
            theme^=1;
            ready();
        }
        if ((desired^theme)&2) {
            auto b=controls.mode;
            frame.tap(desired>=2?b.second:b.x,b.y);
            theme^=2;
            ready();
        }
        if (lang!=english) {
            auto d=controls.language;
            auto popup=[&]{return frame.digest(d.x-80,d.y+20,d.x+20,d.y+120);};
            auto before=popup(),sidebar=frame.digest(58,55,198,370);
            frame.tap(d.x,d.y);
            require(first::until(1800,[&]{frame.read(); return popup()!=before;}),"language menu missing");
            // The deferred menu starts below the trigger, then adds a 36-DIP
            // offset, 4-DIP padding and 16 DIP to the first row's centre.
            frame.tap(d.x,d.y+72+(lang?64:0));
            require(first::until(1800,[&]{frame.read(); return frame.digest(58,55,198,370)!=sidebar;}),
                    "language selection did not change labels");
            english=lang;
            ready();
        }
    }
    auto route(int i) {
        auto content=[&]{return frame.digest(270,95,frame.width-60,320);};
        auto before=content();
        frame.tap(88,center(i));
        require(first::until(2500,[&]{
            frame.read();
            return selected(i) && content()!=before;
        }),"navigation transition missing");
        return content();
    }
};
}

void pages(Context& c,Monitor& watch,bool diagnostic) {
    HWND host=FindWindowW(L"CoopTools.Host.v1",nullptr);
    require(first::belongs(host,c.host_pid),"home owner");
    HWND home{};
    auto active=[&] {
        home=FindWindowW(L"Zed::Window",L"Co-op Tools");
        return first::belongs(home,c.shell_pid) && IsWindowVisible(home) && GetForegroundWindow()==home;
    };
    if (!active()) require(PostMessageW(host,WM_APP+11,0,0) && first::until(5000,active),"GPUI home");
    // SW_SHOW precedes the GPUI restore placement. Don't bind a Frame to
    // its one-pixel standby rect, or let a transient focus steal pass.
    RECT previous{};
    ULONGLONG since=0;
    require(first::until(5000,[&]{
        RECT bounds{}, client{};
        if (!active() || IsIconic(home) || !GetWindowRect(home,&bounds) ||
            !GetClientRect(home,&client) || !GetDpiForWindow(home) ||
            MulDiv(client.right,96,GetDpiForWindow(home))<1000 ||
            MulDiv(client.bottom,96,GetDpiForWindow(home))<650) {
            since=0;
            return false;
        }
        if (!since || !EqualRect(&bounds,&previous)) {
            previous=bounds;
            since=GetTickCount64();
            return false;
        }
        return GetTickCount64()-since>=200 && SUCCEEDED(DwmFlush());
    }),"GPUI home did not settle");
    // Record occlusion without capturing titles or window contents.
    for(HWND h=GetTopWindow(nullptr);h && h!=home;h=GetWindow(h,GW_HWNDNEXT)) {
        RECT r{},overlap{};
        if(!IsWindowVisible(h) || !GetWindowRect(h,&r) || !IntersectRect(&overlap,&r,&previous)) continue;
        char cls[128]{};
        GetClassNameA(h,cls,128);
        std::cerr<<"overlap "<<cls<<' '<<r.left<<','<<r.top<<','<<r.right<<','<<r.bottom<<std::endl;
    }
    Shell ui{Frame(c.shell_pid,home)};
    require(first::until(3000,[&]{ui.frame.read(); return ui.selected(0);}),"initial navigation marker");
    ui.route(6);
    ui.ready();
    std::cerr<<"initial settings markers verified"<<std::endl;
    // The installed IME opens its process-local statistics mapping after
    // 30 minutes (observed at round 87). Keep the same foreground HWND and
    // message pump alive through that first interval. Do not open or close
    // third-party mappings, or choose sample times based on handle counts.
    const auto warmStart=GetTickCount64();
    J warm=J::array();
    for(unsigned minute=1;!diagnostic && minute<=warmMinutes;++minute) {
        const auto until=warmStart+minute*60000ull;
        while(GetTickCount64()<until) {
            pump(500);
            ui.frame.guard();
            require(clipboard::unchanged(),"page warmup clipboard changed");
        }
        watch.health(c);
        HandleTypes types;
        Sections sections;
        auto counts=handle_sample(c.host_pid,c.shell_pid,&types,&sections);
        std::cerr<<"warm minute "<<minute<<" counts="<<J(counts)<<" sections="
                 <<sections[0].size()<<','<<sections[1].size()<<std::endl;
        if(minute==1 || minute==warmMinutes) std::cerr<<"warm sections "<<minute<<' '<<J(sections).dump()<<std::endl;
        if(minute==1 || minute==warmMinutes) warm.push_back({{"minute",minute},{"counts",counts},{"sections",sections},
            {"host_types",types[0]},{"shell_types",types[1]}});
    }
    Resources baseline{};
    std::vector<HandleTypes> tail;
    for (int round=1;round<=(diagnostic?2:100);++round) {
        J cells=J::array();
        for (int theme:{0,1,3,2}) {
            unsigned long long prior{};
            for (int lang:{1,0}) {
                ui.appearance(theme,lang);
                auto sidebar=ui.frame.digest(58,55,198,335);
                require(sidebar!=prior,"locale did not change");
                prior=sidebar;
                std::set<unsigned long long> distinct;
                J routes=J::array();
                for (int i=0;i<int(std::size(destinations));++i) {
                    auto digest=ui.route(i);
                    distinct.insert(digest);
                    routes.push_back(digest);
                }
                require(distinct.size()==7,"duplicated page content");
                cells.push_back({{"theme",theme},{"locale",lang?"en":"zh"},{"sidebar",sidebar},{"pages",routes}});
            }
        }
        // Compare the same quiet point, after the 340 ms navigation spring
        // and deferred settings writes, without searching for a low sample.
        pump(500);
        ui.frame.guard();
        watch.health(c);
        HandleTypes types;
        Sections sections;
        auto counts=handle_sample(c.host_pid,c.shell_pid,&types,&sections);
        if (round==20) baseline={counts,types,sections};
        if (round%10==0)
            std::cerr<<"pages "<<round<<" "<<J{{"counts",counts},{"host_types",types[0]},
                {"shell_types",types[1]}}.dump()<<std::endl;
        bool stable=true;
        if(round>50) tail.push_back(types);
        if (round==100) stable=baseline.covers({counts,types,sections},tail);
        J detail={{"cells",cells},{"counts",counts},{"sections",sections},{"host_types",types[0]},
                  {"shell_types",types[1]},{"endpoint_hits",watch.listeners}};
        if(round==1) detail["warmup"]=std::move(warm);
        c.record("C.pages."+std::to_string(round),stable,detail.dump());
    }
}
}

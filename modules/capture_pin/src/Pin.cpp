// Purpose: F3 clipboard pins, ghost recovery, group filters and bounded close history.
// Entry: Register.
// Thread: Host UI.
// Ownership: Module instance.
// Dependencies: Win32, C++20.
// Failure: propagate errors at the module boundary.
#include "../register.h"
#include "Hover.h"
#include <deque>
#include <sstream>
#include <array>
#include <commdlg.h>
#include <shlobj.h>
#include <fstream>
#include <bitset>
#include <charconv>
#include <condition_variable>
#include <mutex>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>

namespace coop::capture_pin {
namespace {
class Board;
struct Pin final : PinWindow, std::enable_shared_from_this<Pin> {
    Board& owner;
    bool restoring{};
    bool ghostProbePosted{};
    std::optional<Hover> bar;
    std::optional<POINT> spawnCursor;
    void hideBar() {bar.reset();}
    explicit Pin(Board& board):owner(board){ POINT pt{}; if(GetCursorPos(&pt)) spawnCursor=pt; }
    static LRESULT CALLBACK procedure(HWND,UINT,WPARAM,LPARAM) noexcept;
    LRESULT handle(HWND,UINT,WPARAM,LPARAM);
};
using Item=std::shared_ptr<Pin>;

namespace fs=std::filesystem;
fs::path dataFolder() {
    wchar_t exe[32768]{};
    if(!GetModuleFileNameW(nullptr,exe,32768)) return {};
    auto dir=fs::path(exe).parent_path();
    if(fs::exists(dir/L"portable.flag")) return dir/L"data";
    PWSTR path{};
    if(FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,0,nullptr,&path))) return {};
    dir=path;
    CoTaskMemFree(path);
    return dir/L"CoopTools";
}

class Board {
    CommandBus& bus;
    std::bitset<33> hidden;
    bool sessionActive{};
    int slot{};
    struct Apartment {
        HRESULT hr=RoInitialize(RO_INIT_SINGLETHREADED);
        ~Apartment(){if(SUCCEEDED(hr)) RoUninitialize();}
    };
    static fs::path framesFile(const fs::path& dir,int number) {
        return dir/(number?L"pin_frames.1":L"pin_frames.0");
    }
    static constexpr uint64_t sessionBudget=512ull<<20;
    bool saveSession() {
        drainCoolResults();
        auto dir=dataFolder();
        if(dir.empty() || live.size()>256) return false;
        fs::create_directories(dir);
        auto manifest=dir/L"pin_session.json";
        auto temp=dir/L"pin_session.json.tmp";
        auto next=framesFile(dir,1-slot);
        struct Cleanup {
            fs::path temp,next;
            bool committed{};
            ~Cleanup() {
                if(!committed) {DeleteFileW(temp.c_str());DeleteFileW(next.c_str());}
            }
        } cleanup{temp,next};
        std::ofstream json(temp,std::ios::binary),frames(next,std::ios::binary);
        if(!json || !frames) return false;
        json<<R"({"version":1,"slot":)"<<1-slot<<R"(,"filter":)"<<filter
            <<R"(,"hidden":)"<<hidden.to_ullong()<<R"(,"colors":[)";
        for(size_t i=0;i<colors.size();++i) json<<(i?",":"")<<colors[i];
        json<<R"(],"pins":[)";
        uint64_t bytes=0;
        for(auto& p:live) {
            RECT r{};
            if(!GetWindowRect(p->hwnd,&r)) return false;
            auto& image=p->image;
            if(p!=live.front()) json<<',';
            json<<R"({"x":)"<<r.left<<R"(,"y":)"<<r.top<<R"(,"width":)"<<r.right-r.left
                <<R"(,"height":)"<<r.bottom-r.top<<R"(,"group":)"<<p->group<<R"(,"opacity":)"<<p->opacity
                <<R"(,"paused":)"<<p->paused<<R"(,"ghost":)"<<p->ghost<<R"(,"index":)"<<p->index
                <<R"(,"loops":)"<<image.loops<<R"(,"frames":)"<<image.frames.size()<<'}';
            for(size_t i=0;i<image.frames.size();++i) {
                auto before=frames.tellp();
                if(!image.store(frames,i)) return false;
                bytes+=std::max<uint64_t>(uint64_t(image.w)*image.h*4,uint64_t(frames.tellp()-before)-8);
                if(bytes>sessionBudget) return false;
            }
        }
        json<<"]}";
        json.close();
        frames.close();
        auto flushFile=[](const fs::path& file) noexcept -> bool {
            HANDLE h=CreateFileW(file.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
            if(h==INVALID_HANDLE_VALUE) return false;
            const bool ok=FlushFileBuffers(h)!=FALSE;
            CloseHandle(h);
            return ok;
        };
        if(!json || !frames || !flushFile(next) || !flushFile(temp) ||
           !MoveFileExW(temp.c_str(),manifest.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
            return false;
        cleanup.committed=true;
        DeleteFileW(framesFile(dir,slot).c_str());
        slot=1-slot;
        return true;
    }
    inline static thread_local Board* ghostBoard{};
    HHOOK ghostHook{};
    bool shuttingDown{};
    bool anyGhost() const noexcept {
        for(const auto& p:live) if(p && p->ghost && p->hwnd) return true;
        return false;
    }
    void detachGhostHook() noexcept {
        if(ghostHook) UnhookWindowsHookEx(ghostHook);
        if(ghostBoard==this) ghostBoard=nullptr;
        ghostHook=nullptr;
    }
    static LRESULT CALLBACK ghostHookProc(int code,WPARAM wp,LPARAM lp) noexcept {
        if(code==HC_ACTION && wp==WM_MOUSEMOVE && ghostBoard &&
           (GetAsyncKeyState(VK_CONTROL)&0x8000) && (GetAsyncKeyState(VK_SHIFT)&0x8000)) {
            const POINT pt=reinterpret_cast<const MSLLHOOKSTRUCT*>(lp)->pt;
            for(auto it=ghostBoard->live.rbegin();it!=ghostBoard->live.rend();++it) {
                auto& item=*it;
                RECT r{};
                if(item && item->ghost && item->hwnd && !item->ghostProbePosted &&
                   IsWindowVisible(item->hwnd) && GetWindowRect(item->hwnd,&r) && PtInRect(&r,pt)) {
                    item->ghostProbePosted=true;
                    if(!PostMessageW(item->hwnd,pinAction,29,0)) item->ghostProbePosted=false;
                    break;
                }
            }
        }
        return CallNextHookEx(nullptr,code,wp,lp);
    }
    void syncGhostHook() noexcept {
        if(!shuttingDown && anyGhost()) {
            if(!ghostHook) {
                ghostBoard=this;
                ghostHook=SetWindowsHookExW(WH_MOUSE_LL,ghostHookProc,GetModuleHandleW(nullptr),0);
                if(!ghostHook && ghostBoard==this) ghostBoard=nullptr;
            }
        } else {
            detachGhostHook();
        }
    }
    std::vector<Item> live;
    std::deque<Item> bin;
    size_t binBytes{};
    int filter=-1;
    std::array<unsigned,33> colors{};
    std::weak_ptr<Pin> selected;
    bool suspended{};
    struct CoolTask {
        std::weak_ptr<Pin> pin;
        HWND notify{};
        uint64_t epoch{};
        size_t frame{};
        UINT w{},h{};
        std::vector<DWORD> pixels;
    };
    struct CoolResult {
        std::weak_ptr<Pin> pin;
        uint64_t epoch{};
        size_t frame{};
        std::vector<BYTE> png;
    };
    std::mutex coolMutex;
    std::condition_variable coolCv;
    std::deque<CoolTask> coolQueue;
    std::deque<CoolResult> coolDone;
    std::jthread coolWorker;
    bool coolRunning{},coolStopping{};
    void recalcBinBytes() noexcept {
        size_t total=0;
        for(const auto& item:bin) total+=item->image.bytes();
        binBytes=total;
    }
    void stopCoolWorker() noexcept {
        if(coolWorker.joinable()) coolWorker.request_stop();
        {
            std::lock_guard lock(coolMutex);
            coolStopping=true;
            coolQueue.clear();
            coolDone.clear();
        }
        coolCv.notify_all();
        if(coolWorker.joinable()) coolWorker.join();
        std::lock_guard lock(coolMutex);
        coolStopping=false;
        coolDone.clear();
        coolRunning=false;
    }
    void runCoolWorker(std::stop_token token) {
#ifdef THREAD_POWER_THROTTLING_CURRENT_VERSION
        using SetThreadInfoFn=BOOL(WINAPI*)(HANDLE,THREAD_INFORMATION_CLASS,LPVOID,DWORD);
        if(HMODULE k32=GetModuleHandleW(L"kernel32.dll")) {
            if(auto fn=reinterpret_cast<SetThreadInfoFn>(GetProcAddress(k32,"SetThreadInformation"))) {
                THREAD_POWER_THROTTLING_STATE eco{};
                eco.Version=THREAD_POWER_THROTTLING_CURRENT_VERSION;
                eco.ControlMask=THREAD_POWER_THROTTLING_EXECUTION_SPEED;
                eco.StateMask=THREAD_POWER_THROTTLING_EXECUTION_SPEED;
                (void)fn(GetCurrentThread(),ThreadPowerThrottling,&eco,sizeof(eco));
            }
        }
#endif
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
        for(;;) {
            CoolTask task;
            {
                std::unique_lock lock(coolMutex);
                const bool ready=coolCv.wait_for(lock,std::chrono::seconds(2),[&]{
                    return token.stop_requested() || coolStopping || !coolQueue.empty();
                });
                if(token.stop_requested() || coolStopping || (!ready && coolQueue.empty())) {
                    coolRunning=false;
                    return;
                }
                task=std::move(coolQueue.front());
                coolQueue.pop_front();
            }
            if(task.pin.expired()) continue;
            std::vector<BYTE> png;
            try {png=Image::compressFrame(task.pixels,task.w,task.h,true);}
            catch(...) {png.clear();}
            if(token.stop_requested() || task.pin.expired()) continue;
            {
                std::lock_guard lock(coolMutex);
                if(coolStopping) {coolRunning=false;return;}
                coolDone.push_back({std::move(task.pin),task.epoch,task.frame,std::move(png)});
            }
            if(task.notify) PostMessageW(task.notify,coldDone,0,0);
        }
    }
    bool enqueueNextCoolFrame(const Item& p,size_t startIndex=0) {
        if(!p) return false;
        for(size_t i=startIndex;i<p->image.frames.size();++i) {
            const auto& s=p->image.frames[i];
            if(s.pixels.empty()) continue;
            CoolTask task;
            task.pin=p;
            task.notify=p->hwnd?p->hwnd:(!live.empty()?live.front()->hwnd:nullptr);
            task.epoch=p->imageEpoch;
            task.frame=i;
            task.w=p->image.w;
            task.h=p->image.h;
            task.pixels=s.pixels;
            p->cooling=true;
            bool needStart=false;
            {
                std::lock_guard lock(coolMutex);
                coolQueue.push_back(std::move(task));
                if(!coolRunning) {coolRunning=true;needStart=true;}
            }
            if(needStart) {
                if(coolWorker.joinable()) coolWorker.join();
                try {
                    coolWorker=std::jthread([this](std::stop_token token){runCoolWorker(token);});
                } catch(...) {
                    std::lock_guard lock(coolMutex);
                    coolRunning=false;
                    if(!coolQueue.empty()) coolQueue.pop_back();
                    p->cooling=false;
                    return false;
                }
            } else {
                coolCv.notify_one();
            }
            return true;
        }
        return false;
    }
    bool visible(const Pin& pin) const {return !hidden[pin.group] && (filter<0 || unsigned(filter)==pin.group);}
    void refresh(Pin& p) {
        if(!visible(p) || suspended) {
            ShowWindow(p.hwnd,SW_HIDE);
            p.stopAnimation();
            p.stopZoom();
            p.scheduleCold(true);
        } else {
            paint(p);
            ShowWindow(p.hwnd,SW_SHOWNOACTIVATE);
            p.animate();
        }
    }
    void show(int value) {
        filter=value;
        for(auto& p:live) refresh(*p);
    }
    bool open(const Item& p,bool restore=false) {
        drainCoolResults();
        ++p->imageEpoch;
        p->cooling=false;
        WNDCLASSW c{};
        c.style=CS_DBLCLKS;
        c.hInstance=GetModuleHandleW(nullptr);
        c.lpfnWndProc=Pin::procedure;
        c.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        c.lpszClassName=pinClass;
        if(!RegisterClassW(&c) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
        auto r=p->bounds;
        DWORD ex=WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_LAYERED|WS_EX_NOACTIVATE;
        if(p->ghost) ex|=WS_EX_TRANSPARENT;
        auto w=CreateWindowExW(ex,pinClass,L"Co-op Tools",WS_POPUP|WS_THICKFRAME,
                r.left,r.top,r.right-r.left,r.bottom-r.top,nullptr,nullptr,c.hInstance,p.get());
        p->hwnd=w;
        if(!w) return false;
        if(!restore && !p->render(colors[p->group])) {p->destroy();return false;}
        live.push_back(p);
        selected=p;
        sessionActive=true;
        syncGhostHook();
        if(restore) return true;
        bool folded=hidden[p->group];
        hidden.reset(p->group);
        if(!visible(*p)) show(-1);
        else if(folded) show(filter);
        else if(!suspended) {
            ShowWindow(w,SW_SHOWNOACTIVATE);
            p->animate();
            p->scheduleCold();
        }
        return true;
    }
    Item current() {
        if(auto p=selected.lock();p && p->hwnd) return p;
        return live.empty()?Item{}:live.back();
    }
    Status add(Image image) {
        if(!image.w || !image.h || image.frames.empty()) return Status::Failed;
        auto p=std::make_shared<Pin>(*this);
        POINT cursor{};
        GetCursorPos(&cursor);
        const HMONITOR mon=MonitorFromPoint(cursor,MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{sizeof(MONITORINFO)};
        if(!GetMonitorInfoW(mon,&info)) return Status::Failed;
        auto work=info.rcWork;
        const double scale=std::min({1.0,0.65*(work.right-work.left)/image.w,0.7*(work.bottom-work.top)/image.h,
            std::sqrt((16.0*1024*1024)/(double(image.w)*image.h))});
        const LONG minSide=std::max<LONG>(32L,MulDiv(32,int(monitorDpi(mon)),96));
        const LONG w=std::max(minSide,std::lround(image.w*scale)),h=std::max(minSide,std::lround(image.h*scale));
        const LONG x=std::clamp(cursor.x-w/2,work.left,std::max(work.left,work.right-w));
        const LONG y=std::clamp(cursor.y-h/2,work.top,std::max(work.top,work.bottom-h));
        p->bounds={x,y,x+w,y+h};
        p->image=std::move(image);
        if(filter>=0) p->group=unsigned(filter);
        return open(p)?Status::Ok:Status::Failed;
    }
    void assign(Pin& p,unsigned id) {
        p.group=id;
        bool folded=hidden[id];
        hidden.reset(id);
        if(!visible(p)) show(-1);
        else if(folded) show(filter);
        else paint(p);
    }
    void recolor(unsigned group,unsigned colorIndex) {
        colors[group]=palette[colorIndex];
        for(auto& p:live) if(p->group==group && IsWindowVisible(p->hwnd)) paint(*p);
    }
    Status undo() {
        drainCoolResults();
        if(bin.empty()) return Status::Failed;
        auto p=bin.back();
        if(!open(p)) return Status::Failed;
        bin.pop_back();
        recalcBinBytes();
        return Status::Ok;
    }
    bool ghost(Pin& p,bool enabled) {
        p.stopZoom();
        const auto prevStyle=GetWindowLongPtrW(p.hwnd,GWL_EXSTYLE);
        auto style=prevStyle;
        if(enabled) style|=WS_EX_TRANSPARENT;
        else style&=~LONG_PTR(WS_EX_TRANSPARENT);
        SetLastError(0);
        if(!SetWindowLongPtrW(p.hwnd,GWL_EXSTYLE,style) && GetLastError()) return false;
        SetWindowPos(p.hwnd,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_FRAMECHANGED);
        const bool prevGhost=p.ghost;
        p.hideBar();
        p.ghost=enabled;
        p.ghostProbePosted=false;
        syncGhostHook();
        if(!p.render(colors[p.group])) {
            SetWindowLongPtrW(p.hwnd,GWL_EXSTYLE,prevStyle);
            SetWindowPos(p.hwnd,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_FRAMECHANGED);
            p.ghost=prevGhost;
            syncGhostHook();
            return false;
        }
        p.scheduleCold(!IsWindowVisible(p.hwnd));
        ui_d2d::ShowGlobalToastKey(enabled?"toast.pin.ghost_on":"toast.pin.ghost_off");
        return true;
    }
    Status recoverAllGhosts() {
        auto snapshot=live;
        for(auto& item:snapshot) {
            if(item && item->hwnd && item->ghost && !ghost(*item,false)) return Status::Failed;
        }
        syncGhostHook();
        return Status::Ok;
    }
public:
    explicit Board(CommandBus& b):bus(b){std::copy(std::begin(palette),std::end(palette),colors.begin());}
    ~Board(){clear();}
    bool loadSession() {
        if(!live.empty()) return false;
        auto dir=dataFolder();
        if(dir.empty()) return false;
        auto path=dir/L"pin_session.json";
        if(!fs::exists(path) || fs::file_size(path)>1048576) return false;
        std::ifstream in(path,std::ios::binary);
        std::string text(std::istreambuf_iterator<char>{in},{});
        Apartment apartment;
        using namespace winrt::Windows::Data::Json;
        auto doc=JsonObject::Parse(winrt::to_hstring(text));
        auto number=[](const JsonObject& obj,const wchar_t* key,int low,int high) {
            double v=obj.GetNamedNumber(key);
            if(!(v>=low && v<=high) || std::trunc(v)!=v) throw std::invalid_argument("session number");
            return int(v);
        };
        if(doc.GetNamedNumber(L"version")!=1) return false;
        slot=number(doc,L"slot",0,1);
        int active=number(doc,L"filter",-1,32);
        double folded=doc.GetNamedNumber(L"hidden");
        if(!(folded>=0 && folded<8589934592.0)) return false;
        auto pins=doc.GetNamedArray(L"pins"),rgb=doc.GetNamedArray(L"colors");
        if(pins.Size()>256 || rgb.Size()!=33) return false;
        auto savedColors=colors;
        for(unsigned i=0;i<33;++i) {
            double value=rgb.GetNumberAt(i);
            if(!(value>=0 && value<=0xffffff)) return false;
            savedColors[i]=unsigned(value);
        }
        std::ifstream frames(framesFile(dir,slot),std::ios::binary);
        if(!frames) return false;
        std::vector<Item> items;
        uint64_t budget=sessionBudget;
        for(unsigned i=0;i<pins.Size();++i) {
            auto entry=pins.GetObjectAt(i);
            auto p=std::make_shared<Pin>(*this);
            int count=number(entry,L"frames",1,300);
            p->image=Image::restore(frames,count,budget);
            if(p->image.frames.empty()) return false;
            p->image.loops=number(entry,L"loops",0,65535);
            p->index=number(entry,L"index",0,count-1);
            p->group=number(entry,L"group",0,32);
            p->opacity=number(entry,L"opacity",10,100);
            p->ghost=number(entry,L"ghost",0,1)!=0;
            p->paused=number(entry,L"paused",0,1)!=0;
            LONG x=number(entry,L"x",-1000000,1000000),y=number(entry,L"y",-1000000,1000000);
            LONG w=number(entry,L"width",1,16384),h=number(entry,L"height",1,16384);
            if(int64_t(w)*h>16777216) return false;
            RECT bounds{x,y,x+w,y+h};
            MONITORINFO monitor{sizeof(monitor)};
            if(!GetMonitorInfoW(MonitorFromRect(&bounds,MONITOR_DEFAULTTONEAREST),&monitor)) return false;
            auto work=monitor.rcWork;
            x=std::clamp(x,work.left-w+std::min(w,32L),work.right-std::min(w,32L));
            y=std::clamp(y,work.top-h+std::min(h,32L),work.bottom-std::min(h,32L));
            p->bounds={x,y,x+w,y+h};
            items.push_back(std::move(p));
        }
        colors=savedColors;
        try {
            for(auto& p:items) if(!open(p,true)) throw std::runtime_error("pin window");
            hidden=uint64_t(folded);
            show(active);
        } catch(...) {clear();sessionActive=false;return false;}
        return true;
    }
    void unhook() noexcept {
        shuttingDown=true;
        detachGhostHook();
    }
    void dismiss() noexcept {
        detachGhostHook();
        if(sessionActive) {
            try {if(!saveSession()) ui_d2d::ShowGlobalToast(L"贴图会话保存失败");}
            catch(...) {}
            sessionActive=false;
        }
        clear();
    }
    void snap(HWND moving,RECT& r) const {
        MONITORINFO info{sizeof(info)};
        if(!GetMonitorInfoW(MonitorFromRect(&r,MONITOR_DEFAULTTONEAREST),&info)) return;
        const LONG limit=MulDiv(12,GetDpiForWindow(moving),96);
        LONG dx=limit+1,dy=limit+1;
        auto nearEdge=[](LONG& shift,LONG diff) {
            if(std::abs(diff)<std::abs(shift)) shift=diff;
        };
        auto align=[&](RECT other,bool adjacent) {
            nearEdge(dx,other.left-r.left);nearEdge(dx,other.right-r.right);
            nearEdge(dy,other.top-r.top);nearEdge(dy,other.bottom-r.bottom);
            if(adjacent) {
                nearEdge(dx,other.right-r.left);nearEdge(dx,other.left-r.right);
                nearEdge(dy,other.bottom-r.top);nearEdge(dy,other.top-r.bottom);
            }
        };
        align(info.rcWork,false);
        for(auto& p:live) {
            RECT other{};
            if(p->hwnd!=moving && IsWindowVisible(p->hwnd) && GetWindowRect(p->hwnd,&other)) align(other,true);
        }
        OffsetRect(&r,std::abs(dx)<=limit?dx:0,std::abs(dy)<=limit?dy:0);
    }
    Status tile(int group) {
        std::vector<Item> pins;
        for(auto& p:live) if(group<0 || int(p->group)==group) pins.push_back(p);
        if(pins.empty()) return Status::Failed;
        const HMONITOR mon=MonitorFromWindow(current()->hwnd,MONITOR_DEFAULTTONEAREST);
        MONITORINFO monitor{sizeof(monitor)};
        if(!GetMonitorInfoW(mon,&monitor))
            return Status::Failed;
        if(group<0) hidden.reset();
        else hidden.reset(group);
        if(group<0 || filter!=group) show(-1);
        else show(filter);
        auto work=monitor.rcWork;
        int n=int(pins.size()),width=work.right-work.left,height=work.bottom-work.top;
        int cols=std::clamp(int(std::round(std::sqrt(double(n)*width/height))),1,n);
        int rows=(n+cols-1)/cols;
        int cw=width/cols,ch=height/rows;
        if(cw<1 || ch<1) return Status::Failed;
        const int scaledGap=std::max(8,MulDiv(8,int(monitorDpi(mon,current()->hwnd)),96));
        int gap=std::min(scaledGap,std::min(cw,ch)/8);
        for(int i=0;i<n;++i) {
            auto& p=*pins[i];
            p.stopZoom();
            p.hideBar();
            double scale=std::min({double(cw-2*gap)/p.image.w,double(ch-2*gap)/p.image.h,
                std::sqrt(16777216.0/(double(p.image.w)*p.image.h))});
            int w=std::max(1,int(p.image.w*scale)),h=std::max(1,int(p.image.h*scale));
            int x=work.left+i%cols*cw+(cw-w)/2,y=work.top+i/cols*ch+(ch-h)/2;
            if(!SetWindowPos(p.hwnd,nullptr,x,y,w,h,SWP_NOACTIVATE|SWP_NOZORDER)) return Status::Failed;
        }
        return Status::Ok;
    }
    void fold(unsigned group,bool collapse) {
        hidden.set(group,collapse);
        for(auto& p:live) if(p->group==group) refresh(*p);
    }
    void activate(const Item& p) {selected=p;}
    void detached(Pin* pin) {
        std::erase_if(live,[pin](const Item& item){return item.get()==pin;});
        syncGhostHook();
    }
    void paint(Pin& p) {
        if(!p.render(colors[p.group])) ui_d2d::ShowGlobalToastKey("common.failed",{ui_d2d::ToastTone::Error});
        p.scheduleCold();
    }
    void coolAsync(const Item& p) {
        if(!p) return;
        p->cancelCold();
        p->layer.reset();
        if(p->cooling) return;
        if(!enqueueNextCoolFrame(p,0)) p->cooling=false;
    }
    void drainCoolResults() {
        std::deque<CoolResult> finished;
        bool workerStopped=false;
        {
            std::lock_guard lock(coolMutex);
            finished.swap(coolDone);
            workerStopped=!coolRunning;
        }
        if(workerStopped && coolWorker.joinable()) coolWorker.join();
        if(finished.empty()) return;
        bool binTouched=false;
        for(auto& res:finished) {
            auto p=res.pin.lock();
            if(!p || p->imageEpoch!=res.epoch || res.frame>=p->image.frames.size()) continue;
            if(res.png.empty()) {
                p->cooling=false;
                continue;
            }
            auto& s=p->image.frames[res.frame];
            if(!s.pixels.empty()) {
                s.png=std::move(res.png);
                std::vector<DWORD>().swap(s.pixels);
                if(!p->hwnd) binTouched=true;
            }
            const bool activeAnim=p->hwnd && IsWindowVisible(p->hwnd) && p->image.frames.size()>1 && !p->paused;
            if(activeAnim) {
                p->cooling=false;
                continue;
            }
            if(!enqueueNextCoolFrame(p,res.frame+1)) p->cooling=false;
        }
        if(binTouched) recalcBinBytes();
    }
    void reopenBar(Item p) {
        if(p && p->bar && p->bar->visible()) (void)menu(p,p->bar->currentPage());
    }
    void close(Item p) {
        drainCoolResults();
        if(!p || !p->hwnd) return;
        GetWindowRect(p->hwnd,&p->bounds);
        p->destroy(); // WM_NCDESTROY removes it from live, including external closes.
        const auto size=p->image.bytes();
        constexpr size_t limit=64u<<20;
        if(size>limit) return;
        while(!bin.empty() && (bin.size()>=10 || binBytes+size>limit)) {
            bin.pop_front();
            recalcBinBytes();
        }
        bin.push_back(p);
        recalcBinBytes();
        coolAsync(p);
    }
    void clear() noexcept {
        detachGhostHook();
        stopCoolWorker();
        auto items=std::move(live);
        for(auto& p:items) p->destroy();
        bin.clear();binBytes=0;selected.reset();filter=-1;hidden.reset();
    }
    void trim(TrimLevel level,bool sync=false) {
        drainCoolResults();
        if(level==TrimLevel::Critical) {bin.clear();binBytes=0;}
        for(auto& p:live)
            if(p->image.frames.size()==1 || p->paused || !IsWindowVisible(p->hwnd)) {
                if(sync) p->cool();
                else coolAsync(p);
            }
        if(!sync) for(auto& p:bin) coolAsync(p);
        // The acrylic surfaces own the D3D devices and forward this to IDXGIDevice3::Trim.
        ui_d2d::TrimGraphicsMemory();
    }
    void power(PowerState state) {
        if(state==PowerState::Suspend || state==PowerState::Resume) {
            suspended=state==PowerState::Suspend;
            show(filter);
        }
    }
    Status menu(Item p,int page=1) {
        if(!p->hwnd || !IsWindowVisible(p->hwnd)) return Status::Failed;
        if(!p->bar) p->bar.emplace();
        if(!p->bar->open(*p,page,filter,colors,!bin.empty(),true,anyGhost())) {p->hideBar();return Status::Failed;}
        if(page || p->ghost) p->bar->armLeave(3500);
        return Status::Ok;
    }
    Status imageAction(Pin& p,int id) {
        drainCoolResults();
        ++p.imageEpoch;
        p.cooling=false;
        p.stopZoom();
        struct Rearm {
            Pin& pin;
            ~Rearm(){if(pin.hwnd) pin.scheduleCold(!IsWindowVisible(pin.hwnd));}
        } rearm{p};
        if(id==20) return p.image.copy(p.index,p.hwnd)?Status::Ok:Status::Failed;
        if(id==21) {
            wchar_t name[32768]=L"Pin";
            OPENFILENAMEW dialog{sizeof(dialog)};
            dialog.hwndOwner=p.hwnd;
            dialog.lpstrFile=name;
            dialog.nMaxFile=32768;
            dialog.lpstrFilter=L"PNG (*.png)\0*.png\0JPEG (*.jpg)\0*.jpg\0";
            dialog.lpstrDefExt=L"png";
            dialog.Flags=OFN_PATHMUSTEXIST|OFN_OVERWRITEPROMPT|OFN_NOCHANGEDIR|OFN_EXPLORER;
            if(!GetSaveFileNameW(&dialog)) return CommDlgExtendedError()?Status::Failed:Status::Ok;
            if(!p.hwnd) return Status::Busy;
            return p.image.save(p.index,name)?Status::Ok:Status::Failed;
        }
        if(id==22) {
            auto dir=dataFolder();
            if(dir.empty()) return Status::Failed;
            dir/=L"PinOcr";
            std::error_code ec;
            fs::create_directories(dir,ec);
            if(ec) return Status::Failed;
            GUID guid{};
            wchar_t idString[40]{};
            if(FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid,idString,40)) return Status::Failed;
            auto path=dir/(std::wstring(idString)+L".png");
            if(!p.image.save(p.index,path)) return Status::Failed;
            auto utf=path.u8string();
            auto result=bus.Dispatch(Summon{ToolId::Ocr,{reinterpret_cast<const char*>(utf.data()),utf.size()}});
            if(result!=Status::Ok) DeleteFileW(path.c_str());
            return result;
        }
        if(!p.image.transform(id==23?Transform::Rotate:id==24?Transform::MirrorX:Transform::MirrorY))
            return Status::Failed;
        if(id==23) {
            RECT r{};
            GetWindowRect(p.hwnd,&r);
            const LONG width=r.right-r.left,height=r.bottom-r.top;
            LONG nextLeft=r.left+(width-height)/2, nextTop=r.top+(height-width)/2;
            MONITORINFO mi{sizeof(mi)};
            if(GetMonitorInfoW(MonitorFromRect(&r,MONITOR_DEFAULTTONEAREST),&mi)) {
                const auto work=mi.rcWork;
                const LONG minVisW=std::min(height,32L), minVisH=std::min(width,32L);
                const LONG loX=height<=work.right-work.left?work.left:work.left-height+minVisW;
                const LONG hiX=height<=work.right-work.left?work.right-height:work.right-minVisW;
                const LONG loY=width<=work.bottom-work.top?work.top:work.top-width+minVisH;
                const LONG hiY=width<=work.bottom-work.top?work.bottom-width:work.bottom-minVisH;
                nextLeft=std::clamp(nextLeft,loX,std::max(loX,hiX));
                nextTop=std::clamp(nextTop,loY,std::max(loY,hiY));
            }
            if(!SetWindowPos(p.hwnd,HWND_TOPMOST,nextLeft,nextTop,height,width,
                             SWP_NOACTIVATE)) return Status::Failed;
        }
        return p.render(colors[p.group])?Status::Ok:Status::Failed;
    }
    Status action(Item p,int id) {
        if(id==29) {
            p->ghostProbePosted=false;
            return p->ghost?(ghost(*p,false)?Status::Ok:Status::Failed):Status::Ok;
        }
        if(!p->bar) return Status::Busy;
        if(id==7 || id==8) {
            p->opacity=std::clamp(p->opacity+(id==7?-10:10),10,100);
            paint(*p);
            p->bar->updateOpacity(p->opacity);
            return Status::Ok;
        }
        if(id==6 && p->bar->currentPage()) {p->hideBar();return Status::Ok;}
        if(id==6) return menu(p,1);
        if(id>=10 && id<=12) return menu(p,id-9);
        p->hideBar();
        if(id==30) return recoverAllGhosts();
        if(id>=20 && id<=25) return imageAction(*p,id);
        if(id==26 || id==27) return tile(id==26?int(p->group):-1);
        if(id==28) fold(p->group,true);
        if(id==1 && !ghost(*p,!p->ghost)) return Status::Failed;
        if(id==2) {p->paused=!p->paused;p->animate();p->scheduleCold();}
        if(id==3) close(p);
        if(id==4) {hidden.reset();show(-1);}
        if(id==5) return undo();
        if(id>=100 && id<=132) assign(*p,id-100);
        if(id>=200 && id<=232) {hidden.reset(id-200);show(id-200);}
        if(id>=301 && id<=332) recolor(p->group,id-300);
        return Status::Ok;
    }
    Status clipboard() {
        auto image=Image::clipboard();
        if(image.frames.empty()) {
            ui_d2d::ShowGlobalToastKey("toast.pin.empty_clipboard",{ui_d2d::ToastTone::Warning});
            return Status::Failed;
        }
        auto result=add(std::move(image));
        if(result==Status::Ok) ui_d2d::ShowGlobalToastKey("toast.pin.created");
        return result;
    }
    Status summon(const Summon& s) {
        auto arg=s.payload;
        auto item=current();
        if(arg=="save-session") return saveSession()?Status::Ok:Status::Failed;
        if(arg=="restore-session") return loadSession()?Status::Ok:Status::Failed;
        if(arg=="undo" || arg=="restore") return undo();
        if(arg=="recover-all") return recoverAllGhosts();
        if(arg=="all") {hidden.reset();show(-1);return Status::Ok;}
        if(s.tool==ToolId::PinGroups) {
            if(arg=="recover") return recoverAllGhosts();
            if(arg=="tile" || arg=="arrange") return tile(filter);
            if(arg=="tile all" || arg=="arrange all") return tile(-1);
            if(arg=="tile current" || arg=="arrange current") return item?tile(int(item->group)):Status::Failed;
            if(arg.empty() || arg=="show") {
                if(!item) return undo();
                if(!visible(*item)) {hidden.reset(item->group);show(-1);}
                return menu(item);
            }
            std::istringstream stream{std::string(arg)};
            std::string verb,extra;
            int id,colorIndex;
            if(!(stream>>verb>>id) || id<0 || id>32) return Status::InvalidArgument;
            if(verb=="color" && id && stream>>colorIndex && colorIndex>=1 && colorIndex<=32 && !(stream>>extra)) {
                recolor(id,colorIndex);
            } else if(verb=="assign" && item && !(stream>>extra)) assign(*item,id);
            else if(verb=="filter" && !(stream>>extra)) {hidden.reset(id);show(id);}
            else if((verb=="tile" || verb=="arrange") && !(stream>>extra)) return tile(id);
            else if((verb=="collapse" || verb=="expand" || verb=="toggle") && !(stream>>extra))
                fold(id,verb=="toggle"?!hidden[id]:verb=="collapse");
            else return Status::InvalidArgument;
            return Status::Ok;
        }
        if(arg.empty()) {
            POINT pt{};GetCursorPos(&pt);
            for(auto it=live.rbegin();it!=live.rend();++it) {
                RECT r{};
                if((*it)->ghost && IsWindowVisible((*it)->hwnd) && GetWindowRect((*it)->hwnd,&r) && PtInRect(&r,pt)) {
                    selected=*it;
                    return ghost(**it,false)?Status::Ok:Status::Failed;
                }
            }
            return clipboard();
        }
        if(arg=="clipboard") return clipboard();
        static constexpr std::string_view verbs[]={"copy","saveas","ocr","rotate","flipx","flipy"};
        for(int i=0;i<6;++i) if(arg==verbs[i]) return item?imageAction(*item,20+i):Status::Failed;
        if(arg=="cold") {trim(TrimLevel::Pressure,true);return Status::Ok;}
        if(arg=="close" || arg=="ghost" || arg=="recover" || arg=="pause" || arg=="play") {
            if(!item) return Status::Failed;
            if(arg=="close") close(item);
            else if(arg=="ghost" || arg=="recover") return ghost(*item,arg=="ghost")?Status::Ok:Status::Failed;
            else {item->paused=arg=="pause";item->animate();item->scheduleCold();}
            return Status::Ok;
        }
        struct Placement {
            int x{},y{},w{},h{};
            bool positioned{};
        };
        std::optional<Placement> place;
        if(arg.starts_with("place ")) {
            arg.remove_prefix(6);
            int values[5]{};
            for(int i=0;i<5;++i) {
                const auto space=arg.find(' ');
                if(space==arg.npos || space==0 || space>16) return Status::InvalidArgument;
                const auto* begin=arg.data();
                const auto* end=begin+space;
                auto [ptr,ec]=std::from_chars(begin,end,values[i]);
                if(ec!=std::errc{} || ptr!=end) return Status::InvalidArgument;
                arg.remove_prefix(space+1);
            }
            if(values[4]!=0 && values[4]!=1) return Status::InvalidArgument;
            place=Placement{values[0],values[1],values[2],values[3],values[4]!=0};
        } else if(arg.starts_with("file ")) {
            arg.remove_prefix(5);
        }
        if(arg.empty() || arg.size()>131072 || arg.find('\0')!=arg.npos) return Status::InvalidArgument;
        std::wstring raw(arg.size(),0);
        int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,arg.data(),int(arg.size()),raw.data(),int(raw.size()));
        if(n<3) return Status::InvalidArgument;
        raw.resize(n);
        const bool extended=raw.starts_with(L"\\\\?\\");
        if(extended) raw.erase(0,4);
        const auto normalized=fs::path(raw).lexically_normal();
        const auto drive=normalized.root_name().native();
        if(!normalized.is_absolute() || drive.size()!=2 || drive[1]!=L':' ||
           !((drive[0]>=L'A' && drive[0]<=L'Z') || (drive[0]>=L'a' && drive[0]<=L'z')) ||
           raw.find(L':',2)!=raw.npos || GetDriveTypeW(normalized.root_path().c_str())==DRIVE_REMOTE)
            return Status::InvalidArgument;
        const bool needPrefix=extended || normalized.native().size()>=248;
        const auto status=add(Image::load(needPrefix ? fs::path(L"\\\\?\\"+normalized.native()) : normalized));
        if(status==Status::Ok && place && place->w>0 && place->h>0 &&
           int64_t(place->w)*place->h<=16LL*1024*1024) {
            if(auto p=selected.lock(); p && p->hwnd) {
                int x=place->x, y=place->y;
                bool ready=true;
                if(!place->positioned) {
                    RECT r{};
                    ready=GetWindowRect(p->hwnd,&r)!=FALSE;
                    if(ready) {
                        x=static_cast<int>((r.left+r.right-place->w)/2);
                        y=static_cast<int>((r.top+r.bottom-place->h)/2);
                    }
                }
                if(ready) SetWindowPos(p->hwnd,HWND_TOPMOST,x,y,place->w,place->h,SWP_NOACTIVATE);
            }
        }
        return status;
    }
};

LRESULT CALLBACK Pin::procedure(HWND w,UINT msg,WPARAM wp,LPARAM lp) noexcept {
    auto p=reinterpret_cast<Pin*>(GetWindowLongPtrW(w,GWLP_USERDATA));
    if(msg==WM_NCCREATE) {
        p=static_cast<Pin*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        p->hwnd=w;
        SetWindowLongPtrW(w,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(p));
    }
    if(p) try {
        auto keep=p->shared_from_this();
        return p->handle(w,msg,wp,lp);
    } catch(...) {ui_d2d::ShowGlobalToastKey("common.failed",{ui_d2d::ToastTone::Error});return 0;}
    return DefWindowProcW(w,msg,wp,lp);
}
LRESULT Pin::handle(HWND w,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_NCCALCSIZE:return 0;
    case WM_NCHITTEST: {
        if(ghost) return HTTRANSPARENT;
        RECT r{}; GetWindowRect(w,&r);
        return hit(r,{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)},std::max(5,MulDiv(7,GetDpiForWindow(w),96)));
    }
    case WM_MOUSEACTIVATE:return MA_NOACTIVATE;
    case WM_NCMOUSEMOVE: {
        if(ghost || (GetCapture()==w)) break;
        if(spawnCursor) {
            POINT pt{};
            if(GetCursorPos(&pt) && pt.x==spawnCursor->x && pt.y==spawnCursor->y) break;
            spawnCursor.reset();
        }
        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE|TME_NONCLIENT,w,0};
        TrackMouseEvent(&track);
        if(bar && !bar->visible()) hideBar();
        if(!bar && owner.menu(shared_from_this(),0)!=Status::Ok) ui_d2d::ShowGlobalToast(L"无法打开贴图工具");
        if(bar) bar->cancelLeave();
        break;
    }
    case WM_NCMOUSELEAVE:
        if(bar) bar->armLeave(280);
        break;
    case WM_MOVE:case WM_ENTERSIZEMOVE:hideBar();break;
    case pinAction:
        owner.activate(shared_from_this());
        if(owner.action(shared_from_this(),int(wp))!=Status::Ok) ui_d2d::ShowGlobalToastKey("common.failed");
        return 0;
    case WM_NCLBUTTONDOWN:
        hideBar();
        owner.activate(shared_from_this());
        stopZoom();
        break;
    case WM_MOVING:
        owner.snap(w,*reinterpret_cast<RECT*>(lp));return TRUE;
    case WM_SIZING:
        resize(*reinterpret_cast<RECT*>(lp),UINT(wp),double(image.w)/image.h,GetDpiForWindow(w));return TRUE;
    case WM_DPICHANGED:
        if(IsWindowVisible(w)) {
            if(group) owner.paint(*this);
            if(bar && bar->visible()) owner.reopenBar(shared_from_this());
        }
        return 0;
    case WM_SHOWWINDOW:
        if(!wp) {hideBar();stopAnimation();}
        break;
    case WM_SIZE:
        if(wp==SIZE_MINIMIZED) stopAnimation();
        else if(IsWindowVisible(w)) {
            owner.paint(*this);
            if(restoring) animate();
        }
        restoring=wp==SIZE_MINIMIZED;
        return 0;
    case WM_MOUSEWHEEL:
        hideBar();
        owner.activate(shared_from_this());
        if(GET_KEYSTATE_WPARAM(wp)&MK_CONTROL) {
            opacity=std::clamp(opacity+MulDiv(GET_WHEEL_DELTA_WPARAM(wp),10,WHEEL_DELTA),10,100);
            owner.paint(*this);
            const bool zh=ui_d2d::CurrentAppearance().language.starts_with("zh");
            ui_d2d::GlobalToastHud().Show((zh?L"不透明度 ":L"Opacity ")+std::to_wstring(opacity)+L"%");
            return 0;
        }
        zoom(GET_WHEEL_DELTA_WPARAM(wp),{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)});return 0;
    case zoomTick:step();return 0;
    case WM_NCRBUTTONUP:case WM_CONTEXTMENU:
        owner.activate(shared_from_this());
        if(owner.menu(shared_from_this())!=Status::Ok) ui_d2d::ShowGlobalToastKey("common.failed",{ui_d2d::ToastTone::Error});
        return 0;
    case WM_CLOSE:case WM_NCLBUTTONDBLCLK:owner.close(shared_from_this());return 0;
    case frameDue:
        if(tick(wp)) owner.paint(*this);
        return 0;
    case leaveDue:
        if(bar && bar->due(wp)) {
            bar->cancelLeave();
            POINT point{};
            RECT r{};
            if(bar && (!GetCursorPos(&point) || (!bar->contains(point) &&
                (ghost || !GetWindowRect(w,&r) || !PtInRect(&r,point))))) hideBar();
        }
        return 0;
    case coldDue:
        if(takeCold(wp)) owner.coolAsync(shared_from_this());
        return 0;
    case coldDone:
        owner.drainCoolResults();
        return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(w,GWLP_USERDATA,0);
        cancelCold();
        layer.reset();
        ++imageEpoch;
        cooling=false;
        hideBar();
        stopAnimation();
        stopZoom();
        hwnd=nullptr;
        owner.detached(this);
        break;
    }
    return DefWindowProcW(w,msg,wp,lp);
}

class Module final: public IToolModule {
    std::shared_ptr<Board> board;
    bool primary;
public:
    Module(std::shared_ptr<Board> b,bool main):board(std::move(b)),primary(main){}
    Status OnSummon(const Summon& s) noexcept override {
        try {return board->summon(s);} catch(...) {return Status::Failed;}
    }
    void OnUnhook() noexcept override {board->unhook();}
    void OnDismiss() noexcept override {if(primary) board->dismiss();}
    void OnTrimMemory(TrimLevel l) noexcept override {
        try {if(primary) board->trim(l);} catch(...) {}
    }
    void OnPowerStateChange(PowerState s) noexcept override {
        try {if(primary) board->power(s);} catch(...) {}
    }
};
}
Status Register(CommandBus& bus) noexcept {
    try {
        auto board=std::make_shared<Board>(bus);
        auto pin=std::make_unique<Module>(board,true);
        auto groups=std::make_unique<Module>(board,false);
        auto status=bus.Register(ToolId::Pin,std::move(pin));
        if(status!=Status::Ok) return status;
        status=bus.Register(ToolId::PinGroups,std::move(groups));
        if(status!=Status::Ok) (void)bus.Unregister(ToolId::Pin);
        else try {board->loadSession();} catch(...) {}
        return status;
    } catch(...) {return Status::Failed;}
}
}

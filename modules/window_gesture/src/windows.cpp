// Purpose: Enumerate switchable windows, place and verify layouts, draw selection feedback
// Entry: src/windows.cpp
// Layer: L4 window_gesture
// Thread: UI-Thread
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#include "layout.h"
#include "gesture_i18n.h"
#include <cmath>
#include <cwchar>
#include <dwmapi.h>
#include <algorithm>
#include <fstream>
#include <atomic>
#include <utility>

namespace coop::window_gesture {
bool Target::valid() const noexcept {
    DWORD owner{};
    wchar_t name[256]{};
    return hwnd && pid && GetWindowThreadProcessId(hwnd,&owner) && owner==pid &&
        GetClassNameW(hwnd,name,256)>0 && cls==name;
}
Target inspect(HWND w) {
    Target t;
    if(!w) return t;
    t.hwnd=w;
    GetWindowThreadProcessId(w,&t.pid);
    wchar_t buf[2048]{};
    if(GetClassNameW(w,buf,256)) t.cls=buf;
    if(GetWindowTextW(w,buf,2048)) t.title=buf;
    if(HANDLE h=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,t.pid)) {
        DWORD count=2048;
        BOOL ok=QueryFullProcessImageNameW(h,0,buf,&count);
        CloseHandle(h);
        if(ok) t.image=buf;
    }
    return t;
}
static std::vector<Target> enumerateCandidates(std::span<const Slot> waiting) {
    struct Search {
        std::span<const Slot> waiting;
        std::vector<Target> result;
    } search{waiting,{}};
    EnumWindows([](HWND w,LPARAM lp)->BOOL {
        try {
            auto& query=*reinterpret_cast<Search*>(lp);
            auto& out=query.result;
            if(!IsWindowVisible(w) || w==GetShellWindow()) return TRUE;
            if(!query.waiting.empty()) {
                DWORD pid{};
                if(!GetWindowThreadProcessId(w,&pid) ||
                   std::ranges::none_of(query.waiting,[pid](const Slot& s){return s.launched==pid;}))
                    return TRUE;
            }
            auto ex=GetWindowLongPtrW(w,GWL_EXSTYLE);
            if((ex&WS_EX_NOACTIVATE) || (!(ex&WS_EX_APPWINDOW) &&
                ((ex&WS_EX_TOOLWINDOW) || GetWindow(w,GW_OWNER)))) return TRUE;
            DWORD cloak{};
            if(SUCCEEDED(DwmGetWindowAttribute(w,DWMWA_CLOAKED,&cloak,sizeof(cloak))) && cloak) return TRUE;
            auto t=inspect(w);
            // Keep ApplicationFrameWindow as activation target, never its CoreWindow child.
            if(t.valid() && !t.title.empty() && t.cls!=L"Progman" && t.cls!=L"WorkerW" &&
               t.cls!=L"Shell_TrayWnd" && !nativeSwitcher(t.cls) && t.cls!=L"#32768" && (t.cls!=L"Windows.UI.Core.CoreWindow" || (ex&WS_EX_APPWINDOW)) &&
               !t.cls.starts_with(L"CoopTools.")) out.push_back(std::move(t));
            return out.size()<256;
        } catch(...) {return FALSE;}
    },reinterpret_cast<LPARAM>(&search));
    return std::move(search.result);
}
std::vector<Target> candidates() {
    return enumerateCandidates({});
}
RECT workArea(HMONITOR monitor) noexcept {
    MONITORINFO info{sizeof(info)};
    if(!GetMonitorInfoW(monitor,&info)) return {};
    return info.rcWork;
}
void Overlay::setLayout(int index) noexcept {
    layout=((index%4)+4)%4;
    columns=layout==1?3:2;
    rows=layout==3?2:1;
    wide=layout==2;
    anchor=-1;
    preview={};
}
RECT zone(RECT work,int columns,int rows,int index,bool wide) noexcept {
    if(columns<1 || columns>8 || rows<1 || rows>8 || index<0 || index>=columns*rows ||
        IsRectEmpty(&work)) return {};
    int x=index%columns,y=index/columns;
    auto width=work.right-work.left,height=work.bottom-work.top;
    if(wide && columns==2 && rows==1) {
        LONG split=work.left+width*2/3;
        return {x?split:work.left,work.top,x?work.right:split,work.bottom};
    }
    return {work.left+width*x/columns,work.top+height*y/rows,
            work.left+width*(x+1)/columns,work.top+height*(y+1)/rows};
}
RECT snapSelection(RECT bounds,int columns,int rows,POINT p,bool ctrl,int& anchor,int radius,bool wide) noexcept {
    RECT result{};
    if(!ctrl) anchor=-1;
    if(columns<1 || columns>8 || rows<1 || rows>8 || !PtInRect(&bounds,p)) return {};
    for(int i=0;i<columns*rows;++i) {
        RECT cell=zone(bounds,columns,rows,i,wide);
        if(PtInRect(&cell,p)) {
            if(ctrl && anchor<0) anchor=i;
            UnionRect(&result,&result,&cell);
        } else if(!ctrl) {
            RECT hit=cell;
            InflateRect(&hit,radius,radius);
            if(PtInRect(&hit,p)) UnionRect(&result,&result,&cell);
        }
    }
    if(ctrl && anchor>=0) {
        RECT start=zone(bounds,columns,rows,anchor,wide);
        UnionRect(&result,&result,&start);
    }
    return result;
}
bool correct(RECT r,int show,RECT a,int current,bool dragging) noexcept {
    if(dragging) return false;
    if(show!=current) return true;
    return show==SW_SHOWNORMAL && (std::abs(double(r.left)-a.left)>8 || std::abs(double(r.top)-a.top)>8 ||
        std::abs(double(r.right)-a.right)>8 || std::abs(double(r.bottom)-a.bottom)>8);
}
int showState(HWND w) noexcept {
    return IsIconic(w)?SW_SHOWMINIMIZED:IsZoomed(w)?SW_SHOWMAXIMIZED:SW_SHOWNORMAL;
}
bool place(const Target& target,RECT r,int show,bool snap) {
    auto w=target.hwnd;
    if(!target.valid() || IsRectEmpty(&r)) return false;
    RECT outer{}, frame{};
    if(snap && GetWindowRect(w,&outer) &&
       SUCCEEDED(DwmGetWindowAttribute(w,DWMWA_EXTENDED_FRAME_BOUNDS,&frame,sizeof(frame))) &&
       !IsRectEmpty(&frame) && !IsIconic(w)) {
        r.left-=std::clamp(frame.left-outer.left,0L,64L);
        r.top-=std::clamp(frame.top-outer.top,0L,64L);
        r.right+=std::clamp(outer.right-frame.right,0L,64L);
        r.bottom+=std::clamp(outer.bottom-frame.bottom,0L,64L);
    }
    if(IsIconic(w) || IsZoomed(w)) ShowWindowAsync(w,SW_RESTORE);
    if(!SetWindowPos(w,nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,
        SWP_NOACTIVATE|SWP_NOZORDER|SWP_NOOWNERZORDER|SWP_ASYNCWINDOWPOS)) return false;
    return show==SW_SHOWNORMAL || ShowWindowAsync(w,show)!=FALSE;
}

namespace {
using Path=std::filesystem::path;
struct Record {
    RECT rect{},work{};
    int show{};
    wchar_t image[1024]{},cls[256]{};
    unsigned long long titleHash{};
};
unsigned long long titleId(std::wstring_view title) {
    unsigned long long hash=14695981039346656037ull;
    for(wchar_t c:title) hash=(hash^c)*1099511628211ull;
    return hash;
}
bool sane(RECT r) {
    return r.left>=-100000 && r.top>=-100000 && r.right<=100000 && r.bottom<=100000 &&
           r.right>r.left && r.bottom>r.top;
}
RECT adapt(RECT r,RECT old,RECT now) {
    LONG w=now.right-now.left,h=now.bottom-now.top;
    auto sx=[&](LONG x){return MulDiv(x,w,old.right-old.left);};
    auto sy=[&](LONG y){return MulDiv(y,h,old.bottom-old.top);};
    LONG width=std::clamp<LONG>(sx(r.right-r.left),1,w),height=std::clamp<LONG>(sy(r.bottom-r.top),1,h);
    LONG left=std::clamp(now.left+sx(r.left-old.left),now.left,now.right-width);
    LONG top=std::clamp(now.top+sy(r.top-old.top),now.top,now.bottom-height);
    return {left,top,left+width,top+height};
}
}
bool Workspace::save(const Path& path,const std::vector<Target>& windows) {
    std::vector<Record> data;
    for(auto& t:windows) {
        if(!t.valid() || t.image.empty() || t.image.size()>=1024 || data.size()>=256) continue;
        Record r{};
        r.work=workArea(MonitorFromWindow(t.hwnd,MONITOR_DEFAULTTONEAREST));
        r.show=showState(t.hwnd);
        if(r.show==SW_SHOWNORMAL) {
            if(!GetWindowRect(t.hwnd,&r.rect)) continue;
        } else {
            WINDOWPLACEMENT wp{sizeof(wp)};
            MONITORINFO mi{sizeof(mi)};
            if(!GetWindowPlacement(t.hwnd,&wp) ||
                !GetMonitorInfoW(MonitorFromWindow(t.hwnd,MONITOR_DEFAULTTONEAREST),&mi)) continue;
            r.rect=wp.rcNormalPosition;
            OffsetRect(&r.rect,r.work.left-mi.rcMonitor.left,r.work.top-mi.rcMonitor.top);
        }
        if(!sane(r.work) || !sane(r.rect)) continue;
        wcscpy_s(r.image,t.image.c_str());
        wcscpy_s(r.cls,t.cls.c_str());
        r.titleHash=titleId(t.title);
        data.push_back(r);
    }
    if(data.empty()) return false;
    std::filesystem::create_directories(path.parent_path());
    const DWORD size=static_cast<DWORD>(data.size());
    static std::atomic<unsigned long> sequence{};
    auto temp = path;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64())
          + L"." + std::to_wstring(++sequence) + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    auto writeAll = [file](const void* source, size_t bytes) noexcept {
        auto cursor = static_cast<const char*>(source);
        while (bytes) {
            DWORD written{};
            const auto chunk = static_cast<DWORD>((std::min)(bytes, size_t{1 << 20}));
            if (!WriteFile(file, cursor, chunk, &written, nullptr) || !written) return false;
            bytes -= written;
            cursor += written;
        }
        return true;
    };
    const bool saved = writeAll("CWS1",4) && writeAll(&size,sizeof(size)) &&
                       writeAll(data.data(),sizeof(Record)*size) && FlushFileBuffers(file);
    const bool closed = CloseHandle(file) != FALSE;
    if (saved && closed && MoveFileExW(temp.c_str(), path.c_str(),
                                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temp.c_str());
    return false;
}
namespace {
DWORD launchLocal(const std::wstring& image,foundation::UniqueHandle& process) {
    // Opt-in only. No shell, parameters, remote paths or device names.
    if(image.size()<7 || image[1]!=L':' || image[2]!=L'\\' ||
       image.find_first_of(L"\":/",2)!=image.npos || _wcsicmp(image.c_str()+image.size()-4,L".exe")) return 0;
    auto root=image.substr(0,3);
    if(GetDriveTypeW(root.c_str())!=DRIVE_FIXED) return 0;
    auto path=Path(image);
    if(path.lexically_normal()!=path || !std::filesystem::is_regular_file(path)) return 0;
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if(!CreateProcessW(image.c_str(),nullptr,nullptr,nullptr,FALSE,0,nullptr,nullptr,&si,&pi)) return 0;
    CloseHandle(pi.hThread);
    process.reset(pi.hProcess);
    return pi.dwProcessId;
}
// A WinEvent may arrive while placement or verification is inside a Win32 call.
// Mark slots in that local batch without invalidating the caller's iterators.
struct ActiveBatch {
    Workspace& ws;
    std::vector<Slot>& batch;
    ActiveBatch(Workspace& owner,std::vector<Slot>& slots):ws(owner),batch(slots) {ws.active=&batch;}
    ~ActiveBatch() {if(ws.active==&batch) ws.active=nullptr;}
};
bool creationTime(HANDLE process,FILETIME& created) noexcept {
    FILETIME exited{},kernel{},user{};
    return GetProcessTimes(process,&created,&exited,&kernel,&user)!=FALSE;
}
bool sameProcess(const Slot& s) noexcept {
    if(!s.created.dwLowDateTime && !s.created.dwHighDateTime) return true;
    foundation::UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,s.target.pid));
    FILETIME created{};
    return process && creationTime(process.get(),created) && CompareFileTime(&created,&s.created)==0;
}
}
bool Workspace::abandon(HWND w,bool moving) noexcept {
    DWORD pid{};
    wchar_t cls[256]{};
    if(moving && GetWindowThreadProcessId(w,&pid)) GetClassNameW(w,cls,256);
    auto matches=[&](const Slot& s) {
        return s.target.hwnd==w || (pid && s.launched==pid && s.target.cls==cls);
    };
    if(active) {
        for(auto& s:*active) if(matches(s)) s.checksLeft=0;
        return false;
    }
    return std::erase_if(pending,matches)>0 && pending.empty();
}
bool Workspace::restore(const Path& path,const std::vector<Target>& windows,bool launchMissing) {
    cancel();
    const auto request=generation;
    std::ifstream f(path,std::ios::binary);
    char magic[4]{};
    DWORD count{};
    if(!f.read(magic,4).read(reinterpret_cast<char*>(&count),4) || memcmp(magic,"CWS1",4) ||
       !count || count>256) return false;
    std::vector<Record> data(count);
    if(!f.read(reinterpret_cast<char*>(data.data()),sizeof(Record)*count) || f.peek()!=EOF) return false;
    std::vector<Slot> plan;
    for(auto& r:data) {
        if(!sane(r.rect) || !sane(r.work) || !r.image[0] || r.image[1023] || !r.cls[0] || r.cls[255] ||
            (r.show!=SW_SHOWNORMAL && r.show!=SW_SHOWMAXIMIZED && r.show!=SW_SHOWMINIMIZED)) return false;
        const Target* match=nullptr;
        size_t matches=0;
        for(auto& t:windows) {
            if(t.image!=r.image || t.cls!=r.cls || !t.valid() ||
                std::ranges::any_of(plan,[&](auto& a){return a.target.hwnd==t.hwnd;})) continue;
            match=&t;
            ++matches;
            if(titleId(t.title)==r.titleHash) {matches=1; break;}
        }
        if(matches!=1 && !(launchMissing && !matches)) continue;
        RECT work=workArea(MonitorFromRect(&r.work,MONITOR_DEFAULTTONEAREST));
        if(!sane(work)) continue;
        Target missing{};
        if(!match) {missing.image=r.image; missing.cls=r.cls;}
        plan.push_back({match?*match:missing,adapt(r.rect,r.work,work),work,r.show});
    }
    bool ok=plan.size()==data.size();
    if(request!=generation) return false;
    ActiveBatch current(*this,plan);
    // All records have been validated before any launch or placement.
    for(auto& slot:plan) {
        if(request!=generation) return false;
        if(!slot.checksLeft) continue;
        if(slot.target.hwnd) {
            if(!place(slot.target,slot.rect,slot.show)) ok=false;
        } else {
            slot.launched=launchLocal(slot.target.image,slot.process);
            if(!slot.launched) {
                slot.checksLeft=0;
                ok=false;
            } else slot.deadline=GetTickCount64()+15000;
        }
    }
    if(request!=generation) return false;
    std::erase_if(plan,[](const Slot& s){return !s.checksLeft;});
    pending=std::move(plan);
    return ok;
}

namespace {
struct GdiDcGuard {
    HWND w{nullptr}; HDC dc{nullptr};
    explicit GdiDcGuard(HWND hwnd) noexcept : w(hwnd), dc(GetDC(hwnd)) {}
    ~GdiDcGuard() { if (dc) ReleaseDC(w, dc); }
};
struct MemDcGuard {
    HDC dc{nullptr};
    explicit MemDcGuard(HDC src) noexcept : dc(CreateCompatibleDC(src)) {}
    ~MemDcGuard() { if (dc) DeleteDC(dc); }
};
struct BmpGuard {
    HBITMAP bmp{nullptr};
    explicit BmpGuard(HBITMAP b) noexcept : bmp(b) {}
    ~BmpGuard() { if (bmp) DeleteObject(bmp); }
};

UINT monitorDpi(HMONITOR mon, HWND fallback) noexcept {
    using Fn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static const auto fn = []() noexcept -> Fn {
        HMODULE mod = GetModuleHandleW(L"shcore.dll");
        if (!mod) mod = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return mod ? reinterpret_cast<Fn>(GetProcAddress(mod, "GetDpiForMonitor")) : nullptr;
    }();
    UINT dx = 0, dy = 0;
    if (mon && fn && SUCCEEDED(fn(mon, 0, &dx, &dy)) && dx > 0) return dx;
    const UINT wdpi = fallback ? GetDpiForWindow(fallback) : 0;
    return wdpi ? wdpi : 96u;
}

HICON appIcon(HWND hwnd) noexcept {
    for(WPARAM kind:{WPARAM(ICON_BIG),WPARAM(ICON_SMALL2),WPARAM(ICON_SMALL)}) {
        DWORD_PTR handle{};
        if(!SendMessageTimeoutW(hwnd,WM_GETICON,kind,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,8,&handle)) break;
        if(handle) return reinterpret_cast<HICON>(handle);
    }
    auto result=reinterpret_cast<HICON>(GetClassLongPtrW(hwnd,GCLP_HICON));
    return result?result:LoadIconW(nullptr,IDI_APPLICATION);
}
LRESULT CALLBACK panelProc(HWND w,UINT msg,WPARAM wp,LPARAM lp) noexcept {
    if(msg==WM_NCCREATE) SetWindowLongPtrW(w,GWLP_USERDATA,
        reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto overlay=reinterpret_cast<Overlay*>(GetWindowLongPtrW(w,GWLP_USERDATA));
    if(msg==Overlay::kMsgAppearance && overlay) {
        overlay->syncAppearance();
        return 0;
    }
    if(msg==WM_ERASEBKGND) return 1;
    if(msg==WM_PAINT) {
        PAINTSTRUCT ps{};
        auto dc=BeginPaint(w,&ps);
        RECT r{};
        GetClientRect(w,&r);
        if(overlay) overlay->draw(dc,r);
        EndPaint(w,&ps);
        return 0;
    }
    if(overlay && !overlay->list.empty()) {
        if(msg==WM_NCHITTEST) return HTCLIENT;
        if(msg==WM_MOUSEMOVE || msg==WM_LBUTTONUP) {
            POINT pt{static_cast<short>(LOWORD(lp)),static_cast<short>(HIWORD(lp))};
            if(msg==WM_LBUTTONUP) overlay->hoverBlocked=false;
            if(overlay->hoverBlocked) {
                POINT cursor{};
                if(!GetCursorPos(&cursor) || (std::abs(cursor.x-overlay->hoverOrigin.x)<4 &&
                    std::abs(cursor.y-overlay->hoverOrigin.y)<4)) return 0;
                overlay->hoverBlocked=false;
            }
            overlay->hover(pt);
            if(msg==WM_LBUTTONUP) {
                try {overlay->accept();} catch(...) {overlay->cancel();}
            }
            return 0;
        }
    }
    if(msg==WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(w,msg,wp,lp);
}
void tile(HDC dc,RECT r,COLORREF color,int radius) {
    auto brush=CreateSolidBrush(color);
    auto prev=SelectObject(dc,brush);
    auto pen=SelectObject(dc,GetStockObject(NULL_PEN));
    RoundRect(dc,r.left,r.top,r.right,r.bottom,radius,radius);
    SelectObject(dc,pen);
    SelectObject(dc,prev);
    DeleteObject(brush);
}
GestureKey gestureLabel(DWORD path,bool media,bool script) noexcept {
    if(script) return GestureKey::Script;
    if(media) {
        switch(path) {
        case code("L"): return GestureKey::PrevTrack;
        case code("R"): return GestureKey::NextTrack;
        case code("U"): return GestureKey::Play;
        case code("D"): return GestureKey::Mute;
        default: return GestureKey::Unknown;
        }
    }
    switch(path) {
    case code("L"): return GestureKey::Back;
    case code("R"): return GestureKey::Forward;
    case code("U"): return GestureKey::Maximize;
    case code("D"): return GestureKey::Minimize;
    case code("DR"): return GestureKey::CloseTab;
    case code("RD"): return GestureKey::RestoreTab;
    case code("DL"): return GestureKey::Close;
    case code("URD"): return GestureKey::Pin;
    case code("ULD"): return GestureKey::Opacity;
    case code("UR"): return GestureKey::Next;
    case code("UL"): return GestureKey::Previous;
    case code("LUR"): return GestureKey::Reload;
    case code("UD"): return GestureKey::NewTab;
    case code("LD"): return GestureKey::Desktop;
    case code("RU"): return GestureKey::Tasks;
    case code("DRD"): return GestureKey::Snip;
    case code("LRD"): return GestureKey::Translate;
    case code("LU"): return GestureKey::Cut;
    case code("RL"): return GestureKey::All;
    case code("LR"): return GestureKey::Undo;
    case code("UDU"): return GestureKey::Refresh;
    case code("DUD"): return GestureKey::Manager;
    default: return GestureKey::Unknown;
    }
}
RECT labelBounds(const std::vector<POINT>& points,RECT area,LONG w,LONG h,LONG gap) noexcept {
    if(w>area.right-area.left || h>area.bottom-area.top) return {};
    auto end=points.back();
    for(LONG dy:{gap,-gap-h,2*gap+h,-2*gap-2*h,area.top-end.y,area.bottom-h-end.y}) {
        for(LONG dx:{gap,-gap-w,-w/2,area.left-end.x,area.right-w-end.x}) {
            LONG x=std::clamp(end.x+dx,area.left,area.right-w);
            LONG y=std::clamp(end.y+dy,area.top,area.bottom-h);
            RECT box{x,y,x+w,y+h};
            bool clear=true;
            for(size_t i=1;i<points.size();++i) {
                POINT a=points[i-1],b=points[i];
                RECT segment{std::min(a.x,b.x)-5,std::min(a.y,b.y)-5,
                             std::max(a.x,b.x)+5,std::max(a.y,b.y)+5}, overlap{};
                if(IntersectRect(&overlap,&segment,&box)) { clear=false; break; }
            }
            if(clear) return box;
        }
    }
    return {};
}
std::wstring strokeText(DWORD path) {
    std::wstring out;
    constexpr wchar_t dirs[] = L" →↘↓↙←↖↑↗";
    DWORD rev = 0, count = 0;
    for (DWORD p = path; p && count < 8; p >>= 4, ++count) rev = (rev << 4) | (p & 15u);
    for (DWORD i = 0; i < count; ++i, rev >>= 4) {
        const DWORD d = rev & 15u;
        if (d >= 1 && d <= 8) out.push_back(dirs[d]);
    }
    return out;
}
}
Overlay::~Overlay() {
    if(trailBitmap) DeleteObject(trailBitmap);
    trailEnd();
    appearanceSub.Reset();
    releaseThumbnail();
    if(panel) DestroyWindow(panel);
    if(trailPanel) DestroyWindow(trailPanel);
    noiseBrush.Reset();
    dcTarget.Reset();
    iconCache.Reset();
    dwriteFactory.Reset();
    d2dFactory.Reset();
}
bool Overlay::ensureFactories() noexcept {
    if (!d2dFactory && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory.GetAddressOf())))
        return false;
    if (!dwriteFactory && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwriteFactory.GetAddressOf()))))
        return false;
    if (!iconCache.IsInitialized() && FAILED(iconCache.Initialize(d2dFactory.Get())))
        return false;
    return true;
}
void Overlay::syncAppearance() noexcept {
    const auto app = ui_d2d::CurrentAppearance();
    accent = app.accent;
    mode = app.mode;
    hasExplicitTheme = false;
    if (panel) {
        if (moving) drawSnapLayered(work);
        else InvalidateRect(panel, nullptr, FALSE);
    }
    if (trailActive) renderTrail();
}
void Overlay::releaseThumbnail() noexcept {
    if(thumbnail) DwmUnregisterThumbnail(std::exchange(thumbnail,nullptr));
}
void Overlay::updateThumbnail(RECT r) {
    releaseThumbnail();
    if(!previewWidth || list.empty() || !list[selected].valid()) return;
    if(FAILED(DwmRegisterThumbnail(panel,list[selected].hwnd,&thumbnail))) return;
    SIZE source{};
    if(FAILED(DwmQueryThumbnailSourceSize(thumbnail,&source)) || source.cx<=0 || source.cy<=0) {
        releaseThumbnail();
        return;
    }
    LONG width=r.right-r.left,height=r.bottom-r.top;
    double scale=std::min(double(previewWidth-28)/source.cx,double(height-32)/source.cy);
    LONG w=static_cast<LONG>(source.cx*scale),h=static_cast<LONG>(source.cy*scale);
    LONG x=width-(previewWidth+w)/2,y=(height-h)/2;
    DWM_THUMBNAIL_PROPERTIES properties{};
    properties.dwFlags=DWM_TNP_RECTDESTINATION|DWM_TNP_VISIBLE|DWM_TNP_OPACITY;
    properties.rcDestination={x,y,x+w,y+h};
    properties.fVisible=TRUE;
    properties.opacity=255;
    if(FAILED(DwmUpdateThumbnailProperties(thumbnail,&properties))) releaseThumbnail();
}
void Overlay::hide() noexcept {
    releaseThumbnail();
    if(panel) ShowWindow(panel,SW_HIDE);
    visible=false;
    preview={};
    anchor=-1;
}
void Overlay::cancel() noexcept {
    list.clear();
    selected=0;
    moving=nullptr;
    topLatch=false;
    current=nullptr;
    hide();
}
static bool renderSnapLayered(Overlay& self, RECT workAreaRc) noexcept;

bool Overlay::present(RECT r,bool snap) {
    if(panel && (bool(GetWindowLongPtrW(panel,GWL_EXSTYLE)&WS_EX_LAYERED)!=snap)) {
        appearanceSub.Reset();
        releaseThumbnail();
        DestroyWindow(panel);
        panel=nullptr;
        visible=false;
    }
    if (!hasExplicitTheme) {
        const auto app = ui_d2d::CurrentAppearance();
        accent = app.accent;
        mode = app.mode;
    }
    if(!panel) {
        WNDCLASSW wc{};
        wc.lpfnWndProc=panelProc;
        wc.lpszClassName=L"CoopTools.Gesture.Panel";
        wc.hInstance=GetModuleHandleW(nullptr);
        if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
        panel=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST|(snap?WS_EX_LAYERED|WS_EX_TRANSPARENT:0),
            wc.lpszClassName,L"",WS_POPUP,0,0,0,0,nullptr,nullptr,wc.hInstance,this);
        if(!panel) return false;
        appearanceSub = ui_d2d::SubscribeAppearanceWindow(panel, kMsgAppearance);
    }
    if (snap) {
        // Position while hidden to pick up target monitor DPI, submit layered pixels first, then show.
        if (!visible) {
            if (!SetWindowPos(panel,HWND_TOPMOST,r.left,r.top,r.right-r.left,r.bottom-r.top,
                              SWP_NOACTIVATE|SWP_NOREDRAW)) {
                hide();
                return false;
            }
        }
        if (!renderSnapLayered(*this, r)) {
            hide();
            return false;
        }
        if (!visible) ShowWindow(panel, SW_SHOWNOACTIVATE);
        visible = true;
        return true;
    }
    const auto& tokens = ui_d2d::GetThemeTokens(accent, mode, ui_d2d::QuerySystemDarkMode());
    ui_d2d::AcrylicWindowOptions opts{};
    opts.mode = tokens.mode;
    opts.backdrop = ui_d2d::BackdropMode::Auto;
    opts.corners = ui_d2d::WindowCornerStyle::Round;
    opts.enableLayeredFallback = false;
    (void)ui_d2d::ApplyWindowAcrylic(panel, opts);
    const bool wasVisible = visible;
    if (!wasVisible) {
        BOOL cloak = TRUE;
        (void)DwmSetWindowAttribute(panel, DWMWA_CLOAK, &cloak, sizeof(cloak));
    }
    const bool placed = SetWindowPos(panel,HWND_TOPMOST,r.left,r.top,r.right-r.left,r.bottom-r.top,
                                     SWP_NOACTIVATE|SWP_SHOWWINDOW)!=FALSE;
    if (!placed) {
        if (!wasVisible) {
            BOOL cloak = FALSE;
            (void)DwmSetWindowAttribute(panel, DWMWA_CLOAK, &cloak, sizeof(cloak));
        }
        hide();
        return false;
    }
    visible = true;
    updateThumbnail(r);
    RedrawWindow(panel, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_FRAME);
    if (!wasVisible) {
        BOOL cloak = FALSE;
        (void)DwmSetWindowAttribute(panel, DWMWA_CLOAK, &cloak, sizeof(cloak));
    }
    return true;
}
bool Overlay::theme(std::string_view value) noexcept {
    auto space=value.find(' ');
    auto palette=value.substr(0,space);
    if(space==value.npos || (palette!="clay" && palette!="blue")) return false;
    auto variant=value.substr(space+1);
    if(variant!="system" && variant!="light" && variant!="dark") return false;
    accent=palette=="blue"?ui_d2d::ThemeAccent::Blue:ui_d2d::ThemeAccent::Clay;
    mode=variant=="system"?ui_d2d::ThemeMode::System:
         variant=="dark"?ui_d2d::ThemeMode::Dark:ui_d2d::ThemeMode::Light;
    hasExplicitTheme=true;
    if(panel) {
        if (moving) drawSnapLayered(work);
        else InvalidateRect(panel,nullptr,FALSE);
    }
    if (trailActive) renderTrail();
    return true;
}
static bool renderSnapLayered(Overlay& self, RECT workAreaRc) noexcept {
    if (!self.panel || !IsWindow(self.panel) || !self.ensureFactories()) return false;
    const int w = std::max<int>(1, static_cast<int>(workAreaRc.right - workAreaRc.left));
    const int h = std::max<int>(1, static_cast<int>(workAreaRc.bottom - workAreaRc.top));
    const UINT dpi = monitorDpi(MonitorFromRect(&workAreaRc, MONITOR_DEFAULTTONEAREST), self.panel);
    const float dpiScale = static_cast<float>(dpi) / 96.0f;
    const auto& tokens = ui_d2d::GetThemeTokens(self.accent, self.mode, ui_d2d::QuerySystemDarkMode());
    const auto& mat = ui_d2d::GetAcrylicMaterial(tokens);
    auto candidate = mat;
    candidate.tint.a = .14f;
    candidate.tintWin10Fallback.a = .14f;
    const bool win10 = ui_d2d::DetectDefaultBackdropTier() != ui_d2d::WindowsBackdropTier::Win11DwmAcrylic;
    GdiDcGuard screen(nullptr);
    MemDcGuard mem(screen.dc);
    if (!mem.dc) return false;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    BmpGuard bmp(CreateDIBSection(mem.dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
    if (!bmp.bmp) return false;
    HGDIOBJ old = SelectObject(mem.dc, bmp.bmp);
    struct Restore { HDC dc; HGDIOBJ o; ~Restore() { if (dc && o) SelectObject(dc, o); } } rs{mem.dc, old};
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!self.dcTarget) {
            auto props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f * dpiScale, 96.0f * dpiScale);
            if (FAILED(self.d2dFactory->CreateDCRenderTarget(&props, self.dcTarget.GetAddressOf()))) return false;
        }
        self.dcTarget->SetDpi(96.0f * dpiScale, 96.0f * dpiScale);
        RECT bind{0, 0, w, h};
        if (FAILED(self.dcTarget->BindDC(mem.dc, &bind))) { self.dcTarget.Reset(); continue; }
        self.dcTarget->BeginDraw();
        self.dcTarget->Clear(D2D1::ColorF(0, 0, 0, 0));
        Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> ink;
        if(SUCCEEDED(self.dwriteFactory->CreateTextFormat(tokens.typography.uiFontFamily.data(),nullptr,
            DWRITE_FONT_WEIGHT_SEMI_BOLD,DWRITE_FONT_STYLE_NORMAL,DWRITE_FONT_STRETCH_NORMAL,16.f,
            L"",format.GetAddressOf()))) {
            format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            self.dcTarget->CreateSolidColorBrush(mat.text,ink.GetAddressOf());
        }
        for (int i = 0; i < self.rows * self.columns; ++i) {
            RECT z = zone(workAreaRc, self.columns, self.rows, i, self.wide), ov{};
            const bool sel = IntersectRect(&ov, &z, &self.preview) != FALSE;
            OffsetRect(&z, -workAreaRc.left, -workAreaRc.top);
            const int gap = MulDiv(4,static_cast<int>(dpi),96);
            z.left += z.left == 0 ? 2*gap : gap;
            z.top += z.top == 0 ? 2*gap : gap;
            z.right -= z.right == w ? 2*gap : gap;
            z.bottom -= z.bottom == h ? 2*gap : gap;
            if (IsRectEmpty(&z)) continue;
            const D2D1_RECT_F rc = D2D1::RectF(
                static_cast<float>(z.left) / dpiScale, static_cast<float>(z.top) / dpiScale,
                static_cast<float>(z.right) / dpiScale, static_cast<float>(z.bottom) / dpiScale);
            if (sel) {
                Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> fillB, edgeB;
                D2D1_COLOR_F f = mat.accentColor; f.a = 0.18f;
                D2D1_COLOR_F e = mat.accentColor; e.a = 0.85f;
                (void)self.dcTarget->CreateSolidColorBrush(f, fillB.GetAddressOf());
                (void)self.dcTarget->CreateSolidColorBrush(e, edgeB.GetAddressOf());
                const auto rr = D2D1::RoundedRect(rc, mat.cornerRadiusDip, mat.cornerRadiusDip);
                if (fillB) self.dcTarget->FillRoundedRectangle(rr, fillB.Get());
                if (edgeB) self.dcTarget->DrawRoundedRectangle(rr, edgeB.Get(), 1.5f);
            } else {
                (void)ui_d2d::DrawAcrylicPanel(self.dcTarget.Get(), rc, candidate, mat.cornerRadiusDip, nullptr, false, win10);
            }
            if(format && ink) {
                wchar_t number[12]{};
                swprintf_s(number,L"%d",i+1);
                self.dcTarget->DrawText(number,static_cast<UINT32>(wcslen(number)),format.Get(),rc,ink.Get());
            }
        }
        if(format && ink) {
            auto hint=GestureText(GestureKey::Hint);
            const auto strip=D2D1::RectF(12.f,14.f,static_cast<float>(w)/dpiScale-12.f,58.f);
            (void)ui_d2d::DrawAcrylicPanel(self.dcTarget.Get(),strip,mat,12.f,nullptr,false,win10);
            self.dcTarget->DrawText(hint,static_cast<UINT32>(wcslen(hint)),format.Get(),strip,ink.Get());
        }
        const HRESULT hr = self.dcTarget->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) { self.dcTarget.Reset(); continue; }
        if (FAILED(hr)) return false;
        POINT dst{workAreaRc.left, workAreaRc.top}, src{0, 0};
        SIZE sz{w, h};
        BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        return UpdateLayeredWindow(self.panel, screen.dc, &dst, &sz, mem.dc, &src, 0, &bf, ULW_ALPHA) != FALSE;
    }
    return false;
}
void Overlay::drawSnapLayered(RECT workAreaRc) {
    (void)renderSnapLayered(*this, workAreaRc);
}
void Overlay::draw(HDC dc,RECT r) {
    if(moving) { drawSnapLayered(work); return; }
    const int cw=r.right-r.left, ch=r.bottom-r.top;
    if(cw<=0 || ch<=0) return;
    MemDcGuard mem(dc);
    BmpGuard bmp(mem.dc?CreateCompatibleBitmap(dc,cw,ch):nullptr);
    HGDIOBJ oldBmp=(mem.dc && bmp.bmp)?SelectObject(mem.dc,bmp.bmp):nullptr;
    HDC target=oldBmp?mem.dc:dc;
    auto& tokens=ui_d2d::GetThemeTokens(accent,mode,ui_d2d::QuerySystemDarkMode());
    auto& mat=ui_d2d::GetAcrylicMaterial(tokens);
    auto& colors=tokens.colors;
    auto rgb=[](D2D1_COLOR_F c){return RGB(c.r*255+.5f,c.g*255+.5f,c.b*255+.5f);};
    int radius=MulDiv(2*static_cast<int>(mat.cornerRadiusDip),static_cast<int>(GetDpiForWindow(panel)),96);
    tile(target,r,rgb(mat.tint),radius);
    HPEN borderPen=CreatePen(PS_SOLID,1,rgb(mat.outerBorder));
    auto oldPen=SelectObject(target,borderPen);
    auto oldBrush=SelectObject(target,GetStockObject(NULL_BRUSH));
    RoundRect(target,r.left,r.top,r.right,r.bottom,radius,radius);
    SelectObject(target,oldBrush);
    SelectObject(target,oldPen);
    DeleteObject(borderPen);
    if(previewWidth) {
        HPEN sepPen=CreatePen(PS_SOLID,1,rgb(mat.separator));
        auto sp=SelectObject(target,sepPen);
        MoveToEx(target,r.right-previewWidth,r.top+12,nullptr);
        LineTo(target,r.right-previewWidth,r.bottom-12);
        SelectObject(target,sp);
        DeleteObject(sepPen);
        if(!thumbnail && !list.empty()) {
            auto icon=appIcon(list[selected].hwnd);
            DrawIconEx(target,r.right-previewWidth/2-24,r.bottom/2-24,icon,48,48,0,nullptr,DI_NORMAL);
        }
    }
    int unit=MulDiv(48,static_cast<int>(GetDpiForWindow(panel)),96);
    auto font=CreateFontW(-unit/3,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,tokens.typography.uiFontFamily.data());
    auto old=SelectObject(target,font);
    SetBkMode(target,TRANSPARENT);
    SetTextColor(target,rgb(mat.text));
    size_t first=(selected/8)*8;
    for(size_t i=first;i<std::min(list.size(),first+8);++i) {
        LONG y=8+static_cast<LONG>(i-first)*unit;
        RECT row{8,y,r.right-8-previewWidth,y+unit};
        if(i==selected) {
            tile(target,row,rgb(colors.tile),MulDiv(2*static_cast<int>(mat.controlRadiusDip),static_cast<int>(GetDpiForWindow(panel)),96));
            tile(target,{12,y+(unit-12)/2,15,y+(unit+12)/2},rgb(mat.selectedBar),3);
        }
        auto icon=appIcon(list[i].hwnd);
        DrawIconEx(target,24,y+unit/4,icon,unit/2,unit/2,0,nullptr,DI_NORMAL);
        row.left=36+unit/2;
        row.right-=12;
        DrawTextW(target,list[i].title.c_str(),-1,&row,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
    }
    if(list.size()>8) {
        wchar_t pages[32]{};
        swprintf_s(pages,L"%zu / %zu",selected/8+1,(list.size()+7)/8);
        RECT footer{8,ch-unit/2-8,cw-previewWidth-8,ch-8};
        DrawTextW(target,pages,-1,&footer,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    }
    SelectObject(target,old);
    DeleteObject(font);
    if(oldBmp) {
        BitBlt(dc,0,0,cw,ch,mem.dc,0,0,SRCCOPY);
        SelectObject(mem.dc,oldBmp);
    }
}
void Overlay::trailBegin(POINT pt) {
    trailEnd();
    trail.push_back(pt);
    lastStrokeCode = 0;
    trailActive = true;
}
void Overlay::trailPoint(POINT pt, DWORD strokePath) {
    if (!trailActive) trailBegin(pt);
    else if (trail.empty() || std::abs(trail.back().x - pt.x) >= 6 || std::abs(trail.back().y - pt.y) >= 6) {
        if (trail.size() >= 96) trail.erase(trail.begin());
        trail.push_back(pt);
    } else if(strokePath==lastStrokeCode) return;
    if (strokePath) lastStrokeCode = strokePath;
    if (trail.size() >= 2) renderTrail();
}
void Overlay::fadeTick() noexcept {
    // Skip frames if the UI was busy. A fade consumes at most ten notifications.
    constexpr DWORD frameMs=16, durationMs=160;
    const DWORD elapsed=GetTickCount()-fadeStart;
    if(elapsed>=durationMs || fadeFrame>=durationMs/frameMs) {trailEnd(); return;}
    trailAlpha=static_cast<BYTE>(255*(durationMs-elapsed)/durationMs);
    renderTrail();
    const DWORD now=GetTickCount()-fadeStart;
    if(now>=durationMs) {trailEnd(); return;}
    fadeFrame=std::max(fadeFrame,now/frameMs)+1;
    if(!fadeWake.arm(trailPanel,fadeFrame*frameMs-now)) trailEnd();
}
void Overlay::trailEnd(bool fade) noexcept {
    trailActive = false;
    if(fade && trailPanel && trail.size()>1) {
        fadeStart=GetTickCount();
        fadeFrame=1;
        if(fadeWake.arm(trailPanel,16)) return;
    }
    fadeWake.cancel();
    trailAlpha=255;
    trail.clear();
    lastStrokeCode = 0;
    if (trailPanel && IsWindow(trailPanel)) ShowWindow(trailPanel, SW_HIDE);
}
void Overlay::renderTrail() noexcept {
    if (trail.size() < 2 || !ensureFactories()) return;
    if (!trailPanel || !IsWindow(trailPanel)) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = [](HWND w,UINT msg,WPARAM wp,LPARAM lp)->LRESULT {
            if(msg==WM_NCCREATE) SetWindowLongPtrW(w,GWLP_USERDATA,
                reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
            if(msg==FadeWake::message) {
                auto o=reinterpret_cast<Overlay*>(GetWindowLongPtrW(w,GWLP_USERDATA));
                if(o && o->fadeWake.consume(wp) && !o->trailActive) o->fadeTick();
                return 0;
            }
            return DefWindowProcW(w,msg,wp,lp);
        };
        wc.lpszClassName = L"CoopTools.Gesture.Trail";
        wc.hInstance = GetModuleHandleW(nullptr);
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
        trailPanel = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            wc.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, wc.hInstance, this);
        if (!trailPanel) return;
    }
    const auto end=trail.back();
    const HMONITOR targetMon=MonitorFromPoint(end,MONITOR_DEFAULTTONEAREST);
    const UINT dpi=monitorDpi(targetMon,trailPanel);
    const float dpiScale = static_cast<float>(dpi) / 96.0f;
    RECT wa{end.x,end.y,end.x+1,end.y+1};
    for(auto p:trail) {
        wa.left=std::min(wa.left,p.x);
        wa.top=std::min(wa.top,p.y);
        wa.right=std::max(wa.right,p.x+1);
        wa.bottom=std::max(wa.bottom,p.y+1);
    }
    InflateRect(&wa,10,10);
    RECT monitor=workArea(targetMon);
    const auto& tokens = ui_d2d::GetThemeTokens(accent, mode, ui_d2d::QuerySystemDarkMode());
    const auto& mat = ui_d2d::GetAcrylicMaterial(tokens);
    const auto label=gestureLabel(lastStrokeCode,middleStroke,scriptStroke);
    ui_d2d::ToastCapsuleMetrics tm{};
    RECT hud{};
    std::wstring dirLabel;
    try {
        dirLabel=strokeText(lastStrokeCode);
        if(!dirLabel.empty()) {
            dirLabel+=L"  ";
            dirLabel+=GestureText(label);
            if(SUCCEEDED(ui_d2d::MeasureToastCapsule(dwriteFactory.Get(),dirLabel,tokens,dpiScale,320.f,&tm))) {
                hud=labelBounds(trail,monitor,static_cast<LONG>(std::ceil(tm.windowWidthDip*dpiScale)),
                    static_cast<LONG>(std::ceil(tm.windowHeightDip*dpiScale)),MulDiv(24,dpi,96));
                if(!IsRectEmpty(&hud)) UnionRect(&wa,&wa,&hud);
            }
        }
    } catch(...) { return; }
    if(!IntersectRect(&wa,&wa,&monitor)) return;
    const int w=wa.right-wa.left,h=wa.bottom-wa.top;
    GdiDcGuard screen(nullptr);
    MemDcGuard mem(screen.dc);
    if (!mem.dc) return;
    if(!trailBitmap || w>capacityX || h>capacityY) {
        const int width=std::max(capacityX,(w+127)&~127);
        const int height=std::max(capacityY,(h+127)&~127);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth=width;
        bmi.bmiHeader.biHeight=-height;
        bmi.bmiHeader.biPlanes=1;
        bmi.bmiHeader.biBitCount=32;
        void* bits{};
        auto bitmap=CreateDIBSection(mem.dc,&bmi,DIB_RGB_COLORS,&bits,nullptr,0);
        if(!bitmap) return;
        if(trailBitmap) DeleteObject(trailBitmap);
        trailBitmap=bitmap;
        capacityX=width;
        capacityY=height;
    }
    HGDIOBJ old=SelectObject(mem.dc,trailBitmap);
    if(!old || old==HGDI_ERROR) return;
    struct Restore { HDC dc; HGDIOBJ o; ~Restore() { if (dc && o) SelectObject(dc, o); } } rs{mem.dc, old};
    if (!dcTarget) {
        auto props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f * dpiScale, 96.0f * dpiScale);
        if (FAILED(d2dFactory->CreateDCRenderTarget(&props, dcTarget.GetAddressOf()))) return;
    }
    dcTarget->SetDpi(96.0f * dpiScale, 96.0f * dpiScale);
    RECT bind{0, 0, w, h};
    if (FAILED(dcTarget->BindDC(mem.dc, &bind))) { dcTarget.Reset(); return; }
    dcTarget->BeginDraw();
    dcTarget->Clear(D2D1::ColorF(0, 0, 0, 0));
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> strokeB;
    D2D1_COLOR_F col = mat.accentColor; col.a = 0.88f;
    if (SUCCEEDED(dcTarget->CreateSolidColorBrush(col, strokeB.GetAddressOf())) && strokeB) {
        for (size_t i = 1; i < trail.size(); ++i) {
            const auto a = D2D1::Point2F(static_cast<float>(trail[i - 1].x - wa.left) / dpiScale,
                                         static_cast<float>(trail[i - 1].y - wa.top) / dpiScale);
            const auto b = D2D1::Point2F(static_cast<float>(trail[i].x - wa.left) / dpiScale,
                                         static_cast<float>(trail[i].y - wa.top) / dpiScale);
            strokeB->SetOpacity(.20f+.80f*static_cast<float>(i)/static_cast<float>(trail.size()-1));
            dcTarget->DrawLine(a, b, strokeB.Get(), 3.2f);
        }
    }
    if(!IsRectEmpty(&hud)) {
        auto transform=D2D1::Matrix3x2F::Identity();
        dcTarget->GetTransform(&transform);
        dcTarget->SetTransform(D2D1::Matrix3x2F::Translation(
            static_cast<float>(hud.left-wa.left)/dpiScale,static_cast<float>(hud.top-wa.top)/dpiScale)*transform);
        auto surface=mat;
        const bool matched=label!=GestureKey::Unknown;
        surface.text=matched?mat.accentColor:tokens.colors.text2;
        if(!matched) surface.accentColor=surface.text;
        (void)ui_d2d::DrawToastCapsule(dcTarget.Get(),dwriteFactory.Get(),dirLabel,tm,surface,tokens,
            matched?ui_d2d::ToastTone::Accent:ui_d2d::ToastTone::Info,0.96f,false);
        dcTarget->SetTransform(transform);
    }
    const HRESULT hr = dcTarget->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) { dcTarget.Reset(); return; }
    POINT dst{wa.left, wa.top}, src{0, 0};
    SIZE sz{w, h};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, trailAlpha, AC_SRC_ALPHA};
    UpdateLayeredWindow(trailPanel, screen.dc, &dst, &sz, mem.dc, &src, 0, &bf, ULW_ALPHA);
    ShowWindow(trailPanel, SW_SHOWNOACTIVATE);
}
void Recent::record(HWND w,DWORD pid,ULONGLONG time) noexcept {
    if(!w || !pid) return;
    size_t end=0;
    while(end+1<entries.size() && entries[end].hwnd!=w) ++end;
    for(;end>0;--end) entries[end]=entries[end-1];
    entries[0]={w,pid,time};
}
void Recent::sort(std::vector<Target>& targets) const {
    auto rank=[&](const Target& t) {
        for(size_t i=0;i<entries.size();++i) {
            const auto& e=entries[i];
            if(e.hwnd==t.hwnd && e.pid==t.pid) return std::pair{~e.time,i};
        }
        return std::pair{~0ull,entries.size()};
    };
    std::stable_sort(targets.begin(),targets.end(),[&](const auto& a,const auto& b){
        return rank(a)<rank(b);
    });
    if(targets.size()>entries.size()) targets.resize(entries.size());
}
bool Overlay::cycle(int direction,bool defer) {
    if(moving) return false;
    HWND fg=GetForegroundWindow();
    HWND focus=list.empty()?fg:list[selected].hwnd;
    if(list.empty()) {
        list=candidates();
        recent.sort(list);
    }
    std::erase_if(list,[](auto& t){return !t.valid() || !IsWindowVisible(t.hwnd);});
    if(list.empty()) {
        cancel();
        (void)ui_d2d::ShowGlobalToastKey("toast.alttab.unavailable", {ui_d2d::ToastTone::Info});
        return false;
    }
    auto it=std::ranges::find(list,focus,&Target::hwnd);
    int n=static_cast<int>(list.size());
    int pos=it==list.end()?(direction>0?-1:0):static_cast<int>(it-list.begin());
    selected=static_cast<size_t>((pos+n+direction)%n);
    return (defer && !visible) || showChoices();
}
bool Overlay::page(int direction) {
    if(list.empty()) return false;
    const size_t count=(list.size()+7)/8;
    if(count==1) return cycle(direction);
    const size_t next=(selected/8+(direction>0?1:count-1))%count;
    selected=std::min(next*8+selected%8,list.size()-1);
    return showChoices();
}
bool Overlay::showChoices() {
    hoverBlocked=GetCursorPos(&hoverOrigin)!=FALSE;
    if(list.empty()) return false;
    HWND fg=GetForegroundWindow();
    int n=static_cast<int>(list.size());
    auto r=workArea(MonitorFromWindow(fg,MONITOR_DEFAULTTONEAREST));
    int unit=MulDiv(48,static_cast<int>(GetDpiForWindow(fg)),96);
    if(!unit) unit=48;
    previewWidth=r.right-r.left>=unit*16?unit*7:0;
    LONG w=std::min<LONG>(unit*9+previewWidth,r.right-r.left);
    LONG h=std::max(std::min(n,8),previewWidth?4:1)*unit+16+(n>8?unit/2:0);
    LONG x=(r.left+r.right-w)/2,y=(r.top+r.bottom-h)/2;
    if(present({x,y,x+w,y+h},false)) return true;
    cancel();
    return false;
}
void Overlay::hover(POINT pt) {
    RECT r{};
    if(!visible || list.empty() || !GetClientRect(panel,&r) || pt.x<8 || pt.y<8 ||
       pt.x>=r.right-previewWidth-8) return;
    int unit=MulDiv(48,static_cast<int>(GetDpiForWindow(panel)),96);
    if(unit<=0) return;
    size_t row=static_cast<size_t>((pt.y-8)/unit);
    size_t index=(selected/8)*8+row;
    if(row>=8 || index>=list.size() || index==selected) return;
    selected=index;
    updateThumbnail(r);
    InvalidateRect(panel,nullptr,FALSE);
}
bool Overlay::closeSelected() {
    if(list.empty()) return false;
    auto& t=list[selected];
    if(!t.valid() || !PostMessageW(t.hwnd,WM_CLOSE,0,0)) return false;
    list.erase(list.begin()+selected);
    if(list.empty()) {cancel(); return true;}
    selected=std::min(selected,list.size()-1);
    return !visible || showChoices();
}
bool Overlay::accept() {
    if(list.empty()) return false;
    auto t=list[selected];
    cancel();
    if(!t.valid() || !IsWindowVisible(t.hwnd)) return false;
    if(IsIconic(t.hwnd)) ShowWindowAsync(t.hwnd,SW_RESTORE);
    auto popup=GetLastActivePopup(t.hwnd);
    const bool ok = SetForegroundWindow(popup && IsWindowVisible(popup)?popup:t.hwnd)!=FALSE;
    if (!ok) (void)ui_d2d::ShowGlobalToastKey("toast.alttab.unavailable", {ui_d2d::ToastTone::Warning});
    return ok;
}
void Overlay::drag(POINT p,bool shift,bool control,bool conflict) {
    if(!moving || conflict) {hide(); topLatch=false; return;}
    auto m=MonitorFromPoint(p,MONITOR_DEFAULTTONEAREST);
    if(current!=m) {current=m; work=workArea(m); topLatch=false; hide();}
    if(p.y<=work.top+4) topLatch=true;
    if((!topLatch && !shift) || !PtInRect(&work,p)) {hide(); return;}
    auto next=snapSelection(work,columns,rows,p,control,anchor,
                            MulDiv(6,static_cast<int>(monitorDpi(m,moving)),96),wide);
    if(IsRectEmpty(&next)) {hide(); return;}
    if(visible && EqualRect(&preview,&next)) return;
    preview=next;
    if(!present(work,true)) hide();
}
bool Overlay::snapTo(HWND w,RECT r) {
    auto target=inspect(w);
    RECT before{};
    if(!GetWindowRect(w,&before)) return false;
    if(IsZoomed(w)) {
        WINDOWPLACEMENT wp{sizeof(wp)};
        if(GetWindowPlacement(w,&wp)) before=wp.rcNormalPosition;
    }
    if(!place(target,r,SW_SHOWNORMAL,true)) return false;
    auto it=std::ranges::find(original,w,&BeforeSnap::hwnd);
    if(it==original.end()) it=original.begin()+static_cast<std::ptrdiff_t>(oldest++%original.size());
    if(it->pid!=target.pid || it->hwnd!=w)
        *it={w,target.pid,{before.right-before.left,before.bottom-before.top},{}};
    it->snapped={r.right-r.left,r.bottom-r.top};
    return true;
}
bool Overlay::drop() {
    auto w=moving;
    auto r=preview;
    bool apply=visible && w && !IsRectEmpty(&r);
    cancel();
    const bool ok = apply && snapTo(w,r);
    if(!apply && w && !IsZoomed(w) && !IsIconic(w)) {
        auto it=std::ranges::find(original,w,&BeforeSnap::hwnd);
        DWORD pid{};
        RECT now{};
        if(it!=original.end() && GetWindowThreadProcessId(w,&pid) && pid==it->pid &&
           GetWindowRect(w,&now) && !EqualRect(&now,&dragStart)) {
            const LONG width=now.right-now.left,height=now.bottom-now.top;
            if(width==dragStart.right-dragStart.left && height==dragStart.bottom-dragStart.top &&
               std::abs(width-it->snapped.cx)<=128 && std::abs(height-it->snapped.cy)<=128) {
                const auto area=workArea(MonitorFromWindow(w,MONITOR_DEFAULTTONEAREST));
                const LONG left=std::clamp(now.left+(width-it->size.cx)/2,area.left,
                                           std::max(area.left,area.right-it->size.cx));
                const LONG top=std::clamp(now.top,area.top,std::max(area.top,area.bottom-it->size.cy));
                SetWindowPos(w,nullptr,left,top,it->size.cx,it->size.cy,
                    SWP_NOACTIVATE|SWP_NOZORDER|SWP_ASYNCWINDOWPOS);
            }
            *it={};
        }
    }
    if (apply) {
        (void)ui_d2d::ShowGlobalToastKey(
            ok ? "toast.snap.applied" : "toast.snap.unavailable",
            {ok ? ui_d2d::ToastTone::Success : ui_d2d::ToastTone::Info});
    }
    return ok;
}
DWORD Workspace::nextDelay() const noexcept {
    if(pending.empty()) return 0;
    // One shared wake. Unmatched launches poll at most twice per second on their own.
    for(const auto& s:pending) if(!s.launched && s.checksLeft==2) return 350;
    return 500;
}
bool Workspace::verify(HWND dragging) {
    // Window APIs may reenter the UI. Cancellation invalidates this batch without
    // destroying its iterators or overwriting a newer restore on return.
    const auto request=generation;
    auto batch=std::move(pending);
    ActiveBatch current(*this,batch);
    bool ok=true;
    std::vector<Target> fresh;
    if(std::ranges::any_of(batch,[](const Slot& s){
        return s.launched && GetTickCount64()<s.deadline && WaitForSingleObject(s.process.get(),0)==WAIT_TIMEOUT;
    })) fresh=enumerateCandidates(batch);
    for(auto& s:batch) {
        if(request!=generation) return false;
        if(!s.checksLeft) continue;
        auto fail=[&]{s.checksLeft=0; ok=false;};
        if(s.launched) {
            if(GetTickCount64()>=s.deadline || WaitForSingleObject(s.process.get(),0)!=WAIT_TIMEOUT) {
                fail();
                continue;
            }
            auto it=std::ranges::find_if(fresh,[&](const Target& t){
                return t.pid==s.launched && t.image==s.target.image && t.cls==s.target.cls;
            });
            if(it==fresh.end()) {
                if(std::ranges::any_of(fresh,[&](const Target& t){return t.pid==s.launched;})) fail();
                continue;
            }
            if(it->hwnd==dragging) {s.checksLeft=0; continue;}
            if(!creationTime(s.process.get(),s.created)) {fail(); continue;}
            s.target=*it;
            s.launched=0;
            s.process.reset();
            if(!place(s.target,s.rect,s.show)) fail();
            continue; // The first placement does not consume a drift check.
        }
        RECT actual{};
        auto w=s.target.hwnd;
        if(w==dragging || !IsWindow(w)) {s.checksLeft=0; continue;}
        auto unavailable=[&] {
            if(s.checksLeft && IsWindow(w)) ok=false;
            s.checksLeft=0;
        };
        if(!s.target.valid() || !sameProcess(s) || !GetWindowRect(w,&actual)) {unavailable(); continue;}
        bool drift=correct(s.rect,s.show,actual,showState(w),false);
        if(!drift && s.show!=SW_SHOWNORMAL) {
            WINDOWPLACEMENT wp{sizeof(wp)};
            MONITORINFO mi{sizeof(mi)};
            if(!GetWindowPlacement(w,&wp) ||
               !GetMonitorInfoW(MonitorFromWindow(w,MONITOR_DEFAULTTONEAREST),&mi)) {unavailable(); continue;}
            auto normal=wp.rcNormalPosition;
            OffsetRect(&normal,mi.rcWork.left-mi.rcMonitor.left,mi.rcWork.top-mi.rcMonitor.top);
            drift=correct(s.rect,SW_SHOWNORMAL,normal,SW_SHOWNORMAL,false);
        }
        if(drift && s.checksLeft && request==generation && !place(s.target,s.rect,s.show)) unavailable();
        if(s.checksLeft) --s.checksLeft;
    }
    if(request!=generation) return false;
    std::erase_if(batch,[](const Slot& s){return !s.checksLeft;});
    pending=std::move(batch);
    return ok;
}
} // namespace coop::window_gesture

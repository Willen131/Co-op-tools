// Purpose: Hybrid capture controller, screen selection and CommandBus delivery.
// Entry: Register.
// Thread: Host UI and single capture worker.
// Ownership: Module instance.
// Layer: L4 capture_scroll, Win32 and C++20.
// Failure: propagate errors at the module boundary.
#include "../register.h"
#include "Hybrid.h"
#include "Toolbar.h"
#include <windowsx.h>
#include <shlobj.h>
#include <commdlg.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <algorithm>
#include <atomic>
#include <sstream>
#include <thread>
#include <mutex>

namespace coop::capture_scroll {
namespace {
namespace fs=std::filesystem;
using ui_d2d::ResolveHudText;
constexpr UINT progress=WM_APP+71, complete=WM_APP+72, themeChanged=WM_APP+73;
constexpr wchar_t className[]=L"CoopTools.Scroll";


fs::path outputFolder() {
    wchar_t exe[32768]{};
    if(!GetModuleFileNameW(nullptr,exe,32768)) return {};
    auto dir=fs::path(exe).parent_path();
    if(!fs::exists(dir/L"portable.flag")) {
        PWSTR path{};
        if(FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,0,nullptr,&path))) return {};
        dir=path;
        CoTaskMemFree(path);
        dir/=L"CoopTools";
    } else dir/=L"data";
    dir/=L"Scroll";
    fs::create_directories(dir);
    return dir;
}

// Open Desktop Duplication only after a blank GDI read. This session has a fixed ROI.
class DesktopRetry {
    template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D11Device> device;
    Ptr<ID3D11DeviceContext> context;
    Ptr<IDXGIOutputDuplication> duplication;
    Ptr<ID3D11Texture2D> region;
    D3D11_BOX box{};
    ULONGLONG retryAt{};
    bool setup(RECT r) {
        Ptr<IDXGIFactory1> factory;
        if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
        for(UINT i=0;;++i) {
            Ptr<IDXGIAdapter1> adapter;
            if(FAILED(factory->EnumAdapters1(i,&adapter))) return false;
            for(UINT j=0;;++j) {
                Ptr<IDXGIOutput> output;
                if(FAILED(adapter->EnumOutputs(j,&output))) break;
                DXGI_OUTPUT_DESC info{};
                if(FAILED(output->GetDesc(&info)) || !info.AttachedToDesktop ||
                   info.Rotation!=DXGI_MODE_ROTATION_IDENTITY) continue;
                const RECT screen=info.DesktopCoordinates;
                RECT clip{};
                if(!IntersectRect(&clip,&r,&screen) || !EqualRect(&clip,&r)) continue;
                Ptr<IDXGIOutput1> source;
                if(FAILED(output.As(&source)) || FAILED(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,
                   nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,
                   device.ReleaseAndGetAddressOf(),nullptr,context.ReleaseAndGetAddressOf()))) return false;
                D3D11_TEXTURE2D_DESC desc{};
                desc.Width=r.right-r.left;desc.Height=r.bottom-r.top;
                desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
                desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
                desc.Usage=D3D11_USAGE_STAGING;
                desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
                box={UINT(r.left-screen.left),UINT(r.top-screen.top),0,
                     UINT(r.right-screen.left),UINT(r.bottom-screen.top),1};
                return SUCCEEDED(device->CreateTexture2D(&desc,nullptr,region.ReleaseAndGetAddressOf())) &&
                       SUCCEEDED(source->DuplicateOutput(device.Get(),&duplication));
            }
        }
    }
public:
    Frame grab(RECT r) {
        if(!duplication) {
            if(GetTickCount64()<retryAt) return {};
            retryAt=GetTickCount64()+2000;
            if(!setup(r)) return {};
        }
        DXGI_OUTDUPL_FRAME_INFO info{};
        Ptr<IDXGIResource> resource;
        HRESULT hr=duplication->AcquireNextFrame(30,&info,&resource);
        if(hr==DXGI_ERROR_WAIT_TIMEOUT) return {};
        if(FAILED(hr)) {duplication.Reset();return {};}
        Ptr<ID3D11Texture2D> source;
        bool ok=!info.ProtectedContentMaskedOut && SUCCEEDED(resource.As(&source));
        if(ok) context->CopySubresourceRegion(region.Get(),0,0,0,0,source.Get(),0,&box);
        duplication->ReleaseFrame();
        if(!ok) return {};
        Frame f{r.right-r.left,r.bottom-r.top,{}};
        f.pixels.resize(size_t(f.w)*f.h);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if(FAILED(context->Map(region.Get(),0,D3D11_MAP_READ,0,&mapped))) return {};
        for(int y=0;y<f.h;++y)
            memcpy(f.pixels.data()+size_t(y)*f.w,static_cast<BYTE*>(mapped.pData)+size_t(y)*mapped.RowPitch,f.w*4);
        context->Unmap(region.Get(),0);
        return f;
    }
    void trim() noexcept {
        duplication.Reset();
        region.Reset();
        if(device) {
            Ptr<IDXGIDevice3> dxgi;
            if(SUCCEEDED(device.As(&dxgi)) && dxgi) dxgi->Trim();
        }
        context.Reset();
        device.Reset();
    }
};

Frame grab(RECT r) {
    Frame f{r.right-r.left,r.bottom-r.top,{}};
    f.pixels.resize(size_t(f.w)*f.h);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth=f.w;
    bi.bmiHeader.biHeight=-f.h;
    bi.bmiHeader.biPlanes=1;
    bi.bmiHeader.biBitCount=32;
    HDC screen=GetDC(nullptr);
    if(!screen) return {};
    HDC mem=CreateCompatibleDC(screen);
    void* data{};
    HBITMAP bmp=CreateDIBSection(screen,&bi,DIB_RGB_COLORS,&data,nullptr,0);
    bool ok=false;
    if(mem && bmp && data) {
        auto old=SelectObject(mem,bmp);
        if(old && old!=HGDI_ERROR) {
            if(BitBlt(mem,0,0,f.w,f.h,screen,r.left,r.top,SRCCOPY|CAPTUREBLT) && GdiFlush()) {
                memcpy(f.pixels.data(),data,f.pixels.size()*4);
                ok=true;
            }
            SelectObject(mem,old);
        }
    }
    if(bmp) DeleteObject(bmp);
    if(mem) DeleteDC(mem);
    ReleaseDC(nullptr,screen);
    if(!ok) return {};
    return f;
}
struct DpiScope {
    DPI_AWARENESS_CONTEXT old=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiScope() {if(old) SetThreadDpiAwarenessContext(old);}
};
RECT desktop() {
    DpiScope dpi;
    const LONG x=GetSystemMetrics(SM_XVIRTUALSCREEN), y=GetSystemMetrics(SM_YVIRTUALSCREEN);
    return {x,y,x+GetSystemMetrics(SM_CXVIRTUALSCREEN),y+GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}
bool valid(RECT r) {
    RECT screen=desktop(),clip{};
    return IntersectRect(&clip,&screen,&r) && EqualRect(&clip,&r)
        && r.right-r.left>=64 && r.bottom-r.top>=64
        && r.right-r.left<=16384 && r.bottom-r.top<=16384
        && int64_t(r.right-r.left)*(r.bottom-r.top)<=16*1024*1024;
}
class Scroll final : public IToolModule {
    CommandBus& bus;
    HWND window{};
    std::optional<Toolbar> toolbar;
    RECT capture{};
    ui_d2d::AppearanceSubscription subscription;
    const ui_d2d::ThemeTokens* overrideTheme{};
    std::mutex previewMutex;
    Frame pending;
    int pendingRows{};
    std::optional<ui_d2d::AcrylicToastHud> fallbackToast;
    bool shownAuto{},manualFallback{};
    std::wstring status;
    bool layout() {
        shownAuto=control.automatic();
        return toolbar->layout(window,capture,shownAuto,overrideTheme?*overrideTheme:ui_d2d::CurrentThemeTokens());
    }
    Status changeTheme(std::string_view arg) {
        if(!arg.starts_with("theme clay ") && !arg.starts_with("theme blue ")) return Status::InvalidArgument;
        const auto value=arg.substr(11);
        if(value!="light" && value!="dark" && value!="system") return Status::InvalidArgument;
        auto accent=arg.starts_with("theme clay ")?ui_d2d::ThemeAccent::Clay:ui_d2d::ThemeAccent::Blue;
        auto themeMode=value=="light"?ui_d2d::ThemeMode::Light:value=="dark"?ui_d2d::ThemeMode::Dark:ui_d2d::ThemeMode::System;
        overrideTheme=&ui_d2d::GetThemeTokens(accent,themeMode,ui_d2d::QuerySystemDarkMode());
        if(toolbar && !layout()) {OnDismiss();return Status::Failed;}
        return Status::Ok;
    }
    bool selecting{},dragging{};
    POINT anchor{},cursor{};
    std::thread worker;
    HANDLE wake=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    std::atomic<int> action{};
    CaptureControl control;
    WheelDelivery wheel;
    std::atomic<LPARAM> wheelGeneration{};
    std::atomic<bool> trimRequested{};
    HWND borderWindow{};
    static constexpr wchar_t borderClass[]=L"CoopTools.Scroll.Border";
    fs::path output,destination;
    ClipboardImage clipboard;
    static constexpr UINT wheelStep=WM_APP+74;
    inline static thread_local Scroll* observing{};
    HHOOK hook{};
    HWND target{};
    bool positioned{},overwrite{};
    std::atomic<bool> manualInput{},choosing{};
    static LRESULT CALLBACK borderProc(HWND w,UINT msg,WPARAM wp,LPARAM lp) noexcept {
        if(msg==WM_NCHITTEST) return HTTRANSPARENT;
        if(msg==WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if(msg==WM_ERASEBKGND) return 1;
        if(msg==WM_PAINT) {
            PAINTSTRUCT ps{};
            HDC dc=BeginPaint(w,&ps);
            RECT rc{};
            GetClientRect(w,&rc);
            HBRUSH keyBrush=CreateSolidBrush(RGB(1,0,1));
            if(keyBrush) {FillRect(dc,&rc,keyBrush);DeleteObject(keyBrush);}
            const auto& accent=ui_d2d::CurrentThemeTokens().colors.accent;
            const COLORREF rgb=RGB(std::clamp(int(std::lround(accent.r*255.f)),0,255),
                                   std::clamp(int(std::lround(accent.g*255.f)),0,255),
                                   std::clamp(int(std::lround(accent.b*255.f)),0,255));
            HBRUSH frame=CreateSolidBrush(rgb);
            if(frame) {
                RECT inner=rc;
                FrameRect(dc,&inner,frame);
                InflateRect(&inner,-1,-1);
                FrameRect(dc,&inner,frame);
                DeleteObject(frame);
            }
            EndPaint(w,&ps);
            return 0;
        }
        return DefWindowProcW(w,msg,wp,lp);
    }
    void destroyBorder() noexcept {
        if(borderWindow) {DestroyWindow(borderWindow);borderWindow=nullptr;}
    }
    void createBorder(RECT r) noexcept {
        destroyBorder();
        WNDCLASSW bc{};
        bc.hInstance=GetModuleHandleW(nullptr);
        bc.lpfnWndProc=borderProc;
        bc.lpszClassName=borderClass;
        if(!RegisterClassW(&bc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return;
        const HWND bw=CreateWindowExW(
            WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_TRANSPARENT|WS_EX_LAYERED|WS_EX_NOACTIVATE,
            borderClass,L"",WS_POPUP,r.left-2,r.top-2,(r.right-r.left)+4,(r.bottom-r.top)+4,
            nullptr,nullptr,bc.hInstance,nullptr);
        if(!bw) return;
        if(!SetWindowDisplayAffinity(bw,WDA_EXCLUDEFROMCAPTURE)) {DestroyWindow(bw);return;}
        SetLayeredWindowAttributes(bw,RGB(1,0,1),255,LWA_COLORKEY);
        ShowWindow(bw,SW_SHOWNOACTIVATE);
        borderWindow=bw;
    }
    static LRESULT CALLBACK wheelHook(int code,WPARAM wp,LPARAM lp) noexcept {
        if(code==HC_ACTION && observing) {
            const auto& event=*reinterpret_cast<const MSLLHOOKSTRUCT*>(lp);
            auto& s=*observing;
            if(s.control.onMouse(wp,s.capture,s.window,event)) {
                ++s.wheelGeneration;
                s.manualInput=true;
                SetEvent(s.wake);
            }
        }
        return CallNextHookEx(nullptr,code,wp,lp);
    }
    void issueWheel(int notches,bool retry) {
        if(!control.automatic() || action || choosing) return;
        POINT p{(capture.left+capture.right)/2,(capture.top+capture.bottom)/2};
        if(!target || !IsWindow(target) || WindowFromPoint(p)!=target ||
           GetAsyncKeyState(VK_CONTROL)<0 || GetAsyncKeyState(VK_SHIFT)<0) {
            control.stopAutomatic();
            return;
        }
        const auto foreground=GetForegroundWindow();
        const bool active=foreground==window || foreground==GetAncestor(target,GA_ROOT);
        if(!positioned && active && control.automatic()) {
            positioned=SetCursorPos(p.x,p.y)!=FALSE;
        }
        POINT pointer{};
        bool over=positioned && GetCursorPos(&pointer) && PtInRect(&capture,pointer) && WindowFromPoint(pointer)==target;
        INPUT input{};
        input.type=INPUT_MOUSE;
        input.mi.dwFlags=MOUSEEVENTF_WHEEL;
        input.mi.mouseData=DWORD(-notches*WHEEL_DELTA);
        if(!retry && active && over && control.automatic() &&
           SendInput(1,&input,sizeof(input))==1) return;
        if(control.automatic() && !PostMessageW(target,WM_MOUSEWHEEL,MAKEWPARAM(0,-notches*WHEEL_DELTA),MAKELPARAM(p.x,p.y)))
            control.stopAutomatic();
    }
    fs::path chooseFile() {
        wchar_t path[32768]=L"Scroll";
        OPENFILENAMEW dlg{sizeof(dlg)};
        dlg.hwndOwner=window;
        dlg.lpstrFilter=L"PNG (*.png)\0*.png\0BMP (*.bmp)\0*.bmp\0";
        dlg.lpstrFile=path;
        dlg.nMaxFile=32768;
        dlg.lpstrDefExt=L"png";
        dlg.Flags=OFN_PATHMUSTEXIST|OFN_OVERWRITEPROMPT|OFN_NOCHANGEDIR|OFN_EXPLORER;
        if(!GetSaveFileNameW(&dlg)) return {};
        return path;
    }
    static bool supported(const fs::path& path) {
        auto ext=path.extension();
        return !_wcsicmp(ext.c_str(),L".png") || !_wcsicmp(ext.c_str(),L".bmp");
    }
    static LRESULT CALLBACK proc(HWND w,UINT msg,WPARAM wp,LPARAM lp) noexcept {
        auto self=reinterpret_cast<Scroll*>(GetWindowLongPtrW(w,GWLP_USERDATA));
        if(msg==WM_NCCREATE) {
            self=static_cast<Scroll*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            self->window=w;
            SetWindowLongPtrW(w,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(msg==WM_NCDESTROY && self) {
            SetWindowLongPtrW(w,GWLP_USERDATA,0);
            // An external close also has to drain the worker before its HWND
            // and pending preview are cleared.
            self->stopWorker();
            self->window=nullptr;
            self->destroy();
            return DefWindowProcW(w,msg,wp,lp);
        }
        if(self) try {return self->handle(w,msg,wp,lp);}
        catch(...) {self->OnDismiss(); ui_d2d::ShowGlobalToastKey("common.failed",{ui_d2d::ToastTone::Error}); return 0;}
        return DefWindowProcW(w,msg,wp,lp);
    }
    RECT selection() const {
        return {std::min(anchor.x,cursor.x),std::min(anchor.y,cursor.y),
                std::max(anchor.x,cursor.x),std::max(anchor.y,cursor.y)};
    }
    void stopWorker() noexcept {
        action=Cancel;
        if(wake) SetEvent(wake);
        if(worker.joinable()) worker.join();
    }
    void detachHook() noexcept {
        if(hook) UnhookWindowsHookEx(hook);
        if(observing==this) observing=nullptr;
        hook=nullptr;
        control.releasePointer();
    }
    void attachHook() noexcept {
        if(hook) return;
        observing=this;
        hook=SetWindowsHookExW(WH_MOUSE_LL,wheelHook,GetModuleHandleW(nullptr),0);
        if(!hook) {
            if(observing==this) observing=nullptr;
            control.stopAutomatic();
        }
    }
    void destroy() {
        detachHook();
        destroyBorder();
        clipboard.clear();
        subscription.Reset();
        fallbackToast.reset();
        pending={};
        if(window) {
            SetWindowLongPtrW(window,GWLP_USERDATA,0);
            DestroyWindow(window);
        }
        window=nullptr;
        toolbar.reset();
        status.clear();
        manualFallback=false;
        dragging=selecting=false;
        anchor=cursor={};
    }
    void setAutomatic(bool enabled) {
        ++wheelGeneration;
        wheel.reset();
        if(enabled && !hook) attachHook();
        if(!control.automatic()) positioned=false;
        control.setAutomatic(enabled && hook!=nullptr);
        manualFallback=false;
        SetEvent(wake);
        if(toolbar && window && shownAuto!=control.automatic() && !layout()) OnDismiss();
    }
    void command(int id) {
        if(id==Cancel) {OnDismiss();return;}
        if(selecting || action.load()) return;
        if(choosing) return;
        if(id==Toggle) {
            setAutomatic(!shownAuto);
            return;
        }
        else if(id==Save || id==SaveAs || id==Pin) {
            if(id==SaveAs && destination.empty()) {
                choosing=true;
                detachHook();
                destination=chooseFile();
                choosing=false;
                if(window && destination.empty()) attachHook();
                SetEvent(wake);
                if(!window || destination.empty()) return;
                if(!supported(destination)) {
                    destination.clear();
                    attachHook();
                    ui_d2d::ShowGlobalToastKey("scroll.extension");
                    return;
                }
                overwrite=true;
            }
            action=id;
            SetWindowTextW(window,ResolveHudText("scroll.saving").c_str());
            if(toolbar) toolbar->updateStatus(window,capture,shownAuto);
        }
        SetEvent(wake);
    }
    LRESULT handle(HWND w,UINT msg,WPARAM wp,LPARAM lp) {
        if(msg==WM_CLOSE || (msg==WM_KEYDOWN && wp==VK_ESCAPE)) {OnDismiss();return 0;}
        if(msg==wheelStep) {
            if(lp==wheelGeneration.load()) issueWheel(LOWORD(wp),HIWORD(wp)!=0);
            wheel.dispatched(GetTickCount64());
            SetEvent(wake);
            return 0;
        }
        if(selecting) {
            if(msg==WM_LBUTTONDOWN) {
                dragging=true;
                anchor=cursor={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                SetCapture(w);
                InvalidateRect(w,nullptr,TRUE);
                return 0;
            } else if(msg==WM_MOUSEMOVE && dragging) {
                cursor={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                InvalidateRect(w,nullptr,TRUE);
                return 0;
            } else if(msg==WM_LBUTTONUP && dragging) {
                dragging=false;
                cursor={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                auto r=selection();
                MapWindowPoints(w,nullptr,reinterpret_cast<POINT*>(&r),2);
                if(GetCapture()==w) ReleaseCapture();
                destroy();
                if(!valid(r)) ui_d2d::ShowGlobalToastKey("toast.scroll.invalid_region",{ui_d2d::ToastTone::Warning});
                else if(!start(r)) ui_d2d::ShowGlobalToastKey("scroll.start_failed");
                return 0;
            } else if(msg==WM_CAPTURECHANGED) {
                if(reinterpret_cast<HWND>(lp)!=w && dragging) {
                    dragging=false;
                    anchor=cursor={};
                    InvalidateRect(w,nullptr,TRUE);
                }
                return 0;
            } else if(msg==WM_RBUTTONDOWN) {OnDismiss();return 0;}
            else if(msg==WM_ERASEBKGND) {return 1;}
            else if(msg==WM_PAINT) {
                PAINTSTRUCT ps{};
                HDC dc=BeginPaint(w,&ps);
                RECT client{};
                GetClientRect(w,&client);
                HBRUSH dim=CreateSolidBrush(RGB(18,20,24));
                if(dim) {FillRect(dc,&client,dim);DeleteObject(dim);}
                SetBkMode(dc,TRANSPARENT);
                SetTextColor(dc,RGB(245,243,238));
                if(dragging) {
                    auto r=selection();
                    HBRUSH fill=CreateSolidBrush(RGB(44,50,62));
                    if(fill) {FillRect(dc,&r,fill);DeleteObject(fill);}
                    HBRUSH accent=CreateSolidBrush(RGB(217,119,87));
                    if(accent) {
                        RECT inner=r;
                        FrameRect(dc,&inner,accent);
                        InflateRect(&inner,-1,-1);
                        FrameRect(dc,&inner,accent);
                        DeleteObject(accent);
                    }
                    wchar_t dimLabel[48]{};
                    swprintf_s(dimLabel,L"%ld × %ld",r.right-r.left,r.bottom-r.top);
                    RECT tag{r.left,std::max(8L,r.top-26L),r.left+140,std::max(8L,r.top-26L)+22};
                    DrawTextW(dc,dimLabel,-1,&tag,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
                } else {
                    const auto prompt=ResolveHudText("scroll.select_region");
                    const UINT flags=DT_CENTER|DT_WORDBREAK|DT_NOPREFIX|
                        (ui_d2d::IsRtlHudLanguage(ui_d2d::CurrentAppearance().language)?DT_RTLREADING:0u);
                    RECT bounds=client;
                    DrawTextW(dc,prompt.c_str(),-1,&bounds,flags|DT_CALCRECT);
                    client.top+=std::max(0L,(client.bottom-client.top-(bounds.bottom-bounds.top))/2);
                    DrawTextW(dc,prompt.c_str(),-1,&client,flags);
                }
                EndPaint(w,&ps);return 0;
            }
        } else if(msg==WM_COMMAND) {command(LOWORD(wp));return 0;}
        else if(msg==progress) {
            if(!toolbar || action.load()) return 0;
            const bool wasAuto=shownAuto;
            if(shownAuto!=control.automatic() && !layout()) {OnDismiss();ui_d2d::ShowGlobalToastKey("common.failed");return 0;}
            if(shownAuto) manualFallback=false;
            if((lp&8) && wasAuto && !shownAuto) manualFallback=true;
            if((lp&4) && !shownAuto) {
                manualFallback=true;
                if(!fallbackToast) fallbackToast.emplace();
                auto& toast=*fallbackToast;
                if((toast.Hwnd() || toast.Initialize()) && SetWindowDisplayAffinity(toast.Hwnd(),WDA_EXCLUDEFROMCAPTURE))
                    toast.ShowKey("toast.scroll.manual_fallback",{ui_d2d::ToastTone::Warning});
            }
            {
                std::lock_guard lock(previewMutex);
                if(!pending.pixels.empty()) {
                    toolbar->updatePreview(std::move(pending),pendingRows);
                    InvalidateRect(w,nullptr,FALSE);
                }
            }
            const auto rows=std::to_wstring(wp);
            const std::wstring_view height=rows;
            const auto title=ResolveHudText(shownAuto?"scroll.auto":manualFallback?"scroll.fallback":"scroll.manual")+
                L" · "+ui_d2d::FormatHudText("scroll.height",{&height,1})+L" · "+
                ResolveHudText((lp&3)==2?"scroll.limit":(lp&3)==1?"scroll.overlap":
                    (lp&3)==3?"scroll.stitched":shownAuto?"scroll.hover":
                    manualFallback?"scroll.finish_manual":"scroll.scroll_save");
            if(status!=title) {
                status=title;
                SetWindowTextW(w,status.c_str());
                if(!toolbar->updateStatus(w,capture,shownAuto)) {OnDismiss();ui_d2d::ShowGlobalToastKey("common.failed");return 0;}
            }
            return 0;
        } else if(msg==complete) {
            if(worker.joinable()) worker.join();
            const bool copied=wp==Save && clipboard.publish(w);
            destroy();
            const std::wstring_view savedPath=output.native();
            if(!wp) {
                ui_d2d::ShowGlobalToastKey("scroll.capture_failed",{ui_d2d::ToastTone::Error});
            } else {
                if(wp==Save) {
                    if(copied) ui_d2d::ShowGlobalToastKey("toast.scroll.copied",{ui_d2d::ToastTone::Success});
                    else ui_d2d::ShowGlobalToastKey("scroll.copy_saved",{ui_d2d::ToastTone::Warning},{&savedPath,1});
                    return 0;
                }
                if(wp==Pin) {
                    auto utf=output.u8string();
                    std::string payload(reinterpret_cast<const char*>(utf.data()),utf.size());
                    if(bus.Dispatch(Summon{ToolId::Pin,payload})==Status::Ok) {
                        ui_d2d::ShowGlobalToastKey("toast.pin.created",{ui_d2d::ToastTone::Success});
                        return 0;
                    }
                }
                if(wp==Pin) ui_d2d::ShowGlobalToastKey("scroll.pin_saved",{ui_d2d::ToastTone::Warning},{&savedPath,1});
                else ui_d2d::ShowGlobalToast(ResolveHudText("toast.scroll.saved")+L" · \u2068"+output.native()+L"\u2069",
                    {ui_d2d::ToastTone::Success});
            }
            return 0;
        } else if(toolbar) {
            switch(msg) {
            case WM_SETCURSOR:
                SetCursor(LoadCursorW(nullptr,IDC_ARROW));
                return TRUE;
            case WM_NCHITTEST: {
                POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                ScreenToClient(w,&p);
                return toolbar->caption(p)?HTCAPTION:HTCLIENT;
            }
            case WM_KILLFOCUS:toolbar->key(w,0);return 0;
            case WM_KEYDOWN:
                if(!(lp & (1LL<<30)))
                    if(int id=toolbar->key(w,wp)) command(id);
                return 0;
            case WM_ERASEBKGND:return 1;
            case WM_SIZE:toolbar->lost();return 0;
            case WM_DPICHANGED: {
                const float nextScale=static_cast<float>(HIWORD(wp))/96.f;
                if(nextScale>0.f && std::abs(nextScale-toolbar->dpiScale())<=1e-4f) return 0;
                if(!layout()) {OnDismiss();ui_d2d::ShowGlobalToastKey("common.failed",{ui_d2d::ToastTone::Error});}
                return 0;
            }
            case themeChanged:case WM_SETTINGCHANGE:case WM_DISPLAYCHANGE:
                if(msg==themeChanged) overrideTheme=nullptr;
                if(msg==WM_SETTINGCHANGE) ui_d2d::RefreshSystemThemeIfNeeded();
                if(!layout()) {OnDismiss();ui_d2d::ShowGlobalToastKey("common.failed",{ui_d2d::ToastTone::Error});}
                else if(borderWindow) InvalidateRect(borderWindow,nullptr,FALSE);
                return 0;
            case WM_PAINT:
                if(!toolbar->paint(w)) {OnDismiss();ui_d2d::ShowGlobalToastKey("common.failed",{ui_d2d::ToastTone::Error});}
                return 0;
            case WM_MOUSEMOVE:case WM_MOUSELEAVE:case WM_CAPTURECHANGED:
            case WM_LBUTTONDOWN:case WM_LBUTTONUP:
                if(int id=toolbar->pointer(w,msg,lp)) command(id);
                return 0;
            }
        }
        return DefWindowProcW(w,msg,wp,lp);
    }

    bool deliver(Stitch& stitch,int requested) {
        if(requested==SaveAs) {
            auto temp=destination.parent_path()/output.filename();
            temp.replace_extension(destination.extension());
            if(!stitch.save(temp)) return false;
            if(!MoveFileExW(temp.c_str(),destination.c_str(),MOVEFILE_WRITE_THROUGH|(overwrite?MOVEFILE_REPLACE_EXISTING:0))) {
                DeleteFileW(temp.c_str());
                return false;
            }
            output=destination;
            return true;
        }
        if(!stitch.save(output)) return false;
        if(requested==Save) stitch.prepareClipboard(output,clipboard);
        return true;
    }
    void run(RECT r) noexcept {
        int result=0;
        try {
            Stitch stitch(output.parent_path());
            Hybrid hybrid;
            DesktopRetry retry;
            int blanks=0;
            DWORD manualWaitMs=75;
            bool wasAutoLoop=false;
            while(action.load()!=Cancel) {
                if(trimRequested.exchange(false,std::memory_order_acq_rel)) retry.trim();
                const int preRequested=action.load();
                if(preRequested==Save || preRequested==SaveAs || preRequested==Pin) {
                    if(stitch.rows()>0) {
                        if(deliver(stitch,preRequested)) result=preRequested;
                        break;
                    }
                }
                if(choosing || (control.suspended() && preRequested==0)) {WaitForSingleObject(wake,INFINITE);continue;}
                const auto generation=wheelGeneration.load();
                const auto delay=wheel.wait(GetTickCount64());
                if(!preRequested && control.automatic() && delay) {
                    WaitForSingleObject(wake,delay);
                    continue;
                }
                auto frame=grab(r);
                bool usable=nonBlack(frame);
                if(!usable) {
                    frame=retry.grab(r);
                    usable=nonBlack(frame);
                }
                if(choosing || (control.suspended() && !action.load())) continue;
                if(!usable) {
                    if(++blanks<5) {WaitForSingleObject(wake,80);continue;}
                    if(!stitch.rows()) break;
                    control.stopAutomatic();
                } else blanks=0;
                auto m=blanks?Match{Motion::Uncertain}:stitch.append(std::move(frame));
                if(m.motion==Motion::Error) break;
                const int requested=action.load();
                if(requested==Cancel) return;
                if(requested==Save || requested==SaveAs || requested==Pin) {
                    if(deliver(stitch,requested)) result=requested;
                    break;
                }
                const bool isAuto=control.automatic();
                if(isAuto && !wasAutoLoop) {
                    hybrid.quiet=0;
                    hybrid.issued=false;
                    hybrid.hold=0;
                }
                wasAutoLoop=isAuto;
                auto next=Hybrid::Decision::Observe;
                bool fallback=false;
                if(isAuto) {
                    next=hybrid.observe(m,r.bottom-r.top,GetTickCount64());
                    fallback=next==Hybrid::Decision::Pause && control.stopAutomatic();
                }
                const bool takeover=manualInput.exchange(false);
                if(takeover) {
                    fallback=false;
                    hybrid.hold=GetTickCount64()+900;
                } else if(isAuto && next==Hybrid::Decision::Wheel && control.automatic()) {
                    wheel.posted();
                    hybrid.issued=PostMessageW(window,wheelStep,MAKEWPARAM(hybrid.notches,hybrid.quiet>0),generation)!=FALSE;
                    if(!hybrid.issued) {
                        wheel.reset();
                        fallback=control.stopAutomatic();
                    }
                }
                if(m.motion==Motion::Added) {
                    std::lock_guard lock(previewMutex);
                    pending=stitch.preview();
                    pendingRows=stitch.rows();
                }
                const int state=m.motion==Motion::Limit?2:m.motion==Motion::Added?3:
                    (m.motion==Motion::Uncertain || m.motion==Motion::Backward?1:0);
                PostMessageW(window,progress,stitch.rows(),state|(fallback?4:0)|(takeover?8:0));
                if(control.automatic()) {
                    manualWaitMs=75;
                    if(!hybrid.issued) WaitForSingleObject(wake,150);
                } else {
                    manualWaitMs=control.manualInterval(manualWaitMs,m.motion,takeover);
                    WaitForSingleObject(wake,manualWaitMs);
                }
            }
        } catch(...) {result=0;}
        if(action.load()!=Cancel) PostMessageW(window,complete,result,0);
    }
    bool create(RECT r,bool pick) {
        DpiScope dpi;
        WNDCLASSW c{};
        c.hInstance=GetModuleHandleW(nullptr);
        c.lpfnWndProc=proc; c.lpszClassName=className;
        c.hCursor=LoadCursorW(nullptr,IDC_CROSS);
        c.hbrBackground=GetSysColorBrush(COLOR_WINDOW);
        if(!RegisterClassW(&c) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
        selecting=pick;
        if(pick) {
            dragging=false;
            anchor=cursor={};
        }
        const auto w=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|(pick?WS_EX_LAYERED:0),
            className,ResolveHudText("scroll.title").c_str(),WS_POPUP,r.left,r.top,
            r.right-r.left,r.bottom-r.top,nullptr,nullptr,c.hInstance,this);
        window=w;
        return w!=nullptr;
    }
    bool start(RECT r) {
        if(!wake) return false;
        auto dir=outputFolder();
        if(dir.empty()) return false;
        static std::atomic<uint64_t> seq{};
        output=dir/(L"Scroll-"+std::to_wstring(GetTickCount64())+L"-"+std::to_wstring(GetCurrentProcessId())+
                    L"-"+std::to_wstring(++seq)+L".png");
        destination.clear();
        positioned=overwrite=false;
        ++wheelGeneration;
        wheel.reset();
        choosing=manualInput=false;
        trimRequested=false;
        target=WindowFromPoint({(r.left+r.right)/2,(r.top+r.bottom)/2});
        capture=r;
        if(!create(r,false)) return false;
        subscription=ui_d2d::SubscribeAppearanceWindow(window,themeChanged);
        toolbar.emplace();
        toolbar->enablePreview();
        if(!layout()) {destroy();return false;}
        createBorder(r);
        action=0;
        ResetEvent(wake);
        ShowWindow(window,SW_SHOW);
        SetFocus(window);
        attachHook();
        worker=std::thread([this,r]{run(r);});
        return true;
    }
public:
    explicit Scroll(CommandBus& b):bus(b){}
    ~Scroll() override {OnDismiss();if(wake) CloseHandle(wake);}
    Status invalidRegion() {
        ui_d2d::ShowGlobalToastKey("toast.scroll.invalid_region",{ui_d2d::ToastTone::Warning});
        return Status::InvalidArgument;
    }
    Status OnSummon(const Summon& s) noexcept override {
        try {
            auto arg=s.payload;
            if(arg.starts_with("theme ")) return changeTheme(arg);
            if(arg=="cancel") {OnDismiss();return Status::Ok;}
            if(arg.starts_with("save ") || arg.starts_with("finish ") || arg.starts_with("export ")) {
                if(!worker.joinable() || action || choosing) return Status::Busy;
                arg.remove_prefix(arg.find(' ')+1);
                if(arg.empty() || arg.size()>131072 || arg.find('\0')!=arg.npos) return Status::InvalidArgument;
                std::wstring wide(arg.size(),L'\0');
                const int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,arg.data(),int(arg.size()),wide.data(),int(wide.size()));
                if(n<=0) return Status::InvalidArgument;
                wide.resize(size_t(n));
                fs::path path(std::move(wide));
                if(!path.is_absolute() || !supported(path) || fs::exists(path)) return Status::InvalidArgument;
                destination=std::move(path);
                command(SaveAs);
                return Status::Ok;
            }
            if(arg=="saveas") {
                if(!worker.joinable() || action || choosing) return Status::Busy;
                command(SaveAs);
                return Status::Ok;
            }
            if(arg=="finish" || arg=="pin" || arg=="pause" || arg=="resume") {
                if(!worker.joinable() || action.load() || choosing) return Status::Busy;
                if(arg=="finish" || arg=="pin") command(arg=="pin"?Pin:Save);
                else setAutomatic(arg=="resume");
                return Status::Ok;
            }
            if(window) return Status::Busy;
            if(arg.empty() || arg=="auto" || arg=="manual") {
                control.begin(arg);
                if(!create(desktop(),true)) return Status::Failed;
                SetLayeredWindowAttributes(window,0,128,LWA_ALPHA);
                ShowWindow(window,SW_SHOW);
                SetForegroundWindow(window);
                return Status::Ok;
            }
            std::istringstream input{std::string(arg)};
            std::string mode,extra;
            int x,y,w,h;
            if(!(input>>mode>>x>>y>>w>>h) || input>>extra || (mode!="auto" && mode!="manual")
                || w<64 || h<64 || w>16384 || h>16384 || x>INT_MAX-w || y>INT_MAX-h) return invalidRegion();
            RECT r{x,y,x+w,y+h};
            if(!valid(r)) return invalidRegion();
            control.begin(mode);
            if(start(r)) return Status::Ok;
            ui_d2d::ShowGlobalToastKey("scroll.start_failed",{ui_d2d::ToastTone::Error});
            return Status::Failed;
        } catch(...) {OnDismiss();return Status::Failed;}
    }
    void OnUnhook() noexcept override { detachHook(); }
    void OnDismiss() noexcept override {
        stopWorker();
        destroy();
    }
    void OnTrimMemory(TrimLevel level) noexcept override {
        trimRequested.store(true,std::memory_order_release);
        if(level==TrimLevel::Critical && worker.joinable()) control.suspend();
        if(wake) SetEvent(wake);
        ui_d2d::TrimGraphicsMemory();
    }
    void OnPowerStateChange(PowerState state) noexcept override {if(state==PowerState::Suspend) OnDismiss();}
};
}
Status Register(CommandBus& bus) noexcept {
    try {return bus.Register(ToolId::ScrollCapture,std::make_unique<Scroll>(bus));}
    catch(...) {return Status::Failed;}
}
}

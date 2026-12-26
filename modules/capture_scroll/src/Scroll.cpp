// Purpose: Hybrid capture controller, screen selection and CommandBus delivery.
// Entry: Register.
// Thread: Host UI and single capture worker.
// Ownership: Module instance.
// Dependencies: Win32, C++20.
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
        shownAuto=automatic.load();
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
    std::atomic<bool> automatic{};
    std::atomic<bool> userPaused{};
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
    std::atomic<bool> manualWheel{},choosing{};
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
        if(code==HC_ACTION && wp==WM_MOUSEWHEEL && observing) {
            auto& event=*reinterpret_cast<MSLLHOOKSTRUCT*>(lp);
            auto& s=*observing;
            if(Hybrid::physicalWheel(s.capture,event) && !s.userPaused.load()) {
                (void)s.automatic.exchange(false);
                s.manualWheel=true;
                SetEvent(s.wake);
            }
        }
        return CallNextHookEx(nullptr,code,wp,lp);
    }
    void issueWheel(int notches,bool retry) {
        if(!automatic || action || choosing) return;
        POINT p{(capture.left+capture.right)/2,(capture.top+capture.bottom)/2};
        if(!target || !IsWindow(target) || WindowFromPoint(p)!=target ||
           GetAsyncKeyState(VK_CONTROL)<0 || GetAsyncKeyState(VK_SHIFT)<0) {
            automatic=false;
            return;
        }
        const auto foreground=GetForegroundWindow();
        const bool active=foreground==window || foreground==GetAncestor(target,GA_ROOT);
        if(!positioned && active) {
            positioned=SetCursorPos(p.x,p.y)!=FALSE;
        }
        POINT pointer{};
        bool over=positioned && GetCursorPos(&pointer) && PtInRect(&capture,pointer) && WindowFromPoint(pointer)==target;
        INPUT input{};
        input.type=INPUT_MOUSE;
        input.mi.dwFlags=MOUSEEVENTF_WHEEL;
        input.mi.mouseData=DWORD(-notches*WHEEL_DELTA);
        if(!retry && active && over && automatic &&
           SendInput(1,&input,sizeof(input))==1) return;
        if(automatic && !PostMessageW(target,WM_MOUSEWHEEL,MAKEWPARAM(0,-notches*WHEEL_DELTA),MAKELPARAM(p.x,p.y)))
            automatic=false;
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
    }
    void attachHook() noexcept {
        if(hook) return;
        observing=this;
        hook=SetWindowsHookExW(WH_MOUSE_LL,wheelHook,GetModuleHandleW(nullptr),0);
        if(!hook) {
            if(observing==this) observing=nullptr;
            automatic=false;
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
        userPaused=false;
        dragging=selecting=false;
        anchor=cursor={};
    }
    void command(int id) {
        if(id==Cancel) {OnDismiss();return;}
        if(selecting || action.load()) return;
        if(choosing) return;
        if(id==Toggle) {
            positioned=false;
            const bool nextAuto=!automatic.load();
            automatic=nextAuto;
            userPaused=!nextAuto;
            if(toolbar && window) {
                (void)layout();
                const bool zh=ui_d2d::CurrentAppearance().language.starts_with("zh");
                if(!nextAuto) {
                    status=ui_d2d::ResolveHudText("capture.pause")+L" · "+(zh?L"已暂停，点击开始继续":L"Paused · Click Start to resume");
                    SetWindowTextW(window,status.c_str());
                    (void)toolbar->updateStatus(window,capture,false);
                }
            }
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
                    const bool zh=ui_d2d::CurrentAppearance().language.starts_with("zh");
                    ui_d2d::ShowGlobalToast(zh?L"请选择 PNG 或 BMP 扩展名":L"Choose a PNG or BMP file extension");
                    return;
                }
                overwrite=true;
            }
            action=id;
            const bool zh=ui_d2d::CurrentAppearance().language.starts_with("zh");
            SetWindowTextW(window,zh?L"正在保存长图…":L"Saving scroll capture…");
            if(toolbar) toolbar->updateStatus(window,capture,shownAuto);
        }
        SetEvent(wake);
    }
    LRESULT handle(HWND w,UINT msg,WPARAM wp,LPARAM lp) {
        if(msg==WM_CLOSE || (msg==WM_KEYDOWN && wp==VK_ESCAPE)) {OnDismiss();return 0;}
        if(msg==wheelStep) {issueWheel(int(wp),lp!=0);return 0;}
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
                else if(!start(r)) ui_d2d::ShowGlobalToast(L"无法开始长截图，请检查保存目录和选区");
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
                const bool zh=ui_d2d::CurrentAppearance().language.starts_with("zh");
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
                    const wchar_t* prompt=zh?L"拖动框选长截屏区域 · 右键或 Esc 取消":L"Drag to select scroll region · Right-click or Esc to cancel";
                    DrawTextW(dc,prompt,-1,&client,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
                }
                EndPaint(w,&ps);return 0;
            }
        } else if(msg==WM_COMMAND) {command(LOWORD(wp));return 0;}
        else if(msg==progress) {
            if(!toolbar || action.load()) return 0;
            if(shownAuto!=automatic.load() && !layout()) {OnDismiss();ui_d2d::ShowGlobalToastKey("common.failed");return 0;}
            if(shownAuto) manualFallback=false;
            if((lp&8) && !shownAuto) manualFallback=true;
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
            const bool zh=ui_d2d::CurrentAppearance().language.starts_with("zh");
            const auto title=std::wstring(shownAuto?(zh?L"自动":L"Auto"):manualFallback?(zh?L"已转手动":L"Manual fallback"):(zh?L"手动":L"Manual"))+
                L" · "+std::to_wstring(wp)+(zh?L" 像素 · ":L" px · ")+
                ((lp&3)==2?(zh?L"已达上限，请保存":L"Limit reached, please save"):
                 (lp&3)==1?(zh?L"请回滚至重叠区域":L"Scroll back to overlap"):
                 (lp&3)==3?(zh?L"已拼接":L"Stitched"):
                 shownAuto?(zh?L"指向选区滚动":L"Hover region to scroll"):
                 manualFallback?(zh?L"手动滚动或完成":L"Scroll manually or finish"):
                 (zh?L"滚动或保存":L"Scroll or save"));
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
            const bool zh=ui_d2d::CurrentAppearance().language.starts_with("zh");
            if(!wp) {
                ui_d2d::ShowGlobalToast(zh?L"长图采集或写入失败，请检查磁盘空间":L"Scroll capture or save failed; check disk space",{ui_d2d::ToastTone::Error});
            } else {
                if(wp==Save) {
                    if(copied) ui_d2d::ShowGlobalToastKey("toast.scroll.copied",{ui_d2d::ToastTone::Success});
                    else ui_d2d::ShowGlobalToast((zh?L"复制失败，已保存到 ":L"Copy failed, saved to ")+output.wstring(),{ui_d2d::ToastTone::Warning});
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
                ui_d2d::ShowGlobalToast((wp==Pin?(zh?L"贴图失败，长图已保存 · ":L"Pin failed, saved · "):(ui_d2d::ResolveHudText("toast.scroll.saved")+L" · "))+output.wstring(),
                    {wp==Pin?ui_d2d::ToastTone::Warning:ui_d2d::ToastTone::Success});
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
            DWORD manualWaitMs=150;
            while(action.load()!=Cancel) {
                if(trimRequested.exchange(false,std::memory_order_acq_rel)) retry.trim();
                const int preRequested=action.load();
                if(preRequested==Save || preRequested==SaveAs || preRequested==Pin) {
                    if(stitch.rows()>0 && deliver(stitch,preRequested)) {result=preRequested;break;}
                }
                if(choosing || (userPaused.load() && preRequested==0)) {WaitForSingleObject(wake,INFINITE);continue;}
                auto frame=grab(r);
                bool usable=nonBlack(frame);
                if(!usable) {
                    frame=retry.grab(r);
                    usable=nonBlack(frame);
                }
                if(choosing || userPaused.load()) continue;
                if(!usable) {
                    if(++blanks<5) {WaitForSingleObject(wake,80);continue;}
                    if(!stitch.rows()) break;
                    automatic=false;
                } else blanks=0;
                auto m=blanks?Match{Motion::Uncertain}:stitch.append(std::move(frame));
                if(m.motion==Motion::Error) break;
                const int requested=action.load();
                if(requested==Cancel) return;
                if(requested==Save || requested==SaveAs || requested==Pin) {
                    if(deliver(stitch,requested)) result=requested;
                    break;
                }
                auto next=hybrid.observe(m,r.bottom-r.top,GetTickCount64());
                bool fallback=next==Hybrid::Decision::Pause && automatic.exchange(false);
                const bool takeover=manualWheel.exchange(false);
                if(takeover) {
                    fallback=false;
                    hybrid.hold=GetTickCount64()+900;
                } else if(next==Hybrid::Decision::Wheel && automatic) {
                    hybrid.issued=PostMessageW(window,wheelStep,hybrid.notches,hybrid.quiet>0)!=FALSE;
                    if(!hybrid.issued) fallback=automatic.exchange(false);
                }
                if(m.motion==Motion::Added) {
                    std::lock_guard lock(previewMutex);
                    pending=stitch.preview();
                    pendingRows=stitch.rows();
                }
                const int state=m.motion==Motion::Limit?2:m.motion==Motion::Added?3:
                    (m.motion==Motion::Uncertain || m.motion==Motion::Backward?1:0);
                PostMessageW(window,progress,stitch.rows(),state|(fallback?4:0)|(takeover?8:0));
                if(userPaused.load()) {
                    WaitForSingleObject(wake,INFINITE);
                } else if(automatic.load()) {
                    manualWaitMs=150;
                    WaitForSingleObject(wake,hybrid.issued?260:150);
                } else {
                    if(m.motion==Motion::Added || takeover) manualWaitMs=150;
                    else manualWaitMs=std::min<DWORD>(manualWaitMs*2,2000);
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
            className,L"长截图",WS_POPUP,r.left,r.top,
            r.right-r.left,r.bottom-r.top,nullptr,nullptr,c.hInstance,this);
        window=w;
        return w!=nullptr;
    }
    bool start(RECT r) {
        if(!wake) return false;
        auto dir=outputFolder();
        if(dir.empty()) return false;
        output=dir/(L"Scroll-"+std::to_wstring(GetTickCount64())+L"-"+std::to_wstring(GetCurrentProcessId())+L".png");
        destination.clear();
        positioned=overwrite=false;
        choosing=manualWheel=false;
        userPaused=false;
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
                fs::path path(std::u8string(reinterpret_cast<const char8_t*>(arg.data()),arg.size()));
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
                if(!worker.joinable() || action.load()) return Status::Busy;
                if(arg=="finish" || arg=="pin") command(arg=="pin"?Pin:Save);
                else {
                    positioned=false;
                    const bool resume=arg=="resume";
                    automatic=resume;
                    userPaused=!resume;
                    SetEvent(wake);
                }
                return Status::Ok;
            }
            if(window) return Status::Busy;
            if(arg.empty() || arg=="auto" || arg=="manual") {
                automatic=arg!="manual";
                userPaused=false;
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
            automatic=mode=="auto";
            if(start(r)) return Status::Ok;
            ui_d2d::ShowGlobalToast(L"无法开始长截图，请检查保存目录和选区",{ui_d2d::ToastTone::Error});
            return Status::Failed;
        } catch(...) {OnDismiss();return Status::Failed;}
    }
    void OnDismiss() noexcept override {
        stopWorker();
        destroy();
    }
    void OnTrimMemory(TrimLevel level) noexcept override {
        trimRequested.store(true,std::memory_order_release);
        if(level==TrimLevel::Critical) {automatic=false;userPaused=true;}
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

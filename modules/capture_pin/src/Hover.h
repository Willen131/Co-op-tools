// Purpose: No-activate pin actions and numbered colour palette.
// Entry: Hover::open, pinAction.
// Layer: capture_pin
// Thread: Host UI.
// Ownership: The pin owns this popup and receives deferred commands.
// Failure: Dismiss the popup without changing the image.
#pragma once
#include "Window.h"
#include <array>
#include <string>
#include <utility>

namespace coop::capture_pin {
constexpr UINT pinAction=WM_APP+622, pinTheme=WM_APP+623;
constexpr UINT leaveDue=WM_APP+624;
constexpr wchar_t hoverClass[]=L"CoopTools.Pin.Hover";
class Hover {
    using Icon=ui_d2d::IconId;
    struct Cell {
        int id;
        D2D1_RECT_F box;
        std::optional<Icon> icon;
        std::wstring label,tip;
        bool active;
        unsigned rgb{};
    };
    HWND hwnd{},pin{};
    PTP_TIMER leave{};
    inline static UINT_PTR nextTicket{};
    std::atomic<UINT_PTR> ticket{};
    static void CALLBACK expired(PTP_CALLBACK_INSTANCE,void* context,PTP_TIMER) noexcept {
        auto& bar=*static_cast<Hover*>(context);
        PostMessageW(bar.pin,leaveDue,bar.ticket.load(std::memory_order_acquire),0);
    }
    float scale=1;
    int page{},hot=-1,pressed=-1;
    ULONGLONG revealStart{};
    ZoomClock revealClock;
    float width{},height{};
    std::wstring percent;
    std::vector<Cell> cells;
    ui_d2d::AcrylicSurface surface;
    ui_d2d::SvgIconCache cache;
    ui_d2d::AcrylicTooltipWindow tip;
    ui_d2d::AppearanceSubscription subscription;
    Microsoft::WRL::ComPtr<IDWriteFactory> write;
    void reset() {
        cache.Reset();
        surface.Reset();
    }
    bool paint() {
        using namespace ui_d2d;
        RECT r{};
        GetClientRect(hwnd,&r);
        const auto& theme=CurrentThemeTokens();
        const auto& mat=GetAcrylicMaterial(theme);
        if(!surface.IsInitialized() && FAILED(surface.Initialize(hwnd,r.right,r.bottom,{mat.mode}))) return false;
        if(!cache.IsInitialized() && FAILED(cache.Initialize(surface.D2DFactory()))) return false;
        ID2D1RenderTarget* rt{};
        if(FAILED(surface.BeginDraw(&rt))) return false;
        rt->SetDpi(scale*96,scale*96);
        rt->Clear(D2D1::ColorF(0,0.f));
        Microsoft::WRL::ComPtr<ID2D1Layer> layer;
        if(revealStart && SUCCEEDED(rt->CreateLayer(nullptr,&layer))) {
            const auto t=std::min(1.f,float(GetTickCount64()-revealStart)/140.f);
            auto params=D2D1::LayerParameters();
            params.opacity=1.f-(1.f-t)*(1.f-t);
            rt->PushLayer(params,layer.Get());
        }
        HRESULT hr=DrawAcrylicPanel(rt,{1,1,width-1,height-1},mat,mat.cornerRadiusDip,nullptr,true,
                                    surface.ActiveTier()!=WindowsBackdropTier::Win11DwmAcrylic);
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> ink;
        if(SUCCEEDED(hr)) hr=rt->CreateSolidColorBrush(mat.text,&ink);
        Microsoft::WRL::ComPtr<IDWriteTextFormat> mono;
        if(SUCCEEDED(hr)) hr=CreateHudTextFormat(write.Get(),L"100% H",theme.typography.monoFontFamily,
            12.f,DWRITE_FONT_WEIGHT_SEMI_BOLD,true,&mono);
        if(SUCCEEDED(hr)) {
            mono->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            mono->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            mono->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        for(int i=0;SUCCEEDED(hr) && i<int(cells.size());++i) {
            auto& c=cells[i];
            if(c.id==3 || c.id==7 || c.id==21)
                hr=DrawAcrylicSeparator(rt,{c.box.left-10,10,c.box.left,38},true,mat);
            if(c.id==7) {
                auto radius=theme.radii.control;
                ink->SetColor(theme.colors.tile);
                rt->FillRoundedRectangle({{c.box.left,7,c.box.left+118,41},radius,radius},ink.Get());
                ink->SetColor(theme.colors.text);
                rt->DrawText(percent.data(),static_cast<UINT32>(percent.size()),mono.Get(),
                    {c.box.right,7,c.box.right+46,41},ink.Get());
            }
            if(c.id==10) hr=DrawAcrylicSeparator(rt,{8,45,width-8,49},false,mat);
            using S=GhostButtonState;
            auto state=i==pressed?S::Pressed:c.active?(i==hot?S::SelectedHovered:S::Selected):
                       i==hot?S::Hovered:S::Normal;
            auto body=c.box;
            if(SUCCEEDED(hr)) hr=DrawGhostIconButton(rt,write.Get(),&cache,body,{c.icon,c.label},mat,theme,state);
            if(c.id==2 && !c.icon) {
                ink->SetColor(mat.text);
                for(float dx:{13.f,21.f}) rt->FillRoundedRectangle(
                    {{c.box.left+dx,17,c.box.left+dx+3,31},1,1},ink.Get());
            }
            if(c.rgb) {
                ink->SetColor(D2D1::ColorF(c.rgb));
                rt->FillRoundedRectangle({{c.box.left+6,c.box.top+3,c.box.right-6,c.box.top+7},2,2},ink.Get());
            }
        }
        if(layer) rt->PopLayer();
        return SUCCEEDED(surface.EndDraw()) && SUCCEEDED(hr);
    }
    void tooltip() {
        tip.Hide();
        if(hot<0 || !IsWindowVisible(hwnd)) return;
        RECT r{};
        GetWindowRect(hwnd,&r);
        MONITORINFO m{sizeof(m)};
        if(!GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&m)) return;
        const auto& c=cells[hot];
        ui_d2d::TooltipSpec spec{};
        spec.label=c.tip;
        spec.dpiScale=scale;
        spec.anchorRectPx={r.left+c.box.left*scale,r.top+c.box.top*scale,
                           r.left+c.box.right*scale,r.top+c.box.bottom*scale};
        spec.toolbarRectPx={float(r.left),float(r.top),float(r.right),float(r.bottom)};
        spec.viewportRectPx={float(m.rcWork.left),float(m.rcWork.top),float(m.rcWork.right),float(m.rcWork.bottom)};
        if(tip.Hwnd() || tip.Initialize()) tip.Show(spec);
    }
    int hit(LPARAM lp) const {
        float x=GET_X_LPARAM(lp)/scale,y=GET_Y_LPARAM(lp)/scale;
        for(int i=0;i<int(cells.size());++i) {
            auto r=cells[i].box;
            if(x>=r.left && y>=r.top && x<r.right && y<r.bottom) return i;
        }
        return -1;
    }
    static LRESULT CALLBACK proc(HWND w,UINT msg,WPARAM wp,LPARAM lp) noexcept {
        auto self=reinterpret_cast<Hover*>(GetWindowLongPtrW(w,GWLP_USERDATA));
        if(msg==WM_NCCREATE) {
            self=static_cast<Hover*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            self->hwnd=w;
            SetWindowLongPtrW(w,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(self) try {
            auto& bar=*self;
            switch(msg) {
            case WM_ERASEBKGND:return 1;
            case WM_MOUSEACTIVATE:return MA_NOACTIVATE;
            case WM_DPICHANGED: {
                const float nextScale=static_cast<float>(LOWORD(wp))/96.f;
                if(nextScale>0.f && std::abs(nextScale-bar.scale)>1e-4f) {
                    bar.scale=nextScale;
                    bar.tip.Hide();
                    bar.reset();
                    if(const auto* suggested=reinterpret_cast<const RECT*>(lp)) {
                        SetWindowPos(w,HWND_TOPMOST,suggested->left,suggested->top,
                            suggested->right-suggested->left,suggested->bottom-suggested->top,
                            SWP_NOACTIVATE|SWP_NOZORDER);
                    }
                    InvalidateRect(w,nullptr,FALSE);
                }
                return 0;
            }
            case pinTheme:case WM_SETTINGCHANGE:
                if(msg==WM_SETTINGCHANGE) ui_d2d::RefreshSystemThemeIfNeeded();
                bar.tip.Hide();bar.reset();InvalidateRect(w,nullptr,FALSE);return 0;
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                BeginPaint(w,&ps);
                bool ok=bar.paint();
                EndPaint(w,&ps);
                if(!ok) {bar.reset();ShowWindow(w,SW_HIDE);}
                return 0;
            }
            case zoomTick:
                bar.revealClock.acknowledge();
                if(!bar.revealStart) return 0;
                if(GetTickCount64()-bar.revealStart>=140) {
                    bar.revealClock.stop();
                    bar.revealStart=0;
                }
                InvalidateRect(w,nullptr,FALSE);
                return 0;
            case WM_SHOWWINDOW:
                if(!wp) {bar.revealClock.stop();bar.revealStart=0;}
                break;
            case WM_MOUSEMOVE:case WM_MOUSELEAVE: {
                if(msg==WM_MOUSEMOVE) {
                    TRACKMOUSEEVENT t{sizeof(t),TME_LEAVE,w,0};
                    TrackMouseEvent(&t);
                    bar.cancelLeave();
                } else {bar.armLeave(280);}
                int i=msg==WM_MOUSELEAVE?-1:bar.hit(lp);
                if(bar.hot!=i) {bar.hot=i;bar.tooltip();InvalidateRect(w,nullptr,FALSE);}
                return 0;
            }
            case WM_LBUTTONDOWN:
                bar.pressed=bar.hit(lp);SetCapture(w);InvalidateRect(w,nullptr,FALSE);return 0;
            case WM_LBUTTONUP: {
                const int i=std::exchange(bar.pressed,-1);
                if(GetCapture()==w) ReleaseCapture();
                if(i>=0 && i<int(bar.cells.size()) && i==bar.hit(lp)) {
                    PostMessageW(bar.pin,pinAction,bar.cells[i].id,0);
                }
                return 0;
            }
            case WM_CAPTURECHANGED:bar.pressed=-1;InvalidateRect(w,nullptr,FALSE);return 0;
            case WM_NCDESTROY:
                bar.cancelLeave();
                bar.revealClock.stop();
                bar.subscription.Reset();bar.tip.Shutdown();bar.reset();bar.hwnd=nullptr;
                SetWindowLongPtrW(w,GWLP_USERDATA,0);break;
            }
        } catch(...) {ShowWindow(w,SW_HIDE);return 0;}
        return DefWindowProcW(w,msg,wp,lp);
    }
public:
    void cancelLeave() noexcept {
        if(!ticket.load(std::memory_order_acquire)) return;
        SetThreadpoolTimer(leave,nullptr,0,0);
        WaitForThreadpoolTimerCallbacks(leave,TRUE);
        ticket.store(0,std::memory_order_release);
    }
    void armLeave(int ms) {
        cancelLeave();
        if(!leave) leave=CreateThreadpoolTimer(expired,this,nullptr);
        if(!leave) {ShowWindow(hwnd,SW_HIDE);return;}
        ticket.store(++nextTicket,std::memory_order_release);
        LARGE_INTEGER delay{};
        delay.QuadPart=-10000LL*ms;
        FILETIME due{delay.LowPart,static_cast<DWORD>(delay.HighPart)};
        SetThreadpoolTimer(leave,&due,0,0);
    }
    bool due(WPARAM id) const {
        const auto cur=ticket.load(std::memory_order_acquire);
        return cur && id==cur;
    }
    ~Hover(){
        cancelLeave();
        if(leave) CloseThreadpoolTimer(leave);
        if(hwnd) DestroyWindow(hwnd);
    }
    bool ready() const {return surface.IsInitialized() && cache.IsInitialized();}
    HWND window() const {return hwnd;}
    bool visible() const {return hwnd && IsWindowVisible(hwnd);}
    int currentPage() const {return page;}
    bool contains(POINT p) const {
        RECT r{};
        return visible() && GetWindowRect(hwnd,&r) && PtInRect(&r,p);
    }
    void updateOpacity(int opacity) {
        percent=std::to_wstring(opacity)+L"%";
        cancelLeave();
        if(hwnd && IsWindowVisible(hwnd)) InvalidateRect(hwnd,nullptr,FALSE);
    }
    bool open(const PinWindow& p,int tab,int filter,const std::array<unsigned,33>& colors,bool undo,bool show=true,bool anyGhost=false) {
        cancelLeave();
        pin=p.hwnd;
        if(!hwnd) {
            WNDCLASSW wc{};
            wc.hInstance=GetModuleHandleW(nullptr);
            wc.lpszClassName=hoverClass;
            wc.lpfnWndProc=proc;
            wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
            if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
            if(FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),
                       reinterpret_cast<IUnknown**>(write.ReleaseAndGetAddressOf())))) return false;
            if(!CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,hoverClass,L"贴图工具",
                WS_POPUP,0,0,1,1,pin,nullptr,wc.hInstance,this)) return false;
            subscription=ui_d2d::SubscribeAppearanceWindow(hwnd,pinTheme);
        }
        const HMONITOR mon=MonitorFromWindow(pin,MONITOR_DEFAULTTONEAREST);
        scale=static_cast<float>(monitorDpi(mon,pin))/96.f;
        tip.Hide();
        hot=pressed=-1;
        page=tab;
        cells.clear();
        float x=8;
        auto add=[&](int id,std::optional<Icon> icon,std::wstring label,std::wstring hint,bool active=false) {
            ui_d2d::PillMetrics metrics{};
            float span=36;
            if(!label.empty() && SUCCEEDED(ui_d2d::MeasureDynamicPill(write.Get(),{icon,label,{}},{},
                                                    ui_d2d::CurrentThemeTokens(),&metrics)))
                span=std::max(span,metrics.widthDip);
            if(id==7 || id==8) span=36;
            cells.push_back({id,{x,7,x+span,41},icon,std::move(label),std::move(hint),active});
            x+=span+2;
        };
        using ui_d2d::ResolveHudText;
        const bool zh=ui_d2d::CurrentAppearance().language.starts_with("zh");
        add(1,Icon::ToolMouseGesture,ResolveHudText("pin.ghost"),ResolveHudText("pin.ghost"),p.ghost);
        add(22,Icon::ToolOcr,ResolveHudText("viewer.ocr"),ResolveHudText("viewer.ocr"));
        add(20,Icon::ActCopy,ResolveHudText("common.copy"),ResolveHudText("common.copy"));
        x+=8;
        percent=std::to_wstring(p.opacity)+L"%";
        add(7,{},L"−",zh?L"降低不透明度 · Ctrl + 滚轮向下":L"Decrease opacity · Ctrl + wheel down");
        x+=44;
        add(8,{},L"+",zh?L"提高不透明度 · Ctrl + 滚轮向上":L"Increase opacity · Ctrl + wheel up");
        x+=8;
        add(21,Icon::ActSave,ResolveHudText("common.save"),ResolveHudText("common.save"));
        add(23,Icon::ActRedo,ResolveHudText("viewer.rotate"),zh?L"顺时针旋转 90°":L"Rotate 90° CW");
        add(6,Icon::ToolPinGroups,ResolveHudText("pin.groups"),ResolveHudText("pin.groups"),tab!=0);
        if(anyGhost && !p.ghost) add(30,Icon::ToolMouseGesture,L"",zh?L"一键解除全部穿透":L"Restore all click-through",true);
        if(p.image.frames.size()>1) add(2,p.paused?std::optional<Icon>(Icon::ActChevronRight):std::nullopt,
            L"",p.paused?(zh?L"播放动图":L"Play animation"):(zh?L"暂停动图":L"Pause animation"),p.paused);
        if(undo) add(5,Icon::ActUndo,L"",zh?L"撤销关闭":L"Undo close");
        x+=8;
        add(3,Icon::ActClose,L"",ResolveHudText("common.close"));
        width=tab?std::max(328.f,x+6):x+6;
        height=tab?(anyGhost?404.f:366.f):48.f;
        if(tab) {
            auto action=[&](int id,float left,float top,std::wstring label) {
                cells.push_back({id,{left,top,left+100,top+34},{},label,label,false});
            };
            action(23,10,282,zh?L"旋转 90°":L"Rotate 90°");
            action(24,114,282,zh?L"水平翻转":L"Flip H");
            action(25,218,282,zh?L"垂直翻转":L"Flip V");
            action(26,10,322,zh?L"本组平铺":L"Tile group");
            action(27,114,322,zh?L"全部平铺":L"Tile all");
            action(28,218,322,zh?L"折叠本组":L"Fold group");
            if(anyGhost) {
                const std::wstring unghost=zh?L"一键解除全部穿透":L"Restore all click-through";
                cells.push_back({30,{10,362,318,396},Icon::ToolMouseGesture,unghost,unghost,true});
            }
            for(int i=0;i<3;++i) {
                if(i==2 && !p.group) break;
                float left=10+i*100.f;
                std::wstring label=i==0?(zh?L"移至分组":L"Move group"):i==1?(zh?L"仅显示":L"Filter"):(zh?L"分组颜色":L"Color");
                cells.push_back({10+i,{left,51,left+98,83},{},label,label,tab==i+1});
            }
            for(int i=1;i<=32;++i) {
                float left=9+38.f*((i-1)%8),top=88+37.f*((i-1)/8);
                unsigned color=tab==3?palette[i]:colors[i];
                wchar_t hint[48]{};
                swprintf_s(hint,tab==3?(zh?L"更改为 #%06X":L"Set #%06X"):L"#%06X",color);
                cells.push_back({tab*100+i,{left,top,left+36,top+35},{},std::to_wstring(i),hint,
                    tab==1?p.group==unsigned(i):tab==2?filter==i:color==colors[p.group],color});
            }
            if(tab!=3) cells.push_back({tab*100,{10,240,108,273},{},zh?L"未分组":L"Ungrouped",zh?L"未分组":L"Ungrouped",tab==1?!p.group:filter==0});
            cells.push_back({4,{112,240,210,273},{},zh?L"显示全部":L"Show all",zh?L"取消分组筛选":L"Clear group filter",filter<0});
            cells.push_back({6,{214,240,310,273},{},zh?L"收起":L"Collapse",zh?L"收起分组":L"Collapse panel",false});
        }
        RECT r{};
        MONITORINFO m{sizeof(m)};
        if(!GetWindowRect(pin,&r) || !GetMonitorInfoW(MonitorFromWindow(pin,MONITOR_DEFAULTTONEAREST),&m)) return false;
        const auto a=m.rcWork;
        scale=std::max(0.25f,std::min({scale,float(a.right-a.left)/width,float(a.bottom-a.top)/height}));
        LONG w=std::lround(width*scale),h=std::lround(height*scale);
        const LONG gap=std::max(1L,std::lround(6.f*scale));
        const LONG alignX=std::clamp(r.right-w,a.left,std::max(a.left,a.right-w));
        const LONG alignY=std::clamp(r.top,a.top,std::max(a.top,a.bottom-h));
        LONG left=alignX,top=a.top;
        if(r.top-gap-h>=a.top) {
            top=r.top-gap-h;
        } else if(r.bottom+gap+h<=a.bottom) {
            top=r.bottom+gap;
        } else if(r.right+gap+w<=a.right) {
            left=r.right+gap;
            top=alignY;
        } else if(r.left-gap-w>=a.left) {
            left=r.left-gap-w;
            top=alignY;
        } else {
            top=alignY;
        }
        const bool reveal=show && !visible() && !tab;
        reset();
        if(!SetWindowPos(hwnd,HWND_TOPMOST,left,top,w,h,SWP_NOACTIVATE|(show?SWP_SHOWWINDOW:0))) return false;
        if(reveal) {
            revealStart=GetTickCount64();
            revealClock.start(hwnd);
        }
        InvalidateRect(hwnd,nullptr,FALSE);
        return true;
    }
};
}

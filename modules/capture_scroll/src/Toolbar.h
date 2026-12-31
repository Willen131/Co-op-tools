// Purpose: Measured scroll actions, status and pointer feedback.
// Entry: Toolbar::layout, Toolbar::paint.
// Thread: Host UI.
// Ownership: One capture session holds the render target and SVG cache.
// Dependencies: L2 DirectWrite and Direct2D primitives.
// Failure: Recreate device resources once before reporting failure.
#pragma once
#include <coop/ui_d2d/Acrylic.h>
#include "Stitch.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <dwmapi.h>
#include <windowsx.h>

namespace coop::capture_scroll {
inline UINT monitorDpi(HMONITOR mon,HWND fallback) noexcept {
    using Fn=HRESULT(WINAPI*)(HMONITOR,int,UINT*,UINT*);
    static const auto fn=[]() noexcept -> Fn {
        HMODULE mod=GetModuleHandleW(L"shcore.dll");
        if(!mod) mod=LoadLibraryExW(L"shcore.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        return mod?reinterpret_cast<Fn>(GetProcAddress(mod,"GetDpiForMonitor")):nullptr;
    }();
    UINT dx=0,dy=0;
    if(mon && fn && SUCCEEDED(fn(mon,0,&dx,&dy)) && dx>0) return dx;
    const UINT wdpi=fallback?GetDpiForWindow(fallback):0;
    return wdpi?wdpi:96u;
}
enum Action { Toggle=1, Save, SaveAs, Pin, Cancel };
inline bool createToolbarStatusLayout(const Microsoft::WRL::ComPtr<IDWriteFactory>& write,
        std::wstring_view text,const ui_d2d::ThemeTokens* theme,const ui_d2d::PillStyle& style,
        float gap,float inset,float workWidth,Microsoft::WRL::ComPtr<IDWriteTextLayout>& title,
        float& statusWidth) {
    const auto n=static_cast<UINT32>(text.size());
    Microsoft::WRL::ComPtr<IDWriteTextFormat> font;
    DWRITE_TEXT_METRICS tm{};
    if(FAILED(ui_d2d::CreateHudTextFormat(write.Get(),text,theme->typography.monoFontFamily,
              style.labelFontSizeDip,DWRITE_FONT_WEIGHT_NORMAL,true,&font)) ||
       FAILED(font->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP))) return false;
    // The status origin is its physical left edge even for RTL text.
    // Preserve reading direction; use the trailing alignment for RTL.
    if(font->GetReadingDirection()==DWRITE_READING_DIRECTION_RIGHT_TO_LEFT &&
       FAILED(font->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING))) return false;
    if(FAILED(write->CreateTextLayout(text.data(),n,font.Get(),100000,1000,title.ReleaseAndGetAddressOf()))) return false;
    ui_d2d::ApplyTabularFigures(write.Get(),title.Get(),n);
    if(FAILED(title->GetMetrics(&tm))) return false;
    statusWidth=std::ceil(tm.widthIncludingTrailingWhitespace)+4*gap+inset;
    if(statusWidth>workWidth) {
        Microsoft::WRL::ComPtr<IDWriteInlineObject> sign;
        const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER,0,0};
        if(FAILED(write->CreateEllipsisTrimmingSign(font.Get(),&sign)) ||
           FAILED(title->SetTrimming(&trim,sign.Get()))) return false;
        statusWidth=workWidth;
    }
    // Measure with an oversized layout, but always draw using the real row width.
    return SUCCEEDED(title->SetMaxWidth(std::max(1.f,statusWidth-4*gap-inset)));
}

class Toolbar {
    using Content=ui_d2d::PillContent;
    using Icon=ui_d2d::IconId;
    using State=ui_d2d::GhostButtonState;
    struct Item {
        Content content;
        ui_d2d::PillMetrics metrics;
        D2D1_POINT_2F at{};
    };
    static constexpr std::array order{Toggle, SaveAs, Pin, Save, Cancel};
    std::array<Item,5> items{};
    std::array<std::wstring,5> labels{};
    bool compact{};
    ui_d2d::AcrylicSurface surface;
    ui_d2d::AcrylicTooltipWindow tip;
    Frame preview;
    float inset=0;
    int previewRows=0;
    RECT region{};
    Microsoft::WRL::ComPtr<IDWriteFactory> write;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> title;

    ui_d2d::SvgIconCache icons;
    ui_d2d::PillStyle style;
    const ui_d2d::ThemeTokens* theme{};
    float statusBottom{},statusWidth{},barWidth{},workWidth{};
    int hover{},down{},focus{};
    bool retry{};
    static constexpr float gap=6;

    bool init() {
        if(write) return true;
        if(FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),
                                      reinterpret_cast<IUnknown**>(write.ReleaseAndGetAddressOf())))) return false;
        return true;
    }
    bool measureStatus(HWND w) {
        std::wstring text(static_cast<size_t>(GetWindowTextLengthW(w))+1,L'\0');
        const auto n=GetWindowTextW(w,text.data(),static_cast<int>(text.size()));
        text.resize(n);
        return createToolbarStatusLayout(write,text,theme,style,gap,inset,workWidth,title,statusWidth);
    }
    void tooltip(HWND w) {
        tip.Hide();
        if(!hover || !IsWindowVisible(w)) return;
        const auto& item=items[hover-1];
        RECT r{};
        MONITORINFO mi{sizeof(mi)};
        if(!GetWindowRect(w,&r) || !GetMonitorInfoW(MonitorFromWindow(w,MONITOR_DEFAULTTONEAREST),&mi)) return;
        ui_d2d::TooltipSpec spec{};
        spec.label=item.content.label;
        spec.shortcut=hover==Cancel?L"Esc":L"";
        spec.dpiScale=style.dpiScale;
        spec.anchorRectPx={r.left+item.at.x*style.dpiScale,r.top+item.at.y*style.dpiScale,
            r.left+(item.at.x+item.metrics.widthDip)*style.dpiScale,r.top+(item.at.y+item.metrics.heightDip)*style.dpiScale};
        spec.toolbarRectPx={float(r.left),float(r.top),float(r.right),float(r.bottom)};
        spec.viewportRectPx={float(mi.rcWork.left),float(mi.rcWork.top),float(mi.rcWork.right),float(mi.rcWork.bottom)};
        spec.secondaryObstaclePx=ui_d2d::RectF{float(region.left),float(region.top),float(region.right),float(region.bottom)};
        if(tip.Hwnd() || tip.Initialize()) {
            if(SetWindowDisplayAffinity(tip.Hwnd(),WDA_EXCLUDEFROMCAPTURE)) tip.Show(spec);
        }
    }
    HRESULT draw(HWND w) {
        using namespace ui_d2d;
        RECT r{};
        GetClientRect(w,&r);
        const auto& mat=GetAcrylicMaterial(*theme);
        if(!surface.IsInitialized() && FAILED(surface.Initialize(w,r.right,r.bottom,{mat.mode}))) return E_FAIL;
        if(!icons.IsInitialized() && FAILED(icons.Initialize(surface.D2DFactory()))) return E_FAIL;
        ID2D1RenderTarget* target{};
        if(FAILED(surface.BeginDraw(&target))) return E_FAIL;
        target->SetDpi(style.dpiScale*96,style.dpiScale*96);
        target->Clear(D2D1::ColorF(0,0.f));
        auto size=target->GetSize();
        HRESULT hr=DrawAcrylicPanel(target,{1,1,size.width-1,size.height-1},mat,mat.cornerRadiusDip,nullptr,true,
                                     surface.ActiveTier()!=WindowsBackdropTier::Win11DwmAcrylic);
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> ink;
        if(SUCCEEDED(hr)) hr=target->CreateSolidColorBrush(mat.textSecondary,&ink);
        if(SUCCEEDED(hr)) target->DrawTextLayout({inset+2*gap,statusBottom-22},title.Get(),ink.Get());
        if(SUCCEEDED(hr) && inset>0) {
            hr=DrawAcrylicSeparator(target,{inset-2,6,inset+2,size.height-6},true,mat);
            if(SUCCEEDED(hr) && !preview.pixels.empty() && preview.w>0 && preview.h>0 &&
               previewRows>0 && region.right>region.left && region.bottom>region.top) {
                Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
                hr=target->CreateBitmap(D2D1::SizeU(preview.w,preview.h),preview.pixels.data(),preview.w*4,
                    D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE)),&bitmap);
                if(SUCCEEDED(hr)) {
                    const float ratio=std::min((inset-18)/float(region.right-region.left),
                                               (size.height-18)/float(previewRows));
                    const float h=ratio*previewRows;
                    const float width=std::max(16.f,ratio*(region.right-region.left));
                    const float top=(size.height-h)/2;
                    const float right=(inset+width)/2;
                    target->DrawBitmap(bitmap.Get(),{inset-right,top,right,top+h});
                    ink->SetColor(mat.accentColor);
                    const float tail=std::clamp(ratio*(region.bottom-region.top),3.f,std::max(h,3.f));
                    target->DrawLine({right+4,top+h-tail},{right+4,top+h},ink.Get(),2);

                }
            }
        }
        int id=0;
        for(auto& item:items) {
            ++id;
            if(FAILED(hr)) break;
            auto box=D2D1::RectF(item.at.x,item.at.y,item.at.x+item.metrics.widthDip,item.at.y+item.metrics.heightDip);
            if(id==Save || id==SaveAs || id==Cancel) {
                hr=DrawAcrylicSeparator(target,{box.left-gap,box.top,box.left,box.bottom},true,mat);
                if(FAILED(hr)) break;
            }
            const bool hot=hover==id;
            const bool active=id==Toggle && automaticMode;
            auto state=hot && down==id?State::Pressed:active?(hot?State::SelectedHovered:State::Selected):
                       hot?State::Hovered:State::Normal;
            GhostButtonSpec spec{};
            if(id==Save) state=hot && down==id?State::PrimaryPressed:hot?State::PrimaryHovered:State::Primary;
            spec.icon=item.content.icon;
            if(!compact) spec.label=item.content.label;
            spec.focused=focus==id;
            hr=DrawGhostIconButton(target,write.Get(),&icons,box,spec,mat,*theme,state);
        }
        auto end=surface.EndDraw();
        return FAILED(end)?end:hr;
    }
    bool automaticMode{};
    static bool placeOutside(const RECT& capture,const RECT& primaryArea,LONG bw,LONG bh,POINT& out) noexcept {
        if(primaryArea.right-primaryArea.left>=bw && primaryArea.bottom-primaryArea.top>=bh) {
            auto tryPos=[&](LONG l,LONG t) noexcept {
                if(l<primaryArea.left || t<primaryArea.top ||
                   l+bw>primaryArea.right || t+bh>primaryArea.bottom) return false;
                RECT cand{l,t,l+bw,t+bh},ov{};
                if(IntersectRect(&ov,&cand,&capture)) return false;
                out={l,t};
                return true;
            };
            const LONG cx=std::clamp(capture.left,primaryArea.left,primaryArea.right-bw);
            const LONG cy=std::clamp(capture.top,primaryArea.top,primaryArea.bottom-bh);
            if(tryPos(cx,capture.bottom) || tryPos(cx,capture.top-bh) ||
               tryPos(capture.right,cy) || tryPos(capture.left-bw,cy))
                return true;
        }
        struct Search {
            const RECT& capture;
            LONG bw,bh;
            POINT out{};
            bool found{};
        } search{capture,bw,bh};
        EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR mon,HDC,LPRECT,LPARAM lp)->BOOL {
            auto& s=*reinterpret_cast<Search*>(lp);
            MONITORINFO mi{sizeof(mi)};
            if(!GetMonitorInfoW(mon,&mi)) return TRUE;
            const auto& wa=mi.rcWork;
            if(wa.right-wa.left<s.bw || wa.bottom-wa.top<s.bh) return TRUE;
            auto tryPos=[&](LONG l,LONG t) noexcept {
                if(l<wa.left || t<wa.top || l+s.bw>wa.right || t+s.bh>wa.bottom) return false;
                RECT cand{l,t,l+s.bw,t+s.bh},ov{};
                if(IntersectRect(&ov,&cand,&s.capture)) return false;
                s.out={l,t};
                s.found=true;
                return true;
            };
            const LONG cx=std::clamp(s.capture.left,wa.left,wa.right-s.bw);
            const LONG cy=std::clamp(s.capture.top,wa.top,wa.bottom-s.bh);
            const LONG mx=wa.left+(wa.right-wa.left-s.bw)/2;
            if(tryPos(cx,s.capture.bottom) || tryPos(cx,s.capture.top-s.bh) ||
               tryPos(s.capture.right,cy) || tryPos(s.capture.left-s.bw,cy) ||
               tryPos(mx,wa.bottom-s.bh) || tryPos(mx,wa.top))
                return FALSE;
            return TRUE;
        },reinterpret_cast<LPARAM>(&search));
        if(search.found) {out=search.out;return true;}
        return false;
    }
public:
    void enablePreview() {inset=112;}
    void updatePreview(Frame frame,int rows) {preview=std::move(frame);previewRows=rows;}
    bool ready() const {return surface.IsInitialized() && !retry;}
    float dpiScale() const noexcept {return style.dpiScale;}
    bool updateStatus(HWND w,RECT capture,bool automatic) {
        if(!measureStatus(w)) return false;
        if(statusWidth>barWidth) return layout(w,capture,automatic,*theme);
        InvalidateRect(w,nullptr,FALSE);
        return true;
    }
    bool layout(HWND w,RECT capture,bool automatic,const ui_d2d::ThemeTokens& tokens) {
        tip.Hide();
        region=capture;
        theme=&tokens;
        automaticMode=automatic;
        if(!init()) return false;
        const HMONITOR mon=MonitorFromRect(&capture,MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{sizeof(MONITORINFO)};
        if(!mon || !GetMonitorInfoW(mon,&info)) return false;
        style.dpiScale=static_cast<float>(monitorDpi(mon,w))/96.f;
        using ui_d2d::ResolveHudText;
        labels={automatic?ResolveHudText("capture.pause"):ResolveHudText("capture.start"),
                ResolveHudText("capture.done"),ResolveHudText("common.save"),
                ResolveHudText("viewer.pin"),ResolveHudText("common.cancel")};
        items[0].content={Icon::ToolScrollCapture,labels[0],{}};
        items[1].content={Icon::ActCheck,labels[1],{}};
        items[2].content={Icon::ActSave,labels[2],{}};
        items[3].content={Icon::ToolPin,labels[3],{}};
        items[4].content={Icon::ActClose,labels[4],{}};
        auto area=info.rcWork;
        workWidth=static_cast<float>(area.right-area.left)/style.dpiScale;
        statusBottom=inset>0?58.f:30.f;
        for(auto& item:items) {
            if(FAILED(ui_d2d::MeasureDynamicPill(write.Get(),item.content,style,*theme,&item.metrics))) return false;
            item.metrics.heightDip=34;
        }
        items[Save-1].metrics.widthDip=std::max(72.f,items[Save-1].metrics.widthDip);
        items[Cancel-1].metrics.widthDip=std::max(items[Cancel-1].metrics.widthDip,items[Save-1].metrics.widthDip+6);
        auto arrange=[&](bool iconsOnly) {
            float x=inset+2*gap;
            for(auto id:order) {
                auto& item=items[id-1];
                if(iconsOnly) item.metrics.widthDip=id==Cancel?46.f:40.f;
                if(id==Save || id==Cancel) x+=gap;
                item.at={x,statusBottom};
                x+=item.metrics.widthDip+gap;
            }
            return x;
        };
        float x=arrange(false);
        compact=x>workWidth;
        if(compact) x=arrange(true);
        const float height=inset>0?64.f:36.f;
        if(!measureStatus(w)) return false;
        barWidth=std::min(workWidth,std::max(statusWidth,x+gap));
        LONG width=static_cast<LONG>(std::ceil(barWidth*style.dpiScale));
        LONG h=static_cast<LONG>(std::ceil((statusBottom+height+gap)*style.dpiScale));
        const LONG padPx=std::max(1L,static_cast<LONG>(std::lround(6.f*style.dpiScale)));
        LONG left=std::clamp(capture.left,area.left,std::max(area.left,area.right-width));
        LONG top=capture.bottom+padPx+h<=area.bottom?capture.bottom+padPx:
                 capture.bottom+h<=area.bottom?capture.bottom:
                 capture.top-padPx-h>=area.top?capture.top-padPx-h:
                 std::max(area.top,capture.top-h);
        RECT bar{left,top,left+width,top+h},overlap{};
        const bool excluded=SetWindowDisplayAffinity(w,WDA_EXCLUDEFROMCAPTURE)!=FALSE;
        if(IntersectRect(&overlap,&bar,&capture)) {
            POINT avoided{};
            bool placed=placeOutside(capture,area,width,h,avoided);
            if(!placed && !compact) {
                compact=true;
                x=arrange(true);
                barWidth=std::min(workWidth,std::max(statusWidth,x+gap));
                width=static_cast<LONG>(std::ceil(barWidth*style.dpiScale));
                placed=placeOutside(capture,area,width,h,avoided);
            }
            if(placed) {
                left=avoided.x;
                top=avoided.y;
            } else if(!excluded) {
                (void)SetWindowDisplayAffinity(w,WDA_NONE);
                return false;
            }
        }
        const int rounded=2;
        DwmSetWindowAttribute(w,33,&rounded,sizeof(rounded));
        lost();
        InvalidateRect(w,nullptr,FALSE);
        return SetWindowPos(w,HWND_TOPMOST,left,top,width,h,SWP_NOACTIVATE)!=FALSE;
    }
    bool paint(HWND w) {
        PAINTSTRUCT ps{};
        BeginPaint(w,&ps);
        const auto hr=draw(w);
        EndPaint(w,&ps);
        if(SUCCEEDED(hr)) {retry=false;return true;}
        lost();
        if(retry) return false;
        retry=true;
        InvalidateRect(w,nullptr,FALSE);
        return true;
    }
    int hit(POINT p) const {
        const float x=p.x/style.dpiScale,y=p.y/style.dpiScale;
        int id=0;
        for(auto& item:items) {
            ++id;
            if(x>=item.at.x && x<item.at.x+item.metrics.widthDip &&
               y>=item.at.y && y<item.at.y+item.metrics.heightDip) return id;
        }
        return 0;
    }
    bool caption(POINT p) const {return p.y>=0 && p.y<statusBottom*style.dpiScale;}
    int key(HWND w,WPARAM vk) {
        if(vk==VK_RETURN && !focus) return Save;
        if(vk==VK_SPACE || vk==VK_RETURN) return focus;
        if(vk==VK_TAB || vk==VK_RIGHT || vk==VK_LEFT) {
            const bool back=vk==VK_LEFT || (vk==VK_TAB && GetKeyState(VK_SHIFT)<0);
            auto it=std::find(order.begin(),order.end(),focus);
            if(back) focus=it==order.begin() || it==order.end()?order.back():*(it-1);
            else focus=it==order.end() || it+1==order.end()?order.front():*(it+1);
        } else if(vk==0) {
            focus=down=hover=0;
            tip.Hide();
            if(GetCapture()==w) ReleaseCapture();
        }
        InvalidateRect(w,nullptr,FALSE);
        return 0;
    }
    int pointer(HWND w,UINT msg,LPARAM lp) {
        const int old=hover;
        hover=msg==WM_MOUSELEAVE || msg==WM_CAPTURECHANGED?0:hit({GET_X_LPARAM(lp),GET_Y_LPARAM(lp)});
        if(old!=hover) tooltip(w);
        if(msg!=WM_MOUSEMOVE || old!=hover) InvalidateRect(w,nullptr,FALSE);
        if(msg==WM_MOUSEMOVE && hover && !old) {
            TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,w,0};
            TrackMouseEvent(&track);
        } else if(msg==WM_LBUTTONDOWN && hover) {
            focus=0;
            down=hover;
            SetCapture(w);
        } else if(msg==WM_LBUTTONUP) {
            const int id=down==hover?down:0;
            down=0;
            if(GetCapture()==w) ReleaseCapture();
            return id;
        } else if(msg==WM_CAPTURECHANGED) down=0;
        return 0;
    }
    void lost() {icons.Reset();surface.Reset();}
};
}

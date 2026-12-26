// Purpose: Multi-monitor layered region selector with DWM window pick and 8-handle adjustment
// Entry: RegionSelector::open, RegionSelector::destroy
// Layer: L4 capture_studio
// Thread: UI thread only (Win32 HWND, D2D, DirectWrite)
// Ownership: Owns RegionSelector HWND, offscreen DIB, and COM drawing resources via ComPtr
// License: GPL-3.0
#include "studio_selection.h"
#include "studio_i18n.h"
#include <coop/ui_d2d/Acrylic.h>
#include <coop/ui_d2d/HudAvoidanceEngine.h>
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace coop::capture_studio {
namespace {

using namespace coop::ui_d2d;
using Microsoft::WRL::ComPtr;

constexpr wchar_t kSelectorClass[] = L"CoopTools.CaptureStudio.RegionSelector";
constexpr LONG kMinSelectionPx = 16;

enum class SelectMode : uint8_t { Hover = 0, Dragging, Adjusting };
enum class Grip : uint8_t { NW = 0, N, NE, E, SE, S, SW, W, Move, None };

LONG rectW(const RECT& r) noexcept { return r.right > r.left ? r.right - r.left : 0; }
LONG rectH(const RECT& r) noexcept { return r.bottom > r.top ? r.bottom - r.top : 0; }

RECT normalizeBox(POINT a, POINT b) noexcept {
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)};
}

POINT clampPt(POINT p, const RECT& bounds) noexcept {
    return {std::clamp(p.x, bounds.left, bounds.right), std::clamp(p.y, bounds.top, bounds.bottom)};
}

std::array<POINT, 8> handlePoints(const RECT& r) noexcept {
    const LONG mx = (r.left + r.right) / 2;
    const LONG my = (r.top + r.bottom) / 2;
    return {{{r.left, r.top}, {mx, r.top}, {r.right, r.top}, {r.right, my},
             {r.right, r.bottom}, {mx, r.bottom}, {r.left, r.bottom}, {r.left, my}}};
}

Grip hitGrip(const RECT& r, POINT p, LONG radiusPx) noexcept {
    if (rectW(r) < kMinSelectionPx || rectH(r) < kMinSelectionPx) return Grip::None;
    const auto pts = handlePoints(r);
    Grip best = PtInRect(&r, p) ? Grip::Move : Grip::None;
    LONG bestDistSq = radiusPx * radiusPx + 1;
    for (size_t i = 0; i < pts.size(); ++i) {
        const LONG dx = std::abs(pts[i].x - p.x);
        const LONG dy = std::abs(pts[i].y - p.y);
        if (dx <= radiusPx && dy <= radiusPx) {
            const LONG d2 = dx * dx + dy * dy;
            if (d2 < bestDistSq) {
                bestDistSq = d2;
                best = static_cast<Grip>(i);
            }
        }
    }
    return best;
}

RECT adjustBox(RECT orig, Grip g, POINT start, POINT cur, const RECT& bounds) noexcept {
    const LONG dx = cur.x - start.x;
    const LONG dy = cur.y - start.y;
    if (g == Grip::Move) {
        const LONG ox = std::clamp(dx, bounds.left - orig.left, bounds.right - orig.right);
        const LONG oy = std::clamp(dy, bounds.top - orig.top, bounds.bottom - orig.bottom);
        OffsetRect(&orig, ox, oy);
        return orig;
    }
    if (g == Grip::NW || g == Grip::W || g == Grip::SW)
        orig.left = std::clamp(orig.left + dx, bounds.left, orig.right - kMinSelectionPx);
    if (g == Grip::NE || g == Grip::E || g == Grip::SE)
        orig.right = std::clamp(orig.right + dx, orig.left + kMinSelectionPx, bounds.right);
    if (g == Grip::NW || g == Grip::N || g == Grip::NE)
        orig.top = std::clamp(orig.top + dy, bounds.top, orig.bottom - kMinSelectionPx);
    if (g == Grip::SW || g == Grip::S || g == Grip::SE)
        orig.bottom = std::clamp(orig.bottom + dy, orig.top + kMinSelectionPx, bounds.bottom);
    return orig;
}

LPCWSTR cursorForGrip(Grip g) noexcept {
    switch (g) {
    case Grip::NW: case Grip::SE: return IDC_SIZENWSE;
    case Grip::NE: case Grip::SW: return IDC_SIZENESW;
    case Grip::N:  case Grip::S:  return IDC_SIZENS;
    case Grip::E:  case Grip::W:  return IDC_SIZEWE;
    case Grip::Move:              return IDC_SIZEALL;
    default:                      return IDC_CROSS;
    }
}

} // namespace

struct RegionSelector::Impl : std::enable_shared_from_this<Impl> {
    RegionSelector* owner = nullptr;
    HWND hwnd = nullptr;
    HWND ownerStudio = nullptr;
    SelectionCallbacks callbacks{};
    const ThemeTokens* theme = nullptr;
    RECT virtualScreen{};
    RECT clientBounds{};
    std::vector<MonitorWorkArea> monitors;
    std::vector<RECT> windows;

    SelectMode mode = SelectMode::Hover;
    RECT selection{};
    RECT hoverWindow{};
    RECT dragOrigRect{};
    POINT anchor{};
    POINT pointer{};
    Grip activeGrip = Grip::None;
    Grip hoverGrip = Grip::None;
    RECT confirmRect{};
    RECT cancelRect{};
    int hoverAction = 0;   // 1 = confirm, 2 = cancel
    int pressedAction = 0; // 1 = confirm, 2 = cancel
    bool tooSmallTip = false;
    bool pointerDown = false;
    unsigned interaction = 0;
    bool dirty = true;
    bool finishing = false;
    bool opened = false;

    ComPtr<ID2D1Factory> d2dFactory;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<ID2D1DCRenderTarget> dcTarget;
    SvgIconCache iconCache;
    HDC memDc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ oldObj = nullptr;
    void* dibBits = nullptr;

    ~Impl() { releaseSurface(); }

    void releaseSurface() noexcept {
        iconCache.Reset();
        dcTarget.Reset();
        if (memDc) {
            if (oldObj) { SelectObject(memDc, oldObj); oldObj = nullptr; }
            DeleteDC(memDc);
            memDc = nullptr;
        }
        if (dib) { DeleteObject(dib); dib = nullptr; }
        dibBits = nullptr;
        dwrite.Reset();
        d2dFactory.Reset();
    }

    bool initSurface() noexcept {
        releaseSurface();
        const LONG w = rectW(clientBounds), h = rectH(clientBounds);
        if (w <= 0 || h <= 0) return false;
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory.GetAddressOf()))) return false;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwrite.GetAddressOf())))) return false;
        const auto props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        if (FAILED(d2dFactory->CreateDCRenderTarget(&props, dcTarget.GetAddressOf()))) return false;
        (void)iconCache.Initialize(d2dFactory.Get());
        memDc = CreateCompatibleDC(nullptr);
        if (!memDc) return false;
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
        if (!dib || !dibBits) return false;
        oldObj = SelectObject(memDc, dib);
        if (!oldObj || oldObj == HGDI_ERROR) { oldObj = nullptr; return false; }
        std::memset(dibBits, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
        return true;
    }

    const MonitorWorkArea* monitorAtClientPt(POINT clientPt) const noexcept {
        const float sx = static_cast<float>(clientPt.x + virtualScreen.left);
        const float sy = static_cast<float>(clientPt.y + virtualScreen.top);
        return HudAvoidanceEngine::SelectMonitorForAnchor(monitors, {sx, sy, sx + 1.0f, sy + 1.0f});
    }

    const MonitorWorkArea* monitorForClientRect(const RECT& r) const noexcept {
        const RectF anchorRect{
            static_cast<float>(r.left + virtualScreen.left),
            static_cast<float>(r.top + virtualScreen.top),
            static_cast<float>(r.right + virtualScreen.left),
            static_cast<float>(r.bottom + virtualScreen.top)};
        return HudAvoidanceEngine::SelectMonitorForAnchor(monitors, anchorRect);
    }

    RECT toClientRect(const RectF& screenRect) const noexcept {
        return {
            static_cast<LONG>(std::lround(screenRect.left)) - virtualScreen.left,
            static_cast<LONG>(std::lround(screenRect.top)) - virtualScreen.top,
            static_cast<LONG>(std::lround(screenRect.right)) - virtualScreen.left,
            static_cast<LONG>(std::lround(screenRect.bottom)) - virtualScreen.top};
    }

    RECT windowAt(POINT clientPt) const noexcept {
        for (const auto& r : windows) {
            if (PtInRect(&r, clientPt)) return r;
        }
        return {};
    }
    static BOOL CALLBACK collectWindowCallback(HWND w, LPARAM lp) noexcept {
        auto* self = reinterpret_cast<Impl*>(lp);
        if (!self || w == self->hwnd || w == self->ownerStudio || w == GetShellWindow()) return TRUE;
        if (!IsWindowVisible(w) || IsIconic(w)) return TRUE;
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;
        const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
        if (ex & WS_EX_TRANSPARENT) return TRUE;
        if (ex & WS_EX_LAYERED) {
            BYTE alpha = 255;
            DWORD flags = 0;
            if (GetLayeredWindowAttributes(w, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && alpha == 0)
                return TRUE;
        }
        RECT r{};
        if (FAILED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) && !GetWindowRect(w, &r))
            return TRUE;
        RECT clipped{};
        if (!IntersectRect(&clipped, &r, &self->virtualScreen)) return TRUE;
        OffsetRect(&clipped, -self->virtualScreen.left, -self->virtualScreen.top);
        if (rectW(clipped) >= kMinSelectionPx && rectH(clipped) >= kMinSelectionPx) {
            try { self->windows.push_back(clipped); } catch (...) { return FALSE; }
        }
        return TRUE;
    }

    void snapshotWindows() noexcept {
        windows.clear();
        EnumWindows(collectWindowCallback, reinterpret_cast<LPARAM>(this));
    }

    void invalidate() noexcept {
        dirty = true;
        if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
    }

    struct ActionBarGeo {
        bool valid = false;
        float dpi = 1.0f;
        D2D1_RECT_F barRect{};
        D2D1_RECT_F cancelBox{};
        D2D1_RECT_F confirmBox{};
    };

    ActionBarGeo computeActionBarGeo() const noexcept {
        ActionBarGeo geo{};
        if (mode != SelectMode::Adjusting || !dwrite || !theme) return geo;
        if (rectW(selection) < kMinSelectionPx || rectH(selection) < kMinSelectionPx) return geo;
        const auto* curMon = monitorForClientRect(selection);
        const float dpi = curMon ? curMon->ScaleX() : 1.0f;
        const RECT monWork = curMon ? toClientRect(curMon->workAreaPx) : clientBounds;
        PillStyle ps{};
        ps.dpiScale = dpi;
        PillMetrics cancelM{}, confirmM{};
        const std::wstring_view cancelTxt = tr(Sid::SelectCancel);
        const std::wstring_view confirmTxt = tr(Sid::SelectConfirm);
        if (FAILED(MeasureDynamicPill(dwrite.Get(), {IconId::ActClose, cancelTxt, {}}, ps, *theme, &cancelM)) ||
            FAILED(MeasureDynamicPill(dwrite.Get(), {IconId::ActCheck, confirmTxt, {}}, ps, *theme, &confirmM))) {
            return geo;
        }
        const float itemH = 32.0f * dpi;
        const float cancelW = std::ceil(cancelM.widthDip * dpi);
        const float confirmW = std::ceil(confirmM.widthDip * dpi);
        const float gap = 6.0f * dpi, pad = 6.0f * dpi;
        const float barW = pad * 2.0f + cancelW + gap + confirmW;
        const float barH = pad * 2.0f + itemH;
        const float barX = std::clamp(float(selection.right) - barW, float(monWork.left + 6),
                                      std::max(float(monWork.left + 6), float(monWork.right) - barW - 6.0f));
        float barY = float(selection.bottom) + 10.0f * dpi;
        if (barY + barH > float(monWork.bottom - 6)) barY = float(selection.top) - barH - 10.0f * dpi;
        if (barY < float(monWork.top + 6)) barY = float(selection.bottom) - barH - 8.0f * dpi;
        geo.valid = true;
        geo.dpi = dpi;
        geo.barRect = {barX, barY, barX + barW, barY + barH};
        geo.cancelBox = {barX + pad, barY + pad, barX + pad + cancelW, barY + pad + itemH};
        geo.confirmBox = {geo.cancelBox.right + gap, barY + pad,
                          geo.cancelBox.right + gap + confirmW, barY + pad + itemH};
        return geo;
    }

    void updateActionBarRects() noexcept {
        const ActionBarGeo geo = computeActionBarGeo();
        if (!geo.valid) {
            confirmRect = {};
            cancelRect = {};
            return;
        }
        cancelRect = {LONG(std::floor(geo.cancelBox.left)), LONG(std::floor(geo.cancelBox.top)),
                      LONG(std::ceil(geo.cancelBox.right)), LONG(std::ceil(geo.cancelBox.bottom))};
        confirmRect = {LONG(std::floor(geo.confirmBox.left)), LONG(std::floor(geo.confirmBox.top)),
                       LONG(std::ceil(geo.confirmBox.right)), LONG(std::ceil(geo.confirmBox.bottom))};
    }

    void refreshDisplayMetrics(HWND w, bool resizeWindow) {
        monitors = HudAvoidanceEngine::EnumerateSystemMonitors();
        if (resizeWindow) {
            int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
            int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
            int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
            if (vw <= 0 || vh <= 0) {
                vx = 0; vy = 0;
                vw = GetSystemMetrics(SM_CXSCREEN);
                vh = GetSystemMetrics(SM_CYSCREEN);
            }
            if (vw > 0 && vh > 0) {
                const RECT nextVirt{vx, vy, vx + vw, vy + vh};
                if (!EqualRect(&nextVirt, &virtualScreen)) {
                    const LONG shiftX = virtualScreen.left - nextVirt.left;
                    const LONG shiftY = virtualScreen.top - nextVirt.top;
                    virtualScreen = nextVirt;
                    clientBounds = {0, 0, vw, vh};
                    if (rectW(selection) > 0 && rectH(selection) > 0) {
                        OffsetRect(&selection, shiftX, shiftY);
                        RECT clipped{};
                        if (IntersectRect(&clipped, &selection, &clientBounds) &&
                            rectW(clipped) >= kMinSelectionPx && rectH(clipped) >= kMinSelectionPx) {
                            selection = clipped;
                        } else {
                            selection = {};
                            if (mode != SelectMode::Hover) mode = SelectMode::Hover;
                        }
                    }
                    pointer = clampPt({pointer.x + shiftX, pointer.y + shiftY}, clientBounds);
                    if (!initSurface()) { releaseSurface(); cancelSelection(); return; }
                    if (w && IsWindow(w)) {
                        if (!SetWindowPos(w, HWND_TOPMOST, vx, vy, vw, vh, SWP_NOACTIVATE | SWP_NOOWNERZORDER)) {
                            cancelSelection();
                            return;
                        }
                        if (finishing || hwnd != w) return;
                    }
                }
            }
            snapshotWindows();
            if (mode == SelectMode::Hover) hoverWindow = windowAt(pointer);
        }
        updateActionBarRects();
        invalidate();
    }

    void drawSolidCapsule(ID2D1RenderTarget* rt, const D2D1_RECT_F& rect, float radiusPx,
                          const AcrylicMaterial& mat, ID2D1SolidColorBrush* brush) const noexcept {
        D2D1_COLOR_F bg = mat.tintWin10Fallback;
        bg.a = 0.96f;
        brush->SetColor(bg);
        const auto rr = D2D1::RoundedRect(rect, radiusPx, radiusPx);
        rt->FillRoundedRectangle(rr, brush);
        brush->SetColor(mat.outerBorder);
        rt->DrawRoundedRectangle(rr, brush, 1.0f);
    }

    void render() noexcept {
        if (!hwnd || !dcTarget || !memDc || !dwrite || !theme) return;
        const LONG vw = rectW(clientBounds), vh = rectH(clientBounds);
        if (vw <= 0 || vh <= 0) return;
        const RECT bindRect{0, 0, vw, vh};
        if (FAILED(dcTarget->BindDC(memDc, &bindRect))) return;

        const auto& tokens = *theme;
        const auto& mat = GetAcrylicMaterial(tokens);
        const auto& col = tokens.colors;

        dcTarget->BeginDraw();
        dcTarget->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));

        ComPtr<ID2D1SolidColorBrush> brush;
        if (FAILED(dcTarget->CreateSolidColorBrush(col.accent, &brush))) {
            (void)dcTarget->EndDraw();
            return;
        }

        const bool hasActiveBox = (mode == SelectMode::Dragging || mode == SelectMode::Adjusting) &&
                                  rectW(selection) > 0 && rectH(selection) > 0;
        const bool hasHoverBox = (mode == SelectMode::Hover) &&
                                 rectW(hoverWindow) >= kMinSelectionPx && rectH(hoverWindow) >= kMinSelectionPx;
        const RECT activeBox = hasActiveBox ? selection : (hasHoverBox ? hoverWindow : RECT{});
        const bool drawCutout = hasActiveBox || hasHoverBox;

        const D2D1_COLOR_F scrimColor = D2D1::ColorF(0.f, 0.f, 0.f, 0.42f);
        brush->SetColor(scrimColor);
        if (!drawCutout) {
            dcTarget->FillRectangle(D2D1::RectF(0.f, 0.f, float(vw), float(vh)), brush.Get());
        } else {
            const float l = float(activeBox.left), t = float(activeBox.top);
            const float r = float(activeBox.right), b = float(activeBox.bottom);
            if (t > 0.f) dcTarget->FillRectangle(D2D1::RectF(0.f, 0.f, float(vw), t), brush.Get());
            if (b < float(vh)) dcTarget->FillRectangle(D2D1::RectF(0.f, b, float(vw), float(vh)), brush.Get());
            if (l > 0.f) dcTarget->FillRectangle(D2D1::RectF(0.f, t, l, b), brush.Get());
            if (r < float(vw)) dcTarget->FillRectangle(D2D1::RectF(r, t, float(vw), b), brush.Get());
            // Keep cutout alpha=1/255 so UpdateLayeredWindow(ULW_ALPHA) stays hit-testable inside.
            brush->SetColor(hasHoverBox ? D2D1::ColorF(col.accent.r, col.accent.g, col.accent.b, 0.08f)
                                        : D2D1::ColorF(0.f, 0.f, 0.f, 1.0f / 255.0f));
            dcTarget->FillRectangle(D2D1::RectF(l, t, r, b), brush.Get());
        }

        confirmRect = {};
        cancelRect = {};
        const auto* curMon = drawCutout ? monitorForClientRect(activeBox) : monitorAtClientPt(pointer);
        const float dpi = curMon ? curMon->ScaleX() : 1.0f;
        const RECT monWork = curMon ? toClientRect(curMon->workAreaPx) : clientBounds;
        drawSelectionDecorations(dcTarget.Get(), brush.Get(), tokens, mat, activeBox, drawCutout, hasActiveBox, dpi, monWork);

        const HRESULT endHr = dcTarget->EndDraw();
        if (SUCCEEDED(endHr)) {
            POINT srcPt{0, 0};
            POINT dstPt{virtualScreen.left, virtualScreen.top};
            SIZE sz{vw, vh};
            BLENDFUNCTION bf{};
            bf.BlendOp = AC_SRC_OVER;
            bf.SourceConstantAlpha = 255;
            bf.AlphaFormat = AC_SRC_ALPHA;
            UpdateLayeredWindow(hwnd, nullptr, &dstPt, &sz, memDc, &srcPt, 0, &bf, ULW_ALPHA);
            dirty = false;
        }
    }
    void drawSelectionDecorations(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                                  const ThemeTokens& tokens, const AcrylicMaterial& mat,
                                  const RECT& box, bool drawCutout, bool hasActiveBox,
                                  float dpi, const RECT& monWork) noexcept {
        const auto& col = tokens.colors;
        if (drawCutout) {
            const float strokeW = std::max(2.0f, 2.5f * dpi);
            const float halfS = strokeW * 0.5f;
            const D2D1_RECT_F outerHalo{
                float(box.left) - strokeW - 1.0f, float(box.top) - strokeW - 1.0f,
                float(box.right) + strokeW + 1.0f, float(box.bottom) + strokeW + 1.0f};
            brush->SetColor(D2D1::ColorF(0.f, 0.f, 0.f, 0.55f));
            rt->DrawRectangle(outerHalo, brush, 1.0f);

            const D2D1_RECT_F frameRect{
                float(box.left) - halfS, float(box.top) - halfS,
                float(box.right) + halfS, float(box.bottom) + halfS};
            brush->SetColor(col.accent);
            rt->DrawRectangle(frameRect, brush, strokeW);

            if (mode == SelectMode::Adjusting && hasActiveBox) {
                const auto pts = handlePoints(box);
                for (size_t i = 0; i < pts.size(); ++i) {
                    const bool hot = hoverGrip == static_cast<Grip>(i) || activeGrip == static_cast<Grip>(i);
                    const float hs = (hot ? 5.0f : 4.0f) * dpi;
                    const D2D1_RECT_F hr{float(pts[i].x) - hs, float(pts[i].y) - hs,
                                         float(pts[i].x) + hs, float(pts[i].y) + hs};
                    const auto hrr = D2D1::RoundedRect(hr, 2.0f * dpi, 2.0f * dpi);
                    brush->SetColor(D2D1::ColorF(1.f, 1.f, 1.f, 1.f));
                    rt->FillRoundedRectangle(hrr, brush);
                    brush->SetColor(hot ? col.accent : D2D1::ColorF(0.12f, 0.12f, 0.12f, 0.85f));
                    rt->DrawRoundedRectangle(hrr, brush, std::max(1.25f, 1.5f * dpi));
                }
            }

            // Even-pixel W x H badge.
            const LONG evenW = std::max<LONG>(0, rectW(box) & ~1L);
            const LONG evenH = std::max<LONG>(0, rectH(box) & ~1L);
            wchar_t dimBuf[64]{};
            const int dimLen = swprintf_s(dimBuf, L"%ld \u00d7 %ld px", evenW, evenH);
            if (dimLen > 0) {
                ComPtr<IDWriteTextFormat> monoFmt;
                ComPtr<IDWriteTextLayout> dimLayout;
                DWRITE_TEXT_METRICS dm{};
                if (SUCCEEDED(CreateHudTextFormat(dwrite.Get(), dimBuf, tokens.typography.monoFontFamily,
                        12.0f * dpi, DWRITE_FONT_WEIGHT_SEMI_BOLD, true, &monoFmt)) &&
                    SUCCEEDED(monoFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)) &&
                    SUCCEEDED(dwrite->CreateTextLayout(dimBuf, static_cast<UINT32>(dimLen), monoFmt.Get(),
                        10000.f, 1000.f, &dimLayout))) {
                    ApplyTabularFigures(dwrite.Get(), dimLayout.Get(), static_cast<UINT32>(dimLen));
                    if (SUCCEEDED(dimLayout->GetMetrics(&dm))) {
                        const float padX = 9.0f * dpi, padY = 4.0f * dpi;
                        const float bw = std::ceil(dm.widthIncludingTrailingWhitespace + padX * 2.0f);
                        const float bh = std::ceil(dm.height + padY * 2.0f);
                        float bx = std::clamp(float(box.left), float(monWork.left + 6),
                                              std::max(float(monWork.left + 6), float(monWork.right) - bw - 6.0f));
                        float by = float(box.top) - bh - 8.0f * dpi;
                        if (by < float(monWork.top + 6)) by = float(box.top) + 8.0f * dpi;
                        drawSolidCapsule(rt, {bx, by, bx + bw, by + bh}, tokens.radii.control * dpi, mat, brush);
                        brush->SetColor(mat.text);
                        rt->DrawTextLayout({bx + padX, by + padY}, dimLayout.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                }
            }
        }

        // Top-center DPI-aware solid guide bar on the active monitor.
        const std::wstring_view guideText = tooSmallTip ? tr(Sid::SelectTooSmall)
            : (mode == SelectMode::Adjusting ? tr(Sid::SelectGuideAdjust) : tr(Sid::SelectGuideHover));
        ComPtr<IDWriteTextFormat> guideFmt;
        ComPtr<IDWriteTextLayout> guideLayout;
        DWRITE_TEXT_METRICS gm{};
        if (SUCCEEDED(CreateHudTextFormat(dwrite.Get(), guideText, tokens.typography.uiFontFamily,
                12.5f * dpi, DWRITE_FONT_WEIGHT_NORMAL, false, &guideFmt)) &&
            SUCCEEDED(guideFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)) &&
            SUCCEEDED(dwrite->CreateTextLayout(guideText.data(), static_cast<UINT32>(guideText.size()),
                guideFmt.Get(), 10000.f, 1000.f, &guideLayout)) &&
            SUCCEEDED(guideLayout->GetMetrics(&gm))) {
            const float dotGap = tooSmallTip ? 14.0f * dpi : 0.0f;
            const float padX = 14.0f * dpi, padY = 7.0f * dpi;
            const float gw = std::min(float(rectW(monWork)) - 24.0f * dpi,
                                      std::ceil(gm.widthIncludingTrailingWhitespace + padX * 2.0f + dotGap));
            const float gh = std::ceil(gm.height + padY * 2.0f);
            const float gx = float(monWork.left) + (float(rectW(monWork)) - gw) * 0.5f;
            const float gy = float(monWork.top) + 14.0f * dpi;
            drawSolidCapsule(rt, {gx, gy, gx + gw, gy + gh}, tokens.radii.card * dpi, mat, brush);
            if (tooSmallTip) {
                brush->SetColor(GetToastDotColor(mat, ToastTone::Warning));
                rt->FillEllipse({{gx + padX + 3.5f * dpi, gy + gh * 0.5f}, 3.5f * dpi, 3.5f * dpi}, brush);
            }
            brush->SetColor(mat.text);
            rt->DrawTextLayout({gx + padX + dotGap, gy + padY}, guideLayout.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        // Adjusting mode Confirm / Cancel action strip.
        const ActionBarGeo geo = computeActionBarGeo();
        if (geo.valid) {
            cancelRect = {LONG(std::floor(geo.cancelBox.left)), LONG(std::floor(geo.cancelBox.top)),
                          LONG(std::ceil(geo.cancelBox.right)), LONG(std::ceil(geo.cancelBox.bottom))};
            confirmRect = {LONG(std::floor(geo.confirmBox.left)), LONG(std::floor(geo.confirmBox.top)),
                           LONG(std::ceil(geo.confirmBox.right)), LONG(std::ceil(geo.confirmBox.bottom))};
            drawSolidCapsule(rt, geo.barRect, tokens.radii.card * geo.dpi, mat, brush);
            const std::wstring_view cancelTxt = tr(Sid::SelectCancel);
            const std::wstring_view confirmTxt = tr(Sid::SelectConfirm);
            const auto cState = pressedAction == 2 ? GhostButtonState::Pressed
                : (hoverAction == 2 ? GhostButtonState::Hovered : GhostButtonState::Normal);
            const auto okState = pressedAction == 1 ? GhostButtonState::PrimaryPressed
                : (hoverAction == 1 ? GhostButtonState::PrimaryHovered : GhostButtonState::Primary);
            GhostButtonSpec cSpec{IconId::ActClose, cancelTxt, 15.0f * geo.dpi, 12.5f * geo.dpi};
            GhostButtonSpec okSpec{IconId::ActCheck, confirmTxt, 15.0f * geo.dpi, 12.5f * geo.dpi};
            (void)DrawGhostIconButton(rt, dwrite.Get(), &iconCache, geo.cancelBox, cSpec, mat, tokens, cState);
            (void)DrawGhostIconButton(rt, dwrite.Get(), &iconCache, geo.confirmBox, okSpec, mat, tokens, okState);
        } else {
            cancelRect = {};
            confirmRect = {};
        }
    }
    void resetInteraction() noexcept {
        ++interaction;
        pointerDown = false;
        hoverAction = pressedAction = 0;
        activeGrip = hoverGrip = Grip::None;
        if (mode == SelectMode::Dragging) {
            mode = SelectMode::Hover;
            selection = {};
        }
    }

    void cancelInteraction(HWND w, bool release) noexcept {
        if (activeGrip != Grip::None) selection = dragOrigRect;
        resetInteraction();
        if (release && GetCapture() == w) ReleaseCapture();
        if (finishing || hwnd != w) return;
        if (mode == SelectMode::Hover) hoverWindow = windowAt(pointer);
        updateActionBarRects();
        invalidate();
    }

    void capturePointer(HWND w) noexcept {
        SetCapture(w);
        if (hwnd == w && !finishing && GetCapture() != w) cancelInteraction(w, false);
    }

    void notify(const SelectionCallbacks& cb, const RECT* result) noexcept {
        try {
            if (result) {
                if (cb.onCommitted) cb.onCommitted(cb.user, *result);
            } else if (cb.onCancelled) cb.onCancelled(cb.user);
        } catch (...) {
            if (owner && ownerStudio && IsWindow(ownerStudio)) ShowWindow(ownerStudio, SW_SHOWNOACTIVATE);
        }
    }

    void commitSelection() noexcept {
        if (finishing) return;
        RECT r = selection;
        if (rectW(r) < kMinSelectionPx || rectH(r) < kMinSelectionPx) return;
        OffsetRect(&r, virtualScreen.left, virtualScreen.top);
        r.right -= (r.right - r.left) & 1L;
        r.bottom -= (r.bottom - r.top) & 1L;
        if (rectW(r) < kMinSelectionPx || rectH(r) < kMinSelectionPx) return;
        finishing = true;
        resetInteraction();
        const SelectionCallbacks cb = callbacks;
        HWND target = hwnd;
        if (owner && owner->hwnd_ == target) owner->hwnd_ = nullptr;
        if (target && GetCapture() == target) ReleaseCapture();
        if (target && IsWindow(target)) DestroyWindow(target);
        else hwnd = nullptr;
        notify(cb, &r);
    }

    void cancelSelection() noexcept {
        if (finishing) return;
        finishing = true;
        resetInteraction();
        const SelectionCallbacks cb = callbacks;
        HWND target = hwnd;
        if (owner && owner->hwnd_ == target) owner->hwnd_ = nullptr;
        if (target && GetCapture() == target) ReleaseCapture();
        if (target && IsWindow(target)) DestroyWindow(target);
        else hwnd = nullptr;
        notify(cb, nullptr);
    }

    LRESULT handleMessage(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
        if (finishing && msg != WM_NCDESTROY) return DefWindowProcW(w, msg, wp, lp);
        const POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(w, &ps);
            if (dirty) render();
            EndPaint(w, &ps);
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                if (hoverAction != 0 || pressedAction != 0) SetCursor(LoadCursorW(nullptr, IDC_HAND));
                else SetCursor(LoadCursorW(nullptr, cursorForGrip(activeGrip != Grip::None ? activeGrip : hoverGrip)));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN: {
            ++interaction;
            tooSmallTip = false;
            pointerDown = true;
            pointer = clampPt(pt, clientBounds);
            if (mode == SelectMode::Adjusting) {
                if (PtInRect(&confirmRect, pointer)) {
                    pressedAction = hoverAction = 1;
                    capturePointer(w);
                    invalidate();
                    return 0;
                }
                if (PtInRect(&cancelRect, pointer)) {
                    pressedAction = hoverAction = 2;
                    capturePointer(w);
                    invalidate();
                    return 0;
                }
                const auto* mon = monitorForClientRect(selection);
                const LONG hitRad = std::max<LONG>(8L, std::lround(9.0f * (mon ? mon->ScaleX() : 1.0f)));
                const Grip g = hitGrip(selection, pointer, hitRad);
                if (g != Grip::None) {
                    activeGrip = hoverGrip = g;
                    dragOrigRect = selection;
                    anchor = pointer;
                    capturePointer(w);
                    invalidate();
                    return 0;
                }
            }
            mode = SelectMode::Dragging;
            activeGrip = hoverGrip = Grip::None;
            hoverAction = pressedAction = 0;
            anchor = pointer;
            selection = {pointer.x, pointer.y, pointer.x, pointer.y};
            updateActionBarRects();
            capturePointer(w);
            invalidate();
            return 0;
        }
        case WM_MOUSEMOVE: {
            pointer = clampPt(pt, clientBounds);
            if (pointerDown) {
                if (pressedAction != 0) {
                    const int ha = PtInRect(&confirmRect, pointer) ? 1 : (PtInRect(&cancelRect, pointer) ? 2 : 0);
                    if (ha != hoverAction) { hoverAction = ha; invalidate(); }
                    return 0;
                }
                if (activeGrip != Grip::None) {
                    selection = adjustBox(dragOrigRect, activeGrip, anchor, pointer, clientBounds);
                    updateActionBarRects();
                    invalidate();
                    return 0;
                }
                if (mode == SelectMode::Dragging) {
                    selection = normalizeBox(anchor, pointer);
                    invalidate();
                    return 0;
                }
            }
            if (mode == SelectMode::Hover) {
                const RECT hw = windowAt(pointer);
                if (!EqualRect(&hw, &hoverWindow)) { hoverWindow = hw; invalidate(); }
            } else if (mode == SelectMode::Adjusting) {
                const int ha = PtInRect(&confirmRect, pointer) ? 1 : (PtInRect(&cancelRect, pointer) ? 2 : 0);
                const auto* mon = monitorForClientRect(selection);
                const LONG hitRad = std::max<LONG>(8L, std::lround(9.0f * (mon ? mon->ScaleX() : 1.0f)));
                const Grip hg = ha == 0 ? hitGrip(selection, pointer, hitRad) : Grip::None;
                if (ha != hoverAction || hg != hoverGrip) { hoverAction = ha; hoverGrip = hg; invalidate(); }
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!pointerDown) return 0;
            const int savedAction = pressedAction;
            const Grip savedGrip = activeGrip;
            const SelectMode savedMode = mode;
            resetInteraction();
            const auto released = interaction;
            if (GetCapture() == w) ReleaseCapture();
            if (finishing || hwnd != w || interaction != released) return 0;
            pointer = clampPt(pt, clientBounds);
            if (savedAction != 0) {
                hoverAction = PtInRect(&confirmRect, pointer) ? 1
                            : (PtInRect(&cancelRect, pointer) ? 2 : 0);
                if (savedAction == 1 && PtInRect(&confirmRect, pointer)) commitSelection();
                else if (savedAction == 2 && PtInRect(&cancelRect, pointer)) cancelSelection();
                else invalidate();
                return 0;
            }
            if (savedGrip != Grip::None) {
                selection = adjustBox(dragOrigRect, savedGrip, anchor, pointer, clientBounds);
                updateActionBarRects();
                const int ha = PtInRect(&confirmRect, pointer) ? 1
                             : (PtInRect(&cancelRect, pointer) ? 2 : 0);
                const auto* mon = monitorForClientRect(selection);
                const LONG hitRad = std::max<LONG>(8L, std::lround(9.0f * (mon ? mon->ScaleX() : 1.0f)));
                hoverAction = ha;
                hoverGrip = ha == 0 ? hitGrip(selection, pointer, hitRad) : Grip::None;
                invalidate();
                return 0;
            }
            if (savedMode == SelectMode::Dragging) {
                const RECT box = normalizeBox(anchor, pointer);
                const bool isClick = rectW(box) < 5 && rectH(box) < 5;
                if (isClick) {
                    RECT target = windowAt(pointer);
                    if (rectW(target) < kMinSelectionPx || rectH(target) < kMinSelectionPx) {
                        if (const auto* m = monitorAtClientPt(pointer)) target = toClientRect(m->boundsPx);
                    }
                    if (rectW(target) >= kMinSelectionPx && rectH(target) >= kMinSelectionPx) {
                        selection = target;
                        mode = SelectMode::Adjusting;
                        tooSmallTip = false;
                    } else {
                        selection = {};
                        mode = SelectMode::Hover;
                        tooSmallTip = true;
                    }
                    updateActionBarRects();
                    invalidate();
                    return 0;
                }
                if (rectW(box) < kMinSelectionPx || rectH(box) < kMinSelectionPx) {
                    selection = {};
                    mode = SelectMode::Hover;
                    tooSmallTip = true;
                    updateActionBarRects();
                    invalidate();
                    return 0;
                }
                selection = box;
                mode = SelectMode::Adjusting;
                tooSmallTip = false;
                updateActionBarRects();
                invalidate();
                return 0;
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            pointer = clampPt(pt, clientBounds);
            if (mode == SelectMode::Adjusting) {
                if (PtInRect(&confirmRect, pointer) || PtInRect(&cancelRect, pointer)) return 0;
                if (PtInRect(&selection, pointer)) { commitSelection(); return 0; }
            }
            if (mode == SelectMode::Hover && rectW(hoverWindow) >= kMinSelectionPx && rectH(hoverWindow) >= kMinSelectionPx) {
                selection = hoverWindow;
                commitSelection();
                return 0;
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            if (pointerDown && reinterpret_cast<HWND>(lp) != w) cancelInteraction(w, false);
            return 0;
        case WM_CANCELMODE:
            cancelInteraction(w, true);
            return 0;
        case WM_SIZE: {
            const LONG nw = LOWORD(lp), nh = HIWORD(lp);
            if (nw > 0 && nh > 0 && (nw != rectW(clientBounds) || nh != rectH(clientBounds))) {
                cancelInteraction(w, true);
                if (finishing || hwnd != w) return 0;
                clientBounds = {0, 0, nw, nh};
                pointer = clampPt(pointer, clientBounds);
                RECT clipped{};
                if (IntersectRect(&clipped, &selection, &clientBounds) &&
                    rectW(clipped) >= kMinSelectionPx && rectH(clipped) >= kMinSelectionPx) {
                    selection = clipped;
                } else {
                    selection = {};
                    mode = SelectMode::Hover;
                }
                if (!initSurface()) { releaseSurface(); cancelSelection(); return 0; }
            }
            updateActionBarRects();
            invalidate();
            return 0;
        }
        case WM_DPICHANGED:
            refreshDisplayMetrics(w, false);
            return 0;
        case WM_DISPLAYCHANGE:
            cancelInteraction(w, true);
            if (!finishing && hwnd == w) refreshDisplayMetrics(w, true);
            return 0;
        case WM_KEYDOWN: {
            const bool isRepeat = (lp & (1LL << 30)) != 0;
            if (wp == VK_ESCAPE) {
                if (!isRepeat) cancelSelection();
                return 0;
            }
            if (wp == VK_RETURN) {
                if (isRepeat) return 0;
                if (mode == SelectMode::Adjusting && rectW(selection) >= kMinSelectionPx && rectH(selection) >= kMinSelectionPx) {
                    commitSelection();
                } else if (mode == SelectMode::Hover && rectW(hoverWindow) >= kMinSelectionPx && rectH(hoverWindow) >= kMinSelectionPx) {
                    selection = hoverWindow;
                    commitSelection();
                }
                return 0;
            }
            if (mode == SelectMode::Adjusting && (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_UP || wp == VK_DOWN)) {
                const LONG step = GetKeyState(VK_SHIFT) < 0 ? 10 : 1;
                const LONG dx = wp == VK_LEFT ? -step : (wp == VK_RIGHT ? step : 0);
                const LONG dy = wp == VK_UP ? -step : (wp == VK_DOWN ? step : 0);
                selection = adjustBox(selection, Grip::Move, {0, 0}, {dx, dy}, clientBounds);
                updateActionBarRects();
                invalidate();
                return 0;
            }
            return 0;
        }
        case WM_RBUTTONDOWN:
        case WM_CLOSE:
            cancelSelection();
            return 0;
        case WM_NCDESTROY: {
            SetWindowLongPtrW(w, GWLP_USERDATA, 0);
            if (owner && owner->hwnd_ == w) owner->hwnd_ = nullptr;
            if (hwnd == w) hwnd = nullptr;
            const bool shouldCancel = opened && !finishing;
            finishing = true;
            resetInteraction();
            const SelectionCallbacks cb = callbacks;
            const LRESULT res = DefWindowProcW(w, msg, wp, lp);
            if (shouldCancel) notify(cb, nullptr);
            return res;
        }
        }
        return DefWindowProcW(w, msg, wp, lp);
    }

    static LRESULT CALLBACK wndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) noexcept {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(w, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            if (self) {
                self->hwnd = w;
                SetWindowLongPtrW(w, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            }
        }
        if (!self) return DefWindowProcW(w, msg, wp, lp);
        auto keepAlive = self->weak_from_this().lock();
        if (!keepAlive) return DefWindowProcW(w, msg, wp, lp);
        try { return keepAlive->handleMessage(w, msg, wp, lp); }
        catch (...) {
            if (keepAlive->hwnd == w) keepAlive->cancelSelection();
            return 0;
        }
    }
};

RegionSelector::RegionSelector() = default;
RegionSelector::~RegionSelector() { destroy(); }

bool RegionSelector::open(HINSTANCE instance, HWND ownerStudio, RECT initialSelection,
                          const ThemeTokens& tokens, SelectionCallbacks cb) {
    destroy();
    const HINSTANCE inst = instance ? instance : GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.hInstance = inst;
    wc.lpfnWndProc = Impl::wndProc;
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    wc.lpszClassName = kSelectorClass;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) {
        vx = 0; vy = 0;
        vw = GetSystemMetrics(SM_CXSCREEN);
        vh = GetSystemMetrics(SM_CYSCREEN);
    }
    if (vw <= 0 || vh <= 0) return false;

    auto impl = std::make_shared<Impl>();
    impl->owner = this;
    impl->ownerStudio = ownerStudio;
    impl->callbacks = cb;
    impl->theme = &tokens;
    impl->virtualScreen = {vx, vy, vx + vw, vy + vh};
    impl->clientBounds = {0, 0, vw, vh};
    impl->monitors = HudAvoidanceEngine::EnumerateSystemMonitors();
    if (!impl->initSurface()) return false;

    impl->snapshotWindows();
    POINT cur{};
    GetCursorPos(&cur);
    impl->pointer = clampPt({cur.x - vx, cur.y - vy}, impl->clientBounds);

    if (rectW(initialSelection) >= kMinSelectionPx && rectH(initialSelection) >= kMinSelectionPx) {
        RECT clipped{};
        if (IntersectRect(&clipped, &initialSelection, &impl->virtualScreen)) {
            const auto* mon = HudAvoidanceEngine::SelectMonitorForAnchor(
                impl->monitors,
                {float(clipped.left), float(clipped.top), float(clipped.right), float(clipped.bottom)});
            const RECT monRect = mon
                ? RECT{LONG(std::lround(mon->boundsPx.left)), LONG(std::lround(mon->boundsPx.top)),
                       LONG(std::lround(mon->boundsPx.right)), LONG(std::lround(mon->boundsPx.bottom))}
                : impl->virtualScreen;
            if (!EqualRect(&clipped, &monRect) && !EqualRect(&clipped, &impl->virtualScreen)) {
                OffsetRect(&clipped, -vx, -vy);
                if (rectW(clipped) >= kMinSelectionPx && rectH(clipped) >= kMinSelectionPx) {
                    impl->selection = clipped;
                    impl->mode = SelectMode::Adjusting;
                    impl->updateActionBarRects();
                }
            }
        }
    }
    if (impl->mode == SelectMode::Hover) impl->hoverWindow = impl->windowAt(impl->pointer);

    HWND created = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        kSelectorClass, L"", WS_POPUP,
        vx, vy, vw, vh,
        nullptr, nullptr, inst, impl.get());
    if (!created) return false;

    const BOOL noAnim = TRUE;
    (void)DwmSetWindowAttribute(created, DWMWA_TRANSITIONS_FORCEDISABLED, &noAnim, sizeof(noAnim));
    impl_ = std::move(impl);
    hwnd_ = created;
    impl_->opened = true;
    impl_->render();

    BOOL inputDesktop = TRUE;
    DWORD used = 0;
    const bool inactive = GetUserObjectInformationW(
        GetThreadDesktop(GetCurrentThreadId()), UOI_IO, &inputDesktop, sizeof(inputDesktop), &used) && !inputDesktop;
    ShowWindow(hwnd_, inactive ? SW_SHOWNOACTIVATE : SW_SHOW);
    if (!inactive && hwnd_) SetForegroundWindow(hwnd_);
    return true;
}

void RegionSelector::destroy() noexcept {
    auto keep = std::move(impl_);
    HWND target = std::exchange(hwnd_, nullptr);
    if (keep) {
        keep->finishing = true;
        keep->resetInteraction();
        keep->owner = nullptr;
        if (!target) target = keep->hwnd;
        if (target && GetCapture() == target) ReleaseCapture();
    }
    if (target && IsWindow(target)) DestroyWindow(target);
}

RECT RegionSelector::currentRect() const noexcept {
    if (!impl_ || rectW(impl_->selection) <= 0 || rectH(impl_->selection) <= 0) return {};
    RECT r = impl_->selection;
    OffsetRect(&r, impl_->virtualScreen.left, impl_->virtualScreen.top);
    return r;
}

} // namespace coop::capture_studio

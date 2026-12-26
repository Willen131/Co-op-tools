// Purpose: Persistent exterior 4-strip hollow capture border overlay for Setup, Countdown and Recording
// Entry: CaptureBorderOverlay::sync, CaptureBorderOverlay::destroy
// Layer: L4 capture_studio
// Thread: UI thread only (Win32 HWND, D2D, DirectWrite)
// Ownership: Owns 4 exterior strip HWNDs and 1 exterior Setup size badge HWND; zero resting GDI handles
// License: GPL-3.0
#include "studio_border.h"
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

namespace coop::capture_studio {
namespace {

using namespace coop::ui_d2d;
using Microsoft::WRL::ComPtr;

constexpr wchar_t kBorderClass[] = L"CoopTools.CaptureStudio.BorderOverlay";
constexpr LONG kMinBorderCropPx = 16;

enum StripIndex : int { StripTop = 0, StripBottom = 1, StripLeft = 2, StripRight = 3, StripBadge = 4 };
enum class DragEdge : uint8_t { None = 0, N, S, W, E, NW, NE, SW, SE };

LONG rWidth(const RECT& r) noexcept { return r.right > r.left ? r.right - r.left : 0; }
LONG rHeight(const RECT& r) noexcept { return r.bottom > r.top ? r.bottom - r.top : 0; }

RECT virtualDesktopRect() noexcept {
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) {
        vx = 0; vy = 0;
        vw = GetSystemMetrics(SM_CXSCREEN);
        vh = GetSystemMetrics(SM_CYSCREEN);
    }
    return {vx, vy, vx + vw, vy + vh};
}

LPCWSTR cursorForEdge(DragEdge e) noexcept {
    switch (e) {
    case DragEdge::NW: case DragEdge::SE: return IDC_SIZENWSE;
    case DragEdge::NE: case DragEdge::SW: return IDC_SIZENESW;
    case DragEdge::N:  case DragEdge::S:  return IDC_SIZENS;
    case DragEdge::W:  case DragEdge::E:  return IDC_SIZEWE;
    default:                              return IDC_ARROW;
    }
}

struct TransientDib {
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ old = nullptr;
    void* bits = nullptr;
    LONG w = 0, h = 0;

    bool create(LONG width, LONG height) noexcept {
        if (width <= 0 || height <= 0) return false;
        dc = CreateCompatibleDC(nullptr);
        if (!dc) return false;
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width;
        bmi.bmiHeader.biHeight = -height;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp || !bits) { release(); return false; }
        old = SelectObject(dc, bmp);
        if (!old || old == HGDI_ERROR) { old = nullptr; release(); return false; }
        std::memset(bits, 0, static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
        w = width; h = height;
        return true;
    }

    void release() noexcept {
        if (dc) {
            if (old) { SelectObject(dc, old); old = nullptr; }
            DeleteDC(dc);
            dc = nullptr;
        }
        if (bmp) { DeleteObject(bmp); bmp = nullptr; }
        bits = nullptr;
        w = h = 0;
    }
    ~TransientDib() { release(); }
};

} // namespace

struct CaptureBorderOverlay::Impl : std::enable_shared_from_this<Impl> {
    std::array<HWND, 5> hwnds{};
    BorderStage stage = BorderStage::Hidden;
    RECT crop{};
    RECT virtualRect{};
    const ThemeTokens* theme = nullptr;
    float dpi = 1.0f;
    bool excluded = true;
    void* callbackUser = nullptr;
    void (*onAdjusted)(void*, RECT) = nullptr;

    bool dragging = false;
    bool notifying = false;
    HWND dragWindow = nullptr;
    bool destroying = false;
    DragEdge activeEdge = DragEdge::None;
    DragEdge hoverEdge = DragEdge::None;
    POINT dragStartScreen{};
    RECT dragOrigCrop{};

    ComPtr<ID2D1Factory> d2dFactory;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<ID2D1DCRenderTarget> dcTarget;
    ComPtr<ID2D1StrokeStyle> dashStyle;

    ~Impl() { destroyAll(); }

    bool ensureResources() noexcept {
        if (!d2dFactory && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory.GetAddressOf())))
            return false;
        if (!dwrite && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                  reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))))
            return false;
        if (!dcTarget) {
            const auto props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f, 96.0f);
            if (FAILED(d2dFactory->CreateDCRenderTarget(&props, dcTarget.GetAddressOf()))) return false;
        }
        if (!dashStyle) {
            const float dashes[2] = {6.0f, 4.0f};
            D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
                D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                D2D1_LINE_JOIN_MITER, 10.0f, D2D1_DASH_STYLE_CUSTOM, 0.0f);
            (void)d2dFactory->CreateStrokeStyle(sp, dashes, 2u, dashStyle.GetAddressOf());
        }
        return true;
    }

    void endDrag() noexcept {
        const HWND captured = dragWindow;
        dragWindow = nullptr;
        dragging = false;
        activeEdge = hoverEdge = DragEdge::None;
        if (captured && GetCapture() == captured) ReleaseCapture();
    }

    void destroyAll() noexcept {
        destroying = true;
        endDrag();
        for (HWND& h : hwnds) {
            if (h && IsWindow(h)) DestroyWindow(h);
            h = nullptr;
        }
        dashStyle.Reset();
        dcTarget.Reset();
        dwrite.Reset();
        d2dFactory.Reset();
        stage = BorderStage::Hidden;
        excluded = true;
    }

    bool ensureWindows() noexcept {
        const HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSW wc{};
        wc.hInstance = inst;
        wc.lpfnWndProc = wndProc;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kBorderClass;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

        bool allExcluded = true;
        for (int i = 0; i < 5; ++i) {
            if (!hwnds[i] || !IsWindow(hwnds[i])) {
                const DWORD ex = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE;
                hwnds[i] = CreateWindowExW(ex, kBorderClass, L"", WS_POPUP, 0, 0, 1, 1,
                                           nullptr, nullptr, inst, this);
                if (!hwnds[i]) { destroyAll(); return false; }
                const BOOL noAnim = TRUE;
                (void)DwmSetWindowAttribute(hwnds[i], DWMWA_TRANSITIONS_FORCEDISABLED, &noAnim, sizeof(noAnim));
            }
            if (!SetWindowDisplayAffinity(hwnds[i], WDA_EXCLUDEFROMCAPTURE)) allExcluded = false;
        }
        excluded = allExcluded;
        return true;
    }

    int indexOf(HWND h) const noexcept {
        for (int i = 0; i < 5; ++i) if (hwnds[i] == h) return i;
        return -1;
    }

    bool isInteractiveStrip(int idx) const noexcept {
        return !destroying && idx >= StripTop && idx <= StripRight &&
               stage == BorderStage::Setup && onAdjusted != nullptr;
    }

    void updateClickThroughStyles() noexcept {
        for (int i = 0; i < 5; ++i) {
            if (!hwnds[i]) continue;
            const LONG_PTR ex = GetWindowLongPtrW(hwnds[i], GWL_EXSTYLE);
            const bool interactive = isInteractiveStrip(i);
            const LONG_PTR next = interactive ? (ex & ~WS_EX_TRANSPARENT) : (ex | WS_EX_TRANSPARENT);
            if (next != ex) SetWindowLongPtrW(hwnds[i], GWL_EXSTYLE, next);
        }
    }
    bool commitLayered(HWND h, const RECT& r, TransientDib& dib) const noexcept {
        POINT src{0, 0};
        POINT dst{r.left, r.top};
        SIZE sz{dib.w, dib.h};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = 255;
        bf.AlphaFormat = AC_SRC_ALPHA;
        if (!UpdateLayeredWindow(h, nullptr, &dst, &sz, dib.dc, &src, 0, &bf, ULW_ALPHA)) return false;
        SetWindowPos(h, HWND_TOPMOST, r.left, r.top, int(dib.w), int(dib.h),
                     SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
        return true;
    }

    void parkCaptureStrip(int idx) noexcept {
        HWND h = hwnds[idx];
        if (!h) return;
        const LONG parkLeft = std::min(virtualRect.left, crop.left) - 2;
        const LONG parkTop = std::min(virtualRect.top, crop.top) - 2;
        TransientDib dib;
        if (!dib.create(1, 1)) return;
        POINT src{0, 0};
        POINT dst{parkLeft, parkTop};
        SIZE sz{1, 1};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = 0;
        bf.AlphaFormat = AC_SRC_ALPHA;
        if (UpdateLayeredWindow(h, nullptr, &dst, &sz, dib.dc, &src, 0, &bf, ULW_ALPHA)) {
            SetWindowPos(h, HWND_TOPMOST, parkLeft, parkTop, 1, 1,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
        }
    }

    void paintStrip(int idx, const RECT& r) noexcept {
        HWND h = hwnds[idx];
        const LONG w = rWidth(r), ht = rHeight(r);
        if (!h || w <= 0 || ht <= 0 || !dcTarget || !theme) {
            if (h) {
                if (dragging && GetCapture() == h) parkCaptureStrip(idx);
                else ShowWindow(h, SW_HIDE);
            }
            return;
        }
        TransientDib dib;
        if (!dib.create(w, ht)) return;
        const RECT bindRc{0, 0, w, ht};
        if (FAILED(dcTarget->BindDC(dib.dc, &bindRc))) return;

        const auto& tokens = *theme;
        const auto& mat = GetAcrylicMaterial(tokens);
        dcTarget->BeginDraw();
        dcTarget->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));

        ComPtr<ID2D1SolidColorBrush> brush;
        if (SUCCEEDED(dcTarget->CreateSolidColorBrush(tokens.colors.accent, &brush))) {
            const float fw = float(w), fh = float(ht);
            const float lineW = std::min<float>(std::max(2.0f, 2.5f * dpi),
                                                (idx == StripTop || idx == StripBottom) ? fh : fw);
            if (isInteractiveStrip(idx)) {
                // Keep exterior grab target hit-testable across full strip thickness.
                brush->SetColor(D2D1::ColorF(0.f, 0.f, 0.f, 2.0f / 255.0f));
                dcTarget->FillRectangle({0.f, 0.f, fw, fh}, brush.Get());
            }

            // Compute stroke rect flush against the crop-facing inner edge of each exterior strip.
            auto edgeBar = [&](float thick) noexcept -> D2D1_RECT_F {
                if (idx == StripTop)    return {0.f, std::max(0.f, fh - thick), fw, fh};
                if (idx == StripBottom) return {0.f, 0.f, fw, std::min(fh, thick)};
                if (idx == StripLeft)   return {std::max(0.f, fw - thick), 0.f, fw, fh};
                return {0.f, 0.f, std::min(fw, thick), fh};
            };

            if (stage == BorderStage::Setup || stage == BorderStage::Countdown) {
                const D2D1_RECT_F halo = edgeBar(lineW + 1.0f);
                brush->SetColor(D2D1::ColorF(0.f, 0.f, 0.f, 0.48f));
                dcTarget->FillRectangle(halo, brush.Get());
                brush->SetColor(tokens.colors.accent);
                dcTarget->FillRectangle(edgeBar(lineW), brush.Get());
            } else if (stage == BorderStage::Recording) {
                const D2D1_COLOR_F recColor = GetToastDotColor(mat, ToastTone::Error);
                D2D1_COLOR_F subtle = recColor;
                subtle.a = 0.35f;
                brush->SetColor(subtle);
                dcTarget->FillRectangle(edgeBar(1.0f), brush.Get());

                brush->SetColor(recColor);
                const float arm = std::min(20.0f * dpi, ((idx == StripTop || idx == StripBottom) ? fw : fh) * 0.45f);
                const D2D1_RECT_F bar = edgeBar(lineW);
                if (idx == StripTop || idx == StripBottom) {
                    dcTarget->FillRectangle({0.f, bar.top, arm, bar.bottom}, brush.Get());
                    dcTarget->FillRectangle({fw - arm, bar.top, fw, bar.bottom}, brush.Get());
                } else {
                    dcTarget->FillRectangle({bar.left, 0.f, bar.right, arm}, brush.Get());
                    dcTarget->FillRectangle({bar.left, fh - arm, bar.right, fh}, brush.Get());
                }
            } else if (stage == BorderStage::Paused) {
                brush->SetColor(GetToastDotColor(mat, ToastTone::Warning));
                const float strokeW = std::max(1.8f, 2.0f * dpi);
                if (idx == StripTop || idx == StripBottom) {
                    const float y = idx == StripTop ? std::max(strokeW * 0.5f, fh - strokeW * 0.5f) : strokeW * 0.5f;
                    dcTarget->DrawLine({0.f, y}, {fw, y}, brush.Get(), strokeW, dashStyle.Get());
                } else {
                    const float x = idx == StripLeft ? std::max(strokeW * 0.5f, fw - strokeW * 0.5f) : strokeW * 0.5f;
                    dcTarget->DrawLine({x, 0.f}, {x, fh}, brush.Get(), strokeW, dashStyle.Get());
                }
            }
        }
        if (SUCCEEDED(dcTarget->EndDraw())) (void)commitLayered(h, r, dib);
    }
    void paintBadge(LONG thick) noexcept {
        HWND h = hwnds[StripBadge];
        if (!h || stage != BorderStage::Setup || !dcTarget || !dwrite || !theme) {
            if (h) ShowWindow(h, SW_HIDE);
            return;
        }
        const LONG evenW = std::max<LONG>(0, rWidth(crop) & ~1L);
        const LONG evenH = std::max<LONG>(0, rHeight(crop) & ~1L);
        wchar_t label[64]{};
        const int len = swprintf_s(label, L"%ld \u00d7 %ld px", evenW, evenH);
        if (len <= 0) { ShowWindow(h, SW_HIDE); return; }

        const auto& tokens = *theme;
        const auto& mat = GetAcrylicMaterial(tokens);
        ComPtr<IDWriteTextFormat> fmt;
        ComPtr<IDWriteTextLayout> layout;
        DWRITE_TEXT_METRICS tm{};
        if (FAILED(CreateHudTextFormat(dwrite.Get(), label, tokens.typography.monoFontFamily,
                11.5f * dpi, DWRITE_FONT_WEIGHT_SEMI_BOLD, true, &fmt)) ||
            FAILED(fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)) ||
            FAILED(dwrite->CreateTextLayout(label, static_cast<UINT32>(len), fmt.Get(), 10000.f, 1000.f, &layout))) {
            ShowWindow(h, SW_HIDE);
            return;
        }
        ApplyTabularFigures(dwrite.Get(), layout.Get(), static_cast<UINT32>(len));
        if (FAILED(layout->GetMetrics(&tm))) { ShowWindow(h, SW_HIDE); return; }

        const float padX = 8.0f * dpi, padY = 4.0f * dpi;
        const LONG bw = std::max<LONG>(1, static_cast<LONG>(std::ceil(tm.widthIncludingTrailingWhitespace + padX * 2.0f)));
        const LONG bh = std::max<LONG>(1, static_cast<LONG>(std::ceil(tm.height + padY * 2.0f)));
        const LONG gap = std::max<LONG>(4, static_cast<LONG>(std::lround(4.0f * dpi)));
        const LONG bx = std::clamp(crop.left - thick, virtualRect.left,
                                   std::max(virtualRect.left, virtualRect.right - bw));
        LONG by = crop.top - thick - gap - bh;
        if (by < virtualRect.top) by = crop.bottom + thick + gap;
        const RECT badgeRc{bx, by, bx + bw, by + bh};
        RECT ov{};
        if (badgeRc.bottom > virtualRect.bottom || IntersectRect(&ov, &badgeRc, &crop)) {
            ShowWindow(h, SW_HIDE);
            return;
        }

        TransientDib dib;
        if (!dib.create(bw, bh)) { ShowWindow(h, SW_HIDE); return; }
        const RECT bindRc{0, 0, bw, bh};
        if (FAILED(dcTarget->BindDC(dib.dc, &bindRc))) { ShowWindow(h, SW_HIDE); return; }

        dcTarget->BeginDraw();
        dcTarget->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
        ComPtr<ID2D1SolidColorBrush> brush;
        if (SUCCEEDED(dcTarget->CreateSolidColorBrush(mat.text, &brush))) {
            D2D1_COLOR_F bg = mat.tintWin10Fallback;
            bg.a = 0.96f;
            brush->SetColor(bg);
            const auto rr = D2D1::RoundedRect({0.5f, 0.5f, float(bw) - 0.5f, float(bh) - 0.5f},
                                              tokens.radii.control * dpi, tokens.radii.control * dpi);
            dcTarget->FillRoundedRectangle(rr, brush.Get());
            brush->SetColor(mat.outerBorder);
            dcTarget->DrawRoundedRectangle(rr, brush.Get(), 1.0f);
            brush->SetColor(mat.text);
            dcTarget->DrawTextLayout({padX, padY}, layout.Get(), brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        if (SUCCEEDED(dcTarget->EndDraw())) (void)commitLayered(h, badgeRc, dib);
    }

    void layoutAndPaint() noexcept {
        if ((stage == BorderStage::Recording || stage == BorderStage::Paused) && !excluded) {
            for (HWND h : hwnds) if (h) ShowWindow(h, SW_HIDE);
            return;
        }
        updateClickThroughStyles();
        const bool interactive = (stage == BorderStage::Setup && onAdjusted != nullptr);
        const LONG t = interactive
            ? std::max<LONG>(6L, static_cast<LONG>(std::lround(6.0f * dpi)))
            : std::max<LONG>(3L, static_cast<LONG>(std::lround(3.0f * dpi)));

        // Strictly exterior rects: 0 pixels overlap with half-open crop [left, right) x [top, bottom).
        const std::array<RECT, 4> rawStrips{{
            {crop.left - t, crop.top - t, crop.right + t, crop.top},
            {crop.left - t, crop.bottom, crop.right + t, crop.bottom + t},
            {crop.left - t, crop.top, crop.left, crop.bottom},
            {crop.right, crop.top, crop.right + t, crop.bottom}
        }};
        for (int i = 0; i < 4; ++i) {
            RECT clipped{}, ov{};
            if (IntersectRect(&clipped, &rawStrips[i], &virtualRect) &&
                !IntersectRect(&ov, &clipped, &crop) &&
                rWidth(clipped) > 0 && rHeight(clipped) > 0) {
                paintStrip(i, clipped);
            } else if (hwnds[i]) {
                if (dragging && GetCapture() == hwnds[i]) {
                    parkCaptureStrip(i);
                } else {
                    ShowWindow(hwnds[i], SW_HIDE);
                }
            }
        }
        paintBadge(t);
    }

    DragEdge edgeForClientPt(int idx, POINT clientPt) const noexcept {
        if (idx < StripTop || idx > StripRight || !hwnds[idx]) return DragEdge::None;
        RECT wr{};
        if (!GetWindowRect(hwnds[idx], &wr)) return DragEdge::None;
        const LONG corner = std::max<LONG>(14L, static_cast<LONG>(std::lround(14.0f * dpi)));
        if (idx == StripTop) {
            if (clientPt.x <= corner) return DragEdge::NW;
            if (clientPt.x >= rWidth(wr) - corner) return DragEdge::NE;
            return DragEdge::N;
        }
        if (idx == StripBottom) {
            if (clientPt.x <= corner) return DragEdge::SW;
            if (clientPt.x >= rWidth(wr) - corner) return DragEdge::SE;
            return DragEdge::S;
        }
        if (idx == StripLeft) {
            if (clientPt.y <= corner) return DragEdge::NW;
            if (clientPt.y >= rHeight(wr) - corner) return DragEdge::SW;
            return DragEdge::W;
        }
        if (clientPt.y <= corner) return DragEdge::NE;
        if (clientPt.y >= rHeight(wr) - corner) return DragEdge::SE;
        return DragEdge::E;
    }
    RECT computeDraggedCrop(POINT curScreen) const noexcept {
        RECT r = dragOrigCrop;
        if (r.left < virtualRect.left || r.right > virtualRect.right ||
            r.top < virtualRect.top || r.bottom > virtualRect.bottom) return crop;
        const LONG dx = curScreen.x - dragStartScreen.x;
        const LONG dy = curScreen.y - dragStartScreen.y;
        if (activeEdge == DragEdge::W || activeEdge == DragEdge::NW || activeEdge == DragEdge::SW) {
            LONG nextL = std::clamp(r.left + dx, virtualRect.left, r.right - kMinBorderCropPx);
            const LONG evenW = std::max<LONG>(kMinBorderCropPx, (r.right - nextL) & ~1L);
            r.left = r.right - evenW;
        }
        if (activeEdge == DragEdge::E || activeEdge == DragEdge::NE || activeEdge == DragEdge::SE) {
            LONG nextR = std::clamp(r.right + dx, r.left + kMinBorderCropPx, virtualRect.right);
            const LONG evenW = std::max<LONG>(kMinBorderCropPx, (nextR - r.left) & ~1L);
            r.right = r.left + evenW;
        }
        if (activeEdge == DragEdge::N || activeEdge == DragEdge::NW || activeEdge == DragEdge::NE) {
            LONG nextT = std::clamp(r.top + dy, virtualRect.top, r.bottom - kMinBorderCropPx);
            const LONG evenH = std::max<LONG>(kMinBorderCropPx, (r.bottom - nextT) & ~1L);
            r.top = r.bottom - evenH;
        }
        if (activeEdge == DragEdge::S || activeEdge == DragEdge::SW || activeEdge == DragEdge::SE) {
            LONG nextB = std::clamp(r.bottom + dy, r.top + kMinBorderCropPx, virtualRect.bottom);
            const LONG evenH = std::max<LONG>(kMinBorderCropPx, (nextB - r.top) & ~1L);
            r.bottom = r.top + evenH;
        }
        return r;
    }

    LRESULT handleMessage(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        const int idx = indexOf(h);
        switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_NCHITTEST:
            return isInteractiveStrip(idx) ? HTCLIENT : HTTRANSPARENT;
        case WM_SETCURSOR:
            if (isInteractiveStrip(idx) && LOWORD(lp) == HTCLIENT) {
                const DragEdge e = dragging ? activeEdge : hoverEdge;
                SetCursor(LoadCursorW(nullptr, cursorForEdge(e)));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN:
            if (!dragging && !notifying && isInteractiveStrip(idx)) {
                POINT clientPt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                activeEdge = hoverEdge = edgeForClientPt(idx, clientPt);
                dragStartScreen = clientPt;
                ClientToScreen(h, &dragStartScreen);
                dragOrigCrop = crop;
                dragging = true;
                dragWindow = h;
                SetCapture(h);
                if (dragWindow == h && GetCapture() != h) endDrag();
                return 0;
            }
            return 0;
        case WM_MOUSEMOVE: {
            POINT clientPt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (dragWindow == h && !notifying && isInteractiveStrip(idx)) {
                POINT screenPt = clientPt;
                ClientToScreen(h, &screenPt);
                const RECT nextCrop = computeDraggedCrop(screenPt);
                if (!EqualRect(&nextCrop, &crop)) {
                    crop = nextCrop;
                    layoutAndPaint();
                    if (destroying || dragWindow != h || !isInteractiveStrip(idx)) return 0;
                    auto cb = onAdjusted;
                    void* user = callbackUser;
                    const RECT cbCrop = crop;
                    notifying = true;
                    try { cb(user, cbCrop); }
                    catch (...) { endDrag(); }
                    notifying = false;
                }
                return 0;
            }
            if (isInteractiveStrip(idx)) hoverEdge = edgeForClientPt(idx, clientPt);
            return 0;
        }
        case WM_LBUTTONUP:
        case WM_CANCELMODE:
        case WM_CAPTURECHANGED:
            if (dragWindow == h && (msg != WM_CAPTURECHANGED || reinterpret_cast<HWND>(lp) != h)) {
                endDrag();
                if (!destroying) layoutAndPaint();
            }
            return 0;
        case WM_DISPLAYCHANGE:
            endDrag();
            if (!destroying && idx >= 0) {
                virtualRect = virtualDesktopRect();
                layoutAndPaint();
            }
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            if (idx >= 0) hwnds[idx] = nullptr;
            if (dragWindow == h) endDrag();
            break;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

    static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) noexcept {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            if (self) SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(h, msg, wp, lp);
        auto keepAlive = self->weak_from_this().lock();
        if (!keepAlive) return DefWindowProcW(h, msg, wp, lp);
        try { return keepAlive->handleMessage(h, msg, wp, lp); }
        catch (...) {
            keepAlive->endDrag();
            return 0;
        }
    }
};

CaptureBorderOverlay::CaptureBorderOverlay() = default;
CaptureBorderOverlay::~CaptureBorderOverlay() { destroy(); }

void CaptureBorderOverlay::sync(BorderStage stage, RECT cropScreen, bool isFullscreen,
                                const ThemeTokens& tokens,
                                void* user, void (*onSetupAdjusted)(void* user, RECT newCrop)) {
    if (stage == BorderStage::Hidden || isFullscreen ||
        rWidth(cropScreen) < kMinBorderCropPx || rHeight(cropScreen) < kMinBorderCropPx) {
        destroy();
        return;
    }
    if (!impl_) impl_ = std::make_shared<Impl>();
    if (!impl_->ensureResources() || !impl_->ensureWindows()) { destroy(); return; }
    const auto desktop = virtualDesktopRect();
    if (impl_->dragging && (stage != BorderStage::Setup || !onSetupAdjusted ||
                            !EqualRect(&desktop, &impl_->virtualRect))) {
        auto keep = impl_;
        keep->endDrag();
        if (keep->destroying) return;
    }
    impl_->stage = stage;
    impl_->crop = cropScreen;
    impl_->virtualRect = desktop;
    impl_->theme = &tokens;
    impl_->callbackUser = user;
    impl_->onAdjusted = onSetupAdjusted;
    const auto monitors = HudAvoidanceEngine::EnumerateSystemMonitors();
    const auto* mon = HudAvoidanceEngine::SelectMonitorForAnchor(
        monitors, {float(cropScreen.left), float(cropScreen.top), float(cropScreen.right), float(cropScreen.bottom)});
    impl_->dpi = mon ? mon->ScaleX() : 1.0f;
    impl_->layoutAndPaint();
}

void CaptureBorderOverlay::destroy() noexcept {
    auto keep = std::move(impl_);
    if (keep) keep->destroyAll();
}

bool CaptureBorderOverlay::visible() const noexcept {
    if (!impl_) return false;
    for (HWND h : impl_->hwnds) if (h && IsWindowVisible(h)) return true;
    return false;
}

bool CaptureBorderOverlay::captureExcluded() const noexcept {
    return impl_ ? impl_->excluded : true;
}

size_t CaptureBorderOverlay::activeStripCount() const noexcept {
    if (!impl_) return 0;
    size_t n = 0;
    for (int i = 0; i < 4; ++i) if (impl_->hwnds[i] && IsWindowVisible(impl_->hwnds[i])) ++n;
    return n;
}

bool CaptureBorderOverlay::intersectsCrop(RECT cropScreen) const noexcept {
    if (!impl_) return false;
    for (HWND h : impl_->hwnds) {
        RECT q{}, cut{};
        if (h && IsWindowVisible(h) && GetWindowRect(h, &q) && IntersectRect(&cut, &cropScreen, &q))
            return true;
    }
    return false;
}

} // namespace coop::capture_studio

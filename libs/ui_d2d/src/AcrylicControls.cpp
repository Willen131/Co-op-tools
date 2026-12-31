// Purpose: Acrylic panel, 1px separator, Ghost SVG icon button with 12x2.5 bar, and external Tooltip window.
// Entry: DrawAcrylicPanel, DrawAcrylicSeparator, DrawGhostIconButton, ComputeExternalTooltipLayout, AcrylicTooltipWindow.
// Layer: L2 libs/ui_d2d
// Thread: UI-Thread affine for Direct2D/DirectWrite drawing and tooltip HWND management.
// Ownership: Stateless drawing helpers plus RAII AcrylicTooltipWindow owning HWND and AcrylicSurface.
// License: GPL-3.0

#include "coop/ui_d2d/Acrylic.h"
#include "ToastTimer.h"

#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>

namespace coop::ui_d2d {
namespace {

using Microsoft::WRL::ComPtr;

constexpr const wchar_t* kTooltipWindowClass = L"CoopTools_AcrylicTooltipWindow_v1";
constexpr UINT kMsgTooltipThemeRefresh = WM_APP + 0x51;
constexpr UINT kMsgTooltipDeferredShow = WM_APP + 0x52;

float SnapCeil(float dip, float dpiScale) noexcept {
    const float s = dpiScale > 0.1f ? dpiScale : 1.0f;
    return std::ceil(dip * s) / s;
}

D2D1_RECT_F OffsetRect(D2D1_RECT_F r, float dx, float dy) noexcept {
    return D2D1::RectF(r.left + dx, r.top + dy, r.right + dx, r.bottom + dy);
}

HRESULT CreateSingleLineLayout(
    IDWriteFactory* dwrite,
    std::wstring_view text,
    std::wstring_view fontFamily,
    float fontSizeDip,
    DWRITE_FONT_WEIGHT weight,
    bool mono,
    IDWriteTextLayout** outLayout,
    DWRITE_TEXT_METRICS* outMetrics) noexcept {
    if (!dwrite || !outLayout || !outMetrics) return E_INVALIDARG;
    ComPtr<IDWriteTextFormat> fmt;
    HRESULT hr = CreateHudTextFormat(dwrite, text, fontFamily, fontSizeDip, weight, mono, &fmt);
    if (FAILED(hr)) return hr;
    hr = fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    if (FAILED(hr)) return hr;
    if (fmt->GetReadingDirection() == DWRITE_READING_DIRECTION_RIGHT_TO_LEFT) {
        (void)fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    ComPtr<IDWriteTextLayout> layout;
    hr = dwrite->CreateTextLayout(
        text.data(), static_cast<UINT32>(text.size()), fmt.Get(), 100000.0f, 10000.0f, &layout);
    if (FAILED(hr)) return hr;
    if (mono) ApplyTabularFigures(dwrite, layout.Get(), static_cast<UINT32>(text.size()));
    hr = layout->GetMetrics(outMetrics);
    if (FAILED(hr)) return hr;
    *outLayout = layout.Detach();
    return S_OK;
}

} // namespace

HRESULT DrawAcrylicPanel(
    ID2D1RenderTarget* rt,
    D2D1_RECT_F rectDip,
    const AcrylicMaterial& mat,
    float radiusDip,
    PaperNoiseBrush* optionalNoise,
    bool drawSoftShadow,
    bool useWin10Tint) noexcept {
    if (!rt) return E_INVALIDARG;
    const float r = (radiusDip >= 0.0f) ? radiusDip : mat.cornerRadiusDip;

    if (drawSoftShadow) {
        ComPtr<ID2D1SolidColorBrush> farBrush;
        ComPtr<ID2D1SolidColorBrush> nearBrush;
        HRESULT hr = rt->CreateSolidColorBrush(mat.shadowFar, &farBrush);
        if (FAILED(hr)) return hr;
        hr = rt->CreateSolidColorBrush(mat.shadowNear, &nearBrush);
        if (FAILED(hr)) return hr;

        const D2D1_RECT_F farRect = D2D1::RectF(
            rectDip.left - 3.0f, rectDip.top + 1.0f,
            rectDip.right + 3.0f, rectDip.bottom + 6.0f);
        rt->FillRoundedRectangle(D2D1::RoundedRect(farRect, r + 3.0f, r + 3.0f), farBrush.Get());

        const D2D1_RECT_F nearRect = D2D1::RectF(
            rectDip.left - 1.0f, rectDip.top + 0.5f,
            rectDip.right + 1.0f, rectDip.bottom + 2.5f);
        rt->FillRoundedRectangle(D2D1::RoundedRect(nearRect, r + 1.0f, r + 1.0f), nearBrush.Get());
    }

    ComPtr<ID2D1SolidColorBrush> fillBrush;
    HRESULT hr = rt->CreateSolidColorBrush(useWin10Tint ? mat.tintWin10Fallback : mat.tint, &fillBrush);
    if (FAILED(hr)) return hr;

    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rectDip, r, r);
    rt->FillRoundedRectangle(rr, fillBrush.Get());

    if (optionalNoise != nullptr && mat.noiseOpacity > 0.0f) {
        ComPtr<ID2D1Factory> factory;
        rt->GetFactory(&factory);
        ComPtr<ID2D1RoundedRectangleGeometry> clipGeom;
        if (factory && SUCCEEDED(factory->CreateRoundedRectangleGeometry(rr, &clipGeom))) {
            ComPtr<ID2D1Layer> layer;
            if (SUCCEEDED(rt->CreateLayer(&layer))) {
                const D2D1_LAYER_PARAMETERS params = D2D1::LayerParameters(
                    rectDip, clipGeom.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                    D2D1::IdentityMatrix(), 1.0f, nullptr, D2D1_LAYER_OPTIONS_NONE);
                rt->PushLayer(&params, layer.Get());
                const auto& tokens = GetThemeTokens(mat.accent, mat.mode);
                (void)optionalNoise->FillRect(rt, rectDip, tokens);
                rt->PopLayer();
            }
        }
    }

    float dpiX = 96.0f, dpiY = 96.0f;
    rt->GetDpi(&dpiX, &dpiY);
    const float pixel = 96.0f / std::max(1.0f, dpiX);
    const float stroke = mat.borderWidthDip * pixel;
    ComPtr<ID2D1SolidColorBrush> rimBrush;
    if (SUCCEEDED(rt->CreateSolidColorBrush(mat.innerRim, &rimBrush))) {
        const D2D1_RECT_F innerRect = D2D1::RectF(
            rectDip.left + pixel, rectDip.top + pixel,
            rectDip.right - pixel, rectDip.bottom - pixel);
        if (innerRect.right > innerRect.left && innerRect.bottom > innerRect.top) {
            const float ir = std::max(0.0f, r - pixel);
            rt->DrawRoundedRectangle(D2D1::RoundedRect(innerRect, ir, ir), rimBrush.Get(), 0.75f * pixel);
        }
    }

    ComPtr<ID2D1SolidColorBrush> borderBrush;
    hr = rt->CreateSolidColorBrush(mat.outerBorder, &borderBrush);
    if (FAILED(hr)) return hr;
    const D2D1_RECT_F strokeRect = D2D1::RectF(
        rectDip.left + stroke * 0.5f, rectDip.top + stroke * 0.5f,
        rectDip.right - stroke * 0.5f, rectDip.bottom - stroke * 0.5f);
    rt->DrawRoundedRectangle(D2D1::RoundedRect(strokeRect, r, r), borderBrush.Get(), stroke);
    return S_OK;
}

HRESULT DrawAcrylicSeparator(
    ID2D1RenderTarget* rt,
    D2D1_RECT_F slotRectDip,
    bool vertical,
    const AcrylicMaterial& mat,
    float insetDip) noexcept {
    if (!rt) return E_INVALIDARG;
    ComPtr<ID2D1SolidColorBrush> sepBrush;
    const HRESULT hr = rt->CreateSolidColorBrush(mat.separator, &sepBrush);
    if (FAILED(hr)) return hr;

    if (vertical) {
        const float cx = std::floor((slotRectDip.left + slotRectDip.right) * 0.5f) + 0.5f;
        const float top = std::min(slotRectDip.bottom, slotRectDip.top + insetDip);
        const float bot = std::max(top, slotRectDip.bottom - insetDip);
        rt->DrawLine(D2D1::Point2F(cx, top), D2D1::Point2F(cx, bot), sepBrush.Get(), mat.separatorWidthDip);
    } else {
        const float cy = std::floor((slotRectDip.top + slotRectDip.bottom) * 0.5f) + 0.5f;
        const float left = std::min(slotRectDip.right, slotRectDip.left + insetDip);
        const float right = std::max(left, slotRectDip.right - insetDip);
        rt->DrawLine(D2D1::Point2F(left, cy), D2D1::Point2F(right, cy), sepBrush.Get(), mat.separatorWidthDip);
    }
    return S_OK;
}

HRESULT DrawGhostIconButton(
    ID2D1RenderTarget* rt,
    IDWriteFactory* dwrite,
    SvgIconCache* iconCache,
    D2D1_RECT_F rectDip,
    const GhostButtonSpec& spec,
    const AcrylicMaterial& mat,
    const ThemeTokens& theme,
    GhostButtonState state) noexcept {
    if (!rt) return E_INVALIDARG;

    const bool isSelected = (state == GhostButtonState::Selected || state == GhostButtonState::SelectedHovered);
    const bool isPrimary = (state == GhostButtonState::Primary ||
                            state == GhostButtonState::PrimaryHovered ||
                            state == GhostButtonState::PrimaryPressed);
    const bool isDisabled = (state == GhostButtonState::Disabled);

    D2D1_COLOR_F bgColor = D2D1::ColorF(0, 0, 0, 0);
    bool drawBg = false;
    D2D1_COLOR_F fgColor = mat.text;

    switch (state) {
        case GhostButtonState::Normal:
            // Ghost button: zero background fill and zero border in normal state.
            break;
        case GhostButtonState::Hovered:
            bgColor = mat.hoverFill;
            drawBg = true;
            break;
        case GhostButtonState::Pressed:
            bgColor = mat.pressFill;
            drawBg = true;
            break;
        case GhostButtonState::Selected:
            bgColor = mat.selectedFill;
            fgColor = mat.accentColor;
            drawBg = true;
            break;
        case GhostButtonState::SelectedHovered:
            bgColor = mat.selectedFill;
            bgColor.a = std::min(1.0f, bgColor.a + 0.06f);
            fgColor = mat.accentColor;
            drawBg = true;
            break;
        case GhostButtonState::Disabled:
            fgColor = mat.textMuted;
            fgColor.a *= 0.65f;
            break;
        case GhostButtonState::Primary:
            bgColor = mat.primaryFill;
            fgColor = mat.primaryText;
            drawBg = true;
            break;
        case GhostButtonState::PrimaryHovered:
            bgColor = mat.primaryHoverFill;
            fgColor = mat.primaryText;
            drawBg = true;
            break;
        case GhostButtonState::PrimaryPressed:
            bgColor = mat.primaryPressFill;
            fgColor = mat.primaryText;
            drawBg = true;
            break;
    }

    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rectDip, mat.controlRadiusDip, mat.controlRadiusDip);
    if (drawBg) {
        ComPtr<ID2D1SolidColorBrush> bgBrush;
        const HRESULT hr = rt->CreateSolidColorBrush(bgColor, &bgBrush);
        if (FAILED(hr)) return hr;
        rt->FillRoundedRectangle(rr, bgBrush.Get());
    }

    if (spec.focused && !isDisabled) {
        ComPtr<ID2D1SolidColorBrush> focusBrush;
        const D2D1_COLOR_F fc = isPrimary ? mat.primaryText : mat.accentColor;
        if (SUCCEEDED(rt->CreateSolidColorBrush(fc, &focusBrush))) {
            const D2D1_RECT_F fr = D2D1::RectF(
                rectDip.left + 1.0f, rectDip.top + 1.0f,
                rectDip.right - 1.0f, rectDip.bottom - 1.0f);
            rt->DrawRoundedRectangle(
                D2D1::RoundedRect(fr, std::max(1.0f, mat.controlRadiusDip - 1.0f),
                                  std::max(1.0f, mat.controlRadiusDip - 1.0f)),
                focusBrush.Get(), 1.5f);
        }
    }

    const bool hasIcon = spec.icon.has_value() && iconCache != nullptr;
    const bool hasLabel = !spec.label.empty() && dwrite != nullptr;
    const float w = rectDip.right - rectDip.left;
    const float h = rectDip.bottom - rectDip.top;

    ComPtr<IDWriteTextLayout> labelLayout;
    DWRITE_TEXT_METRICS labelMetrics{};
    if (hasLabel) {
        const HRESULT hr = CreateSingleLineLayout(
            dwrite, spec.label, theme.typography.uiFontFamily, spec.fontSizeDip,
            static_cast<DWRITE_FONT_WEIGHT>(theme.typography.controlWeight),
            false, &labelLayout, &labelMetrics);
        if (FAILED(hr)) return hr;
    }

    const float gap = (hasIcon && hasLabel) ? 5.0f : 0.0f;
    const float contentW = (hasIcon ? spec.iconSizeDip : 0.0f) + gap +
                           (hasLabel ? labelMetrics.widthIncludingTrailingWhitespace : 0.0f);
    float cx = rectDip.left + (w - contentW) * 0.5f;

    if (hasIcon) {
        const float iy = rectDip.top + (h - spec.iconSizeDip) * 0.5f;
        const D2D1_COLOR_F iconColor = spec.iconTintOverride.value_or(fgColor);
        const HRESULT hr = iconCache->DrawIcon(
            rt, *spec.icon,
            D2D1::RectF(cx, iy, cx + spec.iconSizeDip, iy + spec.iconSizeDip),
            iconColor, 1.75f);
        if (FAILED(hr)) return hr;
        cx += spec.iconSizeDip + gap;
    }

    if (hasLabel && labelLayout) {
        ComPtr<ID2D1SolidColorBrush> textBrush;
        const HRESULT hr = rt->CreateSolidColorBrush(fgColor, &textBrush);
        if (FAILED(hr)) return hr;
        const float ty = rectDip.top + (h - labelMetrics.height) * 0.5f;
        rt->DrawTextLayout(D2D1::Point2F(cx, ty), labelLayout.Get(), textBrush.Get());
    }

    if (isSelected) {
        ComPtr<ID2D1SolidColorBrush> barBrush;
        const HRESULT hr = rt->CreateSolidColorBrush(mat.selectedBar, &barBrush);
        if (FAILED(hr)) return hr;
        const float bw = mat.selectedBarWidthDip;   // 12.0f
        const float bh = mat.selectedBarHeightDip;  // 2.5f
        D2D1_RECT_F barRect{};
        switch (spec.selectedBarEdge) {
            case SelectedBarEdge::Top:
                barRect = D2D1::RectF(
                    rectDip.left + (w - bw) * 0.5f, rectDip.top + 2.0f,
                    rectDip.left + (w + bw) * 0.5f, rectDip.top + 2.0f + bh);
                break;
            case SelectedBarEdge::Left:
                barRect = D2D1::RectF(
                    rectDip.left + 2.0f, rectDip.top + (h - bw) * 0.5f,
                    rectDip.left + 2.0f + bh, rectDip.top + (h + bw) * 0.5f);
                break;
            case SelectedBarEdge::Right:
                barRect = D2D1::RectF(
                    rectDip.right - 2.0f - bh, rectDip.top + (h - bw) * 0.5f,
                    rectDip.right - 2.0f, rectDip.top + (h + bw) * 0.5f);
                break;
            case SelectedBarEdge::Bottom:
            default:
                barRect = D2D1::RectF(
                    rectDip.left + (w - bw) * 0.5f, rectDip.bottom - 2.0f - bh,
                    rectDip.left + (w + bw) * 0.5f, rectDip.bottom - 2.0f);
                break;
        }
        const float br = bh * 0.5f;
        rt->FillRoundedRectangle(D2D1::RoundedRect(barRect, br, br), barBrush.Get());
    }
    return S_OK;
}

HRESULT ComputeExternalTooltipLayout(
    IDWriteFactory* dwrite,
    const TooltipSpec& spec,
    const ThemeTokens& theme,
    TooltipLayout* outLayout) noexcept try {
    if (!dwrite || !outLayout || spec.label.empty()) return E_INVALIDARG;

    const auto monitors = HudAvoidanceEngine::EnumerateSystemMonitors();
    const auto* monitor = HudAvoidanceEngine::SelectMonitorForAnchor(monitors, spec.anchorRectPx);
    MonitorWorkArea target{};
    if (monitor) {
        target = *monitor;
        if (target.workAreaPx.IsEmpty()) target.workAreaPx = target.boundsPx;
        const auto clipped = target.workAreaPx.Intersect(spec.viewportRectPx);
        if (!clipped.IsEmpty()) target.workAreaPx = clipped;
    } else {
        if (spec.viewportRectPx.IsEmpty()) return E_FAIL;
        target.workAreaPx = target.boundsPx = spec.viewportRectPx;
        if (spec.dpiScale > 0.1f) target.dpiX = target.dpiY = 96.0f * spec.dpiScale;
    }
    const float dpi = target.ScaleX();
    TooltipLayout layout{};
    layout.dpiScale = dpi;
    layout.shadowMarginDip = 8.0f;

    ComPtr<IDWriteTextLayout> labelLayout;
    DWRITE_TEXT_METRICS tm{};
    HRESULT hr = CreateSingleLineLayout(
        dwrite, spec.label, theme.typography.uiFontFamily, 12.5f,
        static_cast<DWRITE_FONT_WEIGHT>(theme.typography.controlWeight),
        false, &labelLayout, &tm);
    if (FAILED(hr)) return hr;

    const float labelW = SnapCeil(tm.widthIncludingTrailingWhitespace, dpi);
    const float labelH = SnapCeil(tm.height, dpi);

    const auto tokens = SplitShortcutTokens(spec.shortcut, true);
    layout.keycaps.reserve(tokens.size());
    float maxCapH = 0.0f;
    for (const auto& tok : tokens) {
        ComPtr<IDWriteTextLayout> kLayout;
        DWRITE_TEXT_METRICS km{};
        hr = CreateSingleLineLayout(
            dwrite, tok, theme.typography.monoFontFamily, theme.typography.keycapFontSize,
            DWRITE_FONT_WEIGHT_NORMAL, true, &kLayout, &km);
        if (FAILED(hr)) return hr;
        KeycapMetrics cap{};
        cap.text = tok;
        cap.textWidthDip = SnapCeil(km.widthIncludingTrailingWhitespace, dpi);
        cap.textHeightDip = SnapCeil(km.height, dpi);
        cap.lineCount = km.lineCount;
        maxCapH = std::max(maxCapH, SnapCeil(cap.textHeightDip + 4.0f, dpi));
        layout.keycaps.push_back(std::move(cap));
    }

    const float padX = 10.0f;
    const float padY = 5.0f;
    const float contentH = std::max({16.0f, labelH, maxCapH});
    const float panelH = SnapCeil(std::max(26.0f, contentH + padY * 2.0f), dpi);
    const float sm = layout.shadowMarginDip;

    float x = sm + padX;
    layout.labelRectDip = D2D1::RectF(
        x, sm + (panelH - labelH) * 0.5f,
        x + labelW, sm + (panelH + labelH) * 0.5f);
    x += labelW;

    if (!layout.keycaps.empty()) {
        x += 8.0f;
        for (size_t i = 0; i < layout.keycaps.size(); ++i) {
            if (i > 0) x += 3.0f;
            auto& cap = layout.keycaps[i];
            const float boxW = SnapCeil(cap.textWidthDip + 10.0f, dpi);
            const float boxH = SnapCeil(cap.textHeightDip + 4.0f, dpi);
            const float by = sm + (panelH - boxH) * 0.5f;
            cap.boxRect = D2D1::RectF(x, by, x + boxW, by + boxH);
            cap.textRect = D2D1::RectF(x + 5.0f, by + 2.0f, x + 5.0f + cap.textWidthDip, by + 2.0f + cap.textHeightDip);
            x += boxW;
        }
    }

    const float panelW = SnapCeil((x - sm) + padX, dpi);
    layout.panelRectDip = D2D1::RectF(sm, sm, sm + panelW, sm + panelH);
    layout.widthDip = panelW + sm * 2.0f;
    layout.heightDip = panelH + sm * 2.0f;

    // Center on the hovered control, but clear the full thickness of the bar.
    const RectF bar = spec.toolbarRectPx.IsEmpty() ? spec.anchorRectPx : spec.toolbarRectPx;
    HudPlacementRequest request{};
    auto& anchor = request.anchorRectPx;
    anchor = spec.anchorRectPx;
    if (spec.isVerticalToolbar) {
        anchor.left = std::min(anchor.left, bar.left);
        anchor.right = std::max(anchor.right, bar.right);
        request.preferredEdge = HudEdgePreference::Right;
    } else {
        anchor.top = std::min(anchor.top, bar.top);
        anchor.bottom = std::max(anchor.bottom, bar.bottom);
        request.preferredEdge = HudEdgePreference::Top;
    }
    std::vector<RectF> obstacles{bar};
    if (spec.secondaryObstaclePx) obstacles.push_back(*spec.secondaryObstaclePx);
    request.obstaclesPx = obstacles;
    request.hudWidthDip = panelW;
    request.hudHeightDip = panelH;
    request.marginDip = 6.0f;
    request.allowInnerPlacement = false;
    const float smPx = sm * dpi;
    auto& vp = target.workAreaPx;
    if (vp.Width() >= layout.widthDip * dpi && vp.Height() >= layout.heightDip * dpi) {
        vp = {vp.left + smPx, vp.top + smPx, vp.right - smPx, vp.bottom - smPx};
    }
    const auto placement = HudAvoidanceEngine::ComputePlacement({&target, 1}, request);
    const auto& panelPx = placement.hudRectPx;
    layout.placedLeft = panelPx.right <= bar.left;
    layout.placedAbove = panelPx.bottom <= bar.top;
    layout.overlapsAnchor = panelPx.OverlapArea(spec.anchorRectPx) > 0.5f;
    layout.overlapsToolbar = !spec.toolbarRectPx.IsEmpty() && panelPx.OverlapArea(bar) > 0.5f;
    layout.windowRectPx = {panelPx.left - smPx, panelPx.top - smPx,
                           panelPx.right + smPx, panelPx.bottom + smPx};
    *outLayout = std::move(layout);
    return S_OK;
} catch (...) {
    return E_OUTOFMEMORY;
}

HRESULT DrawAcrylicTooltip(
    ID2D1RenderTarget* rt,
    IDWriteFactory* dwrite,
    const TooltipSpec& spec,
    const TooltipLayout& layout,
    const AcrylicMaterial& mat,
    const ThemeTokens& theme,
    bool useWin10Tint) noexcept {
    if (!rt || !dwrite) return E_INVALIDARG;

    HRESULT hr = DrawAcrylicPanel(rt, layout.panelRectDip, mat, 7.0f, nullptr, true, useWin10Tint);
    if (FAILED(hr)) return hr;

    ComPtr<ID2D1SolidColorBrush> textBrush;
    hr = rt->CreateSolidColorBrush(mat.text, &textBrush);
    if (FAILED(hr)) return hr;

    ComPtr<IDWriteTextLayout> labelLayout;
    DWRITE_TEXT_METRICS tm{};
    hr = CreateSingleLineLayout(
        dwrite, spec.label, theme.typography.uiFontFamily, 12.5f,
        static_cast<DWRITE_FONT_WEIGHT>(theme.typography.controlWeight),
        false, &labelLayout, &tm);
    if (FAILED(hr)) return hr;
    rt->DrawTextLayout(
        D2D1::Point2F(layout.labelRectDip.left, layout.labelRectDip.top),
        labelLayout.Get(), textBrush.Get());

    if (!layout.keycaps.empty()) {
        ComPtr<ID2D1SolidColorBrush> capBg;
        ComPtr<ID2D1SolidColorBrush> capBorder;
        ComPtr<ID2D1SolidColorBrush> capText;
        hr = rt->CreateSolidColorBrush(mat.keycapBg, &capBg);
        if (FAILED(hr)) return hr;
        hr = rt->CreateSolidColorBrush(mat.keycapBorder, &capBorder);
        if (FAILED(hr)) return hr;
        hr = rt->CreateSolidColorBrush(mat.keycapText, &capText);
        if (FAILED(hr)) return hr;

        for (const auto& cap : layout.keycaps) {
            const D2D1_ROUNDED_RECT crr = D2D1::RoundedRect(cap.boxRect, theme.radii.keycap, theme.radii.keycap);
            rt->FillRoundedRectangle(crr, capBg.Get());
            rt->DrawRoundedRectangle(crr, capBorder.Get(), 0.75f);
            ComPtr<IDWriteTextLayout> kl;
            DWRITE_TEXT_METRICS km{};
            hr = CreateSingleLineLayout(
                dwrite, cap.text, theme.typography.monoFontFamily, theme.typography.keycapFontSize,
                DWRITE_FONT_WEIGHT_NORMAL, true, &kl, &km);
            if (FAILED(hr)) return hr;
            rt->DrawTextLayout(D2D1::Point2F(cap.textRect.left, cap.textRect.top), kl.Get(), capText.Get());
        }
    }
    return S_OK;
}

struct AcrylicTooltipWindow::Impl {
    std::atomic<HWND> hwnd{nullptr};
    ComPtr<IDWriteFactory> dwrite;
    AcrylicSurface surface;
    AppearanceSubscription themeSub;
    BackdropMode backdrop = BackdropMode::Auto;
    bool visible = false;
    std::wstring lastLabel;
    std::wstring lastShortcut;
    TooltipSpec lastSpec{};
    detail::ToastTimer deferTimer;
    std::atomic<uint64_t> deferTicket{0};
    bool pendingShow = false;

    static void CALLBACK OnDeferTimer(PTP_CALLBACK_INSTANCE, void* ctx, PTP_TIMER) noexcept {
        auto* self = static_cast<Impl*>(ctx);
        if (!self) return;
        const HWND h = self->hwnd.load(std::memory_order_acquire);
        if (!h) return;
        const uint64_t t = self->deferTicket.load(std::memory_order_acquire);
        PostMessageW(
            h,
            kMsgTooltipDeferredShow,
            static_cast<WPARAM>(t & 0xFFFFFFFFull),
            static_cast<LPARAM>((t >> 32) & 0xFFFFFFFFull));
    }

    void CancelDefer() noexcept {
        pendingShow = false;
        deferTicket.fetch_add(1, std::memory_order_acq_rel);
        deferTimer.CancelAndDrain();
    }

    void CloseDefer() noexcept {
        CancelDefer();
        deferTimer.Close();
    }

    static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (self && msg == WM_SHOWWINDOW && !wp) self->visible = false;
        if (self && msg == WM_NCDESTROY) {
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            self->CancelDefer();
            self->visible = false;
            self->hwnd.store(nullptr, std::memory_order_release);
            self->themeSub.Reset();
        }
        if (msg == kMsgTooltipDeferredShow && self) {
            const uint64_t posted =
                static_cast<uint64_t>(static_cast<uint32_t>(wp)) |
                (static_cast<uint64_t>(static_cast<uint32_t>(lp)) << 32);
            if (self->pendingShow &&
                posted == self->deferTicket.load(std::memory_order_acquire)) {
                self->pendingShow = false;
                (void)self->RenderCurrent();
            }
            return 0;
        }
        if (self && (msg == WM_DPICHANGED || msg == WM_DISPLAYCHANGE || msg == WM_SETTINGCHANGE)) {
            if (msg == WM_SETTINGCHANGE) (void)RefreshSystemThemeIfNeeded();
            PostMessageW(h, kMsgTooltipThemeRefresh, 0, 0);
            return 0;
        }
        if (msg == kMsgTooltipThemeRefresh && self && self->visible) {
            self->RenderCurrent();
            return 0;
        }
        if (msg == WM_NCHITTEST) return HTTRANSPARENT;
        if (msg == WM_MOUSEACTIVATE) {
            return MA_NOACTIVATE;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

    bool RenderCurrent() noexcept {
        const HWND h = hwnd.load(std::memory_order_acquire);
        if (!h || !dwrite || lastLabel.empty()) return false;
        TooltipSpec spec = lastSpec;
        spec.label = lastLabel;
        spec.shortcut = lastShortcut;
        const auto app = CurrentAppearance();
        const auto& theme = GetThemeTokens(app.accent, app.resolvedMode);
        const auto mat = GetHudWindowMaterial(app);

        TooltipLayout layout{};
        if (FAILED(ComputeExternalTooltipLayout(dwrite.Get(), spec, theme, &layout))) {
            return false;
        }
        // DWM supplies its own shadow. Keep the transparent padding only for a DIB.
        const bool native = (backdrop == BackdropMode::Auto || backdrop == BackdropMode::Win11Acrylic) &&
                            DetectDefaultBackdropTier() == WindowsBackdropTier::Win11DwmAcrylic &&
                            !IsHighContrastActive();
        const float inset = native ? layout.shadowMarginDip : 0.0f;
        const float margin = inset * layout.dpiScale;
        const uint32_t wPx = std::max<uint32_t>(
            1u, static_cast<uint32_t>(std::ceil(layout.windowRectPx.Width() - 2 * margin)));
        const uint32_t hPx = std::max<uint32_t>(
            1u, static_cast<uint32_t>(std::ceil(layout.windowRectPx.Height() - 2 * margin)));

        AcrylicWindowOptions opts{};
        opts.mode = app.resolvedMode;
        opts.backdrop = native ? backdrop : BackdropMode::LayeredTranslucent;
        opts.corners = native ? WindowCornerStyle::RoundSmall : WindowCornerStyle::None;
        opts.extendFrameIntoClient = native;
        opts.enableLayeredFallback = true;

        if (surface.IsInitialized() &&
            ((surface.ActiveTier() == WindowsBackdropTier::Win11DwmAcrylic) != native)) {
            surface.Reset();
        }
        if (!surface.IsInitialized()) {
            const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
            SetWindowLongPtrW(h, GWL_EXSTYLE, native
                ? (ex & ~WS_EX_LAYERED) | WS_EX_NOREDIRECTIONBITMAP
                : (ex & ~WS_EX_NOREDIRECTIONBITMAP) | WS_EX_LAYERED);
            if (FAILED(surface.Initialize(h, wPx, hPx, opts))) return false;
            (void)surface.SetDismissOnOutsideClick(true);
        } else {
            if (FAILED(surface.Resize(wPx, hPx))) return false;
        }

        ID2D1RenderTarget* rt = nullptr;
        if (FAILED(surface.BeginDraw(&rt)) || !rt) return false;
        const float dpi = layout.dpiScale * 96.0f;
        rt->SetDpi(dpi, dpi);
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        rt->SetTransform(D2D1::Matrix3x2F::Translation(-inset, -inset));
        const bool win10Tint = surface.ActiveTier() != WindowsBackdropTier::Win11DwmAcrylic;
        const HRESULT drawHr = DrawAcrylicTooltip(rt, dwrite.Get(), spec, layout, mat, theme, win10Tint);
        POINT pos{
            static_cast<LONG>(std::lround(layout.windowRectPx.left + margin)),
            static_cast<LONG>(std::lround(layout.windowRectPx.top + margin))};
        const HRESULT endHr = surface.EndDraw(&pos, 255);
        if (FAILED(drawHr) || FAILED(endHr)) return false;

        if (!SetWindowPos(
            h, HWND_TOPMOST, pos.x, pos.y, static_cast<int>(wPx), static_cast<int>(hPx),
            SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER)) return false;
        visible = true;
        return true;
    }
};

AcrylicTooltipWindow::AcrylicTooltipWindow() : impl_(std::make_unique<Impl>()) {}
AcrylicTooltipWindow::~AcrylicTooltipWindow() { Shutdown(); }

bool AcrylicTooltipWindow::Initialize(HINSTANCE hInstance) noexcept {
    Shutdown();
    const HINSTANCE inst = hInstance ? hInstance : GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = Impl::WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kTooltipWindowClass;
    RegisterClassExW(&wc);

    if (FAILED(DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(impl_->dwrite.GetAddressOf())))) {
        return false;
    }

    HWND h = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kTooltipWindowClass, L"", WS_POPUP,
        0, 0, 1, 1, nullptr, nullptr, inst, nullptr);
    if (!h) {
        impl_->dwrite.Reset();
        return false;
    }
    SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(impl_.get()));
    impl_->hwnd.store(h, std::memory_order_release);
    impl_->themeSub = SubscribeAppearanceWindow(h, kMsgTooltipThemeRefresh);
    return true;
}

void AcrylicTooltipWindow::Shutdown() noexcept {
    if (!impl_) return;
    impl_->CloseDefer();
    impl_->themeSub.Reset();
    impl_->surface.Reset();
    if (HWND h = impl_->hwnd.exchange(nullptr, std::memory_order_acq_rel)) {
        DestroyWindow(h);
    }
    impl_->dwrite.Reset();
    impl_->visible = false;
}

bool AcrylicTooltipWindow::Show(const TooltipSpec& spec) noexcept {
    if (!impl_ || !impl_->hwnd.load(std::memory_order_acquire) || spec.label.empty()) return false;
    impl_->CancelDefer();
    impl_->lastLabel = std::wstring(spec.label);
    impl_->lastShortcut = std::wstring(spec.shortcut);
    impl_->lastSpec = spec;
    return impl_->RenderCurrent();
}

bool AcrylicTooltipWindow::ShowDeferred(const TooltipSpec& spec, uint32_t delayMs) noexcept {
    if (!impl_ || !impl_->hwnd.load(std::memory_order_acquire) || spec.label.empty()) return false;
    impl_->CancelDefer();
    impl_->lastLabel = std::wstring(spec.label);
    impl_->lastShortcut = std::wstring(spec.shortcut);
    impl_->lastSpec = spec;
    if (delayMs == 0u || impl_->visible) {
        return impl_->RenderCurrent();
    }
    if (!impl_->deferTimer && !impl_->deferTimer.Open(Impl::OnDeferTimer, impl_.get())) {
        return impl_->RenderCurrent();
    }
    impl_->pendingShow = true;
    LARGE_INTEGER due{};
    due.QuadPart = -10000LL * static_cast<LONGLONG>(delayMs);
    FILETIME ft{due.LowPart, static_cast<DWORD>(due.HighPart)};
    impl_->deferTimer.Arm(ft);
    return true;
}

void AcrylicTooltipWindow::Hide() noexcept {
    if (!impl_) return;
    const HWND h = impl_->hwnd.load(std::memory_order_acquire);
    if (!h) return;
    impl_->CancelDefer();
    ShowWindow(h, SW_HIDE);
    impl_->visible = false;
}

bool AcrylicTooltipWindow::IsInitialized() const noexcept { return Hwnd() != nullptr; }
bool AcrylicTooltipWindow::IsVisible() const noexcept { return impl_ && impl_->visible; }
HWND AcrylicTooltipWindow::Hwnd() const noexcept {
    return impl_ ? impl_->hwnd.load(std::memory_order_acquire) : nullptr;
}
void AcrylicTooltipWindow::SetBackdropMode(BackdropMode mode) noexcept {
    if (!impl_ || impl_->backdrop == mode) return;
    impl_->backdrop = mode;
    impl_->surface.Reset();
    if (impl_->visible && !impl_->RenderCurrent()) Hide();
}

} // namespace coop::ui_d2d

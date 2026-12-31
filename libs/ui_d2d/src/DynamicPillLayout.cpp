// Layer: L2 libs/ui_d2d (Visual Primitives & Floating HUD Engine)
// Role: Implements DirectWrite nowrap dynamic pill layout measurement and Direct2D rendering.
// Dependencies: DynamicPillLayout.h, dwrite.h, d2d1.h, wrl/client.h.
// Thread Affinity: UI-Thread (DirectWrite / Direct2D).
// Ownership: Stateless helper routines; ComPtr temporary resources auto-released on return.
// Invariants: DWRITE_WORD_WRAPPING_NO_WRAP enforced; 400 body/control weight; zero text clipping.

#include "coop/ui_d2d/DynamicPillLayout.h"
#include "coop/ui_d2d/Acrylic.h"

#include <algorithm>
#include <cmath>

namespace coop::ui_d2d {
const wchar_t* HudLocale(std::wstring_view text) noexcept {
    bool han = false;
    for (wchar_t c : text) {
        if ((c >= 0x0600 && c <= 0x06ff) || (c >= 0x0750 && c <= 0x077f) ||
            (c >= 0x08a0 && c <= 0x08ff) || (c >= 0xfb50 && c <= 0xfdff) ||
            (c >= 0xfe70 && c <= 0xfefc)) return L"ar-SA";
        if (c >= 0x3040 && c <= 0x30ff) return L"ja-JP";
        if (c >= 0xac00 && c <= 0xd7af) return L"ko-KR";
        if ((c >= 0x3400 && c <= 0x9fff) || (c >= 0x3000 && c <= 0x303f)) han = true;
    }
    return han ? L"zh-CN" : L"en-US";
}

HRESULT CreateHudTextFormat(
    IDWriteFactory* write, std::wstring_view text, std::wstring_view preferred,
    float size, DWRITE_FONT_WEIGHT weight, bool monospace, IDWriteTextFormat** format) noexcept {
    if (!write || !format) return E_INVALIDARG;
    *format = nullptr;
    Microsoft::WRL::ComPtr<IDWriteFontCollection> fonts;
    HRESULT hr = write->GetSystemFontCollection(&fonts);
    if (FAILED(hr)) return hr;
    // CreateTextFormat may succeed for a nonexistent family. Check availability first.
    const std::wstring first(preferred);
    const wchar_t* const body[]{first.c_str(), L"Segoe UI Variable Display", L"Segoe UI Variable Text", L"Segoe UI", L"Microsoft YaHei UI"};
    const wchar_t* const mono[]{first.c_str(), L"Cascadia Mono", L"Segoe UI Mono", L"Consolas"};
    const auto locale = IsRtlHudLanguage(CurrentAppearance().language) ? L"ar-SA" : HudLocale(text);
    const auto families = monospace ? mono : body;
    const size_t count = monospace ? std::size(mono) : std::size(body);
    for (size_t i = 0; i < count; ++i) {
        UINT32 index{};
        BOOL found{};
        if (FAILED(fonts->FindFamilyName(families[i], &index, &found)) || !found) continue;
        hr = write->CreateTextFormat(families[i], nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                     DWRITE_FONT_STRETCH_NORMAL, size, locale, format);
        if (SUCCEEDED(hr)) {
            if (std::wstring_view(locale) == L"ar-SA") {
                hr = (*format)->SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);
                if (FAILED(hr)) {
                    (*format)->Release();
                    *format = nullptr;
                }
            }
            return hr;
        }
    }
    return FAILED(hr) ? hr : DWRITE_E_NOFONT;
}

void ApplyTabularFigures(IDWriteFactory* factory, IDWriteTextLayout* layout, UINT32 length) noexcept {
    if (!factory || !layout || !length) return;
    Microsoft::WRL::ComPtr<IDWriteTypography> typography;
    if (SUCCEEDED(factory->CreateTypography(&typography)) &&
        SUCCEEDED(typography->AddFontFeature({DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1u}))) {
        (void)layout->SetTypography(typography.Get(), {0u, length});
    }
}

namespace {

float SnapDipToPixelCeil(float dip, float dpiScale) noexcept {
    const float scale = dpiScale > 0.1f ? dpiScale : 1.0f;
    return std::ceil(dip * scale) / scale;
}

HRESULT CreateNowrapTextLayout(
    IDWriteFactory* dwrite,
    std::wstring_view text,
    std::wstring_view fontFamily,
    float fontSizeDip,
    DWRITE_FONT_WEIGHT weight,
    bool monospace,
    IDWriteTextLayout** outLayout,
    DWRITE_TEXT_METRICS* outMetrics) noexcept {
    if (dwrite == nullptr || outLayout == nullptr || outMetrics == nullptr) {
        return E_INVALIDARG;
    }
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt;
    HRESULT hr = CreateHudTextFormat(dwrite, text, fontFamily, fontSizeDip, weight, monospace, &fmt);
    if (FAILED(hr)) {
        return hr;
    }
    hr = fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    if (FAILED(hr)) {
        return hr;
    }
    // The caller centers the measured glyph row, not the oversized layout rectangle.
    if (fmt->GetReadingDirection() == DWRITE_READING_DIRECTION_RIGHT_TO_LEFT) {
        (void)fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    hr = dwrite->CreateTextLayout(
        text.data(),
        static_cast<UINT32>(text.size()),
        fmt.Get(),
        100000.0f,
        10000.0f,
        &layout);
    if (FAILED(hr)) {
        return hr;
    }

    ApplyTabularFigures(dwrite, layout.Get(), static_cast<UINT32>(text.size()));

    hr = layout->GetMetrics(outMetrics);
    if (FAILED(hr)) {
        return hr;
    }
    *outLayout = layout.Detach();
    return S_OK;
}

} // namespace

std::vector<std::wstring> SplitShortcutTokens(
    std::wstring_view shortcut, bool splitOnPlus) noexcept {
    std::vector<std::wstring> tokens;
    auto trim = [](std::wstring_view sv) noexcept -> std::wstring_view {
        while (!sv.empty() && (sv.front() == L' ' || sv.front() == L'\t')) {
            sv.remove_prefix(1);
        }
        while (!sv.empty() && (sv.back() == L' ' || sv.back() == L'\t')) {
            sv.remove_suffix(1);
        }
        return sv;
    };
    shortcut = trim(shortcut);
    if (shortcut.empty()) {
        return tokens;
    }
    if (!splitOnPlus) {
        tokens.emplace_back(shortcut);
        return tokens;
    }
    size_t start = 0;
    while (start < shortcut.size()) {
        while (start < shortcut.size() && (shortcut[start] == L' ' || shortcut[start] == L'\t')) {
            ++start;
        }
        if (start >= shortcut.size()) {
            break;
        }
        const size_t plus = shortcut.find(L'+', start);
        if (plus == std::wstring_view::npos) {
            const auto part = trim(shortcut.substr(start));
            if (!part.empty()) {
                tokens.emplace_back(part);
            }
            break;
        }
        // Preserve literal "+" key (e.g., "+", "Ctrl++", "Ctrl + +").
        if (plus == start) {
            tokens.emplace_back(L"+");
            start = plus + 1;
            continue;
        }
        const auto part = trim(shortcut.substr(start, plus - start));
        if (!part.empty()) {
            tokens.emplace_back(part);
        }
        start = plus + 1;
    }
    return tokens;
}

HRESULT MeasureDynamicPill(
    IDWriteFactory* dwrite,
    const PillContent& content,
    const PillStyle& style,
    const ThemeTokens& theme,
    PillMetrics* outMetrics) noexcept {
    if (dwrite == nullptr || outMetrics == nullptr) {
        return E_INVALIDARG;
    }

    PillMetrics metrics{};
    metrics.hasIcon = content.icon.has_value();
    metrics.hasLabel = !content.label.empty();

    const float dpi = style.dpiScale > 0.1f ? style.dpiScale : 1.0f;
    const auto labelWeight = static_cast<DWRITE_FONT_WEIGHT>(theme.typography.controlWeight);

    float labelW = 0.0f;
    float labelH = 0.0f;
    if (metrics.hasLabel) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        DWRITE_TEXT_METRICS tm{};
        const HRESULT hr = CreateNowrapTextLayout(
            dwrite, content.label, theme.typography.uiFontFamily,
            style.labelFontSizeDip, labelWeight, false, &layout, &tm);
        if (FAILED(hr)) {
            return hr;
        }
        labelW = SnapDipToPixelCeil(tm.widthIncludingTrailingWhitespace, dpi);
        labelH = SnapDipToPixelCeil(tm.height, dpi);
        metrics.labelTextWidthDip = labelW;
        metrics.labelTextHeightDip = labelH;
        metrics.labelLineCount = tm.lineCount;
        if (tm.lineCount > 1u) {
            metrics.didWrap = true;
        }
    }

    const auto keyTokens = SplitShortcutTokens(content.shortcut, style.splitShortcutChord);
    metrics.keycaps.reserve(keyTokens.size());
    float maxKeycapH = 0.0f;
    for (const auto& tok : keyTokens) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> kLayout;
        DWRITE_TEXT_METRICS km{};
        const HRESULT hr = CreateNowrapTextLayout(
            dwrite, tok, theme.typography.monoFontFamily,
            style.keycapFontSizeDip, DWRITE_FONT_WEIGHT_NORMAL, true, &kLayout, &km);
        if (FAILED(hr)) {
            return hr;
        }
        KeycapMetrics cap{};
        cap.text = tok;
        cap.textWidthDip = SnapDipToPixelCeil(km.widthIncludingTrailingWhitespace, dpi);
        cap.textHeightDip = SnapDipToPixelCeil(km.height, dpi);
        cap.lineCount = km.lineCount;
        if (km.lineCount > 1u) {
            metrics.didWrap = true;
        }
        const float boxH = SnapDipToPixelCeil(cap.textHeightDip + style.keycapPaddingVDip * 2.0f, dpi);
        maxKeycapH = std::max(maxKeycapH, boxH);
        metrics.keycaps.push_back(std::move(cap));
    }

    const float contentH = std::max({
        metrics.hasIcon ? style.iconSizeDip : 0.0f,
        labelH,
        maxKeycapH,
    });
    const float totalH = SnapDipToPixelCeil(
        std::max(style.minHeightDip, contentH + style.paddingVerticalDip * 2.0f), dpi);

    float x = style.paddingLeftDip;
    bool hasPreceding = false;
    if (metrics.hasIcon) {
        const float iy = (totalH - style.iconSizeDip) * 0.5f;
        metrics.iconRect = D2D1::RectF(x, iy, x + style.iconSizeDip, iy + style.iconSizeDip);
        x += style.iconSizeDip;
        hasPreceding = true;
    }

    if (metrics.hasLabel) {
        if (hasPreceding) {
            x += style.iconLabelGapDip;
        }
        const float ly = (totalH - labelH) * 0.5f;
        metrics.labelRect = D2D1::RectF(x, ly, x + labelW, ly + labelH);
        x += labelW;
        hasPreceding = true;
    }

    if (!metrics.keycaps.empty()) {
        if (hasPreceding) {
            x += style.labelShortcutGapDip;
        }
        for (size_t i = 0; i < metrics.keycaps.size(); ++i) {
            if (i > 0u) {
                x += style.keycapGapDip;
            }
            auto& cap = metrics.keycaps[i];
            const float boxW = SnapDipToPixelCeil(
                cap.textWidthDip + style.keycapPaddingHDip * 2.0f, dpi);
            const float boxH = SnapDipToPixelCeil(
                cap.textHeightDip + style.keycapPaddingVDip * 2.0f, dpi);
            const float by = (totalH - boxH) * 0.5f;
            cap.boxRect = D2D1::RectF(x, by, x + boxW, by + boxH);
            cap.textRect = D2D1::RectF(
                x + style.keycapPaddingHDip,
                by + style.keycapPaddingVDip,
                x + style.keycapPaddingHDip + cap.textWidthDip,
                by + style.keycapPaddingVDip + cap.textHeightDip);
            x += boxW;
        }
    }

    metrics.widthDip = SnapDipToPixelCeil(x + style.paddingRightDip, dpi);
    if (style.trimLabel && style.maxWidthDip > 0 && metrics.widthDip > style.maxWidthDip && metrics.hasLabel) {
        const float delta = metrics.widthDip - style.maxWidthDip;
        if (labelW > delta) {
            metrics.trimmedLabel = true;
            metrics.widthDip = style.maxWidthDip;
            metrics.labelRect.right -= delta;
            for (auto& cap : metrics.keycaps) {
                cap.boxRect.left -= delta;
                cap.boxRect.right -= delta;
                cap.textRect.left -= delta;
                cap.textRect.right -= delta;
            }
        }
    }
    metrics.heightDip = totalH;
    metrics.exceedsMaxWidth = (style.maxWidthDip > 0.0f) && (metrics.widthDip > style.maxWidthDip);
    *outMetrics = std::move(metrics);
    return S_OK;
}

HRESULT DrawDynamicPill(
    ID2D1RenderTarget* rt,
    IDWriteFactory* dwrite,
    SvgIconCache* iconCache,
    const PillContent& content,
    const PillMetrics& metrics,
    const PillStyle& style,
    const ThemeTokens& theme,
    D2D1_POINT_2F originDip,
    PillVisualState state) noexcept {
    if (rt == nullptr || dwrite == nullptr) {
        return E_INVALIDARG;
    }

    const bool isPrimary =
        state == PillVisualState::Primary ||
        state == PillVisualState::PrimaryHovered ||
        state == PillVisualState::PrimaryPressed;

    D2D1_COLOR_F bgColor = theme.colors.surface;
    D2D1_COLOR_F fgColor = theme.colors.text;
    if (state == PillVisualState::Selected) {
        bgColor = theme.colors.accentSoft;
        fgColor = theme.colors.accent;
    } else if (state == PillVisualState::Hovered) {
        bgColor = theme.colors.hover;
    } else if (state == PillVisualState::Pressed) {
        bgColor = theme.colors.press;
    } else if (state == PillVisualState::Primary) {
        bgColor = theme.colors.pri;
        fgColor = theme.colors.priText;
    } else if (state == PillVisualState::PrimaryHovered) {
        bgColor = theme.colors.priHover;
        fgColor = theme.colors.priText;
    } else if (state == PillVisualState::PrimaryPressed) {
        bgColor = theme.colors.priPress;
        fgColor = theme.colors.priText;
    }

    auto offsetRect = [originDip](D2D1_RECT_F r) noexcept -> D2D1_RECT_F {
        return D2D1::RectF(
            r.left + originDip.x, r.top + originDip.y,
            r.right + originDip.x, r.bottom + originDip.y);
    };

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> bgBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> borderBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> fgBrush;
    HRESULT hr = rt->CreateSolidColorBrush(bgColor, &bgBrush);
    if (FAILED(hr)) return hr;
    hr = rt->CreateSolidColorBrush(theme.colors.btnBorder, &borderBrush);
    if (FAILED(hr)) return hr;
    hr = rt->CreateSolidColorBrush(fgColor, &fgBrush);
    if (FAILED(hr)) return hr;

    const D2D1_RECT_F pillRect = D2D1::RectF(
        originDip.x, originDip.y,
        originDip.x + metrics.widthDip, originDip.y + metrics.heightDip);
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
        pillRect, theme.radii.control, theme.radii.control);
    rt->FillRoundedRectangle(rr, bgBrush.Get());
    if (!isPrimary) {
        rt->DrawRoundedRectangle(rr, borderBrush.Get(), 1.0f);
    }

    if (metrics.hasIcon && content.icon.has_value() && iconCache != nullptr) {
        hr = iconCache->DrawIcon(rt, *content.icon, offsetRect(metrics.iconRect), fgColor, 1.85f);
        if (FAILED(hr)) return hr;
    }

    if (metrics.hasLabel && !content.label.empty()) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        DWRITE_TEXT_METRICS tm{};
        hr = CreateNowrapTextLayout(
            dwrite, content.label, theme.typography.uiFontFamily,
            style.labelFontSizeDip, static_cast<DWRITE_FONT_WEIGHT>(theme.typography.controlWeight),
            false, &layout, &tm);
        if (FAILED(hr)) return hr;
        const D2D1_RECT_F lr = offsetRect(metrics.labelRect);
        if (metrics.trimmedLabel) {
            Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis;
            const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            hr = dwrite->CreateEllipsisTrimmingSign(layout.Get(), &ellipsis);
            if (FAILED(hr)) return hr;
            hr = layout->SetTrimming(&trim, ellipsis.Get());
            if (FAILED(hr)) return hr;
            hr = layout->SetMaxWidth(lr.right - lr.left);
            if (FAILED(hr)) return hr;
        }
        rt->DrawTextLayout(D2D1::Point2F(lr.left, lr.top), layout.Get(), fgBrush.Get());
    }

    if (!metrics.keycaps.empty()) {
        const D2D1_COLOR_F capBg = isPrimary ? Rgba8(255, 255, 255, 0.16f) : theme.colors.tile;
        const D2D1_COLOR_F capFg = isPrimary ? theme.colors.priText : theme.colors.text2;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> capBgBrush;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> capFgBrush;
        hr = rt->CreateSolidColorBrush(capBg, &capBgBrush);
        if (FAILED(hr)) return hr;
        hr = rt->CreateSolidColorBrush(capFg, &capFgBrush);
        if (FAILED(hr)) return hr;

        for (const auto& cap : metrics.keycaps) {
            const D2D1_RECT_F br = offsetRect(cap.boxRect);
            const D2D1_ROUNDED_RECT capRr = D2D1::RoundedRect(
                br, theme.radii.keycap, theme.radii.keycap);
            rt->FillRoundedRectangle(capRr, capBgBrush.Get());
            if (!isPrimary) {
                rt->DrawRoundedRectangle(capRr, borderBrush.Get(), 1.0f);
            }
            Microsoft::WRL::ComPtr<IDWriteTextLayout> kl;
            DWRITE_TEXT_METRICS km{};
            hr = CreateNowrapTextLayout(
                dwrite, cap.text, theme.typography.monoFontFamily,
                style.keycapFontSizeDip, DWRITE_FONT_WEIGHT_NORMAL, true, &kl, &km);
            if (FAILED(hr)) return hr;
            const D2D1_RECT_F tr = offsetRect(cap.textRect);
            rt->DrawTextLayout(D2D1::Point2F(tr.left, tr.top), kl.Get(), capFgBrush.Get());
        }
    }
    return S_OK;
}

} // namespace coop::ui_d2d

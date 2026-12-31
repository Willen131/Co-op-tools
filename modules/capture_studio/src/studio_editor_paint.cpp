// Purpose: Direct2D rendering for 3-tier full-frame editor, filmstrip, popovers, and zoom subtrack
// Entry: editorPaint
// Layer: L4 capture_studio
// Thread: Host UI thread only
// Ownership: Uses caller-owned ID2D1RenderTarget and StudioState::d2dCache (zero leaks)
// License: GPL-3.0
#include "studio_editor.h"
#include "studio_state.h"
#include "studio_i18n.h"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace coop::capture_studio {
namespace {

using namespace coop::ui_d2d;
using Microsoft::WRL::ComPtr;

D2D1_COLOR_F withAlpha(D2D1_COLOR_F c, float a) noexcept { c.a = a; return c; }

D2D1_COLOR_F rgbHex(uint32_t rgb, float a = 1.f) noexcept {
    return D2D1::ColorF(float((rgb >> 16) & 0xffu) / 255.f,
                        float((rgb >> 8) & 0xffu) / 255.f,
                        float(rgb & 0xffu) / 255.f, a);
}

struct StudioEditorPalette {
    bool dark = true;
    D2D1_COLOR_F windowBg{};
    D2D1_COLOR_F stageBg{};
    D2D1_COLOR_F popoverBg{};
    D2D1_COLOR_F islandBg{};
    D2D1_COLOR_F capsuleBg{};
    D2D1_COLOR_F transportFill{};
    D2D1_COLOR_F transportHover{};
    D2D1_COLOR_F transportPress{};
    D2D1_COLOR_F primary{};
    D2D1_COLOR_F primaryHover{};
    D2D1_COLOR_F primaryPress{};
    D2D1_COLOR_F primarySoft{};
    D2D1_COLOR_F primaryText{};
    D2D1_COLOR_F border{};
    D2D1_COLOR_F borderStrong{};
    D2D1_COLOR_F text{};
    D2D1_COLOR_F text2{};
    D2D1_COLOR_F text3{};
};

StudioEditorPalette resolveEditorPalette(const ThemeTokens& tokens, bool win10Fallback) noexcept {
    const auto& c = tokens.colors;
    StudioEditorPalette p{};
    p.dark = tokens.mode == ResolvedThemeMode::Dark;
    p.primaryText = c.priText;
    if (p.dark && tokens.accent == ThemeAccent::Clay) {
        p.windowBg = rgbHex(0x161619u, win10Fallback ? 0.93f : 0.89f);
        p.stageBg = rgbHex(0x0C0C0Fu, 0.86f);
        p.popoverBg = rgbHex(0x1C1C21u, 0.96f);
        p.islandBg = rgbHex(0x1C1C21u, 0.88f);
        p.capsuleBg = D2D1::ColorF(1.f, 1.f, 1.f, 0.06f);
        p.transportFill = D2D1::ColorF(1.f, 1.f, 1.f, 0.09f);
        p.transportHover = D2D1::ColorF(1.f, 1.f, 1.f, 0.14f);
        p.transportPress = D2D1::ColorF(1.f, 1.f, 1.f, 0.19f);
        p.primary = rgbHex(0xE07A5Fu, 1.f);
        p.primaryHover = rgbHex(0xEA8A70u, 1.f);
        p.primaryPress = rgbHex(0xCC6A50u, 1.f);
        p.primarySoft = rgbHex(0xE07A5Fu, 0.18f);
        p.border = D2D1::ColorF(1.f, 1.f, 1.f, 0.08f);
        p.borderStrong = D2D1::ColorF(1.f, 1.f, 1.f, 0.15f);
        p.text = rgbHex(0xF2F0EAu, 1.f);
        p.text2 = rgbHex(0xB4B0A9u, 1.f);
        p.text3 = rgbHex(0x7D7A73u, 1.f);
    } else if (p.dark) {
        p.windowBg = rgbHex(0x15171Cu, win10Fallback ? 0.93f : 0.89f);
        p.stageBg = rgbHex(0x0B0D12u, 0.86f);
        p.popoverBg = rgbHex(0x1C1F26u, 0.96f);
        p.islandBg = rgbHex(0x1C1F26u, 0.88f);
        p.capsuleBg = D2D1::ColorF(1.f, 1.f, 1.f, 0.06f);
        p.transportFill = D2D1::ColorF(1.f, 1.f, 1.f, 0.09f);
        p.transportHover = D2D1::ColorF(1.f, 1.f, 1.f, 0.14f);
        p.transportPress = D2D1::ColorF(1.f, 1.f, 1.f, 0.19f);
        p.primary = c.pri;
        p.primaryHover = c.priHover;
        p.primaryPress = c.priPress;
        p.primarySoft = withAlpha(c.accent, 0.18f);
        p.border = D2D1::ColorF(1.f, 1.f, 1.f, 0.08f);
        p.borderStrong = D2D1::ColorF(1.f, 1.f, 1.f, 0.15f);
        p.text = c.text;
        p.text2 = c.text2;
        p.text3 = c.text3;
    } else {
        p.windowBg = withAlpha(c.bg, win10Fallback ? 0.92f : 0.88f);
        p.stageBg = withAlpha(c.stageBottom, 0.84f);
        p.popoverBg = withAlpha(c.surface, 0.96f);
        p.islandBg = withAlpha(c.surface, 0.90f);
        p.capsuleBg = withAlpha(c.text, 0.05f);
        p.transportFill = withAlpha(c.text, 0.08f);
        p.transportHover = withAlpha(c.text, 0.12f);
        p.transportPress = withAlpha(c.text, 0.16f);
        p.primary = c.pri;
        p.primaryHover = c.priHover;
        p.primaryPress = c.priPress;
        p.primarySoft = withAlpha(c.accent, 0.16f);
        p.border = withAlpha(c.text, 0.09f);
        p.borderStrong = withAlpha(c.text, 0.16f);
        p.text = c.text;
        p.text2 = c.text2;
        p.text3 = c.text3;
    }
    return p;
}

void drawTextSingle(ID2D1RenderTarget* rt, IDWriteFactory* writer, IDWriteTextFormat* fmt,
                    std::wstring_view text, const D2D1_RECT_F& rect, ID2D1Brush* brush,
                    bool tabular = false, DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
    if (!rt || !writer || !fmt || !brush || text.empty() || rect.right <= rect.left || rect.bottom <= rect.top) return;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(writer->CreateTextLayout(text.data(), UINT32(text.size()), fmt,
                                        rect.right - rect.left, rect.bottom - rect.top, &layout))) return;
    layout->SetTextAlignment(align);
    layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    ComPtr<IDWriteInlineObject> ellipsis;
    if (SUCCEEDED(writer->CreateEllipsisTrimmingSign(fmt, &ellipsis))) {
        const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        layout->SetTrimming(&trim, ellipsis.Get());
    }
    if (tabular) ApplyTabularFigures(writer, layout.Get(), UINT32(text.size()));
    rt->DrawTextLayout({rect.left, rect.top}, layout.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void drawPlayTriangle(ID2D1RenderTarget* rt, ID2D1Brush* brush, float cx, float cy, float radius) {
    ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    if (!factory) return;
    ComPtr<ID2D1PathGeometry> geom;
    if (FAILED(factory->CreatePathGeometry(&geom))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geom->Open(&sink))) return;
    sink->BeginFigure({cx - radius * 0.52f, cy - radius * 0.85f}, D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine({cx + radius * 0.92f, cy});
    sink->AddLine({cx - radius * 0.52f, cy + radius * 0.85f});
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (SUCCEEDED(sink->Close())) rt->FillGeometry(geom.Get(), brush);
}

void drawPauseBars(ID2D1RenderTarget* rt, ID2D1Brush* brush, float cx, float cy, float halfH) {
    const float barW = std::max(2.2f, halfH * 0.42f);
    const float gap = std::max(2.6f, halfH * 0.48f);
    rt->FillRoundedRectangle({{cx - gap * 0.5f - barW, cy - halfH, cx - gap * 0.5f, cy + halfH}, 1.f, 1.f}, brush);
    rt->FillRoundedRectangle({{cx + gap * 0.5f, cy - halfH, cx + gap * 0.5f + barW, cy + halfH}, 1.f, 1.f}, brush);
}

void drawStepChevron(ID2D1RenderTarget* rt, ID2D1Brush* brush, float cx, float cy, bool right) {
    const float dx = right ? 2.5f : -2.5f;
    rt->DrawLine({cx - dx, cy - 4.f}, {cx + dx, cy}, brush, 1.5f);
    rt->DrawLine({cx + dx, cy}, {cx - dx, cy + 4.f}, brush, 1.5f);
}

void drawChevron(ID2D1RenderTarget* rt, ID2D1Brush* brush, float cx, float cy, float halfW, bool up) {
    const float dy = up ? -halfW * 0.55f : halfW * 0.55f;
    rt->DrawLine({cx - halfW, cy - dy * 0.6f}, {cx, cy + dy * 0.8f}, brush, 1.4f);
    rt->DrawLine({cx, cy + dy * 0.8f}, {cx + halfW, cy - dy * 0.6f}, brush, 1.4f);
}

void drawFolderMark(ID2D1RenderTarget* rt, ID2D1Brush* brush, float left, float cy) {
    rt->DrawRoundedRectangle({{left, cy - 3.8f, left + 10.5f, cy + 4.2f}, 1.3f, 1.3f}, brush, 1.2f);
    rt->DrawLine({left + 0.8f, cy - 5.2f}, {left + 4.4f, cy - 5.2f}, brush, 1.2f);
}

void drawMinimizeMark(ID2D1RenderTarget* rt, ID2D1Brush* brush, float cx, float cy) {
    rt->FillRoundedRectangle({{cx - 5.f, cy - 0.75f, cx + 5.f, cy + 0.75f}, 0.75f, 0.75f}, brush);
}

void drawResetMark(ID2D1RenderTarget* rt, ID2D1Brush* brush, float cx, float cy) {
    ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    if (!factory) return;
    ComPtr<ID2D1PathGeometry> geom;
    if (FAILED(factory->CreatePathGeometry(&geom))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geom->Open(&sink))) return;
    const float r = 5.2f;
    sink->BeginFigure({cx - r * 0.72f, cy - r * 0.68f}, D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddArc({{cx - r, cy}, {r, r}, 0.f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE});
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (SUCCEEDED(sink->Close())) rt->DrawGeometry(geom.Get(), brush, 1.4f);
    rt->DrawLine({cx - r * 0.85f, cy - r * 0.95f}, {cx - r * 0.72f, cy - r * 0.35f}, brush, 1.4f);
    rt->DrawLine({cx - r * 0.25f, cy - r * 0.55f}, {cx - r * 0.72f, cy - r * 0.35f}, brush, 1.4f);
}

void drawMagnifierMark(ID2D1RenderTarget* rt, ID2D1Brush* brush, float cx, float cy) {
    rt->DrawEllipse({{cx - 1.2f, cy - 1.2f}, 3.6f, 3.6f}, brush, 1.3f);
    rt->DrawLine({cx + 1.4f, cy + 1.4f}, {cx + 4.6f, cy + 4.6f}, brush, 1.5f);
}

void drawStarMark(ID2D1RenderTarget* rt, ID2D1Brush* brush, float cx, float cy, float r) {
    ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    if (!factory) return;
    ComPtr<ID2D1PathGeometry> geom;
    if (FAILED(factory->CreatePathGeometry(&geom))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geom->Open(&sink))) return;
    const float ir = r * 0.38f;
    sink->BeginFigure({cx, cy - r}, D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine({cx + ir, cy - ir});
    sink->AddLine({cx + r, cy});
    sink->AddLine({cx + ir, cy + ir});
    sink->AddLine({cx, cy + r});
    sink->AddLine({cx - ir, cy + ir});
    sink->AddLine({cx - r, cy});
    sink->AddLine({cx - ir, cy - ir});
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (SUCCEEDED(sink->Close())) rt->FillGeometry(geom.Get(), brush);
}

void drawToggleSwitch(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float rightX, float cy,
                      bool on, const StudioEditorPalette& pal) {
    const float w = 28.f, h = 15.f;
    const D2D1_RECT_F track{rightX - w, cy - h * 0.5f, rightX, cy + h * 0.5f};
    brush->SetColor(on ? pal.primary : pal.transportFill);
    rt->FillRoundedRectangle({track, h * 0.5f, h * 0.5f}, brush);
    brush->SetColor(on ? pal.primary : pal.borderStrong);
    rt->DrawRoundedRectangle({track, h * 0.5f, h * 0.5f}, brush, 1.f);
    const float knobX = on ? (track.right - h * 0.5f) : (track.left + h * 0.5f);
    brush->SetColor(on ? pal.primaryText : pal.text2);
    rt->FillEllipse({{knobX, cy}, 5.2f, 5.2f}, brush);
}

void drawInlineField(ID2D1RenderTarget* rt, StudioState& s, const D2D1_RECT_F& box,
                     const std::wstring& value, std::wstring_view suffix, std::wstring_view placeholder,
                     bool active, bool borderless, const StudioEditorPalette& pal, const ThemeTokens& tokens) {
    ID2D1SolidColorBrush* brush = s.d2dCache.solidBrush(rt, pal.transportFill);
    if (active) {
        brush->SetColor(pal.popoverBg);
        rt->FillRoundedRectangle({box, tokens.radii.control, tokens.radii.control}, brush);
        brush->SetColor(pal.primary);
        rt->DrawRoundedRectangle({{box.left + 0.75f, box.top + 0.75f, box.right - 0.75f, box.bottom - 0.75f},
                                  tokens.radii.control, tokens.radii.control}, brush, 1.4f);
    } else if (!borderless) {
        brush->SetColor(pal.capsuleBg);
        rt->FillRoundedRectangle({box, tokens.radii.control, tokens.radii.control}, brush);
        brush->SetColor(pal.borderStrong);
        rt->DrawRoundedRectangle({box, tokens.radii.control, tokens.radii.control}, brush, 1.f);
    }

    const float suffixSpan = suffix.empty() ? 0.f : 31.f;
    const D2D1_RECT_F textRect{box.left + 6.f, box.top, std::max(box.left + 12.f, box.right - 4.f - suffixSpan), box.bottom};
    const std::wstring_view comp = active ? editorImeComposition() : std::wstring_view{};
    if (!active && value.empty()) {
        brush->SetColor(pal.text3);
        drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui12.Get(), placeholder, textRect, brush);
        if (!suffix.empty()) {
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.mono11_5.Get(), suffix,
                           {textRect.right + 1.f, box.top, box.right - 4.f, box.bottom}, brush, true, DWRITE_TEXT_ALIGNMENT_LEADING);
        }
        return;
    }

    std::wstring displayText = value;
    const size_t caretPos = std::min(s.inlineCaret, displayText.size());
    if (!comp.empty()) displayText.insert(caretPos, comp);

    ComPtr<IDWriteTextLayout> layout;
    const float fieldW = std::max(8.f, textRect.right - textRect.left);
    const float fieldH = std::max(8.f, textRect.bottom - textRect.top);
    float textAdvance = fieldW;
    if (s.writer && SUCCEEDED(s.writer->CreateTextLayout(
            displayText.data(), UINT32(displayText.size()), s.d2dCache.ui12.Get(), 10000.f, fieldH, &layout))) {
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (!comp.empty()) layout->SetUnderline(TRUE, {UINT32(caretPos), UINT32(comp.size())});
        DWRITE_TEXT_METRICS tm{};
        if (SUCCEEDED(layout->GetMetrics(&tm))) textAdvance = std::min(fieldW, std::ceil(tm.widthIncludingTrailingWhitespace));
        float caretX = 0.f;
        if (active) {
            const size_t vc = caretPos + comp.size();
            FLOAT px = 0.f, py = 0.f; DWRITE_HIT_TEST_METRICS hm{};
            if (vc > 0 && vc >= displayText.size()) {
                if (SUCCEEDED(layout->HitTestTextPosition(UINT32(displayText.size() - 1), TRUE, &px, &py, &hm))) caretX = px;
            } else if (vc < displayText.size()) {
                if (SUCCEEDED(layout->HitTestTextPosition(UINT32(vc), FALSE, &px, &py, &hm))) caretX = px;
            }
        }
        const float scrollX = (active && caretX > fieldW - 4.f) ? (caretX - (fieldW - 4.f)) : 0.f;
        rt->PushAxisAlignedClip(textRect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        brush->SetColor(pal.text);
        rt->DrawTextLayout({textRect.left - scrollX, textRect.top}, layout.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_NONE);
        if (active) {
            const float cx = textRect.left + caretX - scrollX;
            brush->SetColor(pal.primary);
            rt->DrawLine({cx, box.top + 5.f}, {cx, box.bottom - 5.f}, brush, 1.5f);
        }
        rt->PopAxisAlignedClip();
    }
    if (!suffix.empty()) {
        const float sufL = active ? (textRect.right + 1.f) : std::min(textRect.right + 1.f, textRect.left + textAdvance + 2.f);
        brush->SetColor(pal.text3);
        drawTextSingle(rt, s.writer.Get(), s.d2dCache.mono11_5.Get(), suffix,
                       {sufL, box.top, box.right - 2.f, box.bottom}, brush, true, DWRITE_TEXT_ALIGNMENT_LEADING);
    }
}

void drawTier1Chrome(ID2D1RenderTarget* rt, StudioState& s, const AcrylicMaterial& mat,
                     const ThemeTokens& tokens, const StudioEditorPalette& pal) {
    ID2D1SolidColorBrush* brush = s.d2dCache.solidBrush(rt, pal.text);
    const ToastTone dotTone = s.stagingBusy.load() ? ToastTone::Warning
                            : s.saved.empty() ? ToastTone::Error
                            : s.hasUnsavedEdits ? ToastTone::Accent : ToastTone::Success;
    brush->SetColor(GetToastDotColor(mat, dotTone));
    rt->FillEllipse({{18.f, 22.f}, 3.5f, 3.5f}, brush);

    const std::wstring& stemText = s.renamingTitle ? s.titleDraft : s.titleStem;
    drawInlineField(rt, s, s.titleEditBox, stemText, L".mp4", tr(Sid::RenameHint), s.renamingTitle, true, pal, tokens);

    if (s.clip && s.buttons.size() > 13) {
        const float chipLeft = s.buttons[13].box().right + 10.f;
        const float chipRight = s.buttons[12].box().left - 10.f;
        if (chipRight - chipLeft >= 74.f) {
            const auto [ow, oh] = s.edit.outputDimensions(s.clip->width, s.clip->height);
            wchar_t dims[48]{};
            swprintf_s(dims, L"%d × %d", ow, oh);
            brush->SetColor(pal.text3);
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.mono11_5.Get(), dims,
                           {chipLeft, 8.f, chipRight, 36.f}, brush, true, DWRITE_TEXT_ALIGNMENT_LEADING);
        }
    }
    brush->SetColor(pal.border);
    rt->DrawLine({10.f, kEditorTopBarH - 0.5f}, {s.width - 10.f, kEditorTopBarH - 0.5f}, brush, 1.f);
}

void drawTier2Preview(ID2D1RenderTarget* rt, StudioState& s, const ThemeTokens& tokens, const StudioEditorPalette& pal) {
    ID2D1SolidColorBrush* brush = s.d2dCache.solidBrush(rt, pal.stageBg);
    const float r = tokens.radii.stage;
    rt->FillRoundedRectangle({s.previewStageBox, r, r}, brush);

    if (s.display.empty() && !s.previewing && !s.previewWorker.isPreviewBusy() && !s.failure) s.doRequestPreview();
    const int bmpW = s.displayW > 0 ? s.displayW : (s.clip ? s.clip->width : 0);
    const int bmpH = s.displayH > 0 ? s.displayH : (s.clip ? s.clip->height : 0);
    if ((!s.preview || s.previewBitmapW != bmpW || s.previewBitmapH != bmpH) &&
        !s.display.empty() && bmpW > 0 && bmpH > 0 && s.display.size() >= size_t(bmpW) * size_t(bmpH)) {
        s.preview.Reset();
        s.previewBitmapW = s.previewBitmapH = 0;
        if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(UINT32(bmpW), UINT32(bmpH)), s.display.data(), UINT32(bmpW * 4),
                D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)), &s.preview))) {
            s.previewBitmapW = bmpW;
            s.previewBitmapH = bmpH;
        }
    }
    // The renderer has already projected the frame and background together. Never
    // stretch the previous frame into a newly selected aspect while waiting.
    if (s.preview && s.previewVideoBox.right > s.previewVideoBox.left) {
        const auto& box = s.previewVideoBox;
        const float w = box.right - box.left, h = box.bottom - box.top;
        const float fit = std::min(w / float(s.previewBitmapW), h / float(s.previewBitmapH));
        const float dx = (w - fit * float(s.previewBitmapW)) * .5f;
        const float dy = (h - fit * float(s.previewBitmapH)) * .5f;
        rt->DrawBitmap(s.preview.Get(), D2D1::RectF(box.left + dx, box.top + dy, box.right - dx, box.bottom - dy),
                       1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }

    // Subtle frosted bottom-right "Space 播放" badge ONLY when paused (auto-hidden when playing).
    float noticeMaxRight = s.previewStageBox.right - 10.f;
    if (!s.playing) {
        const auto hint = tr(Sid::SpaceToPlay);
        const float tagW = std::min(156.f, std::max(84.f, float(hint.size()) * 8.5f + 22.f));
        const D2D1_RECT_F tagBox{
            std::max(s.previewStageBox.left + 8.f, s.previewStageBox.right - tagW - 10.f),
            s.previewStageBox.bottom - 30.f, s.previewStageBox.right - 10.f, s.previewStageBox.bottom - 8.f
        };
        noticeMaxRight = std::min(noticeMaxRight, tagBox.left - 8.f);
        brush->SetColor(withAlpha(pal.popoverBg, 0.78f));
        rt->FillRoundedRectangle({tagBox, 11.f, 11.f}, brush);
        brush->SetColor(pal.border);
        rt->DrawRoundedRectangle({tagBox, 11.f, 11.f}, brush, 1.f);
        brush->SetColor(pal.text2);
        drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), hint,
                       {tagBox.left + 6.f, tagBox.top, tagBox.right - 6.f, tagBox.bottom}, brush, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    if (!s.notice.empty() && !(s.activeDrawer == DrawerTab::Canvas && s.notice == tr(Sid::InvalidBg))) {
        const float banLeft = s.previewStageBox.left + 10.f;
        const float maxW = std::max(140.f, (s.previewStageBox.right - s.previewStageBox.left) * 0.62f);
        const float banRight = std::min(banLeft + maxW, noticeMaxRight);
        if (banRight > banLeft + 24.f) {
            const D2D1_RECT_F banBox{banLeft, s.previewStageBox.bottom - 30.f,
                                     banRight, s.previewStageBox.bottom - 8.f};
            brush->SetColor(withAlpha(pal.popoverBg, 0.88f));
            rt->FillRoundedRectangle({banBox, 8.f, 8.f}, brush);
            brush->SetColor(s.confirmingClose ? pal.primary : pal.borderStrong);
            rt->DrawRoundedRectangle({banBox, 8.f, 8.f}, brush, 1.f);
            brush->SetColor(pal.text);
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), s.notice,
                           {banBox.left + 8.f, banBox.top, banBox.right - 8.f, banBox.bottom}, brush);
        }
    }

    // Hover-only soft translucent monochrome ▶/⏸ strictly inside previewVideoBox.
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG age = (s.toggleFeedbackTick && now >= s.toggleFeedbackTick) ? (now - s.toggleFeedbackTick) : 9999ULL;
    float fbAlpha = 0.f;
    if (s.previewHovered && !editorAnyFloatingOpen(s)) fbAlpha = 0.86f;
    else if (age < 260ULL && !editorAnyFloatingOpen(s)) fbAlpha = 0.82f * (1.f - float(age) / 260.f);
    if (fbAlpha > 0.02f && s.previewVideoBox.right > s.previewVideoBox.left) {
        const float cx = (s.previewVideoBox.left + s.previewVideoBox.right) * 0.5f;
        const float cy = (s.previewVideoBox.top + s.previewVideoBox.bottom) * 0.5f;
        brush->SetColor(withAlpha(pal.popoverBg, 0.72f * fbAlpha));
        rt->FillEllipse({{cx, cy}, 21.f, 21.f}, brush);
        brush->SetColor(withAlpha(pal.borderStrong, fbAlpha));
        rt->DrawEllipse({{cx, cy}, 21.f, 21.f}, brush, 1.f);
        brush->SetColor(withAlpha(pal.text, fbAlpha));
        const bool showPause = s.previewHovered ? s.playing : s.toggleFeedbackPlayState;
        if (showPause) drawPauseBars(rt, brush, cx, cy, 7.f);
        else drawPlayTriangle(rt, brush, cx + 1.f, cy, 7.5f);
    }

    // Top-Center Floating HUD Capsule Island backdrop.
    if (s.hudIslandBox.right > s.hudIslandBox.left) {
        brush->SetColor(pal.islandBg);
        rt->FillRoundedRectangle({s.hudIslandBox, 14.f, 14.f}, brush);
        brush->SetColor(pal.borderStrong);
        rt->DrawRoundedRectangle({s.hudIslandBox, 14.f, 14.f}, brush, 1.f);
    }
}

void drawTimelineRuler(ID2D1RenderTarget* rt, StudioState& s, const StudioEditorPalette& pal) {
    const auto& r = s.timelineRulerBox;
    if (r.right <= r.left + 8.f) return;
    ID2D1SolidColorBrush* brush = s.d2dCache.solidBrush(rt, pal.border);
    const int hz = std::max(1, s.edit.frameRate);
    const double totalSec = double(std::max(1, s.edit.length())) / double(hz);
    const float spanPx = r.right - r.left;
    const double steps[] = {0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0};
    double stepSec = 60.0;
    for (double cand : steps) {
        if (spanPx * (cand / std::max(0.01, totalSec)) >= 52.f) { stepSec = cand; break; }
    }
    for (double sec = 0.0; sec <= totalSec + 1e-4; sec += stepSec) {
        const float tx = r.left + spanPx * float(std::clamp(sec / std::max(0.01, totalSec), 0.0, 1.0));
        brush->SetColor(pal.borderStrong);
        rt->DrawLine({tx, r.bottom - 4.f}, {tx, r.bottom}, brush, 1.f);
        wchar_t lbl[24]{};
        if (stepSec < 1.0) swprintf_s(lbl, L"%.1fs", sec);
        else swprintf_s(lbl, L"%ds", int(std::lround(sec)));
        const float lblSpan = 38.f;
        const float lx = std::clamp(tx - lblSpan * 0.5f, r.left, std::max(r.left, r.right - lblSpan));
        const auto align = (tx <= r.left + 4.f) ? DWRITE_TEXT_ALIGNMENT_LEADING
                         : (tx >= r.right - 4.f) ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER;
        brush->SetColor(pal.text3);
        drawTextSingle(rt, s.writer.Get(), s.d2dCache.mono11_5.Get(), lbl,
                       {lx, r.top, lx + lblSpan, r.bottom - 3.f}, brush, true, align);
    }
}

void uploadThumbAtlasIfNeeded(ID2D1RenderTarget* rt, StudioState& s) {
    const int atlasW = s.thumbTileCount * s.thumbTileW;
    const int atlasH = s.thumbTileH;
    if (atlasW <= 0 || atlasH <= 0 || s.thumbPixels.size() < size_t(atlasW) * size_t(atlasH)) return;
    if (s.thumbAtlas && s.thumbAtlasW == atlasW && s.thumbAtlasH == atlasH) return;
    s.thumbAtlas.Reset();
    s.thumbAtlasW = s.thumbAtlasH = 0;
    if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(UINT32(atlasW), UINT32(atlasH)), s.thumbPixels.data(), UINT32(atlasW * 4),
            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)), &s.thumbAtlas))) {
        s.thumbAtlasW = atlasW;
        s.thumbAtlasH = atlasH;
    }
}

void drawTier3Filmstrip(ID2D1RenderTarget* rt, StudioState& s, const StudioEditorPalette& pal) {
    ID2D1SolidColorBrush* brush = s.d2dCache.solidBrush(rt, pal.text);

    // Upper Tier 3: Timecode (constant neutral color), Selected Segment Badge, and Clip Capsule backdrop.
    if (s.buttons.size() > 2) {
        const int hz = std::max(1, s.edit.frameRate);
        const int curRel = std::max(0, s.playhead - s.edit.first);
        const int effTotal = std::max(1, s.edit.end - s.edit.first);
        const std::wstring tc = editorTimeText(curRel, hz) + L" / " + editorTimeText(effTotal, hz);
        const auto& box = s.timecodeBox;
        const float available = box.right - box.left - 2.f;
        ComPtr<IDWriteTextLayout> layout;
        if (SUCCEEDED(s.writer->CreateTextLayout(tc.data(), UINT32(tc.size()), s.d2dCache.mono11_5.Get(),
                                                  available, box.bottom - box.top, &layout))) {
            layout->SetReadingDirection(DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
            layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(layout->GetMetrics(&metrics)) && metrics.width > available)
                layout->SetFontSize(11.5f * available / metrics.width, {0, UINT32(tc.size())});
            brush->SetColor(pal.text2);
            rt->DrawTextLayout({box.left + 1.f, box.top}, layout.Get(), brush);
        }
    }
    if (s.segBadgeBox.right > s.segBadgeBox.left) {
        const bool multi = s.edit.activeCount() >= 2;
        brush->SetColor(multi ? pal.primarySoft : pal.capsuleBg);
        rt->FillRoundedRectangle({s.segBadgeBox, 6.f, 6.f}, brush);
        brush->SetColor(multi ? pal.primary : pal.border);
        rt->DrawRoundedRectangle({s.segBadgeBox, 6.f, 6.f}, brush, 1.f);
        brush->SetColor(multi ? pal.primary : pal.text2);
        drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), editorSegmentBadgeText(s),
                       {s.segBadgeBox.left + 7.f, s.segBadgeBox.top, s.segBadgeBox.right - 7.f, s.segBadgeBox.bottom},
                       brush, true, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (s.clipIslandBox.right > s.clipIslandBox.left) {
        brush->SetColor(pal.capsuleBg);
        rt->FillRoundedRectangle({s.clipIslandBox, 8.f, 8.f}, brush);
        brush->SetColor(pal.border);
        rt->DrawRoundedRectangle({s.clipIslandBox, 8.f, 8.f}, brush, 1.f);
    }

    drawTimelineRuler(rt, s, pal);
    uploadThumbAtlasIfNeeded(rt, s);

    const auto& wb = s.timelineWaveBox;
    const float leftX = editorFrameX(s, s.edit.first);
    const float rightX = editorFrameX(s, s.edit.end);
    brush->SetColor(pal.stageBg);
    rt->FillRoundedRectangle({wb, 6.f, 6.f}, brush);

    const bool multiSeg = s.segmentBoxes.size() >= 2;
    const float tileAspect = (s.thumbTileW > 0 && s.thumbTileH > 0)
        ? (float(s.thumbTileW) / float(s.thumbTileH)) : (16.f / 9.f);
    const float tileDrawSpan = std::max(28.f, (wb.bottom - wb.top) * tileAspect);

    for (size_t k = 0; k < s.segmentBoxes.size() && k < s.segmentClipIndices.size(); ++k) {
        const auto& sb = s.segmentBoxes[k];
        const int clipIdx = s.segmentClipIndices[k];
        if (clipIdx < 0 || clipIdx >= int(s.edit.clips.size())) continue;
        const auto& seg = s.edit.clips[size_t(clipIdx)];
        const bool isSelected = !multiSeg || (clipIdx == s.selectedClipIndex);
        const float segAlpha = isSelected ? 1.0f : 0.45f;

        rt->PushAxisAlignedClip(sb, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        brush->SetColor(withAlpha(pal.popoverBg, isSelected ? 0.92f : 0.50f));
        rt->FillRoundedRectangle({sb, 5.f, 5.f}, brush);

        if (s.thumbAtlas && s.thumbTileCount > 0 && s.thumbSrcFrames > 0) {
            const float segSpan = std::max(1.f, sb.right - sb.left);
            for (float tx = sb.left; tx < sb.right; tx += tileDrawSpan) {
                const float tileR = std::min(sb.right, tx + tileDrawSpan);
                const float midFrac = std::clamp(((tx + tileR) * 0.5f - sb.left) / segSpan, 0.f, 1.f);
                const double srcF = double(seg.begin) + double(midFrac) * double(std::max(1, seg.end - seg.begin));
                const int tIdx = std::clamp(int(srcF * double(s.thumbTileCount) / double(s.thumbSrcFrames)),
                                            0, s.thumbTileCount - 1);
                const float srcL = float(tIdx * s.thumbTileW);
                const float srcSpan = float(s.thumbTileW) * ((tileR - tx) / tileDrawSpan);
                rt->DrawBitmap(s.thumbAtlas.Get(), {tx, sb.top, tileR, sb.bottom}, segAlpha,
                               D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,
                               {srcL, 0.f, srcL + std::max(1.f, srcSpan), float(s.thumbTileH)});
            }
        }
        // Soft translucent audio envelope waveform along lower 42% of segment.
        const float waveBaseY = sb.bottom - 2.f;
        for (size_t i = 0; i < s.bars.size(); ++i) {
            const float bx = wb.left + float(i) * 3.f + 1.5f;
            if (bx < sb.left || bx > sb.right) continue;
            const float amp = 1.5f + ((i < s.levels.size() ? std::max(s.levels[i], s.bars[i] * 0.5f) : s.bars[i]) * 14.f);
            brush->SetColor(withAlpha(isSelected ? pal.primaryText : pal.text3, isSelected ? 0.42f : 0.22f));
            rt->DrawLine({bx, waveBaseY - amp}, {bx, waveBaseY}, brush, 1.5f);
        }
        if (!isSelected) {
            brush->SetColor(D2D1::ColorF(0.f, 0.f, 0.f, 0.42f));
            rt->FillRectangle(sb, brush);
        }
        rt->PopAxisAlignedClip();

        if (multiSeg) {
            const std::wstring tag = editorSegmentTagText(int(k + 1), isSelected);
            const float segSpan = sb.right - sb.left;
            if (isSelected) {
                brush->SetColor(pal.primary);
                rt->DrawRoundedRectangle({{sb.left + 1.f, sb.top + 1.f, sb.right - 1.f, sb.bottom - 1.f}, 5.f, 5.f}, brush, 2.f);
                if (segSpan >= 42.f) {
                    const float tagW = std::min(segSpan - 8.f, std::max(54.f, float(tag.size()) * 9.5f + 22.f));
                    const D2D1_RECT_F tagBox{sb.left + 4.f, sb.top + 4.f, sb.left + 4.f + tagW, sb.top + 20.f};
                    brush->SetColor(pal.primary);
                    rt->FillRoundedRectangle({tagBox, 4.f, 4.f}, brush);
                    brush->SetColor(pal.primaryText);
                    drawStarMark(rt, brush, tagBox.left + 8.f, (tagBox.top + tagBox.bottom) * 0.5f, 3.8f);
                    drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), tag,
                                   {tagBox.left + 14.f, tagBox.top, tagBox.right - 4.f, tagBox.bottom}, brush);
                }
            } else {
                brush->SetColor(pal.border);
                rt->DrawRoundedRectangle({sb, 5.f, 5.f}, brush, 1.f);
                if (segSpan >= 36.f) {
                    const float tagW = std::min(segSpan - 8.f, std::max(34.f, float(tag.size()) * 9.f + 12.f));
                    const D2D1_RECT_F tagBox{sb.left + 4.f, sb.top + 4.f, sb.left + 4.f + tagW, sb.top + 19.f};
                    brush->SetColor(withAlpha(pal.popoverBg, 0.78f));
                    rt->FillRoundedRectangle({tagBox, 4.f, 4.f}, brush);
                    brush->SetColor(pal.text2);
                    drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), tag,
                                   {tagBox.left + 4.f, tagBox.top, tagBox.right - 4.f, tagBox.bottom}, brush);
                }
            }
        } else {
            brush->SetColor(pal.borderStrong);
            rt->DrawRoundedRectangle({sb, 5.f, 5.f}, brush, 1.f);
        }
        if ((seg.num() != 1 || seg.den() != 1) && (sb.right - sb.left) >= 48.f) {
            const wchar_t* sp = (seg.num() == 1 && seg.den() == 2) ? L"0.5×"
                              : (seg.num() == 3 && seg.den() == 2) ? L"1.5×" : L"2.0×";
            const D2D1_RECT_F spBox{sb.right - 36.f, sb.top + 4.f, sb.right - 4.f, sb.top + 19.f};
            brush->SetColor(withAlpha(pal.popoverBg, 0.85f));
            rt->FillRoundedRectangle({spBox, 4.f, 4.f}, brush);
            brush->SetColor(pal.text);
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.mono11_5.Get(), sp, spBox, brush, true, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }

    // Dimmed regions outside [first, end) + accent In/Out trim handles.
    brush->SetColor(D2D1::ColorF(0.f, 0.f, 0.f, 0.55f));
    if (leftX > wb.left) rt->FillRectangle({wb.left, wb.top, leftX, wb.bottom}, brush);
    if (rightX < wb.right) rt->FillRectangle({rightX, wb.top, wb.right, wb.bottom}, brush);
    const float midY = (wb.top + wb.bottom) * 0.5f;
    for (float hx : {leftX, rightX}) {
        brush->SetColor(pal.primary);
        rt->FillRoundedRectangle({{hx - 3.5f, wb.top, hx + 3.5f, wb.bottom}, 3.f, 3.f}, brush);
        brush->SetColor(withAlpha(pal.primaryText, 0.90f));
        rt->DrawLine({hx, midY - 6.5f}, {hx, midY + 6.5f}, brush, 1.2f);
    }
}

void drawTier3ZoomAndPlayhead(ID2D1RenderTarget* rt, StudioState& s, const StudioEditorPalette& pal) {
    ID2D1SolidColorBrush* brush = s.d2dCache.solidBrush(rt, pal.text);

    // Always-visible Auto-Zoom Sub-Track header: left self-explanatory label, right active X/Y count.
    int enabledCount = 0;
    for (const auto& item : s.zoomBarItems) if (item.enabled) ++enabledCount;
    const int totalCount = int(s.zoomBarItems.size());
    const auto lang = currentStudioLang();
    std::wstring countText = std::wstring(tr(Sid::ZoomActiveLabel)) + L" " +
                             std::to_wstring(enabledCount) + L"/" + std::to_wstring(totalCount);
    if (lang == StudioLang::ZhCN || lang == StudioLang::ZhTW) countText += L" " + std::wstring(tr(Sid::ZoomCountUnit));

    const auto& zh = s.zoomHeaderBox;
    brush->SetColor(pal.text3);
    drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), tr(Sid::ZoomSubHeader),
                   {zh.left, zh.top, std::max(zh.left + 80.f, zh.right - 96.f), zh.bottom}, brush);
    brush->SetColor(enabledCount > 0 && s.edit.zoom ? pal.primary : pal.text3);
    drawTextSingle(rt, s.writer.Get(), s.d2dCache.mono11_5.Get(), countText,
                   {zh.right - 94.f, zh.top, zh.right, zh.bottom}, brush, true, DWRITE_TEXT_ALIGNMENT_TRAILING);

    // Auto-Zoom bar track.
    const auto& zb = s.timelineZoomBox;
    brush->SetColor(pal.capsuleBg);
    rt->FillRoundedRectangle({zb, 5.f, 5.f}, brush);
    brush->SetColor(pal.border);
    rt->DrawRoundedRectangle({zb, 5.f, 5.f}, brush, 1.f);

    if (s.zoomBarItems.empty()) {
        brush->SetColor(pal.text3);
        drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), tr(Sid::ZoomNoClicks),
                       {zb.left + 8.f, zb.top, zb.right - 8.f, zb.bottom}, brush);
    } else {
        ComPtr<ID2D1Factory> factory;
        ComPtr<ID2D1StrokeStyle> dashStyle;
        rt->GetFactory(&factory);
        if (factory) {
            D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties();
            props.dashStyle = D2D1_DASH_STYLE_DASH;
            (void)factory->CreateStrokeStyle(props, nullptr, 0, &dashStyle);
        }
        wchar_t factorBuf[24]{};
        swprintf_s(factorBuf, L" %.2f×", s.edit.factor);
        const std::wstring enabledLbl = std::wstring(tr(Sid::ZoomBarEnabled)) + factorBuf;
        for (size_t i = 0; i < s.zoomBarItems.size(); ++i) {
            const auto& item = s.zoomBarItems[i];
            const auto& kb = item.box;
            const bool hot = s.hoverCustomZone == int(300 + i);
            const float cy = (kb.top + kb.bottom) * 0.5f;
            const float barW = kb.right - kb.left;
            if (item.enabled && s.edit.zoom) {
                brush->SetColor(withAlpha(pal.primary, hot ? 0.34f : 0.22f));
                rt->FillRoundedRectangle({kb, 4.f, 4.f}, brush);
                brush->SetColor(pal.primary);
                rt->DrawRoundedRectangle({kb, 4.f, 4.f}, brush, hot ? 1.4f : 1.f);
                brush->SetColor(pal.text);
                if (barW >= 22.f) drawMagnifierMark(rt, brush, kb.left + 9.f, cy);
                if (barW >= 44.f) {
                    drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), enabledLbl,
                                   {kb.left + 19.f, kb.top, kb.right - 4.f, kb.bottom}, brush);
                }
            } else {
                brush->SetColor(withAlpha(pal.popoverBg, hot ? 0.72f : 0.45f));
                rt->FillRoundedRectangle({kb, 4.f, 4.f}, brush);
                brush->SetColor(hot ? pal.text2 : pal.text3);
                rt->DrawRoundedRectangle({kb, 4.f, 4.f}, brush, 1.f, dashStyle.Get());
                if (barW >= 44.f) {
                    drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), tr(Sid::ZoomBarDisabled),
                                   {kb.left + 6.f, kb.top, kb.right - 4.f, kb.bottom}, brush);
                }
            }
        }
    }

    // Glow-free white vertical playhead starting at timelineWaveBox.top (NEVER covering 0s text!).
    const float px = editorFrameX(s, s.playhead);
    const float capY = s.timelineWaveBox.top;
    brush->SetColor(pal.dark ? pal.text : pal.primary);
    rt->DrawLine({px, capY}, {px, zb.bottom + 1.f}, brush, 1.5f);
    rt->FillEllipse({{px, capY}, 4.5f, 4.5f}, brush);
}

void drawBackgroundThumb(ID2D1RenderTarget* rt, StudioState& s, D2D1_RECT_F box) {
    const auto& image = s.edit.customBg;
    if (!image || image->thumbnail.size() != 64 * 64) return;
    if (!s.backgroundThumb || s.backgroundThumbId != image->id) {
        s.backgroundThumb.Reset();
        std::array<uint32_t, 64 * 64> pixels;
        std::transform(image->thumbnail.begin(), image->thumbnail.end(), pixels.begin(), [](uint32_t c) {
            const uint32_t a = c >> 24;
            auto channel = [=](int shift) { return (((c >> shift) & 255u) * a + 127) / 255 << shift; };
            return (a << 24) | channel(16) | channel(8) | channel(0);
        });
        const auto props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(rt->CreateBitmap(D2D1::SizeU(64, 64), pixels.data(), 64 * 4, props, &s.backgroundThumb))) return;
        s.backgroundThumbId = image->id;
    }
    rt->DrawBitmap(s.backgroundThumb.Get(), box);
}

void drawBaseButtons(ID2D1RenderTarget* rt, StudioState& s, const AcrylicMaterial& mat,
                     const ThemeTokens& tokens, const StudioEditorPalette& pal) {
    ID2D1SolidColorBrush* brush = s.d2dCache.solidBrush(rt, pal.text);
    const bool hasFocus = s.keyboard && GetFocus() == s.hwnd;
    const int baseLimit = std::min(int(s.buttons.size()), s.clip && s.clip->audio ? 24 : 23);

    for (int i = 0; i < baseLimit; ++i) {
        const auto& b = s.buttons[size_t(i)];
        const auto r = b.box();
        if (b.separator) (void)DrawAcrylicSeparator(rt, {r.left - 8.f, r.top + 3.f, r.left - 2.f, r.bottom - 3.f}, true, mat, 2.f);

        const bool disabled = editorButtonDisabled(s, b.action);
        const bool hot = !disabled && i == s.hover;
        const bool down = !disabled && i == s.pressed;
        const bool focused = !disabled && hasFocus && i == s.focus;
        const float cx = (r.left + r.right) * 0.5f;
        const float cy = (r.top + r.bottom) * 0.5f;

        // [0] Glow-free dual-state Play/Pause square: CONSTANT color & width across states!
        if (b.action == Action::Play) {
            brush->SetColor(down ? pal.transportPress : (hot ? pal.transportHover : pal.transportFill));
            rt->FillRoundedRectangle({r, tokens.radii.control, tokens.radii.control}, brush);
            brush->SetColor(focused ? pal.primary : pal.borderStrong);
            rt->DrawRoundedRectangle({r, tokens.radii.control, tokens.radii.control}, brush, focused ? 1.5f : 1.f);
            brush->SetColor(pal.text);
            if (s.playing) drawPauseBars(rt, brush, cx, cy, 5.2f);
            else drawPlayTriangle(rt, brush, cx + 1.f, cy, 5.8f);
            continue;
        }
        if (b.action == Action::StepBack || b.action == Action::StepFwd) {
            if (down || hot) {
                brush->SetColor(down ? pal.transportPress : pal.transportHover);
                rt->FillRoundedRectangle({r, 5.f, 5.f}, brush);
            }
            if (focused) { brush->SetColor(pal.primary); rt->DrawRoundedRectangle({r, 5.f, 5.f}, brush, 1.4f); }
            brush->SetColor(hot ? pal.text : pal.text2);
            drawStepChevron(rt, brush, cx, cy, b.action == Action::StepFwd);
            continue;
        }
        // [10] & [11] Sole primary accent split button (Export MP4 ▾).
        if (i == kEditorMp4ButtonIndex && s.buttons.size() > 11 && s.buttons[11].action == Action::ExportMenu) {
            const auto chevR = s.buttons[11].box();
            const D2D1_RECT_F fullR{r.left, r.top, chevR.right, r.bottom};
            const bool mainHot = i == s.hover, mainDown = i == s.pressed;
            const bool chevHot = 11 == s.hover, chevDown = 11 == s.pressed;
            brush->SetColor((mainDown || chevDown) ? pal.primaryPress
                          : (mainHot || chevHot) ? pal.primaryHover : pal.primary);
            rt->FillRoundedRectangle({fullR, mat.controlRadiusDip, mat.controlRadiusDip}, brush);
            brush->SetColor(withAlpha(pal.primaryText, 0.28f));
            rt->DrawLine({r.right, r.top + 6.f}, {r.right, r.bottom - 6.f}, brush, 1.f);
            brush->SetColor(pal.primaryText);
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.uiSemi12.Get(), b.label,
                           {r.left + 6.f, r.top, r.right - 4.f, r.bottom}, brush, false, DWRITE_TEXT_ALIGNMENT_CENTER);
            drawChevron(rt, brush, (chevR.left + chevR.right) * 0.5f, (chevR.top + chevR.bottom) * 0.5f, 3.6f, s.formatMenuOpen);
            if (focused || (hasFocus && s.focus == 11)) {
                const auto& fr = focused ? r : chevR;
                brush->SetColor(pal.primaryText);
                rt->DrawRoundedRectangle({{fr.left + 1.5f, fr.top + 1.5f, fr.right - 1.5f, fr.bottom - 1.5f},
                                          mat.controlRadiusDip - 1.f, mat.controlRadiusDip - 1.f}, brush, 1.5f);
            }
            continue;
        }
        if (b.action == Action::ExportMenu) continue;

        if (b.action == Action::OpenFolder) {
            brush->SetColor(down ? pal.transportPress : (hot ? pal.transportHover : pal.capsuleBg));
            rt->FillRoundedRectangle({r, 6.f, 6.f}, brush);
            brush->SetColor(focused ? pal.primary : pal.border);
            rt->DrawRoundedRectangle({r, 6.f, 6.f}, brush, focused ? 1.4f : 1.f);
            brush->SetColor(pal.text2);
            drawFolderMark(rt, brush, r.left + 7.f, cy);
            if (r.right - r.left > 34.f) {
                drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), b.label,
                               {r.left + 21.f, r.top, r.right - 5.f, r.bottom}, brush);
            }
            continue;
        }
        if (b.action == Action::MinimizeWin || b.action == Action::Reset) {
            if (down || hot) {
                brush->SetColor(down ? pal.transportPress : pal.transportHover);
                rt->FillRoundedRectangle({r, 5.f, 5.f}, brush);
            }
            if (focused) { brush->SetColor(pal.primary); rt->DrawRoundedRectangle({r, 5.f, 5.f}, brush, 1.4f); }
            brush->SetColor(hot ? pal.text : pal.text2);
            if (b.action == Action::MinimizeWin) drawMinimizeMark(rt, brush, cx, cy);
            else drawResetMark(rt, brush, cx, cy);
            continue;
        }
        // Top-Center Floating HUD summary pills ([7, 8, 9, 17]).
        const bool isHudItem = i == 7 || i == 8 || i == 9 || i == 17;
        if (isHudItem) {
            if (b.active || down || hot) {
                brush->SetColor(b.active ? pal.primarySoft : (down ? pal.transportPress : pal.transportHover));
                rt->FillRoundedRectangle({r, 11.f, 11.f}, brush);
            }
            if (focused || b.active) {
                brush->SetColor(b.active ? withAlpha(pal.primary, 0.55f) : pal.primary);
                rt->DrawRoundedRectangle({r, 11.f, 11.f}, brush, 1.f);
            }
            float textL = r.left + 8.f;
            if (b.action == Action::ToggleDrawerCanvas) {
                const auto& pair = kEditorCanvasPairs[unsigned(s.edit.theme) % kEditorCanvasPairs.size()];
                if (s.customBackgroundActive()) {
                    drawBackgroundThumb(rt, s, {textL - 2.f, cy - 6.f, textL + 10.f, cy + 6.f});
                } else if (s.edit.canvas) {
                    brush->SetColor(rgbHex(pair[0]));
                    rt->FillEllipse({{textL + 4.f, cy}, 4.2f, 4.2f}, brush);
                    brush->SetColor(pal.borderStrong);
                    rt->DrawEllipse({{textL + 4.f, cy}, 4.2f, 4.2f}, brush, 1.f);
                } else {
                    brush->SetColor(pal.text3);
                    rt->DrawEllipse({{textL + 4.f, cy}, 4.2f, 4.2f}, brush, 1.1f);
                }
                textL += 12.f;
            } else if (b.action == Action::ToggleDrawerCamera && s.edit.zoom) {
                brush->SetColor(pal.primary);
                rt->FillEllipse({{textL + 3.f, cy}, 2.8f, 2.8f}, brush);
                textL += 9.f;
            }
            brush->SetColor(b.active ? pal.primary : pal.text);
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), b.label,
                           {textL, r.top, r.right - 14.f, r.bottom}, brush);
            brush->SetColor(b.active ? pal.primary : pal.text3);
            drawChevron(rt, brush, r.right - 8.f, cy, 3.f, b.active);
            continue;
        }
        // Clip Capsule & SpeedMenu & AppendRecord & icon buttons.
        if (b.action == Action::Split || b.action == Action::TrimHead || b.action == Action::TrimTail ||
            b.action == Action::Delete || b.action == Action::SpeedMenu || b.action == Action::AppendRecord) {
            if (b.active || down || hot) {
                brush->SetColor(b.active ? pal.primarySoft : (down ? pal.transportPress : pal.transportHover));
                rt->FillRoundedRectangle({r, 5.f, 5.f}, brush);
            } else if (b.action == Action::AppendRecord) {
                brush->SetColor(pal.capsuleBg);
                rt->FillRoundedRectangle({r, 5.f, 5.f}, brush);
                brush->SetColor(pal.border);
                rt->DrawRoundedRectangle({r, 5.f, 5.f}, brush, 1.f);
            }
            if (focused) { brush->SetColor(pal.primary); rt->DrawRoundedRectangle({r, 5.f, 5.f}, brush, 1.4f); }
            brush->SetColor(disabled ? withAlpha(pal.text3, 0.55f) : (b.active ? pal.primary : pal.text));
            const float textR = (b.action == Action::SpeedMenu) ? (r.right - 12.f) : (r.right - 3.f);
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), b.label,
                           {r.left + 3.f, r.top, textR, r.bottom}, brush, true, DWRITE_TEXT_ALIGNMENT_CENTER);
            if (b.action == Action::SpeedMenu) drawChevron(rt, brush, r.right - 7.f, cy, 2.8f, s.speedMenuOpen);
            continue;
        }

        using S = GhostButtonState;
        const auto st = disabled ? S::Disabled : down ? S::Pressed
                      : b.active ? (hot ? S::SelectedHovered : S::Selected) : hot ? S::Hovered : S::Normal;
        GhostButtonSpec spec{};
        spec.icon = b.icon;
        const bool iconOnly = b.action == Action::Undo || b.action == Action::Redo ||
                              b.action == Action::PinTop || b.action == Action::Close || b.action == Action::Listen;
        if (!iconOnly) spec.label = b.label;
        spec.iconSizeDip = 14.5f;
        spec.fontSizeDip = 12.f;
        spec.focused = focused;
        (void)DrawGhostIconButton(rt, s.writer.Get(), &s.icons, r, spec, mat, tokens, st);
    }
}

void drawLabeledSlider(ID2D1RenderTarget* rt, StudioState& s, const D2D1_RECT_F& box,
                       std::wstring_view label, float norm01, std::wstring_view valueText,
                       bool activeColor, const StudioEditorPalette& pal) {
    if (box.right <= box.left + 132.f) return;
    ID2D1SolidColorBrush* brush = s.d2dCache.solidBrush(rt, pal.text2);
    drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), label,
                   {box.left, box.top, box.left + 82.f, box.bottom}, brush);
    const float trackL = box.left + 86.f;
    const float trackR = box.right - 44.f;
    const float cy = (box.top + box.bottom) * 0.5f;
    const float t = std::clamp(norm01, 0.f, 1.f);
    const float thumbX = trackL + (trackR - trackL) * t;

    brush->SetColor(pal.borderStrong);
    rt->FillRoundedRectangle({{trackL, cy - 2.f, trackR, cy + 2.f}, 2.f, 2.f}, brush);
    brush->SetColor(activeColor ? pal.primary : pal.text3);
    rt->FillRoundedRectangle({{trackL, cy - 2.f, thumbX, cy + 2.f}, 2.f, 2.f}, brush);
    brush->SetColor(pal.popoverBg);
    rt->FillEllipse({{thumbX, cy}, 5.2f, 5.2f}, brush);
    brush->SetColor(activeColor ? pal.primary : pal.text2);
    rt->DrawEllipse({{thumbX, cy}, 5.2f, 5.2f}, brush, 1.5f);

    brush->SetColor(pal.text2);
    drawTextSingle(rt, s.writer.Get(), s.d2dCache.mono11_5.Get(), valueText,
                   {trackR + 4.f, box.top, box.right, box.bottom}, brush, true, DWRITE_TEXT_ALIGNMENT_TRAILING);
}

void drawAspectFields(ID2D1RenderTarget* rt, StudioState& s, const StudioEditorPalette& pal) {
    const auto& left = s.aspectBoxes[0];
    const auto& right = s.aspectBoxes[1];
    const auto& pb = s.popoverBox;
    auto* brush = s.d2dCache.solidBrush(rt, pal.text2);
    auto caption = [&](std::wstring_view text, D2D1_RECT_F box) {
        drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), text, box, brush, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    };
    caption(tr(Sid::Custom), {pb.left + 8.f, left.top, left.left - 4.f, left.bottom});
    caption(L"×", {left.right, left.top, right.left, left.bottom});
    caption(tr(Sid::AspectHint), {pb.left + 8.f, left.bottom + 2.f, pb.right - 8.f, pb.bottom - 5.f});
    const auto orange = rgbHex(pal.dark ? 0xFF9955u : 0xCE550Fu);
    for (int field = 0; field < 2; ++field) {
        const auto& box = s.aspectBoxes[size_t(field)];
        const bool focused = field == s.aspectFocus;
        const auto value = s.aspectFocus >= 0 ? s.aspectDraft[size_t(field)]
            : std::to_wstring(field == 0 ? s.edit.customAspectW : s.edit.customAspectH);
        brush->SetColor(focused && s.replaceAspectDigits ? pal.primarySoft : pal.capsuleBg);
        rt->FillRoundedRectangle({box, 5.f, 5.f}, brush);
        brush->SetColor(focused ? orange : pal.borderStrong);
        rt->DrawRoundedRectangle({box, 5.f, 5.f}, brush, focused ? 1.5f : 1.f);
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(s.writer->CreateTextLayout(value.data(), UINT32(value.size()), s.d2dCache.mono12.Get(),
                                               box.right - box.left, box.bottom - box.top, &layout))) continue;
        layout->SetReadingDirection(DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
        layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        brush->SetColor(pal.text);
        rt->DrawTextLayout({box.left, box.top}, layout.Get(), brush);
        if (focused && s.aspectCaretVisible) {
            DWRITE_TEXT_METRICS metrics{};
            layout->GetMetrics(&metrics);
            const float x = (box.left + box.right + metrics.width) * .5f + 1.f;
            brush->SetColor(orange);
            rt->DrawLine({x, box.top + 4.f}, {x, box.bottom - 4.f}, brush, 1.5f);
        }
    }
}

void drawFloatingPopover(ID2D1RenderTarget* rt, StudioState& s, const AcrylicMaterial& mat,
                         const ThemeTokens& tokens, const StudioEditorPalette& pal) {
    if (s.activeDrawer == DrawerTab::None || s.popoverBox.right <= s.popoverBox.left) return;
    const auto& pb = s.popoverBox;
    ID2D1SolidColorBrush* brush = s.d2dCache.solidBrush(rt, withAlpha(mat.shadowNear, 0.30f));
    rt->FillRoundedRectangle({{pb.left - 1.f, pb.top + 3.f, pb.right + 1.f, pb.bottom + 5.f}, 11.f, 11.f}, brush);
    brush->SetColor(pal.popoverBg);
    rt->FillRoundedRectangle({pb, 10.f, 10.f}, brush);
    brush->SetColor(pal.borderStrong);
    rt->DrawRoundedRectangle({pb, 10.f, 10.f}, brush, 1.f);

    // Popover buttons (all indices >= baseLimit).
    const int baseStart = s.clip && s.clip->audio ? 24 : 23;
    const bool hasFocus = s.keyboard && GetFocus() == s.hwnd;
    for (int i = baseStart; i < int(s.buttons.size()); ++i) {
        const auto& b = s.buttons[size_t(i)];
        const auto r = b.box();
        const bool disabled = editorButtonDisabled(s, b.action);
        const bool hot = !disabled && i == s.hover;
        const bool down = !disabled && i == s.pressed;
        const bool focused = !disabled && hasFocus && i == s.focus;
        const float cy = (r.top + r.bottom) * 0.5f;
        const bool isSwitch = b.action == Action::Zoom || b.action == Action::Tilt ||
                              b.action == Action::ToggleRipples || b.action == Action::ToggleSrtOverlay;
        if (isSwitch) {
            if (down || hot) {
                brush->SetColor(down ? pal.transportPress : pal.transportHover);
                rt->FillRoundedRectangle({r, 6.f, 6.f}, brush);
            }
            if (focused) { brush->SetColor(pal.primary); rt->DrawRoundedRectangle({r, 6.f, 6.f}, brush, 1.4f); }
            brush->SetColor(disabled ? withAlpha(pal.text3, 0.55f) : pal.text);
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), b.label,
                           {r.left + 6.f, r.top, r.right - 36.f, r.bottom}, brush);
            drawToggleSwitch(rt, brush, r.right - 4.f, cy, b.active && !disabled, pal);
            continue;
        }
        if (b.action == Action::NoBackground || b.action == Action::ChooseBg || b.action == Action::PasteBg) {
            const float radius = (r.bottom - r.top) * .5f;
            if (down || hot || b.active) {
                brush->SetColor(down ? pal.transportPress : hot ? pal.transportHover : pal.primarySoft);
                rt->FillRoundedRectangle({r, radius, radius}, brush);
            }
            brush->SetColor(focused || hot || b.active ? pal.primary : pal.borderStrong);
            rt->DrawRoundedRectangle({r, radius, radius}, brush, focused ? 2.f : 1.f);
            brush->SetColor(hot || b.active ? pal.primary : pal.text);
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), b.label, r, brush, false, DWRITE_TEXT_ALIGNMENT_CENTER);
            continue;
        }
        brush->SetColor(b.active ? pal.primarySoft : (down ? pal.transportPress : (hot ? pal.transportHover : pal.capsuleBg)));
        rt->FillRoundedRectangle({r, 6.f, 6.f}, brush);
        brush->SetColor(focused || b.active ? pal.primary : pal.border);
        rt->DrawRoundedRectangle({r, 6.f, 6.f}, brush, 1.f);
        brush->SetColor(disabled ? withAlpha(pal.text3, 0.55f) : (b.active ? pal.primary : pal.text));
        const bool isAspectRow = b.action >= Action::AspectAuto && b.action < Action::AspectApply;
        if (isAspectRow) {
            if (b.active) { brush->SetColor(pal.primary); rt->FillEllipse({{r.left + 12.f, cy}, 3.f, 3.f}, brush); }
            brush->SetColor(b.active ? pal.primary : pal.text);
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui12.Get(), b.label,
                           {r.left + 22.f, r.top, r.right - 8.f, r.bottom}, brush);
        } else {
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), b.label,
                           {r.left + 6.f, r.top, r.right - 6.f, r.bottom}, brush, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }

    if (s.activeDrawer == DrawerTab::Camera) {
        wchar_t val[24]{}; swprintf_s(val, L"%.2f×", s.edit.factor);
        drawLabeledSlider(rt, s, s.zoomSliderBox, tr(Sid::ZoomScale), float((s.edit.factor - 1.20) / 1.30), val, s.edit.zoom, pal);
    } else if (s.activeDrawer == DrawerTab::Aspect) {
        drawAspectFields(rt, s, pal);
    } else if (s.activeDrawer == DrawerTab::Canvas) {
        const auto& image = s.edit.customBg;
        const bool invalid = s.notice == tr(Sid::InvalidBg);
        std::wstring status(tr(invalid ? Sid::InvalidBg : image ? Sid::BgReady : Sid::BgHint));
        if (image && !invalid)
            status += L" · " + std::to_wstring(image->width) + L" × " + std::to_wstring(image->height);
        if (!invalid && s.hoverCustomZone >= 200 && s.hoverCustomZone < 200 + kGradientCount)
            status = tr(Sid(int(Sid::Swatch0) + s.hoverCustomZone - 200));
        brush->SetColor(invalid ? pal.primary : pal.text2);
        drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), status, s.imageStatusBox, brush, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        if (s.swatchBoxes.size() > kImageBackground) {
            const auto& box = s.swatchBoxes[kImageBackground];
            const float x = (box.left + box.right) * .5f, y = (box.top + box.bottom) * .5f;
            const bool selected = s.customBackgroundActive();
            const bool hot = s.hoverCustomZone == 200 + kImageBackground;
            const float radius = (box.right - box.left) * .5f + (selected ? 1.f : 0.f);
            drawBackgroundThumb(rt, s, box);
            brush->SetColor(selected ? pal.primary : hot ? pal.text2 : pal.borderStrong);
            rt->DrawEllipse({{x, y}, radius, radius}, brush, selected ? 2.f : 1.f);
        }
        for (size_t i = 0; i < s.swatchBoxes.size() && i < kEditorCanvasPairs.size(); ++i) {
            const auto& sb = s.swatchBoxes[i];
            const float cx = (sb.left + sb.right) * 0.5f, cy = (sb.top + sb.bottom) * 0.5f;
            const float rad = (sb.right - sb.left) * 0.5f - 1.f;
            const D2D1_GRADIENT_STOP stops[2] = {{0.f, rgbHex(kEditorCanvasPairs[i][0])}, {1.f, rgbHex(kEditorCanvasPairs[i][1])}};
            ComPtr<ID2D1GradientStopCollection> sc;
            ComPtr<ID2D1LinearGradientBrush> grad;
            if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, &sc)) &&
                SUCCEEDED(rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({sb.left, sb.top}, {sb.right, sb.bottom}), sc.Get(), &grad))) {
                rt->FillEllipse({{cx, cy}, rad, rad}, grad.Get());
            } else {
                brush->SetColor(rgbHex(kEditorCanvasPairs[i][0]));
                rt->FillEllipse({{cx, cy}, rad, rad}, brush);
            }
            const bool sel = s.edit.canvas && !s.customBackgroundActive() && s.edit.theme == int(i);
            const bool hot = s.hoverCustomZone == int(200 + i);
            brush->SetColor(sel ? pal.primary : (hot ? pal.text2 : pal.borderStrong));
            rt->DrawEllipse({{cx, cy}, rad + (sel ? 1.5f : 0.f), rad + (sel ? 1.5f : 0.f)}, brush, sel ? 2.f : 1.f);
        }
        wchar_t insetVal[24]{}; swprintf_s(insetVal, L"%d%%", int(std::lround(s.edit.canvasInset * 100.0)));
        drawLabeledSlider(rt, s, s.insetSliderBox, tr(Sid::CanvasInsetLabel), float((s.edit.canvasInset - 0.25) / 1.50), insetVal, s.edit.canvas, pal);
        wchar_t scaleVal[24]{}; swprintf_s(scaleVal, L"%d%%", int(std::lround(s.edit.canvasScale * 100.0)));
        drawLabeledSlider(rt, s, s.canvasScaleSliderBox, tr(Sid::CanvasScaleLabel), float((s.edit.canvasScale - 0.70) / 0.40), scaleVal, s.edit.canvas, pal);
        if (s.customBackgroundActive()) {
            const auto blur = std::to_wstring(std::lround(s.edit.bgBlur * 100.f)) + L"%";
            drawLabeledSlider(rt, s, s.blurSliderBox, tr(Sid::BgBlur), s.edit.bgBlur, blur, true, pal);
        }
    } else if (s.activeDrawer == DrawerTab::Subtitle) {
        const std::wstring curText = s.editingSubtitle
            ? s.subtitleDraft : (s.clip ? s.edit.caption(s.edit.source(s.playhead)) : std::wstring{});
        drawInlineField(rt, s, s.subtitleEditBox, curText, {}, tr(Sid::SubPlaceholder), s.editingSubtitle, false, pal, tokens);
    }
}

void drawSpeedDropdown(ID2D1RenderTarget* rt, StudioState& s, const AcrylicMaterial& mat, const StudioEditorPalette& pal) {
    if (!s.speedMenuOpen || s.speedMenuBox.right <= s.speedMenuBox.left) return;
    const auto& mb = s.speedMenuBox;
    ID2D1SolidColorBrush* brush = s.d2dCache.solidBrush(rt, withAlpha(mat.shadowNear, 0.28f));
    rt->FillRoundedRectangle({{mb.left - 1.f, mb.top + 2.f, mb.right + 1.f, mb.bottom + 4.f}, 9.f, 9.f}, brush);
    brush->SetColor(pal.popoverBg);
    rt->FillRoundedRectangle({mb, 8.f, 8.f}, brush);
    brush->SetColor(pal.borderStrong);
    rt->DrawRoundedRectangle({mb, 8.f, 8.f}, brush, 1.f);

    const Segment* curSeg = (s.selectedClipIndex >= 0 && s.selectedClipIndex < int(s.edit.clips.size()))
        ? &s.edit.clips[size_t(s.selectedClipIndex)] : s.edit.segmentAt(s.playhead);
    const int sn = curSeg ? curSeg->num() : 1, sd = curSeg ? curSeg->den() : 1;
    constexpr std::array<std::wstring_view, 4> kLabels{{L"0.5×", L"1.0×", L"1.5×", L"2.0×"}};
    constexpr std::array<std::pair<int, int>, 4> kRatios{{{1, 2}, {1, 1}, {3, 2}, {2, 1}}};
    for (size_t i = 0; i < s.speedItemBoxes.size() && i < 4; ++i) {
        const auto& row = s.speedItemBoxes[i];
        const bool hot = s.hoverCustomZone == int(150 + i);
        const bool sel = (sn == kRatios[i].first && sd == kRatios[i].second);
        if (hot) { brush->SetColor(pal.transportHover); rt->FillRoundedRectangle({row, 5.f, 5.f}, brush); }
        const float cy = (row.top + row.bottom) * 0.5f;
        if (sel) { brush->SetColor(pal.primary); rt->FillEllipse({{row.left + 10.f, cy}, 2.8f, 2.8f}, brush); }
        brush->SetColor(sel ? pal.primary : pal.text);
        drawTextSingle(rt, s.writer.Get(), s.d2dCache.mono12.Get(), kLabels[i],
                       {row.left + 18.f, row.top, row.right - 6.f, row.bottom}, brush, true, DWRITE_TEXT_ALIGNMENT_LEADING);
    }
}

void drawFormatDropdown(ID2D1RenderTarget* rt, StudioState& s, const AcrylicMaterial& mat, const StudioEditorPalette& pal) {
    if (!s.formatMenuOpen || s.formatMenuBox.right <= s.formatMenuBox.left) return;
    const auto entries = editorFormatEntries(s);
    const auto& mb = s.formatMenuBox;
    ID2D1SolidColorBrush* brush = s.d2dCache.solidBrush(rt, withAlpha(mat.shadowNear, 0.28f));
    rt->FillRoundedRectangle({{mb.left - 1.f, mb.top + 2.f, mb.right + 1.f, mb.bottom + 4.f}, 10.f, 10.f}, brush);
    brush->SetColor(pal.popoverBg);
    rt->FillRoundedRectangle({mb, 9.f, 9.f}, brush);
    brush->SetColor(pal.borderStrong);
    rt->DrawRoundedRectangle({mb, 9.f, 9.f}, brush, 1.f);

    for (size_t i = 0; i < s.formatItemBoxes.size() && i < entries.size(); ++i) {
        const auto& row = s.formatItemBoxes[i];
        const auto& entry = entries[i];
        const bool isChoose = entry.action == Action::ChoosePath;
        if (isChoose && i > 0) {
            brush->SetColor(pal.border);
            rt->DrawLine({mb.left + 8.f, row.top - 1.f}, {mb.right - 8.f, row.top - 1.f}, brush, 1.f);
        }
        const bool hot = s.hoverCustomZone == int(100 + i);
        const bool sel = !isChoose && entry.action == s.primaryExportAction;
        if (hot) { brush->SetColor(pal.transportHover); rt->FillRoundedRectangle({row, 6.f, 6.f}, brush); }
        const float cy = (row.top + row.bottom) * 0.5f;
        if (sel) { brush->SetColor(pal.primary); rt->FillEllipse({{row.left + 9.f, cy}, 3.f, 3.f}, brush); }
        const float textL = row.left + 18.f;
        if (isChoose) {
            brush->SetColor(pal.text);
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui12.Get(), tr(entry.title),
                           {textL, row.top, row.right - 8.f, row.bottom}, brush);
        } else {
            const std::wstring est = editorFormatSizeText(s, entry.action);
            const float sizeColL = row.right - 68.f;
            brush->SetColor(sel ? pal.primary : pal.text);
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.uiSemi12.Get(), tr(entry.title),
                           {textL, row.top + 1.f, sizeColL - 4.f, row.top + 17.f}, brush);
            brush->SetColor(pal.text3);
            drawTextSingle(rt, s.writer.Get(), s.d2dCache.ui11_5.Get(), tr(entry.desc),
                           {textL, row.top + 16.f, sizeColL - 4.f, row.bottom - 1.f}, brush);
            if (!est.empty()) {
                brush->SetColor(pal.text2);
                drawTextSingle(rt, s.writer.Get(), s.d2dCache.mono11_5.Get(), est,
                               {sizeColL, row.top, row.right - 8.f, row.bottom}, brush, true, DWRITE_TEXT_ALIGNMENT_TRAILING);
            }
        }
    }
}

} // namespace

void editorPaint(StudioState& s, ID2D1RenderTarget* target) {
    if (!target || !s.clip) return;
    const auto& tokens = s.currentTheme();
    const auto& mat = GetAcrylicMaterial(tokens);
    s.d2dCache.ensureFormats(s.writer.Get(), tokens);
    if (!s.icons.IsInitialized() && s.surface.D2DFactory()) (void)s.icons.Initialize(s.surface.D2DFactory());

    const bool win10Tint = s.surface.ActiveTier() != WindowsBackdropTier::Win11DwmAcrylic;
    const StudioEditorPalette pal = resolveEditorPalette(tokens, win10Tint);

    target->Clear(D2D1::ColorF(0, 0.f));
    ID2D1SolidColorBrush* brush = s.d2dCache.solidBrush(target, pal.windowBg);
    const D2D1_RECT_F winBox{1.f, 1.f, s.width - 1.f, s.height - 1.f};
    target->FillRoundedRectangle({winBox, mat.cornerRadiusDip, mat.cornerRadiusDip}, brush);
    brush->SetColor(pal.borderStrong);
    target->DrawRoundedRectangle({winBox, mat.cornerRadiusDip, mat.cornerRadiusDip}, brush, 1.f);

    drawTier1Chrome(target, s, mat, tokens, pal);
    drawTier2Preview(target, s, tokens, pal);
    drawTier3Filmstrip(target, s, pal);
    drawTier3ZoomAndPlayhead(target, s, pal);
    drawBaseButtons(target, s, mat, tokens, pal);
    drawFloatingPopover(target, s, mat, tokens, pal);
    drawSpeedDropdown(target, s, mat, pal);
    drawFormatDropdown(target, s, mat, pal);
}

} // namespace coop::capture_studio

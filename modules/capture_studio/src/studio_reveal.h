// Purpose: Submit a freshly laid-out Recorder frame before its first reveal.
// Entry: revealStudio, sequenceStudioReveal, StudioActivation, RecoveryAfterOpen
// Layer: L4 capture_studio (private)
// Thread: Host UI; recovery scan runs on its existing worker.
// Ownership: HWND lifetime owns one pending foreground request; no polling or global hooks.
// License: GPL-3.0
#pragma once
#include "media_safety.h"
#include "studio_open_diag.h"
#include "studio_state.h"

namespace coop::capture_studio {
// A fresh setup bar is a short-lived per-pixel HUD. Its existing software BGRA
// surface can submit while hidden; neither a private D3D device nor a hidden
// swap-chain Present belongs on the summon path. The editor and capture keep
// their normal window styles and renderer.
struct StudioSetupBackdrop {
    bool owned = false;
    DWORD creationStyle() noexcept {
        owned = true;
        return WS_EX_LAYERED;
    }

    template<class Studio>
    void retire(Studio& studio) {
        if (!owned) return;
        SetLastError(ERROR_SUCCESS);
        const LONG_PTR ex = GetWindowLongPtrW(studio.hwnd, GWL_EXSTYLE);
        if (!ex && GetLastError()) throw std::runtime_error("recorder window style");
        studio.trim(); // Release the DIB and its target-dependent brushes first.
        if (ex & WS_EX_LAYERED) {
            SetLastError(ERROR_SUCCESS);
            if (!SetWindowLongPtrW(studio.hwnd, GWL_EXSTYLE, ex & ~LONG_PTR(WS_EX_LAYERED)) && GetLastError())
                throw std::runtime_error("recorder setup backdrop");
        }
        owned = false;
    }
};

// UpdateLayeredWindow installs the finished premultiplied image before the
// first reveal. Never show an initialized but unsubmitted or empty frame.
template<class Draw, class Submitted, class Reveal>
void sequenceStudioReveal(bool first, Draw draw, Submitted submitted, Reveal reveal) {
    if (first) {
        draw();
        if (!submitted()) throw std::runtime_error("recorder frame not submitted");
    }
    reveal();
}

struct RecoveryAfterOpen {
    RecoveryWorker* worker;
    std::filesystem::path (*cache)();
    std::filesystem::path (*movie)();
    HWND target{};
    UINT message{};
    bool armed = false;
    ~RecoveryAfterOpen() {
        if (!worker || !armed) return;
        if (target && message && PostMessageW(target, message, 0, 0)) return;
        startRecovery(*worker, cache, movie);
    }
};

struct StudioActivation {
    static constexpr UINT message = WM_APP + 707;
    HWND previous{};
    DWORD inputTick{};

    void request(HWND target) noexcept {
        previous = nullptr;
        const HWND foreground = GetForegroundWindow();
        if (!target || target == foreground) return;
        DWORD pid{};
        LASTINPUTINFO input{sizeof(input)};
        if (!foreground || (GetWindowThreadProcessId(foreground, &pid) && pid == GetCurrentProcessId()) ||
            !GetLastInputInfo(&input)) {
            SetForegroundWindow(target);
            return;
        }
        // There is no API to query a foreground grant. Let ShowWindow activate
        // normally; if a foreign window remains, make the ordinary best-effort
        // request after dispatch, without stealing focus after a newer gesture.
        previous = foreground;
        inputTick = input.dwTime;
        if (!PostMessageW(target, message, 0, 0)) dispatch(target);
    }

    void dispatch(HWND target) noexcept {
        const HWND expected = std::exchange(previous, nullptr);
        LASTINPUTINFO input{sizeof(input)};
        if (expected && target && IsWindowVisible(target) && !IsIconic(target) &&
            GetForegroundWindow() == expected && GetLastInputInfo(&input) &&
            input.dwTime == inputTick && inputDesktopAvailable()) SetForegroundWindow(target);
    }
};

template<class Studio>
void revealStudio(Studio& studio, bool first) {
    const bool interactive = inputDesktopAvailable();
    bool repaired = false;
    const auto render = [&] {
        studio.paint();
        if (!studio.surface.IsInitialized()) throw std::runtime_error("empty recorder layout");
        ValidateRect(studio.hwnd, nullptr);
    };
    const auto draw = [&] {
        try { render(); }
        catch (...) {
            if (repaired) throw;
            repaired = true;
            studio.trim();
            render();
        }
    };
    try {
        sequenceStudioReveal(first, draw, [&] { return studio.surface.HasSubmittedFrame(); }, [&] {
            ShowWindow(studio.hwnd, interactive ? SW_SHOW : SW_SHOWNOACTIVATE);
        });
    } catch (...) {
        if (first) studio.dismiss();
        throw;
    }
    if (interactive) studio.activation.request(studio.hwnd);
}

inline void drawBarPanel(ID2D1RenderTarget* rt, D2D1_RECT_F rectDip, const coop::ui_d2d::AcrylicMaterial& mat,
                         D2DResourceCache& cache, bool useWin10Tint) {
    const float r = mat.cornerRadiusDip;
    auto* brush = cache.solidBrush(rt, useWin10Tint ? mat.tintWin10Fallback : mat.tint);
    rt->FillRoundedRectangle(D2D1::RoundedRect(rectDip, r, r), brush);
    float dpiX = 96.f, dpiY = 96.f;
    rt->GetDpi(&dpiX, &dpiY);
    const float pixel = 96.f / std::max(1.f, dpiX);
    const float stroke = mat.borderWidthDip * pixel;
    const D2D1_RECT_F inner{rectDip.left + pixel, rectDip.top + pixel, rectDip.right - pixel, rectDip.bottom - pixel};
    if (inner.right > inner.left && inner.bottom > inner.top) {
        const float ir = std::max(0.f, r - pixel);
        brush->SetColor(mat.innerRim);
        rt->DrawRoundedRectangle(D2D1::RoundedRect(inner, ir, ir), brush, 0.75f * pixel);
    }
    const D2D1_RECT_F outer{rectDip.left + stroke * 0.5f, rectDip.top + stroke * 0.5f,
                            rectDip.right - stroke * 0.5f, rectDip.bottom - stroke * 0.5f};
    brush->SetColor(mat.outerBorder);
    rt->DrawRoundedRectangle(D2D1::RoundedRect(outer, r, r), brush, stroke);
}

inline void drawBarSeparator(ID2D1RenderTarget* rt, D2D1_RECT_F slotRectDip,
                             const coop::ui_d2d::AcrylicMaterial& mat, D2DResourceCache& cache) {
    auto* brush = cache.solidBrush(rt, mat.separator);
    const float cx = std::floor((slotRectDip.left + slotRectDip.right) * 0.5f) + 0.5f;
    const float top = std::min(slotRectDip.bottom, slotRectDip.top + 6.f);
    const float bot = std::max(top, slotRectDip.bottom - 6.f);
    rt->DrawLine(D2D1::Point2F(cx, top), D2D1::Point2F(cx, bot), brush, mat.separatorWidthDip);
}

inline HRESULT drawBarButton(ID2D1RenderTarget* rt, IDWriteFactory* writer, coop::ui_d2d::SvgIconCache* icons,
                             D2D1_RECT_F rectDip, Button& b, bool focused, const coop::ui_d2d::AcrylicMaterial& mat,
                             const coop::ui_d2d::ThemeTokens& tokens, coop::ui_d2d::GhostButtonState state,
                             D2DResourceCache& cache) {
    using S = coop::ui_d2d::GhostButtonState;
    const bool isSelected = state == S::Selected || state == S::SelectedHovered;
    const bool isPrimary = state == S::Primary || state == S::PrimaryHovered || state == S::PrimaryPressed;
    const bool isDisabled = state == S::Disabled;
    D2D1_COLOR_F bgColor = D2D1::ColorF(0, 0, 0, 0), fgColor = mat.text;
    bool drawBg = false;
    switch (state) {
        case S::Normal: break;
        case S::Hovered: bgColor = mat.hoverFill; drawBg = true; break;
        case S::Pressed: bgColor = mat.pressFill; drawBg = true; break;
        case S::Selected: bgColor = mat.selectedFill; fgColor = mat.accentColor; drawBg = true; break;
        case S::SelectedHovered:
            bgColor = mat.selectedFill; bgColor.a = std::min(1.f, bgColor.a + 0.06f);
            fgColor = mat.accentColor; drawBg = true; break;
        case S::Disabled: fgColor = mat.textMuted; fgColor.a *= 0.65f; break;
        case S::Primary: bgColor = mat.primaryFill; fgColor = mat.primaryText; drawBg = true; break;
        case S::PrimaryHovered: bgColor = mat.primaryHoverFill; fgColor = mat.primaryText; drawBg = true; break;
        case S::PrimaryPressed: bgColor = mat.primaryPressFill; fgColor = mat.primaryText; drawBg = true; break;
    }
    if (drawBg) {
        auto* bg = cache.solidBrush(rt, bgColor);
        rt->FillRoundedRectangle(D2D1::RoundedRect(rectDip, mat.controlRadiusDip, mat.controlRadiusDip), bg);
    }
    if (focused && !isDisabled) {
        auto* fb = cache.solidBrush(rt, isPrimary ? mat.primaryText : mat.accentColor);
        const float frRad = std::max(1.f, mat.controlRadiusDip - 1.f);
        rt->DrawRoundedRectangle(D2D1::RoundedRect(
            {rectDip.left + 1.f, rectDip.top + 1.f, rectDip.right - 1.f, rectDip.bottom - 1.f}, frRad, frRad), fb, 1.5f);
    }
    const bool hasIcon = b.icon.has_value() && icons != nullptr;
    const bool hasLabel = !b.audioToggle() && !b.label.empty() && writer != nullptr;
    if (hasLabel && !b.drawLayout) {
        IDWriteTextFormat* fmt = nullptr;
        HRESULT hr = cache.ensureBarFormat(writer, tokens, b.label, 12.5f, false, &fmt);
        if (FAILED(hr)) return hr;
        hr = writer->CreateTextLayout(b.label.data(), static_cast<UINT32>(b.label.size()), fmt, 100000.f, 10000.f, &b.drawLayout);
        if (FAILED(hr)) return hr;
        DWRITE_TEXT_METRICS tm{};
        hr = b.drawLayout->GetMetrics(&tm);
        if (FAILED(hr)) return hr;
        b.drawTextW = tm.widthIncludingTrailingWhitespace;
        b.drawTextH = tm.height;
    }
    const float iconSz = b.audioToggle() ? 18.f : 16.f;
    const float gap = (hasIcon && hasLabel) ? 5.f : 0.f;
    const float w = rectDip.right - rectDip.left, h = rectDip.bottom - rectDip.top;
    const float contentW = (hasIcon ? iconSz : 0.f) + gap + (hasLabel ? b.drawTextW : 0.f);
    float cx = rectDip.left + (w - contentW) * 0.5f;
    if (hasIcon) {
        const float iy = rectDip.top + (h - iconSz) * 0.5f;
        const HRESULT hr = icons->DrawIcon(rt, *b.icon, D2D1::RectF(cx, iy, cx + iconSz, iy + iconSz), fgColor, 1.75f);
        if (FAILED(hr)) return hr;
        cx += iconSz + gap;
    }
    if (hasLabel && b.drawLayout) {
        auto* tb = cache.solidBrush(rt, fgColor);
        rt->DrawTextLayout(D2D1::Point2F(cx, rectDip.top + (h - b.drawTextH) * 0.5f), b.drawLayout.Get(), tb);
    }
    if (isSelected && mat.selectedBar.a > 0.f) {
        auto* sb = cache.solidBrush(rt, mat.selectedBar);
        const float bw = mat.selectedBarWidthDip, bh = mat.selectedBarHeightDip, br = bh * 0.5f;
        const D2D1_RECT_F barRect{rectDip.left + (w - bw) * 0.5f, rectDip.bottom - 2.f - bh,
                                  rectDip.left + (w + bw) * 0.5f, rectDip.bottom - 2.f};
        rt->FillRoundedRectangle(D2D1::RoundedRect(barRect, br, br), sb);
    }
    return S_OK;
}

template<class Studio>
void paintStudioBar(Studio& s, ID2D1RenderTarget* target, const coop::ui_d2d::ThemeTokens& tokens,
                    const coop::ui_d2d::AcrylicMaterial& mat) {
    auto ok = [](HRESULT hr) { if (FAILED(hr)) throw std::runtime_error("Windows graphics"); };
    s.d2dCache.ensureFormats(s.writer.Get(), tokens, {}, s.stage == Stage::Files ? StudioFontSet::Files : StudioFontSet::Bar);
    const auto& c = tokens.colors;
    auto* brush = s.d2dCache.solidBrush(target, c.text);
    std::wstring status;
    if (s.stage == Stage::Countdown) {
        const auto now = GetTickCount64();
        status = tr(Sid::StartsIn);
        status.replace(status.find(L"{}"), 2, std::to_wstring(now < s.deadline ? (s.deadline - now + 999) / 1000 : 0));
    } else if (s.stage == Stage::Files) {
        status = s.files.error.empty() ? std::wstring(tr(Sid::FilesEnterPath)) + L" · " + std::wstring(tr(Sid::ConfirmEnter)) : s.files.error;
    } else if (s.stage == Stage::Recording || s.stage == Stage::Stopping) {
        status = tr(s.stage == Stage::Stopping ? Sid::Finalizing
                  : (s.control && s.control->paused) ? Sid::RecordingPaused
                  : (s.control && s.control->audioDegraded) ? Sid::AudioUnavailable : Sid::Recording);
        status += L"   " + ((s.stage == Stage::Recording && s.control)
            ? timeLabelMs(s.control->elapsed100ns() / 10000) : timeLabel(s.progress.load(), s.edit.frameRate));
    } else if (s.stage == Stage::Export) {
        status = tr(s.stopping ? Sid::Cancelling : Sid::Exporting);
        if (!s.stopping) status += L"   " + std::to_wstring(std::min(99, s.progress.load())) + L"%";
    } else {
        status = std::wstring(tr(s.edit.zoom ? Sid::AutoZoomShort : Sid::ScreenRecording)) + L"   " +
                 std::to_wstring(s.monitor.right - s.monitor.left) + L" × " + std::to_wstring(s.monitor.bottom - s.monitor.top);
    }
    if (!s.notice.empty() && !s.timerBar()) status += L"     " + s.notice;
    drawBarPanel(target, {1, 1, s.width - 1, s.height - 1}, mat, s.d2dCache,
                 s.surface.ActiveTier() != coop::ui_d2d::WindowsBackdropTier::Win11DwmAcrylic);
    if (s.timerBar()) {
        drawBarSeparator(target, {s.timerRight + 2, 6, s.timerRight + 8, 42}, mat, s.d2dCache);
        const float meterWidth = s.timerRight - 44.f;
        brush->SetColor(s.stage == Stage::Recording && s.control && !s.control->paused
            ? coop::ui_d2d::GetToastDotColor(mat, coop::ui_d2d::ToastTone::Error) : c.accent);
        target->FillEllipse({{18, 24}, 4, 4}, brush);
        if (s.stage == Stage::Recording && s.audio != Audio::Off && s.control) {
            if (s.control->paused) { s.level = 0.f; s.lastMeterTick = 0; }
            else s.level = decayAudioLevel(s.level, s.control->peak.exchange(0.f), s.lastMeterTick, GetTickCount64());
            brush->SetColor(mat.separator);
            target->FillRoundedRectangle({{32, 36, 32 + meterWidth, 39}, 1.5f, 1.5f}, brush);
            brush->SetColor(s.level > 0.95f ? coop::ui_d2d::GetToastDotColor(mat, coop::ui_d2d::ToastTone::Error) : c.accent);
            if (s.level > 0) target->FillRoundedRectangle({{32, 36, 32 + meterWidth * s.level, 39}, 1.5f, 1.5f}, brush);
        }
        if (s.stage == Stage::Export) {
            brush->SetColor(mat.separator);
            target->FillRoundedRectangle({{32, 35, 32 + meterWidth, 38}, 1.5f, 1.5f}, brush);
            brush->SetColor(c.accent);
            target->FillRoundedRectangle({{32, 35, 32 + meterWidth * std::clamp(s.progress.load(), 0, 99) * 0.01f, 38}, 1.5f, 1.5f}, brush);
        }
    }
    if (s.stage == Stage::Files) s.files.draw(target, s.d2dCache.ui13.Get(), brush, mat, s.width);
    auto btnMat = mat;
    if (s.stage == Stage::Setup) btnMat.selectedBar.a = 0.f;
    for (int i = 0; i < int(s.buttons.size()); ++i) {
        auto& b = s.buttons[i];
        const auto r = b.box();
        if (b.separator) {
            const float left = s.setupRtl ? r.right : r.left - 12.f;
            drawBarSeparator(target, {left, r.top, left + 12.f, r.bottom}, mat, s.d2dCache);
        }
        if (b.segmented()) {
            const float rad = tokens.radii.control, mid = (r.left + r.right) * 0.5f;
            const auto track = D2D1::RoundedRect(r, rad, rad);
            brush = s.d2dCache.solidBrush(target, c.tile); target->FillRoundedRectangle(track, brush);
            for (int n = 0; n < 2; ++n) {
                const bool sec = n != 0, sel = sec == b.active, hot = i == s.hover && sec == s.hoverSecond;
                const auto cell = D2D1::RectF(sec ? mid : r.left + 2, r.top + 2, sec ? r.right - 2 : mid, r.bottom - 2);
                if (sel || hot) {
                    brush->SetColor(hot && i == s.pressed && sec == s.pressedSecond ? c.press : sel ? c.surface : c.hover);
                    target->FillRoundedRectangle(D2D1::RoundedRect(cell, rad - 1, rad - 1), brush);
                }
                const wchar_t* lbl = sec ? L"60 fps" : L"30 fps";
                auto& ch = s.choiceFonts[sel ? 1 : 0];
                if (!ch) {
                    const wchar_t* loc = coop::ui_d2d::IsRtlHudLanguage(s.d2dCache.cachedLang) ? L"ar-SA" : L"en-US";
                    ok(s.d2dCache.createFormat(s.writer.Get(), tokens.typography.monoFontFamily, 12.f,
                        sel ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, true, loc, ch));
                    ok(ch->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER));
                    ok(ch->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
                }
                brush->SetColor(sel ? c.text : c.text2);
                target->DrawText(lbl, UINT32(std::char_traits<wchar_t>::length(lbl)), ch.Get(), cell, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
            if (s.keyboard && s.focus == i && GetFocus() == s.hwnd) { brush->SetColor(c.text2); target->DrawRoundedRectangle(track, brush, 1.5f); }
            continue;
        }
        using S = coop::ui_d2d::GhostButtonState;
        auto st = i == s.pressed ? S::Pressed : b.active ? (i == s.hover ? S::SelectedHovered : S::Selected) : i == s.hover ? S::Hovered : S::Normal;
        if (b.action == Action::Record || b.action == Action::Skip || b.action == Action::Stop || b.action == Action::Accept || b.action == Action::Mp4)
            st = i == s.pressed ? S::PrimaryPressed : i == s.hover ? S::PrimaryHovered : S::Primary;
        ok(drawBarButton(target, s.writer.Get(), &s.icons, r, b, s.keyboard && s.focus == i && GetFocus() == s.hwnd, btnMat, tokens, st, s.d2dCache));
    }
    brush = s.d2dCache.solidBrush(target, c.text2);
    auto area = s.timerBar() ? D2D1::RectF(32, (s.stage == Stage::Export || (s.stage == Stage::Recording && s.audio != Audio::Off)) ? 10.f : 15.f, s.timerRight, 35)
                             : D2D1::RectF(16, s.height - 27, s.width - 10, s.height - 4);
    Microsoft::WRL::ComPtr<IDWriteTextLayout> line;
    ok(s.writer->CreateTextLayout(status.data(), UINT32(status.size()), s.d2dCache.mono12_5.Get(),
                                  area.right - area.left, area.bottom - area.top, &line));
    s.d2dCache.applyTabular(s.writer.Get(), line.Get(), UINT32(status.size()));
    target->DrawTextLayout({area.left, area.top}, line.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    ok(s.surface.EndDraw());
}
} // namespace coop::capture_studio

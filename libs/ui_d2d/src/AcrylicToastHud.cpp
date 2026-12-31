// Purpose: Thread-safe no-focus AcrylicToastHud with on-demand fade-out and up to two lines.
// Entry: AcrylicToastHud, GlobalToastHud, ShowGlobalToast, MeasureToastCapsule, DrawToastCapsule.
// Layer: L2 libs/ui_d2d
// Thread: Show/ShowKey/Hide/state getters are thread-safe; HWND/D2D runs on bound UI or dedicated GetMessage thread.
// Ownership: RAII AcrylicSurface, HWND, theme subscription, and optional worker thread joined in Shutdown().
// License: GPL-3.0

#include "coop/ui_d2d/Acrylic.h"
#include "ToastTimer.h"

#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <thread>

namespace coop::ui_d2d {
namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

constexpr const wchar_t* kToastWindowClass = L"CoopTools_AcrylicToastHud_v1";
constexpr UINT kMsgToastShow = WM_APP + 0x61;
constexpr UINT kMsgToastTheme = WM_APP + 0x63;
constexpr UINT kMsgToastQuit = WM_APP + 0x64;
constexpr UINT kMsgToastTick = WM_APP + 0x65;
constexpr UINT kMsgToastReflow = WM_APP + 0x66;

constexpr uint32_t kFadeStepMs = 16;

std::optional<uint32_t> HexPreview(std::wstring_view text) noexcept {
    if (text.size() != 7 || text.front() != L'#') return std::nullopt;
    uint32_t color = 0;
    for (const wchar_t c : text.substr(1)) {
        color <<= 4;
        if (c >= L'0' && c <= L'9') color |= c - L'0';
        else if (c >= L'A' && c <= L'F') color |= c - L'A' + 10;
        else if (c >= L'a' && c <= L'f') color |= c - L'a' + 10;
        else return std::nullopt;
    }
    return color;
}

float SnapCeil(float dip, float dpiScale) noexcept {
    const float s = dpiScale > 0.1f ? dpiScale : 1.0f;
    return std::ceil(dip * s) / s;
}

bool EqAsciiInsensitive(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        wchar_t ca = a[i];
        wchar_t cb = b[i];
        if (ca >= L'a' && ca <= L'z') ca = static_cast<wchar_t>(ca - L'a' + L'A');
        if (cb >= L'a' && cb <= L'z') cb = static_cast<wchar_t>(cb - L'a' + L'A');
        if (ca != cb) return false;
    }
    return true;
}

HRESULT CreateToastTextLayout(
    IDWriteFactory* dwrite,
    std::wstring_view text,
    const ThemeTokens& theme,
    float maxTextWidthDip,
    bool wrap,
    IDWriteTextLayout** outLayout,
    DWRITE_TEXT_METRICS* outMetrics) noexcept {
    if (!dwrite || !outLayout || !outMetrics) return E_INVALIDARG;
    ComPtr<IDWriteTextFormat> fmt;
    HRESULT hr = CreateHudTextFormat(
        dwrite, text, theme.typography.uiFontFamily, 14.5f,
        static_cast<DWRITE_FONT_WEIGHT>(theme.typography.controlWeight), false, &fmt);
    if (FAILED(hr)) return hr;
    hr = fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (FAILED(hr)) return hr;

    constexpr float lineHeightDip = 22.0f;
    if (wrap) {
        hr = fmt->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lineHeightDip, 16.5f);
        if (FAILED(hr)) return hr;
    }
    const float layoutMaxW = maxTextWidthDip > 1.0f ? maxTextWidthDip : 100000.0f;
    ComPtr<IDWriteTextLayout> layout;
    hr = dwrite->CreateTextLayout(
        text.data(), static_cast<UINT32>(text.size()), fmt.Get(), layoutMaxW,
        wrap ? lineHeightDip * 2.0f : 1000.0f, &layout);
    if (FAILED(hr)) return hr;

    if (maxTextWidthDip > 1.0f) {
        ComPtr<IDWriteInlineObject> ellipsis;
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        hr = dwrite->CreateEllipsisTrimmingSign(layout.Get(), &ellipsis);
        if (FAILED(hr)) return hr;
        hr = layout->SetTrimming(&trimming, ellipsis.Get());
        if (FAILED(hr)) return hr;
    }

    hr = layout->GetMetrics(outMetrics);
    if (FAILED(hr)) return hr;
    *outLayout = layout.Detach();
    return S_OK;
}

} // namespace

std::wstring StripToastStatusPrefix(std::wstring_view text) {
    while (!text.empty() && (text.front() == L' ' || text.front() == L'\t')) {
        text.remove_prefix(1);
    }
    if (text.size() >= 4 && text.front() == L'[') {
        const size_t close = text.find(L']');
        if (close != std::wstring_view::npos && close >= 3 && close <= 9) {
            const std::wstring_view tag = text.substr(1, close - 1);
            if (EqAsciiInsensitive(tag, L"OK") ||
                EqAsciiInsensitive(tag, L"INFO") ||
                EqAsciiInsensitive(tag, L"WARN") ||
                EqAsciiInsensitive(tag, L"WARNING") ||
                EqAsciiInsensitive(tag, L"ERROR") ||
                EqAsciiInsensitive(tag, L"ERR")) {
                std::wstring_view rest = text.substr(close + 1);
                while (!rest.empty() && (rest.front() == L' ' || rest.front() == L'\t')) {
                    rest.remove_prefix(1);
                }
                if (!rest.empty()) text = rest;
            }
        }
    }
    std::wstring singleLine;
    singleLine.reserve(text.size());
    for (wchar_t ch : text) {
        if (ch == L'\r' || ch == L'\n') {
            if (!singleLine.empty() && singleLine.back() != L' ') singleLine.push_back(L' ');
        } else {
            singleLine.push_back(ch);
        }
    }
    return singleLine;
}

static HRESULT MeasureCapsule(
    IDWriteFactory* dwrite,
    std::wstring_view text,
    const ThemeTokens& theme,
    float dpiScale,
    float maxWidthDip,
    bool wrap,
    ToastCapsuleMetrics* outMetrics) noexcept {
    if (!dwrite || !outMetrics) return E_INVALIDARG;
    const std::wstring clean = StripToastStatusPrefix(text);
    if (clean.empty()) return E_INVALIDARG;

    const float dpi = dpiScale > 0.1f ? dpiScale : 1.0f;
    ToastCapsuleMetrics m{};
    m.shadowMarginDip = 10.0f;

    ComPtr<IDWriteTextLayout> layout;
    DWRITE_TEXT_METRICS tm{};
    HRESULT hr = CreateToastTextLayout(dwrite, clean, theme, 0.0f, false, &layout, &tm);
    if (FAILED(hr)) return hr;

    const float padLeft = 14.0f;
    const float padRight = 16.0f;
    const float padV = 8.0f;
    const float dotSize = 6.0f;
    const float dotGap = 9.0f;
    const float chromeW = padLeft + dotSize + dotGap + padRight;

    float textW = SnapCeil(tm.widthIncludingTrailingWhitespace, dpi);
    float textH = SnapCeil(tm.height, dpi);
    m.lineCount = tm.lineCount;

    if (maxWidthDip > chromeW + 24.0f && (chromeW + textW) > maxWidthDip) {
        textW = maxWidthDip - chromeW;
        m.trimmed = true;
        if (wrap) {
            hr = CreateToastTextLayout(dwrite, clean, theme, textW, true, &layout, &tm);
            if (FAILED(hr)) return hr;
            textH = SnapCeil(tm.height, dpi);
            m.lineCount = tm.lineCount;
            DWRITE_LINE_METRICS lines[2]{};
            UINT32 count = 0;
            if (SUCCEEDED(layout->GetLineMetrics(lines, 2, &count)) && count && count <= 2) {
                m.trimmed = lines[count - 1].isTrimmed != FALSE;
            }
        }
    }

    const float panelW = SnapCeil(std::max(108.0f, chromeW + textW), dpi);
    const float panelH = SnapCeil(std::max(42.0f, textH + padV * 2.0f), dpi);
    const float sm = m.shadowMarginDip;

    m.widthDip = panelW;
    m.heightDip = panelH;
    m.windowWidthDip = panelW + sm * 2.0f;
    m.windowHeightDip = panelH + sm * 2.0f;
    m.panelRectDip = D2D1::RectF(sm, sm, sm + panelW, sm + panelH);
    const float dotY = sm + (panelH - dotSize) * 0.5f;
    m.dotRectDip = D2D1::RectF(sm + padLeft, dotY, sm + padLeft + dotSize, dotY + dotSize);
    const float textX = m.dotRectDip.right + dotGap;
    const float textY = sm + (panelH - textH) * 0.5f;
    m.textRectDip = D2D1::RectF(textX, textY, textX + textW, textY + textH);

    *outMetrics = m;
    return S_OK;
}

HRESULT MeasureToastCapsule(
    IDWriteFactory* dwrite, std::wstring_view text, const ThemeTokens& theme,
    float dpiScale, float maxWidthDip, ToastCapsuleMetrics* outMetrics) noexcept {
    // Standalone callers retain the original one-line measurement contract.
    return MeasureCapsule(dwrite, text, theme, dpiScale, maxWidthDip, false, outMetrics);
}

HRESULT DrawToastCapsule(
    ID2D1RenderTarget* rt,
    IDWriteFactory* dwrite,
    std::wstring_view text,
    const ToastCapsuleMetrics& metrics,
    const AcrylicMaterial& mat,
    const ThemeTokens& theme,
    ToastTone tone,
    float opacity,
    bool useWin10Tint) noexcept {
    ToastOptions options;
    options.tone = tone;
    return DrawToastCapsule(rt, dwrite, text, metrics, mat, theme, options, opacity, useWin10Tint);
}

HRESULT DrawToastCapsule(
    ID2D1RenderTarget* rt,
    IDWriteFactory* dwrite,
    std::wstring_view text,
    const ToastCapsuleMetrics& metrics,
    const AcrylicMaterial& mat,
    const ThemeTokens& theme,
    const ToastOptions& options,
    float opacity,
    bool useWin10Tint) noexcept {
    if (!rt || !dwrite) return E_INVALIDARG;
    const std::wstring clean = StripToastStatusPrefix(text);
    if (clean.empty()) return E_INVALIDARG;

    const float clampedOpacity = std::clamp(opacity, 0.0f, 1.0f);
    AcrylicMaterial faded = mat;
    faded.tint.a *= clampedOpacity;
    faded.tintWin10Fallback.a *= clampedOpacity;
    faded.outerBorder.a *= clampedOpacity;
    faded.innerRim.a *= clampedOpacity;
    faded.shadowNear.a *= clampedOpacity;
    faded.shadowFar.a *= clampedOpacity;

    const float capsuleRadius = metrics.lineCount > 1 ? 16.0f : metrics.heightDip * 0.5f;
    HRESULT hr = DrawAcrylicPanel(rt, metrics.panelRectDip, faded, capsuleRadius, nullptr, true, useWin10Tint);
    if (FAILED(hr)) return hr;

    // One flat status dot preserves the exact preview color.
    const auto preview = options.dotSrgb ? options.dotSrgb : HexPreview(clean);
    D2D1_COLOR_F dotColor = preview
        ? D2D1::ColorF(*preview & 0xffffffu)
        : GetToastDotColor(mat, options.tone);
    dotColor.a *= clampedOpacity;

    const D2D1_POINT_2F dotCenter = D2D1::Point2F(
        (metrics.dotRectDip.left + metrics.dotRectDip.right) * 0.5f,
        (metrics.dotRectDip.top + metrics.dotRectDip.bottom) * 0.5f);
    const float dotRadius = (metrics.dotRectDip.right - metrics.dotRectDip.left) * 0.5f;

    ComPtr<ID2D1SolidColorBrush> dotBrush;
    hr = rt->CreateSolidColorBrush(dotColor, &dotBrush);
    if (FAILED(hr)) return hr;
    rt->FillEllipse(D2D1::Ellipse(dotCenter, dotRadius, dotRadius), dotBrush.Get());

    // Match the measured width for wrapping and RTL leading alignment.
    ComPtr<IDWriteTextLayout> layout;
    DWRITE_TEXT_METRICS tm{};
    const float allowedTextW = metrics.textRectDip.right - metrics.textRectDip.left;
    hr = CreateToastTextLayout(dwrite, clean, theme, allowedTextW, metrics.lineCount > 1, &layout, &tm);
    if (FAILED(hr)) return hr;

    D2D1_COLOR_F textColor = mat.text;
    textColor.a *= clampedOpacity;
    ComPtr<ID2D1SolidColorBrush> textBrush;
    hr = rt->CreateSolidColorBrush(textColor, &textBrush);
    if (FAILED(hr)) return hr;

    rt->DrawTextLayout(
        D2D1::Point2F(metrics.textRectDip.left, metrics.textRectDip.top),
        layout.Get(), textBrush.Get());
    return S_OK;
}

struct ToastState {
    enum class Phase : uint8_t { Hidden = 0, FadingIn = 1, Holding = 2, FadingOut = 3 };

    struct PendingRequest {
        std::wstring text;
        ToastOptions options{};
        bool hasPending = false;
    };

    std::mutex lifecycle;
    std::mutex reqMutex;
    PendingRequest pending;

    std::atomic<HWND> hwnd{nullptr};
    std::atomic<bool> stopping{false};
    // Keep a bound-thread window alive until asynchronous destruction completes.
    std::shared_ptr<ToastState> boundLifetime;
    std::atomic<bool> visible{false};
    std::atomic<bool> timerActive{false};
    std::thread workerThread;
    std::atomic<DWORD> workerThreadId{0};
    std::atomic<uint32_t> activeWorkers{0};
    std::atomic<bool> ready{false};
    bool workerInitOk = false;

    ComPtr<IDWriteFactory> dwrite;
    AcrylicSurface surface;
    AppearanceSubscription themeSub;

    std::wstring currentText;
    ToastOptions currentOptions{};
    ToastCapsuleMetrics currentMetrics{};
    POINT windowPosPx{};
    std::optional<HudEdgePreference> lastEdge;
    float dpiScale = 1.0f;
    detail::ToastTimer tpTimer;
    std::atomic<WPARAM> timerToken{0};
    Phase phase = Phase::Hidden;
    Clock::time_point phaseStart{};
    float currentOpacity = 0.0f;

    static VOID CALLBACK OnThreadpoolTimer(PTP_CALLBACK_INSTANCE, PVOID ctx, PTP_TIMER) noexcept {
        auto* self = static_cast<ToastState*>(ctx);
        if (!self) return;
        const HWND h = self->hwnd.load(std::memory_order_acquire);
        const WPARAM tok = self->timerToken.load(std::memory_order_acquire);
        if (h && !PostMessageW(h, kMsgToastTick, tok, 0)) {
            // A saturated post queue must not leave the final frame visible forever.
            (void)SendNotifyMessageW(h, kMsgToastTick, tok, 0);
        }
    }

    bool EnsureDWrite() noexcept {
        if (dwrite) return true;
        return SUCCEEDED(DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwrite.GetAddressOf())));
    }

    bool ScheduleOneShot(uint32_t delayMs) noexcept {
        if (!tpTimer && !tpTimer.Open(OnThreadpoolTimer, this)) return false;
        timerToken.fetch_add(1, std::memory_order_acq_rel);
        const LONGLONG rel100ns = -static_cast<LONGLONG>(std::max<uint32_t>(1u, delayMs)) * 10000LL;
        FILETIME due{};
        due.dwLowDateTime = static_cast<DWORD>(rel100ns & 0xFFFFFFFFULL);
        due.dwHighDateTime = static_cast<DWORD>((static_cast<ULONGLONG>(rel100ns) >> 32) & 0xFFFFFFFFULL);
        timerActive.store(true, std::memory_order_release);
        tpTimer.Arm(due);
        return true;
    }

    void StopTimers() noexcept {
        if (tpTimer) {
            // A pending callback must never read the replacement toast's token.
            tpTimer.CancelAndDrain();
        }
        timerToken.fetch_add(1, std::memory_order_acq_rel);
        timerActive.store(false, std::memory_order_release);
    }

    void HideOnUiThread() noexcept {
        StopTimers();
        if (tpTimer) tpTimer.Close();
        themeSub.Reset();
        phase = Phase::Hidden;
        currentOpacity = 0.0f;
        visible.store(false, std::memory_order_release);
        const HWND h = hwnd.load(std::memory_order_acquire);
        if (h) ShowWindow(h, SW_HIDE);
        surface.Reset();
        dwrite.Reset();
        currentText.clear();
        currentText.shrink_to_fit();
    }

    bool RenderFrame(float alpha) noexcept {
        const HWND h = hwnd.load(std::memory_order_acquire);
        if (!h || !dwrite || currentText.empty()) return false;
        const auto app = CurrentAppearance();
        const auto& theme = GetThemeTokens(app.accent, app.resolvedMode);
        const auto mat = GetHudWindowMaterial(app);

        const uint32_t wPx = std::max<uint32_t>(
            1u, static_cast<uint32_t>(std::ceil(currentMetrics.windowWidthDip * dpiScale)));
        const uint32_t hPx = std::max<uint32_t>(
            1u, static_cast<uint32_t>(std::ceil(currentMetrics.windowHeightDip * dpiScale)));

        AcrylicWindowOptions opts{};
        opts.mode = app.resolvedMode;
        opts.backdrop = BackdropMode::LayeredTranslucent;
        opts.corners = WindowCornerStyle::None;
        opts.extendFrameIntoClient = false;
        opts.enableLayeredFallback = true;

        if (!surface.IsInitialized()) {
            if (FAILED(surface.Initialize(h, wPx, hPx, opts))) return false;
        } else {
            if (FAILED(surface.Resize(wPx, hPx))) return false;
        }

        ID2D1RenderTarget* rt = nullptr;
        if (FAILED(surface.BeginDraw(&rt)) || !rt) return false;
        const float dpi = dpiScale * 96.0f;
        rt->SetDpi(dpi, dpi);
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        const bool win10Tint = (currentOptions.backdrop == BackdropMode::Win10Fallback ||
                                DetectDefaultBackdropTier() != WindowsBackdropTier::Win11DwmAcrylic);
        const HRESULT drawHr = DrawToastCapsule(
            rt, dwrite.Get(), currentText, currentMetrics, mat, theme,
            currentOptions, 1.0f, win10Tint);
        const BYTE masterAlpha = static_cast<BYTE>(std::lround(std::clamp(alpha, 0.0f, 1.0f) * 255.0f));
        const HRESULT endHr = surface.EndDraw(&windowPosPx, masterAlpha);
        return SUCCEEDED(drawHr) && SUCCEEDED(endHr);
    }

    bool UpdateLayout() noexcept try {
        const auto monitors = HudAvoidanceEngine::EnumerateSystemMonitors();
        std::vector<RectF> obstacles;
        std::optional<RectF> anchor;
        HudAvoidanceEngine::QueryForegroundInputObstacles(obstacles, &anchor);
        if (const auto& pt = currentOptions.anchorScreenPx) {
            anchor = RectF{pt->x, pt->y, pt->x + 1.0f, pt->y + 1.0f};
        }
        const auto* mon = HudAvoidanceEngine::SelectActiveMonitor(monitors, anchor);
        if (!mon || mon->workAreaPx.IsEmpty()) return false;
        dpiScale = mon->ScaleX();
        const float workWidth = mon->workAreaPx.Width() / dpiScale;
        const float maxWidth = std::min(workWidth - 20.0f, std::clamp(workWidth * 0.72f, 220.0f, 640.0f));
        const auto app = CurrentAppearance();
        const auto& theme = GetThemeTokens(app.accent, app.resolvedMode);
        if (FAILED(MeasureCapsule(dwrite.Get(), currentText, theme, dpiScale, maxWidth,
                                  true, &currentMetrics))) return false;

        const HWND keys = FindWindowW(L"CoopTools.KeycastOverlay", nullptr);
        RECT rc{};
        if (keys && IsWindowVisible(keys) && GetWindowRect(keys, &rc) && !IsRectEmpty(&rc)) {
            obstacles.push_back({static_cast<float>(rc.left), static_cast<float>(rc.top),
                                 static_cast<float>(rc.right), static_cast<float>(rc.bottom)});
        }
        HudPlacementRequest request{};
        // Full work area selects the inner slots, bottom center before top center.
        request.anchorRectPx = mon->workAreaPx;
        request.hudWidthDip = currentMetrics.windowWidthDip;
        request.hudHeightDip = currentMetrics.windowHeightDip;
        request.marginDip = 44.0f;
        request.obstaclesPx = obstacles;
        if (visible.load(std::memory_order_acquire)) request.previousEdge = lastEdge;
        POINT cursor{};
        if (GetCursorPos(&cursor)) {
            request.cursorPointPx = PointF{static_cast<float>(cursor.x), static_cast<float>(cursor.y)};
        }
        const auto placement = HudAvoidanceEngine::ComputePlacement({mon, 1}, request);
        lastEdge = placement.chosenEdge;
        windowPosPx = {std::lround(placement.hudRectPx.left), std::lround(placement.hudRectPx.top)};
        return true;
    } catch (...) {
        return false;
    }

    void ApplyPendingOnUiThread() noexcept try {
        std::wstring text;
        ToastOptions opts{};
        {
            std::lock_guard lock(reqMutex);
            if (stopping.load(std::memory_order_acquire) || !pending.hasPending) return;
            text = std::move(pending.text);
            opts = pending.options;
            pending.hasPending = false;
        }
        if (text.empty()) return HideOnUiThread();
        const std::wstring clean = StripToastStatusPrefix(text);
        if (clean.empty()) return;

        currentText = clean;
        currentOptions = opts;
        (void)RefreshSystemThemeIfNeeded();
        if (!EnsureDWrite() || !UpdateLayout() || stopping.load(std::memory_order_acquire)) {
            return HideOnUiThread();
        }
        const auto winWPx = std::ceil(currentMetrics.windowWidthDip * dpiScale);
        const auto winHPx = std::ceil(currentMetrics.windowHeightDip * dpiScale);

        const HWND h = hwnd.load(std::memory_order_acquire);
        if (!h) return;
        StopTimers();
        if (!themeSub) themeSub = SubscribeAppearanceWindow(h, kMsgToastTheme);

        // A burst of wheel updates replaces the displayed value without replaying fade-in.
        if (opts.fadeInDurationMs == 0 || phase != Phase::Hidden) {
            phase = Phase::Holding;
            currentOpacity = 1.0f;
            if (!RenderFrame(1.0f)) return HideOnUiThread();
        } else {
            phase = Phase::FadingIn;
            phaseStart = Clock::now();
            currentOpacity = 0.08f;
            if (!RenderFrame(currentOpacity)) return HideOnUiThread();
        }
        if (stopping.load(std::memory_order_acquire)) return HideOnUiThread();
        if (!SetWindowPos(h, HWND_TOPMOST, windowPosPx.x, windowPosPx.y,
                          static_cast<int>(winWPx), static_cast<int>(winHPx),
                          SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER)) return HideOnUiThread();
        if (stopping.load(std::memory_order_acquire)) return HideOnUiThread();
        if (!ScheduleOneShot(phase == Phase::Holding ? opts.holdDurationMs : kFadeStepMs)) {
            return HideOnUiThread();
        }
        visible.store(true, std::memory_order_release);
    } catch (...) {
        HideOnUiThread();
    }

    void OnTick(WPARAM tok) noexcept {
        if (stopping.load(std::memory_order_acquire)) return;
        if (tok != timerToken.load(std::memory_order_acquire)) return;
        const HWND h = hwnd.load(std::memory_order_acquire);
        if (!h) return;

        if (phase == Phase::Holding) {
            if (currentOptions.fadeOutDurationMs == 0) {
                HideOnUiThread();
                return;
            }
            phase = Phase::FadingOut;
            phaseStart = Clock::now();
            if (!ScheduleOneShot(kFadeStepMs)) HideOnUiThread();
            return;
        }

        const auto elapsedMs = static_cast<float>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - phaseStart).count());
        if (phase == Phase::FadingIn) {
            const float dur = std::max(1.0f, static_cast<float>(currentOptions.fadeInDurationMs));
            const float t = std::clamp(elapsedMs / dur, 0.0f, 1.0f);
            currentOpacity = 1.0f - (1.0f - t) * (1.0f - t);
            if (!RenderFrame(currentOpacity)) return HideOnUiThread();
            if (t >= 1.0f) {
                phase = Phase::Holding;
                if (!ScheduleOneShot(std::max<uint32_t>(16u, currentOptions.holdDurationMs))) {
                    HideOnUiThread();
                }
            } else {
                if (!ScheduleOneShot(kFadeStepMs)) HideOnUiThread();
            }
        } else if (phase == Phase::FadingOut) {
            const float dur = std::max(1.0f, static_cast<float>(currentOptions.fadeOutDurationMs));
            const float t = std::clamp(elapsedMs / dur, 0.0f, 1.0f);
            currentOpacity = (1.0f - t) * (1.0f - t);
            if (t >= 1.0f || currentOpacity <= 0.01f) {
                HideOnUiThread();
            } else {
                if (!RenderFrame(currentOpacity)) return HideOnUiThread();
                if (!ScheduleOneShot(kFadeStepMs)) HideOnUiThread();
            }
        } else {
            StopTimers();
        }
    }

    bool CreateOnCurrentThread(HINSTANCE hInstance) noexcept {
        const HINSTANCE inst = hInstance ? hInstance : GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = WndProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kToastWindowClass;
        RegisterClassExW(&wc);

        const DWORD exStyle = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
                              WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
        HWND h = CreateWindowExW(
            exStyle, kToastWindowClass, L"", WS_POPUP,
            0, 0, 1, 1, nullptr, nullptr, inst, nullptr);
        if (!h) {
            return false;
        }
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        hwnd.store(h, std::memory_order_release);
        return true;
    }

    void DestroyOnCurrentThread() noexcept {
        const HWND h = hwnd.load(std::memory_order_acquire);
        if (h) DestroyWindow(h);
    }

    void OnWindowDestroyed() noexcept {
        themeSub.Reset();
        StopTimers();
        phase = Phase::Hidden;
        currentOpacity = 0.0f;
        visible.store(false, std::memory_order_release);
        surface.Reset();
        if (tpTimer) {
            tpTimer.Close();
        }
        dwrite.Reset();
        if (workerThreadId.load(std::memory_order_acquire) == GetCurrentThreadId()) {
            PostQuitMessage(0);
        }
        hwnd.store(nullptr, std::memory_order_release);
    }

    bool StartWorker(const std::shared_ptr<ToastState>& self, HINSTANCE instance) noexcept {
        if (activeWorkers.load(std::memory_order_acquire) != 0 || hwnd.load()) return false;
        if (workerThread.joinable()) workerThread.join();
        stopping.store(false, std::memory_order_release);
        ready.store(false, std::memory_order_relaxed);
        activeWorkers.fetch_add(1, std::memory_order_acq_rel);
        try {
            workerThread = std::thread([self, instance]() {
                struct ExitGuard {
                    std::shared_ptr<ToastState> state;
                    ~ExitGuard() noexcept {
                        state->workerThreadId.store(0, std::memory_order_release);
                        state->activeWorkers.fetch_sub(1, std::memory_order_release);
                    }
                } exitGuard{self};
                self->workerThreadId.store(GetCurrentThreadId(), std::memory_order_release);
                const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                self->workerInitOk = SUCCEEDED(com) && self->CreateOnCurrentThread(instance);
                self->ready.store(true, std::memory_order_release);
                self->ready.notify_one();
                if (self->workerInitOk) {
                    MSG msg{};
                    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                        TranslateMessage(&msg);
                        DispatchMessageW(&msg);
                    }
                    if (self->hwnd.load(std::memory_order_acquire)) self->DestroyOnCurrentThread();
                }
                if (SUCCEEDED(com)) CoUninitialize();
            });
        } catch (...) {
            activeWorkers.fetch_sub(1, std::memory_order_release);
            return false;
        }
        ready.wait(false, std::memory_order_acquire);
        if (!workerInitOk) workerThread.join();
        return workerInitOk;
    }

    void Stop() noexcept {
        stopping.store(true, std::memory_order_release);
        const HWND h = hwnd.load(std::memory_order_acquire);
        const bool hasWorker = workerThread.joinable();
        const bool hidden = !visible.load(std::memory_order_acquire);
        const ULONGLONG deadline = GetTickCount64() + 150;
        const auto remaining = [deadline]() noexcept -> DWORD {
            const auto now = GetTickCount64();
            return now < deadline ? static_cast<DWORD>(deadline - now) : 0u;
        };
        {
            std::lock_guard lock(reqMutex);
            pending = {};
        }
        if (!h && !hasWorker && activeWorkers.load(std::memory_order_acquire) == 0) return;
        // A detached worker has already consumed its shutdown budget.
        if (!hasWorker && activeWorkers.load(std::memory_order_acquire) != 0) return;
        if (h) {
            if (GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) {
                DestroyOnCurrentThread();
            } else if (!PostMessageW(h, kMsgToastQuit, 0, 0)) {
                if (hasWorker) {
                    const DWORD tid = workerThreadId.load(std::memory_order_acquire);
                    if (tid) (void)PostThreadMessageW(tid, WM_QUIT, 0, 0);
                } else {
                    DWORD_PTR ignored{};
                    (void)SendMessageTimeoutW(
                        h, kMsgToastQuit, 0, 0,
                        SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT | SMTO_BLOCK,
                        hidden ? std::min<DWORD>(100, remaining()) : 250, &ignored);
                }
            }
        } else if (hasWorker) {
            const DWORD tid = workerThreadId.load(std::memory_order_acquire);
            if (tid) (void)PostThreadMessageW(tid, WM_QUIT, 0, 0);
        }
        if (hasWorker) {
            if (workerThread.get_id() == std::this_thread::get_id()) {
                workerThread.detach();
            } else {
                const HANDLE th = static_cast<HANDLE>(workerThread.native_handle());
                const DWORD first = hidden ? std::min<DWORD>(100, remaining()) : 1500;
                if (WaitForSingleObject(th, first) == WAIT_TIMEOUT) {
                    const DWORD tid = workerThreadId.load(std::memory_order_acquire);
                    if (tid) (void)PostThreadMessageW(tid, WM_QUIT, 0, 0);
                    (void)WaitForSingleObject(th, hidden ? remaining() : 500);
                }
                if (WaitForSingleObject(th, 0) == WAIT_OBJECT_0) {
                    workerThread.join();
                } else {
                    workerThread.detach();
                }
            }
        }
    }

    bool Submit(HWND h, std::wstring_view text, const ToastOptions& options) {
        if (stopping.load(std::memory_order_acquire)) return false;
        const bool local = GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId();
        {
            std::lock_guard lock(reqMutex);
            const bool queued = pending.hasPending;
            pending.text.assign(text);
            pending.options = options;
            pending.hasPending = true;
            if (!local) {
                if (queued || PostMessageW(h, kMsgToastShow, 0, 0)) return true;
                pending = {};
                return false;
            }
        }
        ApplyPendingOnUiThread();
        return true;
    }

    static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<ToastState*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (!self) return DefWindowProcW(h, msg, wp, lp);
        switch (msg) {
            case kMsgToastShow:
                self->ApplyPendingOnUiThread();
                return 0;
            case WM_CLOSE:
                self->HideOnUiThread();
                return 0;
            case WM_SETTINGCHANGE:
                if (!self->visible.load(std::memory_order_acquire) ||
                    self->stopping.load(std::memory_order_acquire)) {
                    return 0;
                }
                if (!lp || wp == static_cast<WPARAM>(SPI_SETHIGHCONTRAST) ||
                    CompareStringOrdinal(reinterpret_cast<LPCWSTR>(lp), -1,
                                         L"ImmersiveColorSet", -1, TRUE) == CSTR_EQUAL) {
                    (void)RefreshSystemThemeIfNeeded();
                    PostMessageW(h, kMsgToastReflow, 0, 0);
                }
                return 0;
            case WM_DPICHANGED:
            case WM_DISPLAYCHANGE:
                // Layered window moves can notify us synchronously during EndDraw.
                if (self->visible.load(std::memory_order_acquire) &&
                    !self->stopping.load(std::memory_order_acquire)) {
                    PostMessageW(h, kMsgToastReflow, 0, 0);
                }
                return 0;
            case kMsgToastReflow:
            case kMsgToastTheme:
                if (!self->stopping.load() && self->visible.load() &&
                    (!self->UpdateLayout() || !self->RenderFrame(self->currentOpacity))) {
                    self->HideOnUiThread();
                }
                return 0;
            case kMsgToastTick:
                self->OnTick(wp);
                return 0;
            case kMsgToastQuit:
                self->DestroyOnCurrentThread();
                return 0;
            case WM_NCDESTROY: {
                [[maybe_unused]] auto lifetime = std::move(self->boundLifetime);
                SetWindowLongPtrW(h, GWLP_USERDATA, 0);
                if (self->hwnd.load(std::memory_order_acquire) == h) self->OnWindowDestroyed();
                break;
            }
            case WM_MOUSEACTIVATE:
                return MA_NOACTIVATE;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }
};

struct AcrylicToastHud::Impl {
    const std::shared_ptr<ToastState> state = std::make_shared<ToastState>();
};

AcrylicToastHud::AcrylicToastHud() : impl_(std::make_unique<Impl>()) {}
AcrylicToastHud::~AcrylicToastHud() { Shutdown(); }

bool AcrylicToastHud::Initialize(HINSTANCE hInstance) noexcept {
    if (!impl_ || !impl_->state) return false;
    auto& st = *impl_->state;
    std::lock_guard lock(st.lifecycle);
    st.Stop();
    if (st.activeWorkers.load(std::memory_order_acquire) != 0 || st.hwnd.load()) return false;
    st.stopping.store(false, std::memory_order_release);
    if (!st.CreateOnCurrentThread(hInstance)) return false;
    st.boundLifetime = impl_->state;
    return true;
}

bool AcrylicToastHud::InitializeDedicatedThread(HINSTANCE hInstance) noexcept {
    if (!impl_ || !impl_->state) return false;
    const auto& st = impl_->state;
    std::lock_guard lock(st->lifecycle);
    st->Stop();
    return st->StartWorker(st, hInstance);
}

void AcrylicToastHud::Shutdown() noexcept {
    if (!impl_ || !impl_->state) return;
    std::lock_guard lock(impl_->state->lifecycle);
    impl_->state->Stop();
}

bool AcrylicToastHud::Show(std::wstring_view text, const ToastOptions& options) noexcept {
    if (!impl_ || !impl_->state || text.empty()) return false;
    try {
        const auto& st = impl_->state;
        std::lock_guard lock(st->lifecycle);
        if (!st->hwnd.load() && !st->StartWorker(st, nullptr)) return false;
        const HWND h = st->hwnd.load();
        return h && st->Submit(h, text, options);
    } catch (...) {
        return false;
    }
}

bool AcrylicToastHud::ShowKey(
    std::string_view i18nKey,
    const ToastOptions& options,
    std::span<const std::wstring_view> args) noexcept {
    try {
        const std::wstring text = args.empty()
            ? ResolveHudText(i18nKey)
            : FormatHudText(i18nKey, args);
        return Show(text, options);
    } catch (...) {
        return false;
    }
}

void AcrylicToastHud::Hide() noexcept {
    if (!impl_ || !impl_->state) return;
    auto& st = *impl_->state;
    std::lock_guard lock(st.lifecycle);
    const HWND h = st.hwnd.load(std::memory_order_acquire);
    if (h) (void)st.Submit(h, L"", {});
}

bool AcrylicToastHud::IsVisible() const noexcept {
    return impl_ && impl_->state && impl_->state->visible.load(std::memory_order_acquire);
}
bool AcrylicToastHud::HasActiveTimer() const noexcept {
    return impl_ && impl_->state && impl_->state->timerActive.load(std::memory_order_acquire);
}
HWND AcrylicToastHud::Hwnd() const noexcept {
    return (impl_ && impl_->state) ? impl_->state->hwnd.load(std::memory_order_acquire) : nullptr;
}
DWORD AcrylicToastHud::WindowExStyle() const noexcept {
    const HWND h = Hwnd();
    return h ? static_cast<DWORD>(GetWindowLongPtrW(h, GWL_EXSTYLE)) : 0u;
}

AcrylicToastHud& GlobalToastHud() noexcept {
    // Construct the appearance hub first so it outlives the HUD's subscription.
    (void)CurrentAppearance();
    static AcrylicToastHud instance;
    return instance;
}

bool ShowGlobalToast(std::wstring_view text, const ToastOptions& options) noexcept {
    return GlobalToastHud().Show(text, options);
}

bool ShowGlobalToastKey(
    std::string_view i18nKey,
    const ToastOptions& options,
    std::span<const std::wstring_view> args) noexcept {
    return GlobalToastHud().ShowKey(i18nKey, options, args);
}

} // namespace coop::ui_d2d

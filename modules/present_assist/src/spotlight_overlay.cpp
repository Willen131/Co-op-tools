// Purpose: Spotlight & 2.2x interactive zoom D2D overlay with dynamic Magnification API
// Entry: SpotlightOverlay
// Layer: L4 present_assist (private)
// Thread: UI thread owns HWND/D2D; VSyncClock posts ticks only while active
// Ownership: ComPtr for D2D/DWrite; unique_ptr RAII for GDI/HMODULE handles
// License: GPL-3.0
#include "spotlight_overlay.h"
#include "presentation_monitor.h"
#include <d2d1_1.h>
#include <dwmapi.h>
#include <algorithm>
#include <cmath>

namespace coop::present_assist::detail {
namespace {
constexpr const wchar_t* kSpotlightClass = L"CoopTools.SpotlightOverlay";
struct GdiDcGuard {
    HWND w{nullptr}; HDC dc{nullptr};
    explicit GdiDcGuard(HWND hwnd) noexcept : w(hwnd), dc(GetDC(hwnd)) {}
    ~GdiDcGuard() { if (dc) ReleaseDC(w, dc); }
};

void drawSafeCircleStroke(ID2D1RenderTarget* rt, float cx, float cy, float radius,
                          ID2D1Brush* brush, float strokeW, float surfW, float surfH) noexcept {
    if (!rt || !brush || radius <= 0.5f || strokeW <= 0.0f) return;
    if (radius <= 1200.0f) {
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), brush, strokeW);
        return;
    }
    constexpr int kSegs = 96;
    constexpr float kTwoPi = 6.28318530718f;
    float px = cx + radius, py = cy;
    for (int i = 1; i <= kSegs; ++i) {
        const float a = (kTwoPi * static_cast<float>(i)) / static_cast<float>(kSegs);
        const float nx = cx + std::cos(a) * radius, ny = cy + std::sin(a) * radius;
        if ((std::max)(px, nx) >= -strokeW && (std::min)(px, nx) <= surfW + strokeW &&
            (std::max)(py, ny) >= -strokeW && (std::min)(py, ny) <= surfH + strokeW) {
            rt->DrawLine(D2D1::Point2F(px, py), D2D1::Point2F(nx, ny), brush, strokeW);
        }
        px = nx; py = ny;
    }
}

bool fullscreenForeground() noexcept {
    const HWND fg = GetForegroundWindow();
    if (!fg || fg == GetShellWindow() || fg == GetDesktopWindow() || IsIconic(fg)) return false;
    wchar_t name[64]{};
    if (GetClassNameW(fg, name, 64) &&
        (!lstrcmpW(name, L"Progman") || !lstrcmpW(name, L"WorkerW") ||
         !lstrcmpW(name, L"Shell_TrayWnd"))) return false;
    const auto mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONULL);
    MONITORINFO mi{sizeof(mi)};
    RECT rc{};
    if (!mon || !GetMonitorInfoW(mon, &mi)) return false;
    if (FAILED(DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc))) &&
        !GetWindowRect(fg, &rc)) return false;
    const RECT& screen = mi.rcMonitor;
    return rc.left <= screen.left && rc.top <= screen.top &&
           rc.right >= screen.right && rc.bottom >= screen.bottom;
}
} // namespace

SpotlightOverlay::~SpotlightOverlay() {
    const HWND h = hwnd_.load(std::memory_order_acquire);
    const DWORD ownerTid = (h && IsWindow(h)) ? GetWindowThreadProcessId(h, nullptr) : 0;
    if (ownerTid != 0 && ownerTid != GetCurrentThreadId()) {
        (void)SendMessageW(h, WM_CLOSE, 0, 0);
    } else {
        dismiss();
    }
    releaseDeviceResources();
}

void SpotlightOverlay::setTheme(coop::ui_d2d::ThemeAccent accent, coop::ui_d2d::ThemeMode mode) noexcept {
    {
        std::lock_guard lock(mutex_);
        accent_ = accent;
        mode_ = mode;
        hasExplicitTheme_ = true;
    }
    if (isShowing()) tickAndRender();
}

void SpotlightOverlay::setSettings(const SpotlightSettings& s) {
    bool showing = false;
    {
        std::lock_guard lock(mutex_);
        engine_.setSettings(s);
        showing = engine_.isShowing();
    }
    if (showing) {
        zoom_.configure(s);
        startClockIfNeeded();
    }
}

void SpotlightOverlay::setOnDismissed(std::function<void()> cb) {
    std::lock_guard lock(mutex_);
    onDismissed_ = std::move(cb);
}

SpotlightSettings SpotlightOverlay::getSettings() const {
    std::lock_guard lock(mutex_);
    return engine_.settings();
}

bool SpotlightOverlay::isShowing() const noexcept {
    std::lock_guard lock(mutex_);
    return engine_.isShowing();
}

float SpotlightOverlay::activeZoomFactor() const noexcept {
    std::lock_guard lock(mutex_);
    return zoom_.factor();
}

void SpotlightOverlay::discardTargetResources() noexcept {
    noiseBrush_.Reset();
    dcTarget_.Reset();
    surface_.reset();
}

void SpotlightOverlay::releaseDeviceResources() noexcept {
    discardTargetResources();
    iconCache_.Reset();
    dwriteFactory_.Reset();
    d2dFactory_.Reset();
}

bool SpotlightOverlay::ensureFactories() noexcept {
    if (!d2dFactory_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.GetAddressOf()))) {
        return false;
    }
    if (!dwriteFactory_ && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                      reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf())))) {
        return false;
    }
    if (!iconCache_.IsInitialized() && FAILED(iconCache_.Initialize(d2dFactory_.Get()))) return false;
    return true;
}

bool SpotlightOverlay::ensureWindow() noexcept {
    const HWND existing = hwnd_.load(std::memory_order_acquire);
    if (existing && IsWindow(existing)) return true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    if (!GetClassInfoExW(inst, kSpotlightClass, &wc)) {
        wc.lpfnWndProc = &SpotlightOverlay::wndProc;
        wc.hInstance = inst;
        wc.lpszClassName = kSpotlightClass;
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    }
    HWND created = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kSpotlightClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, this);
    if (!created || hwnd_.load(std::memory_order_acquire) != created) {
        if (created && IsWindow(created)) DestroyWindow(created);
        return false;
    }
    if (!hasExplicitTheme_) {
        const auto app = coop::ui_d2d::CurrentAppearance();
        std::lock_guard lock(mutex_);
        accent_ = app.accent;
        mode_ = app.mode;
    }
    appearanceSub_ = coop::ui_d2d::SubscribeAppearanceWindow(created, kMsgAppearance);
    // Exclude overlay chrome from capture/magnification so 2.2x zoom never mirrors itself.
    if (!SetWindowDisplayAffinity(created, WDA_EXCLUDEFROMCAPTURE)) {
        // Win10 <2004 / RDP does not support WDA_EXCLUDEFROMCAPTURE; fall back smoothly.
        if (!SetWindowDisplayAffinity(created, WDA_MONITOR)) {
            (void)SetWindowDisplayAffinity(created, WDA_NONE);
        }
    }
    return hwnd_.load(std::memory_order_acquire) == created && IsWindow(created);
}

void SpotlightOverlay::hideWindow() noexcept {
    const HWND cur = hwnd_.load(std::memory_order_acquire);
    const DWORD ownerTid = (cur && IsWindow(cur)) ? GetWindowThreadProcessId(cur, nullptr) : 0;
    if (ownerTid != 0 && ownerTid != GetCurrentThreadId()) {
        ShowWindowAsync(cur, SW_HIDE);
        if (!PostMessageW(cur, WM_CLOSE, 0, 0)) (void)SendNotifyMessageW(cur, WM_CLOSE, 0, 0);
        return;
    }
    discardTargetResources();
    appearanceSub_.Reset();
    const HWND h = hwnd_.exchange(nullptr, std::memory_order_acq_rel);
    if (h && IsWindow(h)) {
        ShowWindow(h, SW_HIDE);
        DestroyWindow(h);
    }
}

void SpotlightOverlay::startClockIfNeeded() noexcept {
    try {
        if (!clock_) clock_ = std::make_unique<coop::platform_win::VSyncClock>(&SpotlightOverlay::onVsyncTick, this);
        clock_->request();
    } catch (...) {
        dismiss();
    }
}

void SpotlightOverlay::stopClock() noexcept {
    if (clock_) clock_->cancel();
    clock_.reset();
    tickPosted_.store(false, std::memory_order_release);
}

void SpotlightOverlay::onVsyncTick(void* ctx) noexcept {
    auto* self = static_cast<SpotlightOverlay*>(ctx);
    const HWND h = self ? self->hwnd_.load(std::memory_order_acquire) : nullptr;
    if (!h || !IsWindow(h)) return;
    if (!self->tickPosted_.exchange(true, std::memory_order_acq_rel)) {
        if (!PostMessageW(h, kMsgTick, 0, 0)) {
            self->tickPosted_.store(false, std::memory_order_release);
        }
    }
}

bool SpotlightOverlay::trigger(POINT cursorPx) {
    if (shouldBypassFullscreen()) return false;
    const uint64_t now = GetTickCount64();
    zoom_.stop();
    {
        std::lock_guard lock(mutex_);
        engine_.activate(cursorPx, now);
        lastTickMs_ = now;
    }
    if (!ensureWindow() || !ensureFactories()) {
        dismiss();
        return false;
    }
    const auto settings = getSettings();
    if (settings.mode != SpotlightMode::Spotlight &&
        !zoom_.start(cursorPx, settings, hwnd_.load(), kMsgZoomFailure)) {
        dismiss();
        return false;
    }
    startClockIfNeeded();
    return true;
}

void SpotlightOverlay::dismiss() noexcept {
    const HWND h = hwnd_.load(std::memory_order_acquire);
    const DWORD ownerTid = (h && IsWindow(h)) ? GetWindowThreadProcessId(h, nullptr) : 0;
    if (ownerTid != 0 && ownerTid != GetCurrentThreadId()) {
        {
            std::lock_guard lock(mutex_);
            engine_.reset();
        }
        zoom_.stop();
        ShowWindowAsync(h, SW_HIDE);
        if (!PostMessageW(h, WM_CLOSE, 0, 0)) (void)SendNotifyMessageW(h, WM_CLOSE, 0, 0);
        return;
    }
    if (h && IsWindow(h)) ShowWindow(h, SW_HIDE);
    stopClock();
    {
        std::lock_guard lock(mutex_);
        engine_.reset();
    }
    zoom_.stop();
    hideWindow();
}

void SpotlightOverlay::easeOut() noexcept {
    {
        std::lock_guard lock(mutex_);
        if (!engine_.isShowing()) return;
        engine_.dismiss(GetTickCount64());
    }
    zoom_.easeOut();
    startClockIfNeeded();
}

void SpotlightOverlay::onCursorMove(POINT cursorPx) {
    zoom_.wakeOnCursorMove();
    bool active = false;
    {
        std::lock_guard lock(mutex_);
        engine_.updateCursor(cursorPx, monitorScaleForPoint(cursorPx), GetTickCount64());
        active = engine_.isActive();
    }
    if (active) startClockIfNeeded();
}

void SpotlightOverlay::onMouseWheelZoom(int delta) {
    bool active = false;
    {
        std::lock_guard lock(mutex_);
        if (engine_.isZoomMode() && engine_.settings().zoomWheelAdjust) {
            engine_.adjustZoomByWheel(delta);
            zoom_.configure(engine_.settings());
            active = engine_.isActive();
        }
    }
    if (active) startClockIfNeeded();
}

void SpotlightOverlay::onClickRipple(int button, POINT cursorPx) {
    bool active = false;
    {
        std::lock_guard lock(mutex_);
        engine_.pushClickRipple(button, cursorPx, GetTickCount64());
        active = engine_.isActive();
    }
    if (active) startClockIfNeeded();
}

bool SpotlightOverlay::shouldBypassFullscreen() const noexcept {
    {
        std::lock_guard lock(mutex_);
        if (!engine_.autoBypassFullscreen()) return false;
    }
    return fullscreenForeground();
}

void SpotlightOverlay::tickAndRender() noexcept {
    if (isShowing() && shouldBypassFullscreen()) easeOut();
    const uint64_t now = GetTickCount64();
    bool active = false, animate = false;
    POINT target{};
    std::function<void()> onDismissed;
    {
        std::lock_guard lock(mutex_);
        const float dt = (lastTickMs_ && now >= lastTickMs_) ? static_cast<float>(now - lastTickMs_) / 1000.0f : 0.016f;
        lastTickMs_ = now;
        active = engine_.step(dt, now);
        animate = engine_.needsFrame();
        target = engine_.targetPos();
        if (!engine_.isShowing()) zoom_.easeOut();
        if (!active) onDismissed = onDismissed_;
    }
    if (!active) {
        // The overlay fade is shorter than the spring tail. Let the worker reach
        // identity before releasing the clock, without blocking the UI thread.
        if (zoom_.ready() && clock_) {
            if (const auto window = hwnd_.load()) ShowWindow(window, SW_HIDE);
            clock_->request();
            return;
        }
        stopClock();
        zoom_.stop();
        hideWindow();
        if (onDismissed) {
            try { onDismissed(); } catch (...) {}
        }
        return;
    }
    const auto view = zoom_.ready() ? zoom_.view() : FullscreenZoom::View{monitorRectForPoint(target)};
    if (!renderFrame(view)) {
        dismiss();
        std::function<void()> cb;
        {
            std::lock_guard lock(mutex_);
            cb = onDismissed_;
        }
        if (cb) {
            try { cb(); } catch (...) {}
        }
    } else if (animate && clock_) {
        clock_->request();
    }
}

bool SpotlightOverlay::renderFrame(const FullscreenZoom::View& view) noexcept {
    const RECT& bounds = view.monitor;
    const HWND hWnd = hwnd_.load(std::memory_order_acquire);
    if (!hWnd || !IsWindow(hWnd) || !ensureFactories()) return false;
    const int w = (std::max)(1, static_cast<int>(bounds.right - bounds.left));
    const int h = (std::max)(1, static_cast<int>(bounds.bottom - bounds.top));
    const float dpiScale = monitorScaleForPoint({bounds.left, bounds.top});

    SpotlightSettings s;
    std::vector<ClickRipple> ripples;
    float alpha = 0.0f, zoom = 1.0f, pulse = 1.0f;
    POINT target{};
    bool zoomMode = false;
    coop::ui_d2d::ThemeAccent acc;
    coop::ui_d2d::ThemeMode md;
    {
        std::lock_guard lock(mutex_);
        s = engine_.settings();
        ripples = engine_.ripples();
        alpha = engine_.currentAlpha();
        zoom = view.scale;
        pulse = engine_.scalePulse();
        target = engine_.targetPos();
        zoomMode = engine_.isZoomMode();
        acc = accent_;
        md = mode_;
    }

    const auto& theme = coop::ui_d2d::GetThemeTokens(acc, md, querySystemDark());
    GdiDcGuard screen(nullptr);
    const HDC mem = surface_.ensure(screen.dc, w, h);
    if (!mem) return false;

    if (!dcTarget_) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f * dpiScale, 96.0f * dpiScale);
        if (FAILED(d2dFactory_->CreateDCRenderTarget(&props, dcTarget_.GetAddressOf()))) return false;
    }
    dcTarget_->SetDpi(96.0f * dpiScale, 96.0f * dpiScale);
    RECT bindRc{0, 0, w, h};
    if (FAILED(dcTarget_->BindDC(mem, &bindRc))) { discardTargetResources(); return false; }

    const float surfW = static_cast<float>(w) / dpiScale;
    const float surfH = static_cast<float>(h) / dpiScale;
    const float cx = static_cast<float>(target.x - bounds.left) / dpiScale;
    const float cy = static_cast<float>(target.y - bounds.top) / dpiScale;
    const D2D1_COLOR_F accentCol = parseColorHex(s.spotlightColor, 0.90f * alpha, theme.colors.accent);

    dcTarget_->BeginDraw();
    if (!zoomMode) {
        const float radius = (static_cast<float>(s.spotlightSize) * 0.5f) * pulse;
        Microsoft::WRL::ComPtr<ID2D1DeviceContext> dc1;
        if (SUCCEEDED(dcTarget_.As(&dc1)) && dc1) {
            dc1->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.56f * alpha));
            Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> hole;
            dc1->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0), hole.GetAddressOf());
            if (hole && radius > 0.5f) {
                dc1->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
                dc1->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), hole.Get());
                dc1->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
            }
        } else {
            dcTarget_->Clear(D2D1::ColorF(0, 0, 0, 0));
            Microsoft::WRL::ComPtr<ID2D1RectangleGeometry> outer;
            Microsoft::WRL::ComPtr<ID2D1EllipseGeometry> holeGeo;
            Microsoft::WRL::ComPtr<ID2D1PathGeometry> masked;
            Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
            Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> dimBrush;
            dcTarget_->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.56f * alpha), dimBrush.GetAddressOf());
            if (dimBrush &&
                SUCCEEDED(d2dFactory_->CreateRectangleGeometry(D2D1::RectF(0, 0, surfW, surfH), outer.GetAddressOf())) &&
                SUCCEEDED(d2dFactory_->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), holeGeo.GetAddressOf())) &&
                SUCCEEDED(d2dFactory_->CreatePathGeometry(masked.GetAddressOf())) &&
                SUCCEEDED(masked->Open(sink.GetAddressOf()))) {
                (void)outer->CombineWithGeometry(holeGeo.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get());
                (void)sink->Close();
                dcTarget_->FillGeometry(masked.Get(), dimBrush.Get());
            }
        }
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> ring;
        dcTarget_->CreateSolidColorBrush(accentCol, ring.GetAddressOf());
        if (ring) drawSafeCircleStroke(dcTarget_.Get(), cx, cy, radius + 1.5f, ring.Get(), 2.2f, surfW, surfH);
    } else {
        dcTarget_->Clear(D2D1::ColorF(0, 0, 0, 0));
        if (s.mode == SpotlightMode::CinemaZoomRing) {
            Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> ring;
            dcTarget_->CreateSolidColorBrush(accentCol, ring.GetAddressOf());
            if (ring) drawSafeCircleStroke(dcTarget_.Get(), cx, cy, 22.f / zoom, ring.Get(),
                                            2.2f / zoom, surfW, surfH);
        }
        wchar_t buf[32]{};
        swprintf_s(buf, L"%.1f×", zoom);
        const auto& mat = coop::ui_d2d::GetAcrylicMaterial(theme);
        const bool win10 = coop::ui_d2d::DetectDefaultBackdropTier() != coop::ui_d2d::WindowsBackdropTier::Win11DwmAcrylic;
        coop::ui_d2d::PillContent content{coop::ui_d2d::IconId::ToolSpotlight, buf, L"Esc"};
        coop::ui_d2d::PillStyle style{};
        style.dpiScale = dpiScale;
        style.minHeightDip = 30.0f;
        coop::ui_d2d::PillMetrics pm{};
        if (SUCCEEDED(coop::ui_d2d::MeasureDynamicPill(dwriteFactory_.Get(), content, style, theme, &pm))) {
            // Work in the visible source rectangle, compensating for the
            // desktop transform so the badge retains its apparent DIP size.
            const float vx = static_cast<float>(view.origin.x - bounds.left) / dpiScale;
            const float vy = static_cast<float>(view.origin.y - bounds.top) / dpiScale;
            const float fit = (std::min)({1.f, surfW / (pm.widthDip + 32.f), surfH / (pm.heightDip + 32.f)});
            const float inv = fit / zoom;
            const float px = vx + surfW / zoom - (pm.widthDip + 16.f) * inv;
            const float py = vy + 16.f * inv;
            dcTarget_->SetTransform(D2D1::Matrix3x2F::Scale(inv, inv, D2D1::Point2F(px, py)));
            const D2D1_RECT_F badgeRc = D2D1::RectF(px, py, px + pm.widthDip, py + pm.heightDip);
            (void)coop::ui_d2d::DrawAcrylicPanel(dcTarget_.Get(), badgeRc, mat, mat.cornerRadiusDip, &noiseBrush_, true, win10);
            (void)coop::ui_d2d::DrawDynamicPill(
                dcTarget_.Get(), dwriteFactory_.Get(), &iconCache_, content, pm, style, theme,
                D2D1::Point2F(px, py), coop::ui_d2d::PillVisualState::Normal);
            dcTarget_->SetTransform(D2D1::Matrix3x2F::Identity());
        }
    }

    const auto now = GetTickCount64();
    for (const auto& ripple : ripples) {
        const uint64_t elapsed = now >= ripple.startMs ? (now - ripple.startMs) : 0;
        const float age = std::clamp(static_cast<float>(elapsed) / ripple.durationMs, 0.0f, 1.0f);
        const float radius = 5.0f + (ripple.maxRadius - 5.0f) * age;
        const auto color = parseColorHex(ripple.color, (1.0f - age) * alpha, theme.colors.accent);
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
        if (SUCCEEDED(dcTarget_->CreateSolidColorBrush(color, brush.GetAddressOf())))
            drawSafeCircleStroke(dcTarget_.Get(), static_cast<float>(ripple.pt.x - bounds.left) / dpiScale,
                static_cast<float>(ripple.pt.y - bounds.top) / dpiScale, radius, brush.Get(), 2.5f, surfW, surfH);
    }
    const HRESULT endHr = dcTarget_->EndDraw();
    if (endHr == D2DERR_RECREATE_TARGET) { discardTargetResources(); return false; }
    if (FAILED(endHr)) return false;
    POINT dst{bounds.left, bounds.top};
    SIZE sz{w, h};
    POINT src{0, 0};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    if (!UpdateLayeredWindow(hWnd, screen.dc, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA)) {
        return false;
    }
    ShowWindow(hWnd, SW_SHOWNOACTIVATE);
    return true;
}

LRESULT CALLBACK SpotlightOverlay::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        auto* createdSelf = static_cast<SpotlightOverlay*>(cs ? cs->lpCreateParams : nullptr);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(createdSelf));
        if (createdSelf) createdSelf->hwnd_.store(hwnd, std::memory_order_release);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    auto* self = reinterpret_cast<SpotlightOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        self->appearanceSub_.Reset();
        HWND expected = hwnd;
        if (self->hwnd_.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel)) {
            self->dismiss();
            std::function<void()> cb;
            {
                std::lock_guard lock(self->mutex_);
                cb = self->onDismissed_;
            }
            if (cb) {
                try { cb(); } catch (...) {}
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (self && ((msg == kMsgZoomFailure && !self->zoom_.ready()) ||
                 (msg == WM_ENDSESSION && wp) || msg == WM_CLOSE)) {
        self->dismiss();
        std::function<void()> cb;
        {
            std::lock_guard lock(self->mutex_);
            cb = self->onDismissed_;
        }
        if (cb) {
            try { cb(); } catch (...) {}
        }
        return 0;
    }
    if (self && msg == FullscreenZoom::viewportChanged) {
        if (self->zoom_.ready() && self->clock_) self->clock_->request();
        return 0;
    }
    if (self && msg == kMsgTick) {
        self->tickPosted_.store(false, std::memory_order_release);
        self->tickAndRender();
        return 0;
    }
    if (self && msg == kMsgAppearance) {
        const auto app = coop::ui_d2d::CurrentAppearance();
        {
            std::lock_guard lock(self->mutex_);
            self->accent_ = app.accent;
            self->mode_ = app.mode;
            self->hasExplicitTheme_ = false;
        }
        if (self->isShowing()) self->tickAndRender();
        return 0;
    }
    if (self && msg == WM_DPICHANGED) {
        if (self->isShowing()) self->startClockIfNeeded();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace coop::present_assist::detail

// Purpose: PPT-fullscreen-safe D2D Keycast overlay with 4 themes, SVG icons & nowrap pills
// Entry: KeycastOverlay
// Layer: L4 present_assist (private)
// Thread: UI thread owns HWND/D2D; VSyncClock drives frames only while rows exist
// Ownership: ComPtr for D2D/DWrite; RAII GDI guards; zero bare Release() or WM_TIMER
// License: GPL-3.0
#include "keycast_overlay.h"
#include <d2d1_3.h>
#include <dxgi1_3.h>
#include <algorithm>
#include <cmath>
#include <sstream>

namespace coop::present_assist::detail {
namespace {
constexpr const wchar_t* kKeycastClass = L"CoopTools.KeycastOverlay";

struct GdiDcGuard {
    HWND w{nullptr}; HDC dc{nullptr};
    explicit GdiDcGuard(HWND hwnd) noexcept : w(hwnd), dc(GetDC(hwnd)) {}
    ~GdiDcGuard() { if (dc) ReleaseDC(w, dc); }
};
} // namespace

KeycastOverlay::~KeycastOverlay() {
    const HWND h = hwnd_.load(std::memory_order_acquire);
    const DWORD ownerTid = (h && IsWindow(h)) ? GetWindowThreadProcessId(h, nullptr) : 0;
    if (ownerTid != 0 && ownerTid != GetCurrentThreadId()) {
        (void)SendMessageW(h, kMsgDismiss, 0, 0);
    } else {
        dismiss();
    }
    releaseDeviceResources();
}

void KeycastOverlay::setTheme(coop::ui_d2d::ThemeAccent accent, coop::ui_d2d::ThemeMode mode) noexcept {
    {
        std::lock_guard lock(mutex_);
        accent_ = accent;
        mode_ = mode;
        hasExplicitTheme_ = true;
    }
    if (hasVisibleContent() && !renderFrame()) dismiss();
}

void KeycastOverlay::setSettings(const KeycastSettings& s) {
    bool disabled = false;
    {
        std::lock_guard lock(mutex_);
        if (engine_.settings().filterMode != s.filterMode) ++generation_;
        engine_.setSettings(s);
        disabled = !engine_.settings().enabled;
    }
    if (disabled) dismiss();
    else if (hasVisibleContent()) {
        if (!renderFrame()) dismiss();
        else startClockIfNeeded();
    }
}

KeycastSettings KeycastOverlay::getSettings() const {
    std::lock_guard lock(mutex_);
    return engine_.settings();
}

bool KeycastOverlay::hasVisibleContent() const noexcept {
    std::lock_guard lock(mutex_);
    return engine_.hasVisibleContent();
}

bool KeycastOverlay::isActiveInPowerPoint() noexcept {
    HWND fg = GetForegroundWindow();
    if (!fg || !IsWindow(fg)) return false;
    wchar_t cls[64]{};
    GetClassNameW(fg, cls, static_cast<int>(std::size(cls)));
    return KeycastEngine::isPowerPointSlideshowClass(cls);
}

void KeycastOverlay::setPrivacyPaused(bool paused) noexcept {
    {
        std::lock_guard lock(mutex_);
        engine_.setPrivacyPaused(paused);
    }
    if (paused) dismiss();
}

void KeycastOverlay::pushCombo(std::string_view combo) {
    const uint64_t now = GetTickCount64();
    const uint64_t epoch = generation_.load(std::memory_order_acquire);
    bool privacyCheck = true;
    {
        std::lock_guard lock(mutex_);
        const auto s = engine_.settings();
        if (!s.enabled) return;
        privacyCheck = s.privacyPauseOnPassword;
    }
    const bool pwd = privacyCheck && KeycastEngine::isFocusedControlPasswordBox(GetForegroundWindow());
    if (epoch != generation_.load(std::memory_order_acquire)) return;
    if (pwd) { ++privacyEpoch_; dismiss(); return; }
    if (privacyCheck) privacyCheckMs_.store(now, std::memory_order_release);
    bool pushed = false;
    {
        std::lock_guard lock(mutex_);
        pushed = engine_.pushCombo(combo, now, pwd);
        if (pushed && lastTickMs_ == 0) lastTickMs_ = now;
    }
    if (!pushed) return;
    if (!ensureWindow() || !ensureFactories() ||
        epoch != generation_.load(std::memory_order_acquire) || !hasVisibleContent() ||
        !renderFrame() || epoch != generation_.load(std::memory_order_acquire) || !hasVisibleContent()) {
        if (epoch == generation_.load(std::memory_order_acquire) || hwnd_.load(std::memory_order_acquire)) {
            dismiss();
        }
        return;
    }
    startClockIfNeeded();
}

void KeycastOverlay::pushKeyEvent(const KeyEventInfo& info, HWND expectedFocus, uint64_t expectedUiaEpoch) {
    const uint64_t now = GetTickCount64();
    const uint64_t epoch = generation_.load(std::memory_order_acquire);
    bool privacyCheck = true;
    {
        std::lock_guard lock(mutex_);
        const auto s = engine_.settings();
        privacyCheck = s.privacyPauseOnPassword;
        if (!info.isPasswordFieldFocused && !engine_.hasVisibleContent() &&
            !KeycastEngine::shouldDisplayKey(info, s)) {
            return;
        }
    }
    KeyEventInfo copy = info;
    if (!copy.isPasswordFieldFocused && privacyCheck) {
        uint64_t probedEpoch = 0;
        copy.isPasswordFieldFocused = KeycastEngine::isFocusedControlPasswordBox(
            GetForegroundWindow(), &probedEpoch);
        if (info.singleModifierRelease) {
            GUITHREADINFO current{sizeof(current)};
            const HWND fg = GetForegroundWindow();
            const DWORD tid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
            if (!tid || !GetGUIThreadInfo(tid, &current) ||
                (current.hwndFocus ? current.hwndFocus : fg) != expectedFocus ||
                KeycastEngine::currentFocusEpoch() != expectedUiaEpoch)
                copy.isPasswordFieldFocused = true;
        }
        if (!copy.isPasswordFieldFocused && expectedUiaEpoch != 0 && expectedFocus &&
            !KeycastEngine::isNativeLeafFocusWindow(expectedFocus) && probedEpoch != expectedUiaEpoch) {
            copy.isPasswordFieldFocused = true;
        }
    }
    if (epoch != generation_.load(std::memory_order_acquire)) return;
    if (copy.isPasswordFieldFocused) { ++privacyEpoch_; dismiss(); return; }
    if (privacyCheck) privacyCheckMs_.store(now, std::memory_order_release);
    bool pushed = false;
    {
        std::lock_guard lock(mutex_);
        pushed = engine_.pushKeyEvent(copy, now);
        if (pushed && lastTickMs_ == 0) lastTickMs_ = now;
    }
    if (!pushed) return;
    if (!ensureWindow() || !ensureFactories() ||
        epoch != generation_.load(std::memory_order_acquire) || !hasVisibleContent() ||
        !renderFrame() || epoch != generation_.load(std::memory_order_acquire) || !hasVisibleContent()) {
        if (epoch == generation_.load(std::memory_order_acquire) || hwnd_.load(std::memory_order_acquire)) {
            dismiss();
        }
        return;
    }
    startClockIfNeeded();
}

void KeycastOverlay::dismiss() noexcept {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    privacyCheckMs_.store(0, std::memory_order_release);
    const HWND h = hwnd_.load(std::memory_order_acquire);
    const DWORD ownerTid = (h && IsWindow(h)) ? GetWindowThreadProcessId(h, nullptr) : 0;
    if (ownerTid != 0 && ownerTid != GetCurrentThreadId()) {
        {
            std::lock_guard lock(mutex_);
            engine_.clear();
            lastTickMs_ = 0;
        }
        ShowWindowAsync(h, SW_HIDE);
        if (!PostMessageW(h, kMsgDismiss, 0, 0)) (void)SendNotifyMessageW(h, kMsgDismiss, 0, 0);
        return;
    }
    if (h && IsWindow(h)) ShowWindow(h, SW_HIDE);
    stopClock();
    {
        std::lock_guard lock(mutex_);
        engine_.clear();
        lastTickMs_ = 0;
    }
    hideWindow();
}

void KeycastOverlay::discardTargetResources() noexcept {
    noiseBrush_.Reset();
    fadeLayer_.Reset();
    dcTarget_.Reset();
    surface_.reset();
}

void KeycastOverlay::trimDevice() noexcept {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID2D1DeviceContext> context;
    ComPtr<ID2D1Device> device;
    ComPtr<ID2D1Device2> device2;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIDevice3> trim;
    if (dcTarget_ && SUCCEEDED(dcTarget_.As(&context))) {
        context->GetDevice(&device);
        if (device && SUCCEEDED(device.As(&device2)) && SUCCEEDED(device2->GetDxgiDevice(&dxgi)) &&
            dxgi && SUCCEEDED(dxgi.As(&trim))) trim->Trim();
    }
    // A software DC render target has no DXGI device to trim.
    discardTargetResources();
}

void KeycastOverlay::releaseDeviceResources() noexcept {
    discardTargetResources();
    iconCache_.Reset();
    dwriteFactory_.Reset();
    d2dFactory_.Reset();
}

bool KeycastOverlay::ensureFactories() noexcept {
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

bool KeycastOverlay::ensureWindow() noexcept {
    const HWND existing = hwnd_.load(std::memory_order_acquire);
    if (existing && IsWindow(existing)) return true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    if (!GetClassInfoExW(inst, kKeycastClass, &wc)) {
        wc.lpfnWndProc = &KeycastOverlay::wndProc;
        wc.hInstance = inst;
        wc.lpszClassName = kKeycastClass;
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    }
    // Always use non-activating click-through topmost style so PowerPoint slide shows never lose focus.
    HWND created = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kKeycastClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, this);
    if (!created || hwnd_.load(std::memory_order_acquire) != created) {
        if (created && IsWindow(created)) DestroyWindow(created);
        return false;
    }
    (void)SetWindowDisplayAffinity(created, WDA_NONE);
    if (!hasExplicitTheme_) {
        const auto app = coop::ui_d2d::CurrentAppearance();
        std::lock_guard lock(mutex_);
        accent_ = app.accent;
        mode_ = app.mode;
    }
    appearanceSub_ = coop::ui_d2d::SubscribeAppearanceWindow(created, kMsgAppearance);
    return hwnd_.load(std::memory_order_acquire) == created && IsWindow(created);
}

void KeycastOverlay::hideWindow() noexcept {
    const HWND cur = hwnd_.load(std::memory_order_acquire);
    const DWORD ownerTid = (cur && IsWindow(cur)) ? GetWindowThreadProcessId(cur, nullptr) : 0;
    if (ownerTid != 0 && ownerTid != GetCurrentThreadId()) {
        ShowWindowAsync(cur, SW_HIDE);
        if (!PostMessageW(cur, kMsgDismiss, 0, 0)) (void)SendNotifyMessageW(cur, kMsgDismiss, 0, 0);
        return;
    }
    trimDevice();
    appearanceSub_.Reset();
    uiThreadId_.store(0, std::memory_order_release);
    const HWND h = hwnd_.exchange(nullptr, std::memory_order_acq_rel);
    if (h && IsWindow(h)) {
        ShowWindow(h, SW_HIDE);
        DestroyWindow(h);
    }
}

void KeycastOverlay::startClockIfNeeded() noexcept {
    try {
        if (!clock_) clock_ = std::make_unique<coop::platform_win::VSyncClock>(&KeycastOverlay::onVsyncTick, this);
        clock_->request();
    } catch (...) {
        dismiss();
    }
}

void KeycastOverlay::stopClock() noexcept {
    if (clock_) clock_->cancel();
    clock_.reset();
    tickPosted_.store(false, std::memory_order_release);
}

void KeycastOverlay::onVsyncTick(void* ctx) noexcept {
    auto* self = static_cast<KeycastOverlay*>(ctx);
    const HWND h = self ? self->hwnd_.load(std::memory_order_acquire) : nullptr;
    if (!h || !IsWindow(h)) return;
    if (!self->tickPosted_.exchange(true, std::memory_order_acq_rel)) {
        if (!PostMessageW(h, kMsgTick, 0, 0)) {
            self->tickPosted_.store(false, std::memory_order_release);
        }
    }
}

void KeycastOverlay::tickAndRender() noexcept {
    const uint64_t now = GetTickCount64();
    const uint64_t epoch = generation_.load(std::memory_order_acquire);
    if (now - privacyCheckMs_.load(std::memory_order_acquire) >= 125) {
        privacyCheckMs_.store(now, std::memory_order_release);
        bool privacyCheck = true;
        {
            std::lock_guard lock(mutex_);
            privacyCheck = engine_.settings().privacyPauseOnPassword;
        }
        const bool secret =
            privacyCheck && KeycastEngine::isFocusedControlPasswordBox(GetForegroundWindow(), nullptr, true);
        if (epoch != generation_.load(std::memory_order_acquire)) return;
        if (secret) { ++privacyEpoch_; dismiss(); return; }
    }
    bool active = false;
    {
        std::lock_guard lock(mutex_);
        const float dt = (lastTickMs_ && now >= lastTickMs_) ? static_cast<float>(now - lastTickMs_) / 1000.0f : 0.016f;
        lastTickMs_ = now;
        active = engine_.step(dt, now);
    }
    if (!active) {
        dismiss();
        return;
    }
    if (!renderFrame()) {
        dismiss();
        return;
    }
    if (epoch == generation_.load(std::memory_order_acquire) && hasVisibleContent() && clock_) {
        clock_->request();
    }
}

LRESULT CALLBACK KeycastOverlay::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        auto* createdSelf = static_cast<KeycastOverlay*>(cs ? cs->lpCreateParams : nullptr);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(createdSelf));
        if (createdSelf) {
            createdSelf->uiThreadId_.store(GetCurrentThreadId(), std::memory_order_release);
            createdSelf->hwnd_.store(hwnd, std::memory_order_release);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    auto* self = reinterpret_cast<KeycastOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        self->appearanceSub_.Reset();
        HWND expected = hwnd;
        if (self->hwnd_.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel)) {
            self->uiThreadId_.store(0, std::memory_order_release);
            self->generation_.fetch_add(1, std::memory_order_acq_rel);
            self->stopClock();
            self->trimDevice();
            {
                std::lock_guard lock(self->mutex_);
                self->engine_.clear();
                self->lastTickMs_ = 0;
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (self && (msg == WM_CLOSE || msg == kMsgDismiss || (msg == WM_ENDSESSION && wp))) {
        self->dismiss();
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
        if (self->hasVisibleContent() && !self->renderFrame()) self->dismiss();
        return 0;
    }
    if (self && msg == WM_DPICHANGED) {
        // UpdateLayeredWindow can synchronously notify us during a move.
        // Rebind the cached surface after the current presentation returns.
        if (self->hasVisibleContent()) self->startClockIfNeeded();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool KeycastOverlay::renderFrame() noexcept try {
    const HWND hWnd = hwnd_.load(std::memory_order_acquire);
    if (!hWnd || !IsWindow(hWnd) || !ensureFactories()) return false;
    std::vector<KeycastRow> rows;
    KeycastSettings s;
    coop::ui_d2d::ThemeAccent acc;
    coop::ui_d2d::ThemeMode md;
    {
        std::lock_guard lock(mutex_);
        rows = engine_.rows();
        s = engine_.settings();
        acc = accent_;
        md = mode_;
    }
    if (rows.empty()) { hideWindow(); return false; }

    const auto monitors = coop::ui_d2d::HudAvoidanceEngine::EnumerateSystemMonitors();
    coop::ui_d2d::RectF anchor{};
    if (HWND fg = GetForegroundWindow(); fg && IsWindow(fg)) {
        RECT fgRc{};
        if (GetWindowRect(fg, &fgRc)) {
            anchor = {static_cast<float>(fgRc.left), static_cast<float>(fgRc.top),
                      static_cast<float>(fgRc.right), static_cast<float>(fgRc.bottom)};
        }
    }
    if (anchor.Width() <= 0.0f) {
        POINT pt{}; GetCursorPos(&pt);
        anchor = {static_cast<float>(pt.x), static_cast<float>(pt.y),
                  static_cast<float>(pt.x + 1), static_cast<float>(pt.y + 1)};
    }
    std::vector<coop::ui_d2d::RectF> obstacles;
    std::optional<coop::ui_d2d::RectF> focusAnchor;
    coop::ui_d2d::HudAvoidanceEngine::QueryForegroundInputObstacles(obstacles, &focusAnchor);
    const auto* mon = coop::ui_d2d::HudAvoidanceEngine::SelectMonitorForAnchor(
        monitors, focusAnchor.value_or(anchor));
    float dpiScale = mon ? mon->ScaleX() : 1.0f;
    if (!mon) {
        if (const UINT dpi = GetDpiForWindow(hWnd); dpi > 0) dpiScale = static_cast<float>(dpi) / 96.0f;
    }
    const auto& theme = coop::ui_d2d::GetThemeTokens(acc, md, querySystemDark());
    auto mat = coop::ui_d2d::GetAcrylicMaterial(theme);
    mat.tint.a = mat.tintWin10Fallback.a = static_cast<float>(s.opacity) / 100.f;
    const bool win10 = coop::ui_d2d::DetectDefaultBackdropTier() != coop::ui_d2d::WindowsBackdropTier::Win11DwmAcrylic;

    // Measure every row dynamically with nowrap DirectWrite layout so long chords never clip/wrap.
    coop::ui_d2d::PillStyle style{};
    style.dpiScale = dpiScale;
    const float font = static_cast<float>(s.fontSize);
    style.minHeightDip = font * 1.6f + 16.f;
    style.labelFontSizeDip = font * 0.9f;
    style.keycapFontSizeDip = font;
    style.keycapPaddingVDip = (std::max)(3.f, font * 0.18f);
    style.keycapPaddingHDip = (std::max)(6.f, font * 0.36f);
    style.keycapGapDip = 4.f;
    style.paddingLeftDip = 12.0f;
    style.paddingRightDip = 14.0f;

    float maxRowW = 160.0f;
    float rowH = 42.0f;
    const float rowGap = 6.0f;
    std::vector<coop::ui_d2d::PillMetrics> metrics;
    std::vector<coop::ui_d2d::PillContent> contents;
    std::vector<std::wstring> labels;
    std::vector<std::wstring> chords;
    labels.reserve(rows.size());
    chords.reserve(rows.size());
    contents.reserve(rows.size());
    metrics.reserve(rows.size());
    for (const auto& r : rows) {
        if (r.items.empty()) return false;
        const auto& item = r.items.back();
        std::wstring lbl = item.repeatCount > 1 ? (L"×" + std::to_wstring(item.repeatCount)) : L"";
        std::wstring ch = utf8ToWide(item.rawKey);
        // Measure an equal-width monospaced placeholder so the chord splitter
        // treats the keypad plus as part of one cap. Drawing uses cap.text.
        const bool numPlus = !item.tokens.empty() && item.tokens.back() == "Num+" && ch.ends_with(L"Num+");
        if (numPlus) ch.back() = L'0';
        labels.push_back(std::move(lbl));
        chords.push_back(std::move(ch));
        contents.push_back({coop::ui_d2d::IconId::ToolKeycast, labels.back(), chords.back()});
        coop::ui_d2d::PillMetrics pm{};
        if (FAILED(coop::ui_d2d::MeasureDynamicPill(dwriteFactory_.Get(), contents.back(), style, theme, &pm)))
            return false;
        if (numPlus && !pm.keycaps.empty()) pm.keycaps.back().text = L"Num+";
        maxRowW = (std::max)(maxRowW, pm.widthDip);
        rowH = (std::max)(rowH, pm.heightDip);
        metrics.push_back(std::move(pm));
    }

    const float totalDipW = maxRowW + 16.0f;
    const float totalDipH = static_cast<float>(metrics.size()) * (rowH + rowGap) - rowGap + 16.0f;
    coop::ui_d2d::RectF work{};
    if (mon) {
        work = mon->workAreaPx;
        if (work.Width() <= 0 || work.Height() <= 0) work = mon->boundsPx;
        if (work.Width() <= 0 || work.Height() <= 0) return false;
        dpiScale = (std::min)({dpiScale, work.Width() / totalDipW, work.Height() / totalDipH});
    }
    const int pxW = (std::max)(1, static_cast<int>(std::ceil(totalDipW * dpiScale)));
    const int pxH = (std::max)(1, static_cast<int>(std::ceil(totalDipH * dpiScale)));

    enum class Align { Left, Center, Right };
    auto align = s.position.ends_with("_right") ? Align::Right :
                 s.position.ends_with("_center") ? Align::Center : Align::Left;
    int posX = 40, posY = 40;
    if (mon) {
        const int roomX = (std::max)(0, static_cast<int>(work.Width()) - pxW);
        const int roomY = (std::max)(0, static_cast<int>(work.Height()) - pxH);
        const int mx = (std::min)(roomX / 2, static_cast<int>(24.f * dpiScale));
        const int my = (std::min)(roomY / 2, static_cast<int>(28.f * dpiScale));
        const bool top = s.position.starts_with("top_");
        float best = -1.f;
        for (auto side : {align, Align::Left, Align::Center, Align::Right}) {
            for (bool upper : {top, !top}) {
                const int x = static_cast<int>(work.left) + (side == Align::Left ? mx :
                              side == Align::Right ? roomX - mx : roomX / 2);
                const int y = static_cast<int>(work.top) + (upper ? my : roomY - my);
                const coop::ui_d2d::RectF box{static_cast<float>(x), static_cast<float>(y),
                    static_cast<float>(x + pxW), static_cast<float>(y + pxH)};
                float overlap = 0;
                for (const auto& obstacle : obstacles) overlap += box.OverlapArea(obstacle);
                if (best < 0 || overlap < best) {
                    best = overlap;
                    align = side;
                    posX = x;
                    posY = y;
                }
                if (best == 0) break;
            }
            if (best == 0) break;
        }
    }

    GdiDcGuard screen(nullptr);
    const HDC mem = surface_.ensure(screen.dc, pxW, pxH);
    if (!mem) return false;

    if (!dcTarget_) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f * dpiScale, 96.0f * dpiScale);
        if (FAILED(d2dFactory_->CreateDCRenderTarget(&props, dcTarget_.GetAddressOf()))) return false;
    }
    dcTarget_->SetDpi(96.0f * dpiScale, 96.0f * dpiScale);
    RECT bindRc{0, 0, pxW, pxH};
    if (FAILED(dcTarget_->BindDC(mem, &bindRc))) { discardTargetResources(); return false; }
    if (!fadeLayer_ && FAILED(dcTarget_->CreateLayer(nullptr, fadeLayer_.GetAddressOf()))) return false;

    dcTarget_->BeginDraw();
    dcTarget_->Clear(D2D1::ColorF(0, 0, 0, 0));
    for (size_t i = 0; i < metrics.size(); ++i) {
        const auto& row = rows[i];
        const float px = align == Align::Left ? 8.0f : align == Align::Right ?
            totalDipW - metrics[i].widthDip - 8.0f : (totalDipW - metrics[i].widthDip) * 0.5f;
        const float py = 8.0f + static_cast<float>(i) * (rowH + rowGap) + row.offsetY +
                         (rowH - metrics[i].heightDip) * 0.5f;
        const float opacity = std::clamp(row.opacity * row.items.back().opacity, 0.f, 1.f);
        if (opacity < 1.f) {
            auto params = D2D1::LayerParameters();
            params.opacity = opacity;
            dcTarget_->PushLayer(&params, fadeLayer_.Get());
        }
        const D2D1_RECT_F cardRc = D2D1::RectF(px, py, px + metrics[i].widthDip, py + metrics[i].heightDip);
        const auto panelHr = coop::ui_d2d::DrawAcrylicPanel(dcTarget_.Get(), cardRc, mat,
            mat.cornerRadiusDip, &noiseBrush_, true, win10);
        // Both single presses and repeated chords use the same measured monospaced keycaps.
        auto capTheme = theme;
        capTheme.colors.surface.a = 0.f;
        capTheme.colors.tile = theme.colors.surface;
        capTheme.colors.tile.a = 1.f;
        capTheme.colors.text2 = mat.keycapText;
        capTheme.radii.control = mat.cornerRadiusDip;
        const auto pillHr = coop::ui_d2d::DrawDynamicPill(dcTarget_.Get(), dwriteFactory_.Get(), &iconCache_,
            contents[i], metrics[i], style, capTheme, D2D1::Point2F(px, py), coop::ui_d2d::PillVisualState::Normal);
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> edge;
        if (SUCCEEDED(dcTarget_->CreateSolidColorBrush(mat.keycapBorder, &edge))) {
            for (const auto& key : metrics[i].keycaps) {
                const auto& box = key.boxRect;
                const float left = px + box.left + theme.radii.keycap;
                const float right = px + box.right - theme.radii.keycap;
                edge->SetColor(coop::ui_d2d::Rgba8(255,255,255,
                    theme.mode == coop::ui_d2d::ResolvedThemeMode::Dark ? .05f : .75f));
                dcTarget_->DrawLine({left,py+box.top+1},{right,py+box.top+1},edge.Get());
                edge->SetColor(mat.keycapBorder);
                dcTarget_->DrawLine({left,py+box.bottom-0.5f},{right,py+box.bottom-0.5f},edge.Get(),1.5f);
            }
        }
        if (opacity < 1.f) dcTarget_->PopLayer();
        if (FAILED(panelHr) || FAILED(pillHr)) {
            (void)dcTarget_->EndDraw();
            return false;
        }
    }
    const HRESULT endHr = dcTarget_->EndDraw();
    if (endHr == D2DERR_RECREATE_TARGET) { discardTargetResources(); return false; }
    if (FAILED(endHr)) return false;
    POINT dst{posX, posY};
    SIZE sz{pxW, pxH};
    POINT src{0, 0};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    if (!UpdateLayeredWindow(hWnd, screen.dc, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA)) {
        return false;
    }
    return SetWindowPos(hWnd, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW) != FALSE;
} catch (...) { return false; }

} // namespace coop::present_assist::detail

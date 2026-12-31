// Purpose: Theme, monitor placement and device loss handling
// Entry: Hud::message
// Layer: L4 dev_inspector
// Thread: UI thread
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#include "hud.h"
namespace coop::dev_inspector {
using namespace ui_d2d;
Status Hud::update(View s) {
    if (!s.starts_with("theme clay ") && !s.starts_with("theme blue "))
        return invalid;
    auto accent = s.starts_with("theme clay ") ? ThemeAccent::Clay : ThemeAccent::Blue;
    auto mode = s.substr(11);
    if (mode != "light" && mode != "dark" && mode != "system")
        return invalid;
    generation = CurrentAppearance().generation;
    theme = &GetThemeTokens(accent,
                            mode == "light"  ? ThemeMode::Light
                            : mode == "dark" ? ThemeMode::Dark
                                             : ThemeMode::System,
                            mode == "system" && QuerySystemDarkMode());
    if (hwnd) {
        if (surface.IsInitialized())
            (void)surface.UpdateTheme({theme->mode});
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    return ok;
}
bool Hud::init() {
    return write || SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                  reinterpret_cast<IUnknown **>(write.GetAddressOf())));
}
bool Hud::place(POINT p, int width, int height, LARGE_INTEGER *submitted) {
    const HMONITOR targetMonitor = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(targetMonitor, &info))
        return false;
    const RECT rect = info.rcWork;
    const bool first = !IsWindowVisible(hwnd);
    if (first && MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) != targetMonitor) {
        SetWindowPos(hwnd, nullptr, rect.left, rect.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (!hwnd)
            return false;
    }
    auto layout = [&](int dpi, int &x, int &y, int &w, int &h) {
        w = MulDiv(width, dpi, 96);
        h = MulDiv(height, dpi, 96);
        const int gap = MulDiv(20, dpi, 96);
        x = p.x + gap;
        y = p.y + gap;
        if (x + w > rect.right)
            x = p.x - w - gap;
        if (y + h > rect.bottom)
            y = p.y - h - gap;
        x = std::clamp<int>(x, rect.left, std::max<int>(rect.left, rect.right - w));
        y = std::clamp<int>(y, rect.top, std::max<int>(rect.top, rect.bottom - h));
    };
    int dpi = static_cast<int>(GetDpiForWindow(hwnd));
    int x{}, y{}, w{}, h{};
    layout(dpi, x, y, w, h);
    RECT old{};
    GetWindowRect(hwnd, &old);
    if (!first && x == old.left && y == old.top && w == old.right - x && h == old.bottom - y)
        return true;
    const bool sameSize = (old.right - old.left == w && old.bottom - old.top == h);
    if (!SetWindowPos(hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | (sameSize ? SWP_NOSIZE : 0u)))
        return false;
    const int afterDpi = static_cast<int>(GetDpiForWindow(hwnd));
    if (afterDpi != dpi) {
        layout(afterDpi, x, y, w, h);
        if (!SetWindowPos(hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE))
            return false;
    }
    if (first) {
        if (surface.IsInitialized() && surface.ActiveTier() == WindowsBackdropTier::Win11DwmAcrylic) {
            // An unpresented DirectComposition swap chain stays fully transparent until
            // its first Present+Commit. Exposing the HWND first avoids Win11 26300 DWM
            // dropping flip statistics on hidden-window presents.
            ValidateRect(hwnd, nullptr);
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            if (!paint(w, h, submitted))
                return false;
            ValidateRect(hwnd, nullptr);
        } else {
            // Present real content before exposing the window. The warmup path never calls place().
            if (!paint(w, h, submitted))
                return false;
            ValidateRect(hwnd, nullptr);
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        }
    }
    return IsWindowVisible(hwnd) != FALSE;
}
bool Hud::prepare(UINT width, UINT height) {
    if (!width || !height || !init())
        return false;
    if (surface.IsInitialized())
        return SUCCEEDED(surface.Resize(width, height));
    subscription = SubscribeAppearanceWindow(hwnd, appearanceChanged);
    return SUCCEEDED(surface.Initialize(hwnd, width, height, {theme->mode}));
}
bool Hud::warmSurface(int width, int height) {
    const auto state = CurrentAppearance();
    if (generation != state.generation) {
        generation = state.generation;
        theme = &GetThemeTokens(state.accent, state.resolvedMode);
        if (surface.IsInitialized())
            (void)surface.UpdateTheme({theme->mode});
    }
    if (!hwnd && !create(WS_EX_TOOLWINDOW | WS_EX_TOPMOST))
        return false;
    const auto dpi = static_cast<int>(GetDpiForWindow(hwnd));
    const int w = MulDiv(width, dpi, 96);
    const int h = MulDiv(height, dpi, 96);
    if (!IsWindowVisible(hwnd)) {
        RECT rc{};
        if (!GetWindowRect(hwnd, &rc) || rc.right - rc.left != w || rc.bottom - rc.top != h) {
            SetWindowPos(hwnd, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
        }
    }
    return prepare(static_cast<UINT>(w), static_cast<UINT>(h));
}
bool Hud::paint(UINT width, UINT height, LARGE_INTEGER *submitted, bool confirmVisible) {
    ID2D1RenderTarget *canvas{};
    if (!prepare(width, height) || FAILED(surface.BeginDraw(&canvas)))
        return false;
    const float dpi = static_cast<float>(GetDpiForWindow(hwnd));
    canvas->SetDpi(dpi, dpi);
    canvas->Clear(D2D1::ColorF(0u, 0.f));
    const auto size = canvas->GetSize();
    const auto bounds = D2D1::RectF(0, 0, size.width, size.height);
    const bool fallback = surface.ActiveTier() != WindowsBackdropTier::Win11DwmAcrylic;
    const auto &material = GetAcrylicMaterial(*theme);
    const auto hr = DrawAcrylicPanel(canvas, bounds, material, material.cornerRadiusDip, nullptr, false, fallback);
    if (SUCCEEDED(hr))
        draw(canvas);
    return finishPaint(hr, surface.EndDraw(nullptr, 255, confirmVisible), submitted);
}
bool Hud::paintWarmup(UINT width, UINT height) {
    ID2D1RenderTarget *canvas{};
    if (!prepare(width, height) || FAILED(surface.BeginDraw(&canvas)))
        return false;
    const float dpi = static_cast<float>(GetDpiForWindow(hwnd));
    canvas->SetDpi(dpi, dpi);
    canvas->Clear(D2D1::ColorF(0u, 0.f));
    const auto size = canvas->GetSize();
    const auto bounds = D2D1::RectF(0, 0, size.width, size.height);
    const bool fallback = surface.ActiveTier() != WindowsBackdropTier::Win11DwmAcrylic;
    const auto &material = GetAcrylicMaterial(*theme);
    const auto hr = DrawAcrylicPanel(canvas, bounds, material, material.cornerRadiusDip, nullptr, false, fallback);
    if (SUCCEEDED(hr))
        draw(canvas);
    return SUCCEEDED(surface.EndDrawWarmup()) && SUCCEEDED(hr);
}
LRESULT Hud::message(UINT msg, WPARAM w, LPARAM l) {
    if (msg == appearanceChanged) {
        generation = CurrentAppearance().generation;
        theme = &CurrentThemeTokens();
        if (surface.IsInitialized())
            (void)surface.UpdateTheme({theme->mode});
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    if (msg == WM_DESTROY) {
        subscription = {};
        surface.Reset();
        retry = false;
    }
    if (msg == WM_SIZE || msg == WM_DPICHANGED || msg == WM_DISPLAYCHANGE)
        InvalidateRect(hwnd, nullptr, FALSE);
    if (msg == WM_ERASEBKGND)
        return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        RECT rect{};
        GetClientRect(hwnd, &rect);
        bool painted = false;
        try {
            painted = paint(rect.right, rect.bottom);
        } catch (...) {}
        EndPaint(hwnd, &ps);
        if (!painted) {
            surface.Reset();
            if (retry) {
                toast("common.failed", ToastTone::Error);
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            } else
                InvalidateRect(hwnd, nullptr, FALSE);
        }
        retry = !painted;
        return 0;
    }
    return Window::message(msg, w, l);
}
} // namespace coop::dev_inspector

// Purpose: PPT-fullscreen-safe Direct2D Keycast overlay (4 themes, SVG icons, nowrap keycaps)
// Entry: KeycastOverlay
// Layer: L4 present_assist (private)
// Thread: UI thread owns HWND/D2D; VSyncClock ticks only while rows are visible
// Ownership: ComPtr for D2D/DWrite; zero bare Release()/CloseHandle() and zero WM_TIMER
// License: GPL-3.0
#pragma once
#include "keycast_core.h"
#include "overlay_surface.h"
#include "present_theme.h"
#include <coop/platform_win.h>
#include <coop/ui_d2d/Acrylic.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <algorithm>
#include <cmath>
#include <dwmapi.h>
#include <filesystem>
#include <functional>
#include <optional>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#pragma comment(lib, "windowsapp.lib")

namespace coop::present_assist::detail {

class KeycastOverlay {
public:
    KeycastOverlay() = default;
    ~KeycastOverlay();
    KeycastOverlay(const KeycastOverlay&) = delete;
    KeycastOverlay& operator=(const KeycastOverlay&) = delete;

    void setTheme(coop::ui_d2d::ThemeAccent accent, coop::ui_d2d::ThemeMode mode) noexcept;
    void setSettings(const KeycastSettings& s);
    KeycastSettings getSettings() const;

    bool preview(std::string_view combo);
    bool setRepositionMode(bool active);
    bool isRepositionMode() const noexcept { return reposition_; }
    std::function<void()> onRepositionEnd;
    bool forwardWheel(POINT pt, DWORD mouseData) const noexcept;
    void pushCombo(std::string_view combo);
    void pushKeyEvent(const KeyEventInfo& info, HWND expectedFocus = nullptr, uint64_t expectedUiaEpoch = 0);
    void setPrivacyPaused(bool paused) noexcept;
    void dismiss() noexcept;
    void releaseDeviceResources() noexcept;
    void trimDevice() noexcept;

    [[nodiscard]] bool hasVisibleContent() const noexcept;
    [[nodiscard]] uint64_t privacyEpoch() const noexcept { return privacyEpoch_.load(); }
    [[nodiscard]] bool isActiveInPowerPoint() noexcept;
    [[nodiscard]] coop::ui_d2d::ThemeAccent accent() const noexcept { return accent_; }
    [[nodiscard]] coop::ui_d2d::ThemeMode mode() const noexcept { return mode_; }

private:
    static constexpr UINT kMsgTick = WM_APP + 312;
    static constexpr UINT kMsgAppearance = WM_APP + 313;
    static constexpr UINT kMsgDismiss = WM_APP + 314;
    static void onVsyncTick(void* ctx) noexcept;
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept;

    bool ensureWindow() noexcept;
    bool ensureFactories() noexcept;
    void startClockIfNeeded() noexcept;
    void stopClock() noexcept;
    void tickAndRender() noexcept;
    bool renderFrame() noexcept;
    void discardTargetResources() noexcept;
    void hideWindow() noexcept;

    void endInteraction() noexcept;
    void persistPosition() noexcept;
    bool interact(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool reposition_{}, dragging_{}, moved_{}, showHint_{};
    int wheelDelta_{};
    POINT grab_{}, start_{}, pointer_{};
    std::optional<POINT> customMonitor_;
    POINT origin_{};
    RECT available_{};
    mutable std::mutex mutex_;
    KeycastEngine engine_;
    coop::ui_d2d::ThemeAccent accent_{coop::ui_d2d::ThemeAccent::Clay};
    coop::ui_d2d::ThemeMode mode_{coop::ui_d2d::ThemeMode::Light};
    bool hasExplicitTheme_{false};
    coop::ui_d2d::AppearanceSubscription appearanceSub_{};
    std::atomic<HWND> hwnd_{nullptr};
    std::atomic<DWORD> uiThreadId_{0};
    uint64_t lastTickMs_{0};
    std::atomic<uint64_t> generation_{0};
    std::atomic<uint64_t> privacyCheckMs_{0};
    std::atomic<uint64_t> privacyEpoch_{0};
    std::atomic<bool> tickPosted_{false};
    std::unique_ptr<coop::platform_win::VSyncClock> clock_;

    OverlaySurface surface_;
    Microsoft::WRL::ComPtr<ID2D1Layer> fadeLayer_;
    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> dcTarget_;
    coop::ui_d2d::SvgIconCache iconCache_;
    coop::ui_d2d::PaperNoiseBrush noiseBrush_;
};

} // namespace coop::present_assist::detail

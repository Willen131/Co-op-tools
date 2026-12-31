// Purpose: D2D Spotlight & 2.2x real-time interactive magnification overlay (zero WM_TIMER)
// Entry: SpotlightOverlay
// Layer: L4 present_assist (private)
// Thread: UI thread owns HWND/D2D; VSyncClock drives animation frames on demand only
// Ownership: ComPtr for D2D/DWrite; dynamic Magnification API loaded safely via unique_ptr
// License: GPL-3.0
#pragma once
#include "spotlight_core.h"
#include "fullscreen_zoom.h"
#include "overlay_surface.h"
#include <coop/platform_win.h>
#include <coop/ui_d2d/Acrylic.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>

namespace coop::present_assist::detail {

class SpotlightOverlay {
public:
    SpotlightOverlay() = default;
    ~SpotlightOverlay();
    SpotlightOverlay(const SpotlightOverlay&) = delete;
    SpotlightOverlay& operator=(const SpotlightOverlay&) = delete;

    void setTheme(coop::ui_d2d::ThemeAccent accent, coop::ui_d2d::ThemeMode mode) noexcept;
    void setSettings(const SpotlightSettings& s);
    void setOnDismissed(std::function<void()> cb);
    SpotlightSettings getSettings() const;

    bool trigger(POINT cursorPx);
    void dismiss() noexcept;
    void easeOut() noexcept;
    void onCursorMove(POINT cursorPx);
    void onMouseWheelZoom(int delta);
    void onClickRipple(int button, POINT cursorPx);
    void releaseDeviceResources() noexcept;

    [[nodiscard]] bool isShowing() const noexcept;
    [[nodiscard]] bool shouldBypassFullscreen() const noexcept;
    [[nodiscard]] float activeZoomFactor() const noexcept;
    [[nodiscard]] bool isMagApiAvailable() const noexcept { return zoom_.ready(); }
    [[nodiscard]] coop::ui_d2d::ThemeAccent accent() const noexcept { return accent_; }
    [[nodiscard]] coop::ui_d2d::ThemeMode mode() const noexcept { return mode_; }

private:
    static constexpr UINT kMsgTick = WM_APP + 311;
    static constexpr UINT kMsgAppearance = WM_APP + 314;
    static constexpr UINT kMsgZoomFailure = WM_APP + 315;
    static void onVsyncTick(void* ctx) noexcept;
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept;

    bool ensureWindow() noexcept;
    bool ensureFactories() noexcept;
    void startClockIfNeeded() noexcept;
    void stopClock() noexcept;
    void tickAndRender() noexcept;
    bool renderFrame(const FullscreenZoom::View& view) noexcept;
    void discardTargetResources() noexcept;
    void hideWindow() noexcept;

    mutable std::mutex mutex_;
    SpotlightEngine engine_;
    coop::ui_d2d::ThemeAccent accent_{coop::ui_d2d::ThemeAccent::Clay};
    coop::ui_d2d::ThemeMode mode_{coop::ui_d2d::ThemeMode::Light};
    bool hasExplicitTheme_{false};
    coop::ui_d2d::AppearanceSubscription appearanceSub_{};
    std::atomic<HWND> hwnd_{nullptr};
    FullscreenZoom zoom_;
    uint64_t lastTickMs_{0};
    std::atomic<bool> tickPosted_{false};
    std::unique_ptr<coop::platform_win::VSyncClock> clock_;
    std::function<void()> onDismissed_;

    OverlaySurface surface_;
    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> dcTarget_;
    coop::ui_d2d::SvgIconCache iconCache_;
    coop::ui_d2d::PaperNoiseBrush noiseBrush_;
};

} // namespace coop::present_assist::detail

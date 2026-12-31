// Purpose: Persistent exterior 4-strip hollow capture border overlay for Setup, Countdown and Recording
// Entry: CaptureBorderOverlay::sync, CaptureBorderOverlay::destroy
// Layer: L4 capture_studio
// Thread: UI thread only (Win32 HWND, D2D, DirectWrite)
// Ownership: Owns 4 exterior strip HWNDs and 1 exterior Setup size badge HWND; zero resting GDI handles
// License: GPL-3.0
#pragma once

#include <coop/ui_d2d/ThemeTokens.h>
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace coop::capture_studio {

enum class BorderStage : uint8_t { Hidden, Setup, Countdown, Recording, Paused };

class CaptureBorderOverlay {
public:
    CaptureBorderOverlay();
    ~CaptureBorderOverlay();
    CaptureBorderOverlay(const CaptureBorderOverlay&) = delete;
    CaptureBorderOverlay& operator=(const CaptureBorderOverlay&) = delete;

    void sync(BorderStage stage, RECT cropScreen, bool isFullscreen,
              const coop::ui_d2d::ThemeTokens& tokens,
              void* user = nullptr, void (*onSetupAdjusted)(void* user, RECT newCrop) = nullptr);
    void destroy() noexcept;
    bool visible() const noexcept;
    bool captureExcluded() const noexcept;
    size_t activeStripCount() const noexcept;
    bool intersectsCrop(RECT cropScreen) const noexcept; // For unit test verification (MUST be false!)

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace coop::capture_studio

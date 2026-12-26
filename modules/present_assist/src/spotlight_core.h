// Purpose: Spotlight & 2.2x interactive zoom state machine, shake detector and geometry math
// Entry: SpotlightEngine, SpotlightSettings
// Layer: L4 present_assist (private)
// Thread: Lock-safe core; pure geometry algorithms thread-safe
// Ownership: Value types only; zero timers or OS hooks inside core
// License: GPL-3.0
#pragma once
#include "present_theme.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace coop::present_assist::detail {

enum class SpotlightMode : uint8_t {
    Spotlight = 0,
    CinemaZoom = 1,
    CinemaZoomRing = 2,
};

enum class SpotlightAnimState : uint8_t {
    Idle = 0,
    FadeIn = 1,
    Holding = 2,
    FadeOut = 3,
};

struct SpotlightSettings {
    bool enabled{true};
    bool triggerDoubleCtrl{true};
    bool triggerShakeMouse{false};
    bool autoBypassFullscreen{true};
    SpotlightMode mode{SpotlightMode::CinemaZoomRing};
    float zoomLevel{2.2f}; // Upgraded H-01 default: 2.2x real-time interactive zoom
    bool zoomFollowCursor{true};
    bool zoomWheelAdjust{true};
    int spotlightSize{300};
    int animationDurationMs{280};
    int holdDurationMs{0};
    int shakeThreshold{4};
    int shakeMinDistanceDip{400};
    std::string spotlightColor{"auto"};
    std::string animStyle{"inward_gravity"};
    bool clickRippleEnabled{false};
    bool mouseTrailEnabled{false};
    std::string clickRippleStyle{"sparkle_burst"};
    std::string mouseTrailStyle{"sonar_pulses"};
    std::string mouseTrailColorMode{"rainbow"};
    std::string leftClickColor{"auto"};
    std::string rightClickColor{"#fb7185"};
    std::string middleClickColor{"#fbbf24"};
};

struct ViewportBounds {
    int x{0}, y{0}, w{0}, h{0};
    bool isFullscreen{false};
};

struct FourRectClipLayout {
    D2D1_RECT_F centerBox{};
    D2D1_RECT_F outerStrips[4]{};
    int outerStripCount{0};
};

struct ZoomViewport {
    RECT sourceRect{};
    float effectiveZoom{1.0f};
    float centerX{0.0f};
    float centerY{0.0f};
};

enum class CtrlDoubleTapState : uint8_t {
    Idle = 0,
    FirstPressed = 1,
    WaitingSecond = 2,
};

struct DoubleCtrlMachine {
    CtrlDoubleTapState state{CtrlDoubleTapState::Idle};
    uint64_t firstDownMs{0};
    uint64_t firstUpMs{0};
    bool physicalDown{false};

    bool feed(DWORD vkCode, bool isDown, uint64_t nowMs) noexcept;
    void cancel() noexcept;
};

struct ShakeDetector {
    int reversalThreshold{4};
    int minDistanceDip{400};
    int lastX{0}, lastY{0}, lastDirX{0}, reversals{0};
    float accumDist{0.0f};
    uint64_t windowStartMs{0};
    bool initialized{false};

    bool feed(int x, int y, float dpiScale, uint64_t nowMs) noexcept;
    void reset() noexcept;
};

struct ClickRipple {
    POINT pt{};
    uint64_t startMs{0};
    float durationMs{450.0f};
    float maxRadius{42.0f};
    std::string color;
    std::string style;
};

struct TrailNode {
    POINT pt{};
    uint64_t timeMs{0};
    float durationMs{280.0f};
    float hue{195.0f};
    float size{7.0f};
};

class SpotlightEngine {
public:
    static ViewportBounds applySpatialHysteresisViewport(
        const ViewportBounds& currentSticky,
        int contentMinX, int contentMinY, int contentMaxX, int contentMaxY,
        const RECT& safeBounds, int lookaheadMarginPx,
        int minDimPx = 256, int quantizePx = 64) noexcept;

    static FourRectClipLayout computeFourRectClipGeometry(
        float surfaceW, float surfaceH,
        float centerX, float centerY, float outerRadius) noexcept;

    static ZoomViewport computeZoomViewport(
        const RECT& monitorBounds, POINT cursorPx, float zoomLevel) noexcept;

    static float sanitizeZoomLevel(float level) noexcept {
        return std::clamp(level, 1.25f, 4.0f);
    }

    void setSettings(const SpotlightSettings& raw);
    SpotlightSettings settings() const { return settings_; }
    bool autoBypassFullscreen() const noexcept { return settings_.autoBypassFullscreen; }

    void activate(POINT cursorPx, uint64_t nowMs);
    void toggle(POINT cursorPx, uint64_t nowMs);
    void dismiss(uint64_t nowMs) noexcept;
    void adjustZoomByWheel(int wheelDelta) noexcept;
    void updateCursor(POINT cursorPx, float dpiScale, uint64_t nowMs);
    void pushClickRipple(int button, POINT cursorPx, uint64_t nowMs);
    bool step(float dtSec, uint64_t nowMs); // returns true while animating or active

    void reset() noexcept {
        animState_ = SpotlightAnimState::Idle;
        currentAlpha_ = 0.0f;
        currentZoom_ = 1.0f;
        ripples_.clear();
        trail_.clear();
    }
    [[nodiscard]] bool needsFrame() const noexcept {
        return animState_ == SpotlightAnimState::FadeIn || animState_ == SpotlightAnimState::FadeOut ||
               (animState_ == SpotlightAnimState::Holding && settings_.holdDurationMs > 0) ||
               !ripples_.empty() || !trail_.empty();
    }
    [[nodiscard]] bool isShowing() const noexcept {
        return animState_ == SpotlightAnimState::FadeIn || animState_ == SpotlightAnimState::Holding;
    }
    [[nodiscard]] bool isActive() const noexcept {
        return animState_ != SpotlightAnimState::Idle || !ripples_.empty() || !trail_.empty();
    }
    [[nodiscard]] SpotlightAnimState animState() const noexcept { return animState_; }
    [[nodiscard]] float currentAlpha() const noexcept { return currentAlpha_; }
    [[nodiscard]] float currentZoom() const noexcept { return currentZoom_; }
    [[nodiscard]] float focusProgress() const noexcept { return focusProgress_; }
    [[nodiscard]] float scalePulse() const noexcept { return scalePulse_; }
    [[nodiscard]] float reticleAngle() const noexcept { return reticleAngle_; }
    [[nodiscard]] POINT targetPos() const noexcept { return targetPos_; }
    [[nodiscard]] bool isZoomMode() const noexcept {
        return settings_.mode == SpotlightMode::CinemaZoom || settings_.mode == SpotlightMode::CinemaZoomRing;
    }
    [[nodiscard]] const std::vector<ClickRipple>& ripples() const noexcept { return ripples_; }
    [[nodiscard]] const std::vector<TrailNode>& trail() const noexcept { return trail_; }

private:
    SpotlightSettings settings_{};
    SpotlightAnimState animState_{SpotlightAnimState::Idle};
    uint64_t animStartMs_{0};
    uint64_t holdStartMs_{0};
    POINT targetPos_{0, 0};
    float currentAlpha_{0.0f};
    float currentZoom_{1.0f};
    float focusProgress_{0.0f};
    float scalePulse_{1.0f};
    float reticleAngle_{0.0f};
    float trailHue_{195.0f};
    std::vector<ClickRipple> ripples_;
    std::vector<TrailNode> trail_;
};

} // namespace coop::present_assist::detail

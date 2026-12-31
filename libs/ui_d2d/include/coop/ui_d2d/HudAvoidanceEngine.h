#pragma once
// Layer: L2 libs/ui_d2d (Visual Primitives & Floating HUD Engine)
// Role: Multi-monitor mixed-DPI HUD placement and obstacle/cursor/taskbar avoidance solver.
// Dependencies: C++20 STL + optional Win32 read-only monitor enumeration.
// Thread Affinity: Pure solver is thread-safe/stateless; EnumerateSystemMonitors safe on UI-Thread.
// Ownership: Value types only; zero heap retention across calls.
// Invariants: Output HUD rect is always clamped within chosen monitor workArea when HUD fits.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace coop::ui_d2d {

struct RectF {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;

    [[nodiscard]] constexpr float Width() const noexcept { return std::max(0.0f, right - left); }
    [[nodiscard]] constexpr float Height() const noexcept { return std::max(0.0f, bottom - top); }
    [[nodiscard]] constexpr float Area() const noexcept { return Width() * Height(); }
    [[nodiscard]] constexpr float CenterX() const noexcept { return (left + right) * 0.5f; }
    [[nodiscard]] constexpr float CenterY() const noexcept { return (top + bottom) * 0.5f; }
    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return right <= left || bottom <= top; }

    [[nodiscard]] constexpr bool Contains(const RectF& inner) const noexcept {
        return inner.left >= left && inner.top >= top &&
               inner.right <= right && inner.bottom <= bottom;
    }

    [[nodiscard]] constexpr bool ContainsPoint(float x, float y) const noexcept {
        return x >= left && x <= right && y >= top && y <= bottom;
    }

    [[nodiscard]] constexpr RectF Intersect(const RectF& other) const noexcept {
        const float l = std::max(left, other.left);
        const float t = std::max(top, other.top);
        const float r = std::min(right, other.right);
        const float b = std::min(bottom, other.bottom);
        if (r <= l || b <= t) {
            return RectF{0.0f, 0.0f, 0.0f, 0.0f};
        }
        return RectF{l, t, r, b};
    }

    [[nodiscard]] constexpr float OverlapArea(const RectF& other) const noexcept {
        return Intersect(other).Area();
    }
};

struct PointF {
    float x = 0.0f;
    float y = 0.0f;
};

struct MonitorWorkArea {
    uint32_t monitorId = 0;
    RectF boundsPx{};
    RectF workAreaPx{};
    float dpiX = 96.0f;
    float dpiY = 96.0f;
    bool isPrimary = false;

    [[nodiscard]] constexpr float ScaleX() const noexcept { return dpiX > 0.0f ? dpiX / 96.0f : 1.0f; }
    [[nodiscard]] constexpr float ScaleY() const noexcept { return dpiY > 0.0f ? dpiY / 96.0f : 1.0f; }
};

enum class HudEdgePreference : uint8_t {
    Bottom = 0,
    Top = 1,
    Right = 2,
    Left = 3,
};

struct HudPlacementRequest {
    RectF anchorRectPx{};
    float hudWidthDip = 0.0f;
    float hudHeightDip = 0.0f;
    float marginDip = 10.0f;
    HudEdgePreference preferredEdge = HudEdgePreference::Bottom;
    std::optional<PointF> cursorPointPx;
    float cursorAvoidRadiusDip = 20.0f;
    std::span<const RectF> obstaclesPx{};
    bool allowInnerPlacement = true;
    std::optional<HudEdgePreference> previousEdge{};
    float stabilityBonus = 36.0f;
    bool freezeOnCursorApproach = false;
    std::optional<RectF> previousRectPx{};
};

struct HudPlacementResult {
    RectF hudRectPx{};
    uint32_t monitorId = 0;
    float appliedDpiX = 96.0f;
    float appliedDpiY = 96.0f;
    HudEdgePreference chosenEdge = HudEdgePreference::Bottom;
    bool usedInnerFallback = false;
    bool clampedToWorkArea = false;
    float overlapPenalty = 0.0f;
};

class HudAvoidanceEngine {
public:
    [[nodiscard]] static const MonitorWorkArea* SelectMonitorForAnchor(
        std::span<const MonitorWorkArea> monitors,
        const RectF& anchorRectPx) noexcept;

    [[nodiscard]] static HudPlacementResult ComputePlacement(
        std::span<const MonitorWorkArea> monitors,
        const HudPlacementRequest& request) noexcept;

    [[nodiscard]] static std::vector<MonitorWorkArea> EnumerateSystemMonitors() noexcept;

    // Append screen-space exclusion zones. The optional anchor is the unpadded
    // caret, compact focused control, or foreground window, in that order.
    static void QueryForegroundInputObstacles(
        std::vector<RectF>& outObstaclesPx,
        std::optional<RectF>* outFocusMonitorAnchorPx = nullptr) noexcept;

    // A missing anchor falls back to the pointer, then the primary display.
    [[nodiscard]] static const MonitorWorkArea* SelectActiveMonitor(
        std::span<const MonitorWorkArea> monitors,
        std::optional<RectF> anchorPx = std::nullopt) noexcept;
};

} // namespace coop::ui_d2d

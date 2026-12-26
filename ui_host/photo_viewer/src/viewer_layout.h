#pragma once
// Purpose: Adaptive nowrap floating HUD layout and hit testing.
// Entry: compute_viewer_layout, hit_test_viewer_ui.
// Layer: L5 ui_host
// Thread: UI-Thread (DirectWrite measurement via coop::ui_d2d).
// Ownership: value structs only; zero raw pointers retained.
// License: GPL-3.0

#include <coop/ui_d2d/DynamicPillLayout.h>
#include <coop/ui_d2d/ThemeTokens.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "viewer_types.h"

namespace coop::viewer {

struct HudButton {
    ToolbarAction action = ToolbarAction::None;
    RectF rect{};
    std::optional<coop::ui_d2d::IconId> libIcon;
    std::string_view customSvgPath;
    std::wstring label;
    std::wstring shortcut;
    std::wstring compactHint;
    bool active = false;
    bool isPrimary = false;
    bool fillCustom = false;
    coop::ui_d2d::PillMetrics pillMetrics{};
    coop::ui_d2d::PillStyle pillStyle{};
};

struct FilmstripSlot {
    size_t index = 0;
    RectF rect{};
};

enum class HitKind : uint8_t {
    None = 0, Button, FilmstripItem, AnimScrubber, Canvas, CloseCorner,
};

struct HitResult {
    HitKind kind = HitKind::None;
    ToolbarAction action = ToolbarAction::None;
    size_t index = 0;
    float scrubberRatio = 0.0f;
};

struct LayoutState {
    float viewW = 1280.0f;
    float viewH = 720.0f;
    float dpiScale = 1.0f;
    size_t siblingCount = 0;
    size_t currentIndex = 0;
    float filmstripScrollDip = 0.0f;
    bool isAnimated = false;
    bool animPlaying = true;
    size_t animFrameIndex = 0;
    size_t animFrameCount = 0;
    float animSpeed = 1.0f;
    bool isSlideshow = false;
    bool isFullscreen = false;
    bool isActualZoom = false;
    bool isFlippedH = false;
    bool isFlippedV = false;
    bool isPanorama = false;
    bool panoramaDetected = false;
    bool showInfo = false;
    bool hasSnapshotFallback = false;
    std::wstring titleText;
    std::wstring statusText;
};

struct ViewerLayout {
    RectF topBar{};
    RectF bottomBar{};
    RectF zoomReadout{};
    RectF filmstripRect{};
    RectF animBar{};
    RectF animScrubber{};
    RectF animFrameRect{};
    RectF closeCorner{};
    std::vector<HudButton> buttons;
    std::vector<RectF> separators;
    std::vector<FilmstripSlot> filmstripItems;
    coop::ui_d2d::PillMetrics titleMetrics{};
    coop::ui_d2d::PillMetrics statusMetrics{};
    RectF titleRect{};
    RectF statusRect{};
};

[[nodiscard]] ViewerLayout compute_viewer_layout(
    const LayoutState& state,
    IDWriteFactory* dwrite,
    const coop::ui_d2d::ThemeTokens& theme) noexcept;

[[nodiscard]] HitResult hit_test_viewer_ui(
    const ViewerLayout& layout, float xDip, float yDip, bool hudVisible) noexcept;

} // namespace coop::viewer

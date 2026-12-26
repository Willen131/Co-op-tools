#pragma once
// Layer: L2 libs/ui_d2d (Visual Primitives & Floating HUD Engine)
// Role: DirectWrite single-line nowrap dynamic text + shortcut keycap pill measurement and rendering.
// Dependencies: d2d1.h, dwrite.h, wrl/client.h, IconRegistry.h, SvgPathGeometry.h, ThemeTokens.h.
// Thread Affinity: UI-Thread (DirectWrite / Direct2D resource usage).
// Ownership: Stateless measurement output structs; callers own IDWriteFactory and ID2D1RenderTarget.
// Invariants: Never wraps text or keycaps across lines; always expands pill width to fit cleanly.

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "coop/ui_d2d/IconRegistry.h"
#include "coop/ui_d2d/SvgPathGeometry.h"
#include "coop/ui_d2d/ThemeTokens.h"

namespace coop::ui_d2d {

enum class PillVisualState : uint8_t {
    Normal = 0,
    Hovered = 1,
    Pressed = 2,
    Primary = 3,
    PrimaryHovered = 4,
    PrimaryPressed = 5,
    Selected = 6,
};

struct PillStyle {
    float paddingLeftDip = 12.0f;
    float paddingRightDip = 12.0f;
    float paddingVerticalDip = 6.0f;
    float minHeightDip = 32.0f;
    float iconSizeDip = 16.0f;
    float iconLabelGapDip = 6.0f;
    float labelShortcutGapDip = 10.0f;
    float keycapPaddingHDip = 6.0f;
    float keycapPaddingVDip = 2.0f;
    float keycapGapDip = 4.0f;
    float labelFontSizeDip = 13.0f;
    float keycapFontSizeDip = 11.0f;
    float maxWidthDip = 0.0f; // 0 = unconstrained
    float dpiScale = 1.0f;
    bool splitShortcutChord = true;
    bool trimLabel = false; // Keep icon and keycaps intact when maxWidthDip is set.
};

struct PillContent {
    std::optional<IconId> icon;
    std::wstring_view label;
    std::wstring_view shortcut; // e.g., L"Ctrl+Alt+Shift+C" or L"Alt+Space"
};

struct KeycapMetrics {
    std::wstring text;
    D2D1_RECT_F boxRect{};
    D2D1_RECT_F textRect{};
    float textWidthDip = 0.0f;
    float textHeightDip = 0.0f;
    uint32_t lineCount = 1;
};

struct PillMetrics {
    float widthDip = 0.0f;
    float heightDip = 0.0f;
    bool hasIcon = false;
    bool hasLabel = false;
    D2D1_RECT_F iconRect{};
    D2D1_RECT_F labelRect{};
    float labelTextWidthDip = 0.0f;
    float labelTextHeightDip = 0.0f;
    uint32_t labelLineCount = 0;
    std::vector<KeycapMetrics> keycaps;
    bool didWrap = false;
    bool exceedsMaxWidth = false;
    bool trimmedLabel = false;
};

void ApplyTabularFigures(IDWriteFactory* factory, IDWriteTextLayout* layout, UINT32 length) noexcept;
[[nodiscard]] const wchar_t* HudLocale(std::wstring_view text) noexcept;
[[nodiscard]] HRESULT CreateHudTextFormat(
    IDWriteFactory* write, std::wstring_view text, std::wstring_view preferred,
    float size, DWRITE_FONT_WEIGHT weight, bool monospace, IDWriteTextFormat** format) noexcept;

[[nodiscard]] std::vector<std::wstring> SplitShortcutTokens(
    std::wstring_view shortcut, bool splitOnPlus) noexcept;

[[nodiscard]] HRESULT MeasureDynamicPill(
    IDWriteFactory* dwrite,
    const PillContent& content,
    const PillStyle& style,
    const ThemeTokens& theme,
    PillMetrics* outMetrics) noexcept;

[[nodiscard]] HRESULT DrawDynamicPill(
    ID2D1RenderTarget* rt,
    IDWriteFactory* dwrite,
    SvgIconCache* iconCache,
    const PillContent& content,
    const PillMetrics& metrics,
    const PillStyle& style,
    const ThemeTokens& theme,
    D2D1_POINT_2F originDip,
    PillVisualState state = PillVisualState::Normal) noexcept;

} // namespace coop::ui_d2d

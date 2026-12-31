#pragma once
// Layer: L2 libs/ui_d2d (Visual Primitives & Floating HUD Engine)
// Role: Compile-time registry of 73 pure-geometry 24x24 SVG path icons and 32 kernel tool-key mappings.
// Dependencies: C++20 STL only (<span>, <string_view>, <cstdint>).
// Thread Affinity: Pure immutable static tables; lock-free read on any thread.
// Ownership: Static read-only memory; returned views remain valid for process lifetime.
// Invariants: Every icon has >=1 pure geometric SVG path, 24x24 viewBox, zero text/character glyphs.

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace coop::ui_d2d {

enum class IconCategory : uint8_t {
    Brand = 0,
    Navigation = 1,
    Tool = 2,
    Action = 3,
};

enum class IconId : uint16_t {
    BrandCoop = 0,
    NavHome,
    NavSearch,
    NavCapture,
    NavInput,
    NavWindow,
    NavDevtools,
    NavSettings,

    ToolOmniSearch,
    ToolBookmarks,
    ToolCalculator,
    ToolFileDialog,
    ToolLocksmith,
    ToolCommandPalette,

    ToolSnip,
    ToolScrollCapture,
    ToolPin,
    ToolRecordStudio,
    ToolPhotoViewer,
    ToolSpotlight,
    ToolKeycast,
    ToolBeautyShell,
    ToolWatermark,

    ToolOcr,
    ToolTranslate,
    ToolTableExtract,

    ToolClipboard,
    ToolPhrase,
    ToolPasteQueue,
    ToolTodo,
    ToolSync,

    ToolMouseGesture,
    ToolKeyRemap,
    ToolSnapZones,
    ToolWorkspaces,
    ToolAltTab,

    ToolColorPicker,
    ToolPortKiller,
    ToolAwakeDimmer,
    ToolAudioSwitch,
    ToolCleanPaste,

    ActRect,
    ActEllipse,
    ActLine,
    ActArrow,
    ActPen,
    ActHighlight,
    ActMosaic,
    ActBlur,
    ActText,
    ActNumber,
    ActEraser,
    ActInpaint,
    ActUndo,
    ActRedo,
    ActCopy,
    ActSave,
    ActClose,
    ActCheck,
    ActChevronRight,
    ActThemeSun,
    ActThemeMoon,
    ActMicMute,

    ToolContentSearch,
    ToolQuickLook,
    ToolCliMcp,
    ToolAnnotation,
    ToolPinGroups,
    ToolAutoZoom,
    ToolLuaAutomation,

    ActSpeaker,
    ActSpeakerMute,
    ActMic,

    Count
};

struct IconDescriptor {
    IconId id;
    std::string_view slug;
    IconCategory category;
    bool fillMode;
    const std::string_view* paths;
    uint32_t pathCount;
    float viewBoxSize;

    [[nodiscard]] constexpr std::span<const std::string_view> PathSpan() const noexcept {
        return {paths, pathCount};
    }
};

struct ToolIconMapping {
    std::string_view toolKey;
    IconId iconId;
    std::string_view slug;
};

[[nodiscard]] const IconDescriptor& GetIconDescriptor(IconId id) noexcept;
[[nodiscard]] std::optional<IconId> FindIconBySlug(std::string_view slug) noexcept;
[[nodiscard]] std::optional<IconId> FindIconByToolKey(std::string_view toolKey) noexcept;
[[nodiscard]] std::span<const ToolIconMapping> AllToolIconMappings() noexcept;
[[nodiscard]] std::span<const IconDescriptor> AllIcons() noexcept;

} // namespace coop::ui_d2d

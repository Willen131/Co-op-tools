// Purpose: Stable atomic capability IDs
// Entry: ToolId, kTools, FindTool
// Layer: L3 plugin SDK
// Thread: Any
// Ownership: Static immutable descriptors
// License: GPL-3.0
#pragma once
#include <array>
#include <cstdint>
#include <string_view>

namespace coop {
enum class ToolId : std::uint16_t {
    Invalid = 0,
    FileSearch = 1,
    ContentSearch = 2,
    Launcher = 3,
    DialogJump = 4,
    QuickLook = 5,
    CliMcp = 6,
    Snip = 7,
    Annotation = 8,
    ScrollCapture = 9,
    Pin = 10,
    PinGroups = 11,
    Ocr = 12,
    Translate = 13,
    Recorder = 14,
    AutoZoom = 15,
    Spotlight = 16,
    Keycast = 17,
    MouseGesture = 18,
    LuaAutomation = 19,
    Clipboard = 20,
    TextExpander = 21,
    KeyboardRemap = 22,
    SnapZones = 23,
    Workspaces = 24,
    AltTab = 25,
    PhotoViewer = 26,
    FileLocksmith = 27,
    TodoSync = 28,
    ColorPicker = 29,
    PortProcessKiller = 30,
    AwakeNightDimmer = 31,
    AudioCleanPaste = 32,
};

struct ToolInfo {
    ToolId id;
    std::string_view key;
    std::string_view module;
};
inline constexpr std::array kTools{
    ToolInfo{ToolId::FileSearch, "file_search", "search_omni"},
    ToolInfo{ToolId::ContentSearch, "content_search", "search_omni"},
    ToolInfo{ToolId::Launcher, "launcher", "search_omni"},
    ToolInfo{ToolId::DialogJump, "dialog_jump", "file_dialog"},
    ToolInfo{ToolId::QuickLook, "quick_look", "search_omni"},
    ToolInfo{ToolId::CliMcp, "cli_mcp", "search_omni"},
    ToolInfo{ToolId::Snip, "snip", "capture_snip"},
    ToolInfo{ToolId::Annotation, "annotation", "capture_snip"},
    ToolInfo{ToolId::ScrollCapture, "scroll_capture", "capture_scroll"},
    ToolInfo{ToolId::Pin, "pin", "capture_pin"},
    ToolInfo{ToolId::PinGroups, "pin_groups", "capture_pin"},
    ToolInfo{ToolId::Ocr, "ocr", "ocr_translate"},
    ToolInfo{ToolId::Translate, "translate", "ocr_translate"},
    ToolInfo{ToolId::Recorder, "recorder", "capture_studio"},
    ToolInfo{ToolId::AutoZoom, "auto_zoom", "capture_studio"},
    ToolInfo{ToolId::Spotlight, "spotlight", "present_assist"},
    ToolInfo{ToolId::Keycast, "keycast", "present_assist"},
    ToolInfo{ToolId::MouseGesture, "mouse_gesture", "window_gesture"},
    ToolInfo{ToolId::LuaAutomation, "lua_automation", "window_gesture"},
    ToolInfo{ToolId::Clipboard, "clipboard", "clipboard_input"},
    ToolInfo{ToolId::TextExpander, "text_expander", "clipboard_input"},
    ToolInfo{ToolId::KeyboardRemap, "keyboard_remap", "window_gesture"},
    ToolInfo{ToolId::SnapZones, "snap_zones", "window_gesture"},
    ToolInfo{ToolId::Workspaces, "workspaces", "window_gesture"},
    ToolInfo{ToolId::AltTab, "alt_tab", "window_gesture"},
    ToolInfo{ToolId::PhotoViewer, "photo_viewer", "photo_viewer"},
    ToolInfo{ToolId::FileLocksmith, "file_locksmith", "file_dialog"},
    ToolInfo{ToolId::TodoSync, "todo_sync", "todo_sync"},
    ToolInfo{ToolId::ColorPicker, "color_picker", "dev_inspector"},
    ToolInfo{ToolId::PortProcessKiller, "port_process_killer", "dev_inspector"},
    ToolInfo{ToolId::AwakeNightDimmer, "awake_night_dimmer", "dev_inspector"},
    ToolInfo{ToolId::AudioCleanPaste, "audio_clean_paste", "dev_inspector"},
};
[[nodiscard]] constexpr const ToolInfo* FindTool(ToolId id) noexcept {
    auto n = static_cast<std::uint16_t>(id);
    return n && n <= kTools.size() ? &kTools[n - 1u] : nullptr;
}
[[nodiscard]] constexpr const ToolInfo* FindTool(std::string_view key) noexcept {
    for (auto& tool : kTools) if (tool.key == key) return &tool;
    return nullptr;
}
} // namespace coop

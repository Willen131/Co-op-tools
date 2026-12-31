// Purpose: Keycast smart filter, keystroke translator, burst merge and fluid dynamics engine
// Entry: KeycastEngine, KeycastSettings
// Layer: L4 present_assist (private)
// Thread: Caller-synchronized; pure formatting helpers thread-safe
// Ownership: Value types only; zero timers or OS hooks inside core
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace coop::present_assist::detail {

enum class KeycastFilterMode : uint8_t {
    ShortcutsAndConfirm = 0,
    SmartShortcuts = ShortcutsAndConfirm,
    WithSingleModifiers = 1,
    AllKeys = 2,
    ShortcutsOnly = 3,
};

inline constexpr bool validKeycastPosition(std::string_view pos) noexcept {
    return pos == "top_left" || pos == "top_center" || pos == "top_right" ||
           pos == "bottom_left" || pos == "bottom_center" || pos == "bottom_right" || pos == "custom";
}

inline constexpr DWORD modifierFamily(DWORD vk) noexcept {
    switch (vk) {
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return MOD_CONTROL;
    case VK_MENU: case VK_LMENU: case VK_RMENU: return MOD_ALT;
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return MOD_SHIFT;
    case VK_LWIN: case VK_RWIN: return MOD_WIN;
    default: return 0;
    }
}

struct KeycastSettings {
    bool enabled{true};
    bool autoBypassFullscreen{true};
    bool pptFullscreenSafe{true}; // Non-activating topmost overlay safe in PowerPoint slide shows
    bool privacyPauseOnPassword{true};
    bool includeFunctionKeys{false};
    KeycastFilterMode filterMode{KeycastFilterMode::ShortcutsAndConfirm};
    std::string position{"top_left"};
    bool hasCustomPosition{false};
    float customXPct{4.0f}, customYPct{6.0f};
    std::string customAlign{"auto"};
    bool mergeRecentKeys{true};
    int mergeTimeoutMs{1200};
    int displayDurationMs{2500};
    int fontSize{28};
    int opacity{86};
    std::string firstKeyAnim{"slide"};
    std::string subsequentKeyAnim{"fade"};
    bool rowCascadeAnim{true};
    bool exitDriftAnim{true};
};

struct KeycastItem {
    std::string rawKey;
    std::vector<std::string> tokens;
    int repeatCount{1};
    uint64_t pushTimeMs{0};
    float offsetX{0.0f};
    float offsetY{0.0f};
    float scale{1.0f};
    float opacity{0.0f};
    bool isFirstInRow{true};
    float badgeScale{0.0f};
    float badgeScaleVel{0.0f};
    float badgeOpacity{0.0f};
    float badgeWidthProgress{0.0f};
};

struct KeycastRow {
    std::vector<KeycastItem> items;
    uint64_t lastActiveMs{0};
    float offsetY{0.0f};
    float targetOffsetY{0.0f};
    float opacity{1.0f};
    bool isExiting{false};
};

struct KeyEventInfo {
    DWORD vk{0};
    bool ctrl{false};
    bool alt{false};
    bool shift{false};
    bool win{false};
    bool isPasswordFieldFocused{false};
    std::string explicitLabel;
    bool altGr{false};
    bool singleModifierRelease{false};
};

class KeycastEngine {
public:
    static KeycastSettings sanitizeSettings(const KeycastSettings& raw) noexcept;
    static std::vector<std::string> splitComboTokens(std::string_view combo);
    static bool shouldDisplayKey(const KeyEventInfo& info, const KeycastSettings& settings) noexcept;
    static std::vector<std::string> formatKeyTokens(const KeyEventInfo& info);
    static bool isPowerPointSlideshowClass(std::wstring_view className) noexcept;
    static bool shortcut(const KeyEventInfo& k) noexcept {
        return !modifierFamily(k.vk) && !k.altGr &&
            (k.ctrl || k.alt || k.win || k.vk == VK_ESCAPE || (k.vk >= VK_F1 && k.vk <= VK_F24));
    }
    static bool isAltGr(const KeyEventInfo& k) noexcept {
        return k.altGr;
    }
    static bool protectedProcess(HWND) noexcept;
    static void warmFocus() noexcept;
    static void setFocusTrackingActive(bool active) noexcept;
    static uint64_t currentFocusEpoch() noexcept;
    static bool isCurrentlyInPasswordStateFor(HWND focusHwnd, HWND fgHwnd) noexcept;
    static bool isPasswordExitStale(HWND fgHwnd, DWORD eventTimeMs) noexcept;
    static void notifyPasswordObserved(HWND targetHwnd, HWND fgHwnd, DWORD eventTimeMs) noexcept;
    static bool isNativeEditWindow(HWND targetHwnd) noexcept;
    static bool isNativeLeafFocusWindow(HWND targetHwnd) noexcept;
    static bool isFocusedControlPasswordBox(HWND fgHwnd, uint64_t* outFocusEpoch = nullptr,
                                            bool periodicRecheck = false) noexcept;

    void setSettings(const KeycastSettings& raw);
    KeycastSettings settings() const { return settings_; }

    bool pushKeyEvent(const KeyEventInfo& info, uint64_t nowMs);
    bool pushCombo(std::string_view combo, uint64_t nowMs, bool isPasswordFocused = false);
    bool preview(std::string_view combo, uint64_t nowMs);
    bool previewing() const noexcept { return previewing_; }
    void fadePreview() noexcept;
    bool step(float dtSec, uint64_t nowMs); // returns true while still animating/visible
    void clear() noexcept;

    [[nodiscard]] const std::vector<KeycastRow>& rows() const noexcept { return rows_; }
    [[nodiscard]] bool hasVisibleContent() const noexcept { return !rows_.empty(); }
    [[nodiscard]] bool isPrivacySuppressed() const noexcept { return privacySuppressed_; }
    void setPrivacyPaused(bool paused) noexcept { privacyPaused_ = paused; if (paused) clear(); }

private:
    void pushTokensInternal(const std::vector<std::string>& tokens, std::string raw, uint64_t nowMs,
                            bool printable = false);
    bool previewing_{false};
    bool lastPrintable_{false};
    KeycastSettings settings_{};
    std::vector<KeycastRow> rows_;
    std::string lastRawKey_;
    uint64_t lastPushMs_{0};
    bool privacyPaused_{false};
    bool privacySuppressed_{false};
};

} // namespace coop::present_assist::detail

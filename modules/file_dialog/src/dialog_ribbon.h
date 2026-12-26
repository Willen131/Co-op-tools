// Purpose: Acrylic Ghost-icon dialog ribbon with favorites bar, reverse jump, and live theme sync
// Entry: DialogRibbonOverlay
// Layer: L4 file_dialog (private)
// Thread: UI thread only (zero WM_TIMER polling)
// Ownership: Owns HWND, AppearanceSubscription, and COM resources via ComPtr
// License: GPL-3.0
#pragma once
#include "dialog_policy.h"
#include <coop/ui_d2d/Acrylic.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <functional>
#include <string>
#include <vector>

namespace coop::file_dialog::detail {

struct RibbonCallbacks {
    std::function<void()> onQuickJump;
    std::function<void()> onReverseJump;
    std::function<void()> onInlineSearch;
    std::function<void(const std::string&)> onSelectFavorite;
};

class DialogRibbonOverlay {
public:
    DialogRibbonOverlay() = default;
    ~DialogRibbonOverlay();
    DialogRibbonOverlay(const DialogRibbonOverlay&) = delete;
    DialogRibbonOverlay& operator=(const DialogRibbonOverlay&) = delete;

    void setTheme(coop::ui_d2d::ThemeAccent accent, coop::ui_d2d::ThemeMode mode) noexcept;
    static bool querySystemDarkMode() noexcept;
    void setPosition(std::string_view posConfig);
    void setCallbacks(RibbonCallbacks callbacks);
    void setFavorites(std::vector<std::string> favorites);

    bool showForDialog(HWND targetDialog, std::string_view quickJumpHotkey);
    void reposition();
    void hide() noexcept;
    void releaseDeviceResources() noexcept;

    [[nodiscard]] bool isVisible() const noexcept { return hwnd_ != nullptr && IsWindowVisible(hwnd_); }
    [[nodiscard]] HWND getTargetDialog() const noexcept {
        return validateDialogToken(targetToken_) ? targetToken_.hwnd : nullptr;
    }
    [[nodiscard]] bool isOwnOverlayWindow(HWND hwnd) const noexcept { return hwnd && hwnd == hwnd_; }
    [[nodiscard]] coop::ui_d2d::ThemeAccent accent() const noexcept { return accent_; }
    [[nodiscard]] coop::ui_d2d::ThemeMode mode() const noexcept { return mode_; }
    [[nodiscard]] size_t favoriteCount() const noexcept { return favorites_.size(); }

private:
    friend struct DialogRibbonTestAccess;
    static constexpr UINT kMsgAppearance = WM_APP + 261;
    struct RibbonItem {
        enum class Kind : uint8_t { QuickJump, ReverseJump, InlineSearch, Favorite };
        Kind kind{Kind::QuickJump};
        coop::ui_d2d::IconId icon{coop::ui_d2d::IconId::ToolFileDialog};
        std::wstring label;
        std::wstring shortcut;
        std::string payload;
        D2D1_RECT_F rect{};
    };

    bool ensureWindow() noexcept;
    bool ensureFactories() noexcept;
    bool render() noexcept;
    [[nodiscard]] int hitTestItem(LPARAM lp) const noexcept;
    [[nodiscard]] bool isTargetDialogForeground() const noexcept;
    void updateTooltip(int hitIndex) noexcept;
    void discardTargetResources() noexcept;
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept;

    HWND hwnd_{nullptr};
    inline static thread_local DialogRibbonOverlay* watching_{};
    HWINEVENTHOOK lifetime_{};
    HWINEVENTHOOK location_{};
    HWINEVENTHOOK foreground_{};
    RECT lastDlgRect_{};
    bool hasLastDlgRect_{false};
    HMONITOR lastMonitor_{nullptr};
    RECT lastWorkArea_{};
    float lastMonScale_{1.0f};
    void stopWatching() noexcept;
    static void CALLBACK onDialogEvent(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) noexcept;
    DialogHandleToken targetToken_{};
    coop::ui_d2d::ThemeAccent accent_{coop::ui_d2d::ThemeAccent::Clay};
    coop::ui_d2d::ThemeMode mode_{coop::ui_d2d::ThemeMode::Light};
    bool hasExplicitTheme_{false};
    coop::ui_d2d::AppearanceSubscription appearanceSub_{};
    coop::ui_d2d::AcrylicTooltipWindow tooltip_{};
    std::string posConfig_{"top-right"};
    std::wstring quickJumpShortcut_{L"Ctrl+G"};
    std::vector<std::string> favorites_;
    std::wstring currentFolder_;
    std::vector<RibbonItem> items_;
    RibbonCallbacks callbacks_{};

    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> dcTarget_;
    coop::ui_d2d::SvgIconCache iconCache_;
    coop::ui_d2d::PaperNoiseBrush noiseBrush_;

    int hoverIndex_{-1};
    int pressedIndex_{-1};
    bool trackingLeave_{false};
    bool invokingCallback_{false};
    int widthPx_{0};
    int heightPx_{0};
    float dpiScale_{1.0f};
};

} // namespace coop::file_dialog::detail

// Purpose: On-demand results and local confirmation for File Locksmith
// Entry: LockWindow::show
// Layer: L4 file_dialog (private)
// Thread: UI thread, immutable scan requests run on the Windows pool
// Ownership: Domain owns the HWND, workers retain only their mailbox
// License: GPL-3.0
#pragma once
#include "file_locksmith.h"
#include <coop/PluginSdk.h>
#include <coop/ui_d2d/Acrylic.h>
#include <memory>

namespace coop::file_dialog::detail {

class LockWindow final : public std::enable_shared_from_this<LockWindow> {
public:
    explicit LockWindow(DWORD onlyPid = 0) : onlyPid_(onlyPid) {}
    ~LockWindow();
    Status show(std::wstring path);
    Status confirm(DWORD pid, bool force = false);
    void dismiss() noexcept;
    void setTheme(ui_d2d::ThemeAccent accent, ui_d2d::ThemeMode mode) noexcept;
private:
    struct Mailbox;
    static LRESULT CALLBACK procedure(HWND, UINT, WPARAM, LPARAM) noexcept;
    bool createControls();
    void layout();
    bool draw();
    int hit(POINT point) const noexcept;
    void activate(int target);
    void selectRow(int row);
    void hint(const std::wstring& text);
    static LRESULT CALLBACK automation(HWND, UINT, WPARAM, LPARAM) noexcept;
    void updateSelection();
    void clear();
    bool start(std::optional<ProcessIdentity> owner = {});
    void complete(WPARAM generation);
    void finishConfirmation();
    void cancel();
    void status(const std::wstring& text);
    int px(int dip) const noexcept { return MulDiv(dip, dpi_, 96); }
    HWND window_{}, summary_{}, list_{}, refresh_{}, unlock_{};
    ui_d2d::AcrylicSurface surface_;
    RECT rows_{}, refreshRect_{}, unlockRect_{}, closeRect_{};
    int selected_{-1}, first_{}, visible_{1}, hover_{-1}, pressed_{-1}, focus_{};
    int rowHeight_{};
    bool retry_{};
    std::wstring statusText_, hintText_;
    int dpi_{96};
    int minimumWidth_{}, minimumHeight_{};
    ui_d2d::ThemeAccent accent_{};
    ui_d2d::ThemeMode mode_{};
    bool hasExplicitTheme_{false};
    ui_d2d::AppearanceSubscription appearanceSub_{};
    const ui_d2d::ThemeTokens* theme_{};
    Microsoft::WRL::ComPtr<IDWriteFactory> write_;
    std::shared_ptr<Mailbox> mailbox_;
    const DWORD onlyPid_;
    std::wstring target_;
    FileLockScanResult scan_;
    std::optional<ProcessIdentity> confirmed_;
    bool forceConfirmed_{};
    uint64_t generation_{};
    bool working_{}, prompting_{};
};

} // namespace coop::file_dialog::detail

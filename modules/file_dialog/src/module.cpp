// Purpose: CommandBus integration for file_dialog domain (DialogJump=4, FileLocksmith=27)
// Entry: coop::file_dialog::Register
// Layer: L4 file_dialog
// Thread: UI thread
// Ownership: CommandBus owns registered modules; shared domain state via shared_ptr
// License: GPL-3.0
#include "../register.h"
#include "dialog_navigator.h"
#include "dialog_ribbon.h"
#include "explorer_tracker.h"
#include "lock_window.h"
#include <filesystem>
#include "path_memory.h"
#include "remote_master.h"
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <unordered_set>
#include <cctype>
#include <memory>
#include <string>

namespace coop::file_dialog {
namespace {
using namespace detail;

std::string trimView(std::string_view sv) {
    size_t a = 0, b = sv.size();
    while (a < b && static_cast<unsigned char>(sv[a]) <= ' ') ++a;
    while (b > a && static_cast<unsigned char>(sv[b - 1]) <= ' ') --b;
    return std::string(sv.substr(a, b - a));
}

std::string folderKey(std::string path) {
    for (char& ch:path) ch=static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return path;
}

Status inlineSearch(HWND dlg) {
    const auto snap = DialogNavigator::inspectDialog(dlg);
    if (snap.architecture == DialogArchitecture::Unknown || GetForegroundWindow() != dlg) {
        (void)coop::ui_d2d::ShowGlobalToastKey("toast.dialog.no_target", {coop::ui_d2d::ToastTone::Info});
        return Status::Unsupported;
    }
    const auto result = DialogNavigator::focusInlineSearch(snap);
    if (result == SearchFocusResult::Focused && GetForegroundWindow() == dlg) return Status::Ok;
    (void)coop::ui_d2d::ShowGlobalToastKey("common.failed", {coop::ui_d2d::ToastTone::Warning});
    return result == SearchFocusResult::Unsupported ? Status::Unsupported : Status::Failed;
}

bool parseThemePayload(std::string_view payload,
                       coop::ui_d2d::ThemeAccent& outAccent,
                       coop::ui_d2d::ThemeMode& outMode) noexcept {
    if (!payload.starts_with("theme ")) return false;
    std::string rest(payload.substr(6));
    const size_t sp = rest.find(' ');
    if (sp == std::string::npos) return false;
    std::string a = trimView(std::string_view(rest).substr(0, sp));
    std::string m = trimView(std::string_view(rest).substr(sp + 1));
    if (a == "clay") outAccent = coop::ui_d2d::ThemeAccent::Clay;
    else if (a == "blue") outAccent = coop::ui_d2d::ThemeAccent::Blue;
    else return false;
    if (m == "light") outMode = coop::ui_d2d::ThemeMode::Light;
    else if (m == "dark") outMode = coop::ui_d2d::ThemeMode::Dark;
    else if (m == "system") outMode = coop::ui_d2d::ThemeMode::System;
    else return false;
    return true;
}

struct DomainState {
    PathMemoryManager memory;
    ExplorerTracker tracker;
    inline static thread_local DomainState* watching{};
    HWINEVENTHOOK foreground{};
    static void CALLBACK activated(HWINEVENTHOOK hook,DWORD,HWND w,LONG,LONG,DWORD,DWORD) noexcept {
        try {
            if (watching && watching->foreground==hook && w && !IsIconic(w) &&
                ExplorerTracker::detectFileManagerKind(w)!=FileManagerKind::None)
                watching->tracker.notifyFileManagerActivated(w);
        } catch (...) {}
    }
    void watchManagers() noexcept {
        if (watching || foreground) return;
        foreground=SetWinEventHook(EVENT_SYSTEM_FOREGROUND,EVENT_SYSTEM_FOREGROUND,nullptr,
                                   activated,0,0,WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS);
        if (foreground) watching=this;
    }
    void unwatchManagers() noexcept {
        if (watching==this) watching=nullptr;
        if (foreground) UnhookWinEvent(foreground);
        foreground=nullptr;
    }
    ~DomainState() { unwatchManagers(); }
    DialogNavigator navigator;
    DialogRibbonOverlay ribbon;
    RemoteMasterEngine remote;
    std::shared_ptr<LockWindow> locks = std::make_shared<LockWindow>();
    coop::ui_d2d::ThemeAccent accent{coop::ui_d2d::ThemeAccent::Clay};
    coop::ui_d2d::ThemeMode mode{coop::ui_d2d::ThemeMode::Light};

    std::string jumpTarget(HWND dialog, uint32_t timeout) {
        const auto snap = DialogNavigator::inspectDialog(dialog);
        if (snap.architecture == DialogArchitecture::Unknown) return {};
        const auto app = wideToUtf8(snap.processName);
        if (memory.isProcessBlacklisted(app)) return {};
        auto dir = memory.fixedWorkspace(app);
        if (dir.empty()) dir = tracker.getActiveExplorerPathFresh(timeout);
        if (dir.find('\0') != dir.npos || !std::filesystem::path(utf8ToWide(dir)).is_absolute() ||
            !validateDialogToken(snap.token) || GetForegroundWindow() != dialog) return {};
        return dir;
    }

    void wireRibbonCallbacks() {
        RibbonCallbacks cbs{};
        cbs.onQuickJump = [this]() {
            HWND dlg = ribbon.getTargetDialog();
            if (!dlg || !DialogNavigator::isFileDialog(dlg, false)) {
                (void)coop::ui_d2d::ShowGlobalToastKey("toast.dialog.no_target", {coop::ui_d2d::ToastTone::Info});
                return;
            }
            const std::string dir = jumpTarget(dlg, 260);
            const bool ok = !dir.empty() && navigator.navigateToFolder(dlg, dir);
            if (ok) memory.recordRecentPath(dir);
            (void)coop::ui_d2d::ShowGlobalToastKey(
                ok ? "toast.dialog.jumped" : "common.failed",
                {ok ? coop::ui_d2d::ToastTone::Success : coop::ui_d2d::ToastTone::Warning});
        };
        cbs.onReverseJump = [this]() {
            HWND dlg = ribbon.getTargetDialog();
            if (!dlg || !DialogNavigator::isFileDialog(dlg, false)) {
                (void)coop::ui_d2d::ShowGlobalToastKey("toast.dialog.no_target", {coop::ui_d2d::ToastTone::Info});
                return;
            }
            const std::string dlgDir = DialogNavigator::getCurrentDialogFolder(dlg);
            HWND explorer = tracker.recentExplorer();
            const bool ok = !dlgDir.empty() && explorer &&
                            ExplorerTracker::navigateExplorerWindow(explorer, dlgDir, true);
            (void)coop::ui_d2d::ShowGlobalToastKey(
                ok ? "toast.dialog.jumped" : "common.failed",
                {ok ? coop::ui_d2d::ToastTone::Success : coop::ui_d2d::ToastTone::Warning});
        };
        cbs.onInlineSearch = [this]() { (void)inlineSearch(ribbon.getTargetDialog()); };
        cbs.onSelectFavorite = [this](const std::string& fav) {
            HWND dlg = ribbon.getTargetDialog();
            if (!dlg || !DialogNavigator::isFileDialog(dlg, false)) {
                (void)coop::ui_d2d::ShowGlobalToastKey("toast.dialog.no_target", {coop::ui_d2d::ToastTone::Info});
                return;
            }
            const bool ok = !fav.empty() && GetForegroundWindow() == dlg && navigator.navigateToFolder(dlg, fav);
            if (ok) memory.recordRecentPath(fav);
            (void)coop::ui_d2d::ShowGlobalToastKey(
                ok ? "toast.dialog.jumped" : "common.failed",
                {ok ? coop::ui_d2d::ToastTone::Success : coop::ui_d2d::ToastTone::Warning});
        };
        ribbon.setCallbacks(std::move(cbs));
    }

    void applyTheme(coop::ui_d2d::ThemeAccent a, coop::ui_d2d::ThemeMode m) noexcept {
        accent = a;
        mode = m;
        ribbon.setTheme(a, m);
        locks->setTheme(a, m);
    }
};

class DialogJumpModule final : public IToolModule {
public:
    explicit DialogJumpModule(std::shared_ptr<DomainState> state) : state_(std::move(state)) {
        if (state_) { state_->wireRibbonCallbacks(); state_->watchManagers(); }
    }

    Status OnSummon(const Summon& cmd) noexcept override {
        try {
            if (cmd.payload.size() > 4096 || cmd.payload.find('\0') != std::string_view::npos) {
                return Status::InvalidArgument;
            }
            const std::string p = trimView(cmd.payload);
            coop::ui_d2d::ThemeAccent a{};
            coop::ui_d2d::ThemeMode m{};
            if (parseThemePayload(p, a, m)) {
                state_->applyTheme(a, m);
                return Status::Ok;
            }
            if (p == "remote_reset" || p == "remote_flush") {
                state_->remote.flushModifiers(nullptr, true, false);
                return Status::Ok;
            }
            if (p == "remote_flush_dry") {
                (void)state_->remote.flushModifiers(nullptr, true, true);
                return Status::Ok;
            }
            if (p == "remote_reconcile") {
                state_->remote.reconcileForegroundState();
                return Status::Ok;
            }
            state_->watchManagers();
            HWND fg = GetForegroundWindow();
            if (!fg || !IsWindow(fg)) {
                (void)coop::ui_d2d::ShowGlobalToastKey("toast.dialog.no_target", {coop::ui_d2d::ToastTone::Info});
                return Status::Unsupported;
            }
            if (p == "ribbon" || p == "show") {
                if (!DialogNavigator::isFileDialog(fg, false)) {
                    (void)coop::ui_d2d::ShowGlobalToastKey("toast.dialog.no_target", {coop::ui_d2d::ToastTone::Info});
                    return Status::Unsupported;
                }
                auto folders = state_->memory.getRecentPaths(5);
                std::unordered_set<std::string> seen;
                for (const auto& item:folders) seen.insert(folderKey(item));
                for (const auto& favorite:state_->memory.getFavorites())
                    if (seen.insert(folderKey(favorite)).second) folders.push_back(favorite);
                state_->ribbon.setFavorites(std::move(folders));
                const bool ok = state_->ribbon.showForDialog(fg, state_->memory.getConfig().quickJumpHotkey);
                if (p == "show") {
                    const auto dir = state_->jumpTarget(fg, 400);
                    if (dir.empty() || GetForegroundWindow() != fg || !state_->navigator.navigateToFolder(fg, dir))
                        return Status::Failed;
                    state_->memory.recordRecentPath(dir);
                    return Status::Ok;
                }
                if (!ok) (void)coop::ui_d2d::ShowGlobalToastKey("common.failed", {coop::ui_d2d::ToastTone::Warning});
                return ok ? Status::Ok : Status::Failed;
            }
            if (p == "reverse") {
                if (!DialogNavigator::isFileDialog(fg, false)) {
                    (void)coop::ui_d2d::ShowGlobalToastKey("toast.dialog.no_target", {coop::ui_d2d::ToastTone::Info});
                    return Status::Unsupported;
                }
                const std::string dlgDir = DialogNavigator::getCurrentDialogFolder(fg);
                HWND explorer = state_->tracker.recentExplorer();
                const bool ok = !dlgDir.empty() && explorer &&
                                ExplorerTracker::navigateExplorerWindow(explorer, dlgDir, true);
                (void)coop::ui_d2d::ShowGlobalToastKey(
                    ok ? "toast.dialog.jumped" : "common.failed",
                    {ok ? coop::ui_d2d::ToastTone::Success : coop::ui_d2d::ToastTone::Warning});
                return ok ? Status::Ok : Status::Failed;
            }
            if (p == "inline_search") return inlineSearch(fg);
            if (p.empty() || p == "jump" || p == "quick_jump" || p.starts_with("jump ")) {
                if (!DialogNavigator::isFileDialog(fg, false)) {
                    (void)coop::ui_d2d::ShowGlobalToastKey("toast.dialog.no_target", {coop::ui_d2d::ToastTone::Info});
                    return Status::Unsupported;
                }
                const std::string dir = p.starts_with("jump ") ? trimView(std::string_view(p).substr(5))
                                                               : state_->jumpTarget(fg, 400);
                if (p.starts_with("jump ") && !std::filesystem::path(utf8ToWide(dir)).is_absolute())
                    return Status::InvalidArgument;
                if (dir.empty()) {
                    (void)coop::ui_d2d::ShowGlobalToastKey("common.failed", {coop::ui_d2d::ToastTone::Warning});
                    return Status::Failed;
                }
                const bool ok = GetForegroundWindow() == fg && state_->navigator.navigateToFolder(fg, dir);
                if (ok) state_->memory.recordRecentPath(dir);
                (void)coop::ui_d2d::ShowGlobalToastKey(
                    ok ? "toast.dialog.jumped" : "common.failed",
                    {ok ? coop::ui_d2d::ToastTone::Success : coop::ui_d2d::ToastTone::Warning});
                return ok ? Status::Ok : Status::Failed;
            }
            return Status::InvalidArgument;
        } catch (...) {
            return Status::Failed;
        }
    }

    void OnDismiss() noexcept override {
        state_->unwatchManagers();
        state_->ribbon.hide();
        state_->navigator.cancelPendingNavigation();
        state_->remote.reconcileForegroundState();
    }

    void OnTrimMemory(TrimLevel level) noexcept override {
        if (level == TrimLevel::Critical) {
            state_->ribbon.releaseDeviceResources();
            state_->tracker.shutdown();
            state_->navigator.shutdownAsyncWorker();
        }
    }

    void OnPowerStateChange(PowerState state) noexcept override {
        if (state == PowerState::Suspend || state == PowerState::Resume) {
            state_->navigator.cancelPendingNavigation();
            state_->remote.resetAllState();
        }
    }

private:
    std::shared_ptr<DomainState> state_;
};

class FileLocksmithModule final : public IToolModule {
public:
    explicit FileLocksmithModule(std::shared_ptr<DomainState> state) : state_(std::move(state)) {}

    Status OnSummon(const Summon& cmd) noexcept override {
        try {
            if (cmd.payload.size() > 4096 || cmd.payload.find('\0') != std::string_view::npos) {
                return Status::InvalidArgument;
            }
            const std::string p = trimView(cmd.payload);
            coop::ui_d2d::ThemeAccent a{};
            coop::ui_d2d::ThemeMode m{};
            if (parseThemePayload(p, a, m)) {
                state_->applyTheme(a, m);
                return Status::Ok;
            }
            if (p.empty()) return Status::Ok;
            if (p == "scan" || p == "unlock" || cmd.payload.find('\0') != std::string_view::npos)
                return Status::InvalidArgument;
            if (p.starts_with("unlock ") || p.starts_with("unlock_force ")) {
                const bool force = p.starts_with("unlock_force ");
                DWORD pid{};
                const auto end = p.data() + p.size();
                const auto parsed = std::from_chars(p.data() + (force ? 13 : 7), end, pid);
                if (parsed.ec != std::errc{} || parsed.ptr != end || pid <= 4) return Status::InvalidArgument;
                return state_->locks->confirm(pid, force);
            }
            if (p == "check_menu") {
                bool shiftOnly = false;
                (void)FileLocksmithEngine::isExplorerContextMenuRegistered(&shiftOnly);
                return Status::Ok;
            }
            // A path alone only opens the scan. The user must confirm a specific owner.
            const auto path = p.starts_with("unlock_path ") ? trimView(std::string_view(p).substr(12)) :
                p.starts_with("scan ") ? trimView(std::string_view(p).substr(5)) : p;
            if (path.empty() || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(),
                static_cast<int>(path.size()), nullptr, 0)) return Status::InvalidArgument;
            auto target = utf8ToWide(path);
            if (!std::filesystem::path(target).is_absolute()) return Status::InvalidArgument;
            return state_->locks->show(std::move(target));
        } catch (...) {
            return Status::Failed;
        }
    }

    void OnDismiss() noexcept override {
        state_->locks->dismiss();
    }

    void OnTrimMemory(TrimLevel level) noexcept override {
        if (level != TrimLevel::Idle) state_->locks->dismiss();
    }

    void OnPowerStateChange(PowerState) noexcept override { state_->locks->dismiss(); }

private:
    std::shared_ptr<DomainState> state_;
};

} // namespace

Status Register(CommandBus& bus, const std::filesystem::path& data) noexcept {
    try {
        auto state = std::make_shared<DomainState>();
        if (!data.empty()) {
            state->memory.setStorageDirectory(data);
            const auto file = data / L"file_dialog_memory.tsv";
            WIN32_FILE_ATTRIBUTE_DATA attrs{};
            if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &attrs) &&
                !(attrs.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
                !attrs.nFileSizeHigh && attrs.nFileSizeLow <= 1024 * 1024) state->memory.load();
        }
        const Status s1 = bus.Register(ToolId::DialogJump, std::make_unique<DialogJumpModule>(state));
        if (s1 != Status::Ok) return s1;
        const Status s2 = bus.Register(ToolId::FileLocksmith, std::make_unique<FileLocksmithModule>(state));
        if (s2 != Status::Ok) {
            (void)bus.Unregister(ToolId::DialogJump);
            return s2;
        }
        return Status::Ok;
    } catch (...) {
        return Status::Failed;
    }
}

} // namespace coop::file_dialog

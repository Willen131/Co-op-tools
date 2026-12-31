// Purpose: Local host services and UI thread handoff
// Entry: Kernel, Shell, Hotkeys
// Layer: L5
// Thread: UI except pipe workers
// Ownership: Services outlive their workers and borrow the window
// License: GPL-3.0
#pragma once
#include "idle.h"
#include "hotkey_diag.h"
#include <coop/platform_win.h>
#include <coop/KernelIpc.hpp>
#include <coop/SingleFlightGate.h>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <map>
#include <vector>

namespace coop::host {
namespace fs = std::filesystem;
using foundation::UniqueHandle;
constexpr UINT frame_ready = WM_APP + 1, shell_exit = WM_APP + 2, input_changed = WM_APP + 3,
               key_pressed = WM_APP + 4, ipc_error = WM_APP + 5, frame_idle = WM_APP + 6,
               deferred_picker = WM_APP + 8;
struct Paths {
    fs::path bin, data;
    bool portable;
};
Paths locations();
bool syncLink(const fs::path& bin, const fs::path& dir, bool startup, bool remove);
bool install_crash_capture(const Paths&) noexcept;
UniqueHandle start(const fs::path& exe, const std::vector<std::wstring>& args,
                   HANDLE job = nullptr, DWORD flags = 0);
Status register_apps(CommandBus&, const fs::path& bin, HWND window = nullptr);
constexpr UINT settings_reload = WM_APP + 7;
struct RuntimeSettings {
    unsigned dimmer = 25, minutes = 60;
    std::string format = "hex";
    bool confirmKill = true, stripUtm = true;
    bool processBound{};
    bool residentsStarted{};
    std::string keycastPosition = "top_left";
    std::string keycastFilterMode = "shortcuts_and_confirm";
    float keycastCustomX = 4.f, keycastCustomY = 6.f;
    unsigned keycastFontSize = 28, keycastOpacity = 86, keycastDuration = 2500;
    bool keycastMergeKeys = true;
    unsigned keycastMergeTimeout = 1200;
    bool keycastBypassFullscreen = true;
    bool keycastNeedsReplay{};
    std::map<std::string, bool, std::less<>> enabled;
    static std::optional<RuntimeSettings> parse(std::string_view) noexcept;
    bool allows(std::string_view name) const;
    Status dispatch(CommandBus&, Summon) noexcept;
    Status update(CommandBus&, RuntimeSettings);
};
UniqueHandle event(bool manual = true);
UniqueHandle server(std::wstring_view);
std::wstring pipe_name(std::wstring_view);
class Shell;
class Kernel {
    struct PendingFrame {
        enum class State : uint8_t { Queued, Running, Done, TimedOut };
        std::vector<uint8_t> request;
        std::array<uint8_t, COOP_HEADER_BYTES> reply{};
        size_t replyLength{};
        ULONG clientPid{};
        std::atomic<State> state{State::Queued};
        UniqueHandle done{event(false)};
    };
    UniqueHandle pipe_, stop_{event()};
    std::mutex inflightMutex_;
    std::shared_ptr<PendingFrame> inflight_;
    TransferActivity transfer_;
    void run(HWND);
    std::thread worker_;
public:
    explicit Kernel(std::wstring_view);
    ~Kernel();
    void start(HWND);
    bool deferUntilIdle() noexcept { return transfer_.defer(); }
    bool dispatch(CommandBus&, RuntimeSettings* = nullptr, Shell* = nullptr) noexcept;
};
enum class View { Home, Search, Clipboard, Ocr, Tray, Phrases, QuickLook, Translate, TodoSync, Workspaces, SuperPanel, LuaAutomation, PhotoViewer, FileLocksmith, Launcher };
constexpr ToolId view_tool(View view) noexcept {
    if (view == View::Translate) return ToolId::Translate;
    if (view == View::TodoSync) return ToolId::TodoSync;
    if (view == View::Workspaces) return ToolId::Workspaces;
    if (view == View::SuperPanel) return ToolId::MouseGesture;
    if (view == View::LuaAutomation) return ToolId::LuaAutomation;
    if (view == View::PhotoViewer) return ToolId::PhotoViewer;
    if (view == View::FileLocksmith) return ToolId::FileLocksmith;
    if (view == View::Launcher) return ToolId::Launcher;
    if (view == View::Ocr) return ToolId::Ocr;
    if (view == View::QuickLook) return ToolId::QuickLook;
    if (view == View::Phrases) return ToolId::TextExpander;
    return view == View::Clipboard ? ToolId::Clipboard :
           view == View::Search ? ToolId::FileSearch : ToolId::Invalid;
}
enum class ShellExit { Stale, Clean, Failed };
class Shell {
    friend struct ShellTest;
    HANDLE liveProcess_{};
    std::atomic<DWORD> livePid_{};
    HWND window_;
    Paths paths_;
    std::wstring kernel_;
    UniqueHandle stop_{event()}, wake_{event(false)};
    struct Request { View view; std::string line; bool launched{}; };
    std::mutex mutex_;
    using Gate = foundation::SingleFlightGate;
    Gate gate_;
    Gate::Lease opening_;
    static constexpr size_t maxPending = 64;
    std::deque<Request> pending_;
    bool hotkeys_{};
    std::string hotkeyEvent_;
    DWORD exited_{};
    bool failed_{};
    DWORD handshakeWarningMs_{10000};
    std::function<bool(DWORD)> visibilityProbe_;
    std::thread worker_;
    bool schedule();
    bool enqueue(std::optional<Request>);
    void run() noexcept;
    struct Exit { DWORD child{}; bool failed{}; };
    Exit session(std::optional<View>, Gate::Lease&);
    void serve(HANDLE pipe, HANDLE process, DWORD child, Gate::Lease&);
public:
    Shell(HWND window, Paths paths, std::wstring kernel)
        : window_(window), paths_(std::move(paths)), kernel_(std::move(kernel)) {}
    ~Shell();
    void requestStop() noexcept;
    DWORD livePid() const noexcept { return livePid_.load(); }
    bool ownsClient(HANDLE pipe, ULONG expectedPid = 0) noexcept;
    bool prewarm() { return enqueue({}); }
    bool show(View view = View::Home, std::wstring_view path = {});
    void hotkeysChanged(std::string line = "hotkeys\n");
    ShellExit exited(DWORD pid);
};
enum SettingChange : unsigned { shortcuts = 1, appearance = 2, runtime = 4, all_settings = 7 };
class SettingsWatch {
    UniqueHandle directory_, changed_{event()};
    OVERLAPPED operation_{};
    alignas(DWORD) std::array<std::byte, 8192> buffer_{};
    bool pending_{};
    bool arm() noexcept;
public:
    ~SettingsWatch();
    void stop() noexcept;
    bool start(const fs::path& data);
    HANDLE signal() const noexcept { return pending_ ? changed_.get() : nullptr; }
    unsigned consume() noexcept;
};
std::optional<std::string> setting_bytes(const fs::path&, DWORD limit);
bool publish_shortcuts(const fs::path&, std::string_view);
struct Binding {
    ToolId tool;
    UINT mods, key;
    std::string_view payload{};
};
enum class Fallback { Conflict, PickerChord, Hook };
Fallback fallback_for(Binding);
struct Scope {
    bool silent{}, dialog{}, explorer{};
    bool operator==(const Scope&) const = default;
};
bool eligible(Binding, Scope);
class Hotkeys {
    friend struct HotkeyTest;
    HWND window_;
    const Shell* shell_;
    HWINEVENTHOOK foreground_{}, location_{};
    DWORD location_thread_{};
    HHOOK hook_{};
    Scope scope_{};
    bool active_{}, paused_{}, suspended_{}, locked_{}, refreshed_{};
    bool stopped_{};
    struct Slot {
        Binding binding;
        bool registered{}, fallback{}, alternate{}, enabled{true}, conflict{};
    };
    std::vector<Slot> slots_;
    std::array<bool,256> held_{};
    std::array<HWND,256> dialogHeld_{};
    std::optional<DWORD> last_ctrl_;
    DWORD ctrl_down_{};
    DWORD ctrl_down_time_{};
    bool solo_ctrl_{};
    int spotlight_{};
    int tapSlot_{};
    WPARAM deferredAltSpaceSlot_{};
    WPARAM deferredPickerSlot_{};
    bool ctrlPhysicallyDown_{};
    static inline thread_local Hotkeys* owner_{};
    static LRESULT CALLBACK keyboard(int, WPARAM, LPARAM) noexcept;
    bool handle_key(const KBDLLHOOKSTRUCT&, UINT (*read_modifiers)()) noexcept;
    static void CALLBACK changed(HWINEVENTHOOK,DWORD,HWND,LONG,LONG,DWORD,DWORD) noexcept;
    bool watch_location(HWND front, bool detachOnNull = false) noexcept;
    void release(Scope next = {true}) noexcept;
    bool unresolved(const Slot&) const noexcept;
    bool conflicted(const Slot& slot) const noexcept { return slot.conflict && unresolved(slot); }
public:
    explicit Hotkeys(HWND window, const Shell* shell = nullptr) : window_(window), shell_(shell) {}
    ~Hotkeys();
    void shutdown() noexcept;
    void install(const CommandBus&, const fs::path&, const RuntimeSettings& = {});
    void install(const CommandBus&, std::string_view ini, const RuntimeSettings& = {});
    std::string effective() const;
    bool dialogActive() const noexcept { return scope_.dialog; }
    bool refreshed() const noexcept { return refreshed_; }
    bool registrationFailed() const noexcept;
    bool hasConflict() const noexcept;
    std::wstring refresh(bool force = false, bool retry = false);
    bool awaitingForeground() const noexcept {
        return scope_.silent && !paused_ && !locked_ && !suspended_;
    }
    bool paused() const { return paused_; }
    void pause() { paused_ = !paused_; }
    void suspend(bool value) { suspended_ = value; }
    void lock(bool value) { locked_ = value; }
    bool isColorPicker(WPARAM id) const noexcept {
        return id && id <= slots_.size() && slots_[id - 1].registered &&
               slots_[id - 1].binding.tool == ToolId::ColorPicker;
    }
    bool deferPickerUntilCtrlUp(WPARAM slot) noexcept {
        if (!hook_ || !slot || !ctrlPhysicallyDown_ || !(GetAsyncKeyState(VK_CONTROL) & 0x8000)) return false;
        deferredPickerSlot_ = slot;
        return true;
    }
    WPARAM takeDeferredPicker() noexcept { return std::exchange(deferredPickerSlot_, 0); }
    std::optional<Summon> lookup(WPARAM, bool hook) const;
};
}

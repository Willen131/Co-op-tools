// Purpose: Global shortcuts, fallback and foreground yielding
// Entry: Hotkeys::install and refresh
// Layer: L5
// Thread: UI pump, no allocations or module calls inside keyboard callbacks
// Ownership: The installing thread owns all hook and hotkey registrations
// License: GPL-3.0
#include "host.h"
#include <coop/PhysicalInput.h>
#include <charconv>
#include <utility>

namespace coop::host {
namespace {
Scope foreground_scope(HWND front, const Shell* shell) {
    Scope scope{};
    wchar_t name[128]{};
    // A desktop without a shell can remain foreground-less indefinitely.
    if (!front) return {GetShellWindow() != nullptr};
    DWORD pid{};
    if (GetWindowThreadProcessId(front, &pid) &&
        (pid == GetCurrentProcessId() || (shell && pid && pid == shell->livePid()))) return scope;
    if (!GetClassNameW(front, name, 128)) return {true};
    std::wstring_view cls(name);
    scope.explorer = cls==L"CabinetWClass" || cls==L"ExploreWClass" || cls==L"Progman" || cls==L"WorkerW";
    scope.dialog = cls == L"#32770" &&
        (FindWindowExW(front, nullptr, L"DUIViewWndClassName", nullptr) ||
         FindWindowExW(front, nullptr, L"SHELLDLL_DefView", nullptr) ||
         FindWindowExW(front, nullptr, L"ComboBoxEx32", nullptr) ||
         (FindWindowExW(front, nullptr, L"DirectUIHWND", nullptr) &&
          (GetDlgItem(front, 1148) || GetDlgItem(front, 1152))));
    if (scope.dialog || cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd") return scope;
    RECT rect{};
    MONITORINFO monitor{sizeof(monitor)};
    if (GetWindowRect(front, &rect) &&
        GetMonitorInfoW(MonitorFromWindow(front, MONITOR_DEFAULTTONEAREST), &monitor)) {
        auto& bounds = monitor.rcMonitor;
        scope.silent = rect.left <= bounds.left && rect.top <= bounds.top &&
                       rect.right >= bounds.right && rect.bottom >= bounds.bottom &&
                       !(GetWindowLongPtrW(front, GWL_STYLE) & WS_CAPTION);
    }
    return scope;
}
bool control(DWORD vk) { return vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_CONTROL; }
UINT modifierKey(UINT key) {
    if (control(key)) return VK_CONTROL;
    if (key==VK_MENU || key==VK_LMENU || key==VK_RMENU) return VK_MENU;
    if (key==VK_SHIFT || key==VK_LSHIFT || key==VK_RSHIFT) return VK_SHIFT;
    if (key==VK_LWIN || key==VK_RWIN) return VK_LWIN;
    return 0;
}
UINT modifiers() {
    auto down = [](int vk) { return GetAsyncKeyState(vk) & 0x8000; };
    return (down(VK_CONTROL) ? MOD_CONTROL : 0) | (down(VK_MENU) ? MOD_ALT : 0) |
           (down(VK_SHIFT) ? MOD_SHIFT : 0) | (down(VK_LWIN) || down(VK_RWIN) ? MOD_WIN : 0);
}
std::string_view trim_ascii(std::string_view text) noexcept {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}
std::string ascii_lower(std::string_view text) {
    std::string out(text);
    for (char& ch : out)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return out;
}
UINT parse_ini_uint(std::string_view text) noexcept {
    text = trim_ascii(text);
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"')
        text = trim_ascii(text.substr(1, text.size() - 2));
    int base = 10;
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16;
        text.remove_prefix(2);
    }
    UINT value{};
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value, base);
    return (ec == std::errc{} && ptr != text.data()) ? value : 0u;
}
struct IniSection {
    std::optional<UINT> enabled;
    std::optional<UINT> key;
    std::optional<UINT> mods;
};
using IniTable = std::map<std::string, IniSection, std::less<>>;
IniTable parse_ini(std::string_view text) {
    IniTable table;
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    IniSection* current = nullptr;
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t end = text.find('\n', pos);
        auto line = end == std::string_view::npos ? text.substr(pos) : text.substr(pos, end - pos);
        pos = end == std::string_view::npos ? text.size() : end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        line = trim_ascii(line);
        if (line.empty() || line.front() == ';' || line.front() == '#') continue;
        if (line.front() == '[') {
            const size_t close = line.find(']');
            if (close == std::string_view::npos) { current = nullptr; continue; }
            const auto name = trim_ascii(line.substr(1, close - 1));
            current = name.empty() ? nullptr : &table[ascii_lower(name)];
            continue;
        }
        if (!current) continue;
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        const auto key = ascii_lower(trim_ascii(line.substr(0, eq)));
        const auto value = trim_ascii(line.substr(eq + 1));
        if (value.empty()) continue;
        if (key == "enabled" && !current->enabled) current->enabled = parse_ini_uint(value);
        else if (key == "key" && !current->key) current->key = parse_ini_uint(value);
        else if (key == "mods" && !current->mods) current->mods = parse_ini_uint(value);
    }
    return table;
}
}

bool eligible(Binding b, Scope scope) {
    if (scope.silent) return false;
    if (b.tool == ToolId::QuickLook && b.key == VK_SPACE && !b.mods) return scope.explorer;
    if (b.tool == ToolId::AltTab && b.key == VK_TAB && b.mods == MOD_ALT) return false;
    if (b.tool == ToolId::DialogJump) return scope.dialog;
    return true;
}
Fallback fallback_for(Binding b) {
    if (b.tool == ToolId::DialogJump || (b.tool==ToolId::QuickLook && !b.mods)) return Fallback::Hook;
    if (b.tool == ToolId::ColorPicker && b.mods == (MOD_WIN|MOD_SHIFT) && b.key == 'C')
        return Fallback::PickerChord;
    if ((b.key == VK_SPACE && b.mods == MOD_ALT) || modifierKey(b.key) ||
        (!b.mods && (b.key == VK_F1 || b.key == VK_F3))) return Fallback::Hook;
    return Fallback::Conflict;
}
void CALLBACK Hotkeys::changed(HWINEVENTHOOK, DWORD type, HWND window, LONG object,
                               LONG, DWORD, DWORD time) noexcept {
    if (!owner_) return;
    if (type == EVENT_OBJECT_LOCATIONCHANGE &&
        (object != OBJID_WINDOW || window != GetForegroundWindow())) return;
    PostMessageW(owner_->window_, input_changed, type, time);
}
LRESULT CALLBACK Hotkeys::keyboard(int code, WPARAM msg, LPARAM lp) noexcept {
    if (code == HC_ACTION && owner_ &&
        owner_->handle_key(*reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp), modifiers)) return 1;
    return CallNextHookEx(nullptr, code, msg, lp);
}
bool Hotkeys::handle_key(const KBDLLHOOKSTRUCT& k, UINT (*read_modifiers)()) noexcept {
    const auto vk = k.vkCode;
    if (vk >= held_.size() || (k.flags & LLKHF_LOWER_IL_INJECTED) || scope_.silent ||
        paused_ || suspended_ || locked_) return false;
    physical_input::Receiver::MaskClaimContext maskContext;
    if (!physical_input::keyboard(physical_input::Consumer::Hotkeys,k,&maskContext)) return false;
    const bool up = (k.flags & LLKHF_UP) != 0;
    if (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL) {
        ctrlPhysicallyDown_ = !up;
    }
    if (up && deferredAltSpaceSlot_ && (vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU)) {
        const auto pendingSlot = std::exchange(deferredAltSpaceSlot_, 0);
        PostMessageW(window_, key_pressed, pendingSlot, 0);
    }
    if (up && deferredPickerSlot_ && (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL)) {
        const auto pendingSlot = std::exchange(deferredPickerSlot_, 0);
        PostMessageW(window_, deferred_picker, pendingSlot, 0);
    }
    // Double taps are observational. Never consume a modifier.
    if (const auto mod=modifierKey(vk)) {
        int slotId=mod==VK_CONTROL?spotlight_:0;
        if (!slotId) for (size_t i=0;i<slots_.size();++i)
            if (slots_[i].fallback && slots_[i].binding.key==mod) { slotId=int(i+1); break; }
        if (!slotId) { solo_ctrl_=false; last_ctrl_.reset(); return false; }
        if (tapSlot_!=slotId) last_ctrl_.reset();
        tapSlot_=slotId;
        if (!up && !ctrl_down_) {
            ctrl_down_ = vk;
            ctrl_down_time_ = k.time;
            solo_ctrl_ = read_modifiers() == 0;
        } else if (ctrl_down_ != vk) {
            solo_ctrl_ = false;
            last_ctrl_.reset();
        } else if (up) {
            ctrl_down_ = 0;
            const bool shortTap=DWORD(k.time-ctrl_down_time_)<=250;
            ctrl_down_time_=0;
            if (solo_ctrl_ && shortTap && last_ctrl_ && k.time - *last_ctrl_ >= 20 && k.time - *last_ctrl_ <= 350) {
                PostMessageW(window_, key_pressed, tapSlot_, 0);
                last_ctrl_.reset();
            } else if (solo_ctrl_ && shortTap) last_ctrl_ = k.time;
            else last_ctrl_.reset();
        }
        return false;
    }
    solo_ctrl_ = false;
    last_ctrl_.reset();
    auto& held = held_[vk];
    if (held) {
        if (dialogHeld_[vk] && dialogHeld_[vk] != GetForegroundWindow()) {
            dialogHeld_[vk] = nullptr;
            held = false;
            return false;
        }
        if (up) held = false;
        return true;
    }
    if (up) return false;
    for (size_t i = 0; i < slots_.size(); ++i) {
        const auto& slot = slots_[i];
        if (!slot.fallback || slot.binding.key != vk) continue;
        auto mods = read_modifiers();
        if (vk == VK_SPACE && (k.flags & LLKHF_ALTDOWN)) mods |= MOD_ALT;
        if (mods != slot.binding.mods) continue;
        HWND dialog{};
        if (slot.binding.tool==ToolId::QuickLook && !mods) {
            dialog=GetForegroundWindow();
            GUITHREADINFO info{sizeof(info)};
            if (!dialog || !foreground_scope(dialog,shell_).explorer ||
                !GetGUIThreadInfo(GetWindowThreadProcessId(dialog,nullptr),&info) || info.hwndCaret) continue;
            wchar_t name[80]{};
            if (!info.hwndFocus || !GetClassNameW(info.hwndFocus,name,80)) continue;
            if (wcscmp(name,L"DirectUIHWND") && wcscmp(name,L"SysListView32") &&
                wcscmp(name,L"SHELLDLL_DefView")) continue;
            if (dialog != GetForegroundWindow()) continue;
        }
        if (slot.binding.tool == ToolId::DialogJump) {
            // EVENT_SYSTEM_FOREGROUND is asynchronous. Never swallow a chord
            // based only on the previous foreground or a queued WM_HOTKEY.
            dialog = GetForegroundWindow();
            if (!dialog || !foreground_scope(dialog,shell_).dialog || dialog != GetForegroundWindow()) continue;
        }
        if (maskContext.required && (!hook_ || vk!=VK_SPACE || mods!=MOD_ALT ||
                                     slot.binding.tool!=ToolId::FileSearch)) return false;
        if (hook_ && vk == VK_SPACE && mods == MOD_ALT) {
            // Swallowing Space alone leaves a bare Alt in the foreground
            // queue. Prevent menu activation from racing the search window.
            // The exact verifier probe must prove this internal pair; it can
            // neither import its tags nor fall back to the legacy marker.
            ULONG_PTR down{},upTag{};
            if(maskContext.required &&
               !physical_input::takeAuthenticatedAltSpaceMask(maskContext,down,upTag)) return false;
            INPUT mask[2]{};
            if(!physical_input::buildAltSpaceMaskPair(maskContext,down,upTag,mask)) return false;
            LARGE_INTEGER begin{},end{};
            if(maskContext.required &&
               (!physical_input::activeAltSpaceMaskGrant(maskContext,down,upTag) ||
                !QueryPerformanceCounter(&begin) || begin.QuadPart<=0)) return false;
            // No receiver lock is held during SendInput or its reentrant hooks.
            const auto sent=SendInput(2,mask,sizeof(INPUT));
            const auto recovered=sent==1?SendInput(1,mask+1,sizeof(INPUT)):0u;
            if(maskContext.required &&
               (!QueryPerformanceCounter(&end) || end.QuadPart<begin.QuadPart ||
                !physical_input::finishAuthenticatedAltSpaceMask(maskContext,sent,recovered,
                    ULONGLONG(begin.QuadPart),ULONGLONG(end.QuadPart)))) return false;
            if(sent!=2) return false;
        }
        if (maskContext.required && hook_ && vk == VK_SPACE && mods == MOD_ALT) {
            deferredAltSpaceSlot_ = i + 1;
            dialogHeld_[vk] = dialog;
            held = true;
            return true;
        }
        if (PostMessageW(window_, key_pressed, i+1, reinterpret_cast<LPARAM>(dialog))) {
            dialogHeld_[vk] = dialog;
            held = true;
            return true;
        }
    }
    return false;
}
void Hotkeys::install(const CommandBus& bus, const fs::path& data, const RuntimeSettings& settings) {
    if (stopped_) return;
    const auto bytes = setting_bytes(data / L"hotkeys.ini", 1024 * 1024);
    install(bus, bytes ? std::string_view(*bytes) : std::string_view{}, settings);
}
void Hotkeys::install(const CommandBus& bus, std::string_view ini, const RuntimeSettings& settings) {
    if (stopped_) return;
    owner_ = this;
    const auto parsed = parse_ini(ini);
    constexpr Binding defaults[]{
        {ToolId::Snip, 0, VK_F1}, {ToolId::Pin, 0, VK_F3},
        {ToolId::FileSearch, MOD_ALT, VK_SPACE}, {ToolId::Clipboard, MOD_ALT, 'V', "show"},
        {ToolId::DialogJump, MOD_CONTROL, 'G'},
        {ToolId::DialogJump, MOD_CONTROL|MOD_SHIFT, 'G', "reverse"},
        {ToolId::ColorPicker, MOD_WIN|MOD_SHIFT, 'C', "pick"},
        {ToolId::AudioCleanPaste, MOD_CONTROL|MOD_SHIFT, 'V', "paste"},
        {ToolId::Spotlight, 0, VK_CONTROL},
        {ToolId::ContentSearch, MOD_CONTROL|MOD_SHIFT, 'F'},
        {ToolId::Launcher, MOD_CONTROL, 'K'},
        {ToolId::QuickLook, 0, VK_SPACE},
        {ToolId::CliMcp, MOD_CONTROL|MOD_ALT, 'I', "--help"},
        {ToolId::Annotation, MOD_CONTROL|MOD_SHIFT, 'B'},
        {ToolId::ScrollCapture, MOD_CONTROL|MOD_SHIFT, 'L', "manual"},
        {ToolId::PinGroups, MOD_CONTROL|MOD_ALT, 'P', "show"},
        {ToolId::Translate, MOD_ALT, 'T'},
        {ToolId::Recorder, MOD_CONTROL|MOD_ALT, 'R', "show"},
        {ToolId::AutoZoom, MOD_CONTROL|MOD_ALT, 'Z', "show"},
        {ToolId::Keycast, MOD_CONTROL|MOD_ALT, 'H', "toggle"},
        {ToolId::MouseGesture, MOD_CONTROL|MOD_ALT, 'G', "superpanel"},
        {ToolId::LuaAutomation, MOD_CONTROL|MOD_ALT, 'L'},
        {ToolId::TextExpander, MOD_CONTROL|MOD_ALT, 'E'},
        {ToolId::KeyboardRemap, MOD_CONTROL|MOD_ALT, 'K', "on"},
        {ToolId::SnapZones, MOD_WIN|MOD_ALT, VK_LEFT, "on"},
        {ToolId::Workspaces, MOD_CONTROL|MOD_ALT, 'W'},
        {ToolId::AltTab, MOD_ALT, VK_TAB, "on"},
        {ToolId::PhotoViewer, MOD_CONTROL|MOD_SHIFT, 'I'},
        {ToolId::FileLocksmith, MOD_CONTROL|MOD_ALT, 'U'},
        {ToolId::TodoSync, MOD_ALT|MOD_SHIFT, 'D'},
        {ToolId::PortProcessKiller, MOD_CONTROL|MOD_ALT|MOD_SHIFT, 'K', ":port"},
        {ToolId::AwakeNightDimmer, MOD_CONTROL|MOD_ALT, 'A', "awake"},
        {ToolId::AudioCleanPaste, MOD_CONTROL|MOD_ALT, 'M', "next"},
        {ToolId::Ocr, MOD_ALT, 'X', "show"}
    };
    std::vector<Slot> updated;
    for (auto b : defaults) {
        auto key = FindTool(b.tool)->key;
        const auto name = b.payload == "next" ? std::string_view("audio_clean_paste.audio") :
                          b.payload == "reverse" ? std::string_view("dialog_jump.reverse") : key;
        const auto found = parsed.find(name);
        const IniSection* section = found != parsed.end() ? &found->second : nullptr;
        // An enabled tool can have its shortcut explicitly cleared in the INI.
        bool enabled = bus.Contains(b.tool) && settings.allows(key) && settings.allows(name) &&
            (!section || !section->enabled || *section->enabled != 0);
        if (section) {
            const UINT vk = section->key.value_or(0);
            const UINT mods = section->mods.value_or(0);
            const bool function = vk >= VK_F1 && vk <= VK_F24;
            const bool supported = function || (vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9') ||
                vk == VK_SPACE || vk == VK_TAB || (vk >= VK_LEFT && vk <= VK_DOWN) ||
                (vk >= VK_OEM_1 && vk <= VK_OEM_3) || (vk >= VK_OEM_4 && vk <= VK_OEM_7);
            if (vk && modifierKey(vk)==vk && !mods) {
                b.key=vk;
                b.mods=0;
            } else if (supported && mods < 16 && (function || (mods & (MOD_CONTROL|MOD_ALT|MOD_WIN))) &&
                !(mods == MOD_WIN && vk == 'L')) {
                b.key = vk;
                b.mods = mods;
            }
        }
        updated.push_back({b, false, false, false, enabled});
    }
    release();
    held_.fill(false);
    dialogHeld_.fill(nullptr);
    tapSlot_ = 0;
    deferredAltSpaceSlot_ = 0;
    deferredPickerSlot_ = 0;
    ctrlPhysicallyDown_ = false;
    slots_ = std::move(updated);
    active_ = false;
    if (foreground_) return;
    bool any = false;
    for (const auto& slot : slots_) any |= slot.enabled;
    if (!any) return;
    foreground_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                                   changed, 0, 0, WINEVENT_OUTOFCONTEXT);
    if (!foreground_) {
        for (auto& slot : slots_) slot.enabled = false;
        OutputDebugStringW(L"Co-op Tools: foreground monitoring unavailable.\n");
    }
}
bool Hotkeys::watch_location(HWND front, bool detachOnNull) noexcept {
    // Filtering inside changed() alone still wakes the pump for every desktop
    // cursor, caret and background window movement. Scope delivery at the source.
    DWORD thread = front ? GetWindowThreadProcessId(front, nullptr) : 0;
    if (!thread) {
        if (!detachOnNull) return true;
        if (location_) UnhookWinEvent(std::exchange(location_, nullptr));
        location_thread_ = 0;
        return true;
    }
    if (location_ && thread == location_thread_) return true;
    // Clear transient modifier tap state across foreground thread transitions
    // so a UIPI-dropped keyup on an elevated window cannot wedge double-tap.
    ctrl_down_ = 0;
    ctrl_down_time_ = 0;
    solo_ctrl_ = false;
    last_ctrl_.reset();
    deferredAltSpaceSlot_ = 0;
    deferredPickerSlot_ = 0;
    ctrlPhysicallyDown_ = false;
    auto subscribe = [](DWORD tid) {
        return SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE,
                               nullptr, changed, 0, tid, WINEVENT_OUTOFCONTEXT);
    };
    auto next = subscribe(thread);
    if (!next) {
        // Keep fullscreen yielding functional if Windows rejects a scoped hook.
        if (location_ && !location_thread_) return true;
        thread = 0;
        next = subscribe(thread);
        if (!next) return false;
    }
    if (location_) UnhookWinEvent(location_);
    location_ = next;
    location_thread_ = thread;
    return true;
}
void Hotkeys::release(Scope next) noexcept {
    spotlight_ = 0;
    ctrl_down_ = 0;
    ctrl_down_time_ = 0;
    solo_ctrl_ = false;
    last_ctrl_.reset();
    deferredAltSpaceSlot_ = 0;
    deferredPickerSlot_ = 0;
    ctrlPhysicallyDown_ = false;
    for (size_t i = 0; i < slots_.size(); ++i) {
        auto& slot = slots_[i];
        // A dialog transition must not interrupt unrelated registrations.
        if (slot.registered && eligible(slot.binding, next)) continue;
        if (slot.registered) UnregisterHotKey(window_, static_cast<int>(i+1));
        slot.registered = slot.fallback = slot.alternate = slot.conflict = false;
    }
}
Hotkeys::~Hotkeys() { shutdown(); }
void Hotkeys::shutdown() noexcept {
    if (std::exchange(stopped_, true)) return;
    if (owner_ == this) owner_ = nullptr;
    paused_ = true;
    if (auto hook = std::exchange(hook_, nullptr)) UnhookWindowsHookEx(hook);
    release();
    if (auto hook = std::exchange(foreground_, nullptr)) UnhookWinEvent(hook);
    if (auto hook = std::exchange(location_, nullptr)) UnhookWinEvent(hook);
    location_thread_ = 0;
    slots_.clear();
    held_.fill(false);
    dialogHeld_.fill(nullptr);
    tapSlot_ = 0;
    deferredAltSpaceSlot_ = 0;
    deferredPickerSlot_ = 0;
    ctrlPhysicallyDown_ = false;
    scope_ = {true};
    active_ = refreshed_ = false;
}
bool Hotkeys::unresolved(const Slot& slot) const noexcept {
    return active_ && !paused_ && !suspended_ && !locked_ && slot.enabled &&
           !slot.registered && !slot.fallback && eligible(slot.binding, scope_);
}
bool Hotkeys::registrationFailed() const noexcept {
    for (const auto& slot : slots_)
        if (unresolved(slot)) return true;
    return false;
}
bool Hotkeys::hasConflict() const noexcept {
    for (const auto& slot : slots_)
        if (conflicted(slot)) return true;
    return false;
}
std::wstring Hotkeys::refresh(bool force, bool retry) {
    if (stopped_) return {};
    const auto started = HotkeyDiag::now();
    const bool inactive = paused_ || suspended_ || locked_;
    HWND front = inactive ? nullptr : GetForegroundWindow();
    // Two normal windows may have identical hotkey scopes but different threads.
    // Subscribe before sampling geometry so a resize cannot fall in between.
    std::wstring report;
    if (foreground_ && !watch_location(front, inactive)) report = L"无法监听前台窗口位置变化。";
    Scope next = inactive ? Scope{true} : foreground_scope(front,shell_);
    const bool retryOnly = active_ && !force && next == scope_ && retry && registrationFailed();
    refreshed_ = !active_ || force || next != scope_ || retryOnly;
    if (!refreshed_) return report;
    active_ = true;
    HotkeyDiag::mark(next.silent ? Stage::yield : Stage::resume, ToolId::Invalid,
                     inactive ? 2u : next.dialog ? 1u : 0u, started);
    if (!retryOnly) release(force ? Scope{true} : next);
    scope_ = next;
    bool need_hook = false;
    for (size_t i = 0; i < slots_.size(); ++i) {
        auto& slot = slots_[i];
        auto b = slot.binding;
        if (slot.fallback) {
            need_hook = true;
            continue;
        }
        if (!slot.enabled || slot.registered || !eligible(b, next)) continue;
        slot.conflict = false;
        int id = static_cast<int>(i+1);
        bool space = b.key == VK_SPACE && b.mods == MOD_ALT;
        bool twice = modifierKey(b.key)!=0;
        DWORD requestedError = ERROR_SUCCESS;
        if (b.tool != ToolId::DialogJump && !(b.tool==ToolId::QuickLook && !b.mods) && !space && !twice) {
            SetLastError(ERROR_SUCCESS);
            if (RegisterHotKey(window_, id, b.mods|MOD_NOREPEAT, b.key)) {
                slot.registered = true;
                HotkeyDiag::mark(Stage::registered, b.tool, 0, started);
                continue;
            }
            // Only the requested chord can establish a conflict. A fallback has its own error.
            requestedError = GetLastError();
        }
        const auto fallback = fallback_for(b);
        if (fallback == Fallback::PickerChord &&
            RegisterHotKey(window_, id, MOD_CONTROL|MOD_ALT|MOD_SHIFT|MOD_NOREPEAT, 'C')) {
            slot.registered = true;
            HotkeyDiag::mark(Stage::fallback, b.tool, 0, started);
            slot.alternate = true;
            continue;
        }
        if (fallback == Fallback::Hook) {
            if (!hook_) hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, keyboard, GetModuleHandleW(nullptr), 0);
            if (hook_) {
                need_hook = slot.fallback = true;
                if (b.key==VK_CONTROL) spotlight_ = id;
                HotkeyDiag::mark(Stage::fallback, b.tool, 0, started);
                continue;
            }
        }
        slot.conflict = requestedError == ERROR_HOTKEY_ALREADY_REGISTERED;
        HotkeyDiag::mark(slot.conflict ? Stage::conflict : Stage::registration_failed, b.tool,
                         requestedError ? requestedError : GetLastError(), started);
    }
    if (!need_hook) {
        if (hook_) UnhookWindowsHookEx(std::exchange(hook_, nullptr));
        held_.fill(false);
        dialogHeld_.fill(nullptr);
    }
    return report;
}
std::string Hotkeys::effective() const {
    std::string json = "{";
    auto append = [&](const Slot& slot, bool conflict) {
        const auto b = slot.binding;
        const auto* info = FindTool(b.tool);
        if (!info) return;
        if (json.size() > 1) json += ',';
        json += '"';
        if (conflict) json += "@conflict:";
        json += info->key;
        if (b.payload == "next") json += ".audio";
        if (b.payload == "reverse") json += ".reverse";
        json += "\":[";
        if (conflict || slot.registered || slot.fallback) {
            const auto mods = !conflict && slot.alternate ? MOD_CONTROL|MOD_ALT|MOD_SHIFT : b.mods;
            if (mods & MOD_CONTROL) json += "\"Ctrl\",";
            if (mods & MOD_ALT) json += "\"Alt\",";
            if (mods & MOD_SHIFT) json += "\"Shift\",";
            if (mods & MOD_WIN) json += "\"Win\",";
            if (b.key >= VK_F1 && b.key <= VK_F24)
                json += "\"F" + std::to_string(b.key - VK_F1 + 1) + "\"";
            else switch (b.key) {
            case 32: json += "\"Space\""; break;
            case 37: json += "\"Left\""; break;
            case 38: json += "\"Up\""; break;
            case 39: json += "\"Right\""; break;
            case 40: json += "\"Down\""; break;
            case 9: json += "\"Tab\""; break;
            case 186: json += "\";\""; break;
            case 187: json += "\"=\""; break;
            case 188: json += "\",\""; break;
            case 189: json += "\"-\""; break;
            case 190: json += "\".\""; break;
            case 191: json += "\"/\""; break;
            case 192: json += "\"Backtick\""; break;
            case 219: json += "\"[\""; break;
            case 220: json += "\"Backslash\""; break;
            case 221: json += "\"]\""; break;
            case 222: json += "\"'\""; break;
            case VK_SHIFT: json += "\"Shift\",\"Shift\""; break;
            case VK_MENU: json += "\"Alt\",\"Alt\""; break;
            case VK_LWIN: json += "\"Win\",\"Win\""; break;
            case VK_CONTROL: json += "\"Ctrl\",\"Ctrl\""; break;
            default:
                json += '"';
                json += static_cast<char>(b.key);
                json += '"';
            }
        }
        json += ']';
    };
    for (const auto& slot : slots_) append(slot, false);
    for (const auto& slot : slots_)
        if (conflicted(slot)) append(slot, true);
    return json + "}\n";
}
std::optional<Summon> Hotkeys::lookup(WPARAM id, bool hook) const {
    if (!id || id > slots_.size()) return {};
    const auto& slot = slots_[id-1];
    const auto started = HotkeyDiag::now();
    if (HotkeyDiag::enabled())
        HotkeyDiag::queued(hook ? Stage::hook_message : Stage::message, slot.binding.tool,
                           static_cast<DWORD>(GetMessageTime()));
    if (paused_ || suspended_ || locked_ || !(hook ? slot.fallback : slot.registered)) {
        HotkeyDiag::mark(Stage::reject, slot.binding.tool, 1, started);
        return {};
    }
    if (!eligible(slot.binding, foreground_scope(GetForegroundWindow(),shell_))) {
        HotkeyDiag::mark(Stage::reject, slot.binding.tool, 2, started);
        return {};
    }
    return Summon{slot.binding.tool, slot.binding.payload};
}
}

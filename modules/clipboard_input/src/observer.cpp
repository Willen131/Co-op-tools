// Purpose: Translate physical keys only after foreground privacy checks
// Entry: Expander::configure, changed, stop
// Layer: L4
// Thread: low-level callbacks and posted work share the host pump
// Ownership: one active observer, bounded volatile state cleared on focus changes
// License: GPL-3.0
#include "native.h"
#include <coop/PhysicalInput.h>

namespace coop::clipboard_input {
void invalidateUiaProbeCache() noexcept;
void shutdownUiaProbe() noexcept;
thread_local Expander* Expander::active{};
void Expander::reset() noexcept {
    ++generation;
    invalidateUiaProbeCache();
    matcher.clear();
    pending.fill({});
    head = count = 0;
}
void Expander::invalidateFocus() noexcept {
    reset();
    verifiedTop = verifiedFocus = nullptr;
    verifiedPid = 0;
    if (sink) PostMessageW(sink, verify, 0, 0);
}
void Expander::verifyFocus() {
    if (!keyboard || verifiedTop) return;
    const auto ticket = generation;
    const auto target = platform_win::CaptureFocusSnapshot();
    if (target.process != GetCurrentProcessId() && safe(target) && ticket == generation) {
        verifiedTop = target.window;
        verifiedFocus = target.focus;
        verifiedPid = target.process;
    }
}
void CALLBACK Expander::onFocus(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) noexcept {
    if (active) active->invalidateFocus();
}
LRESULT CALLBACK Expander::onMouse(int code, WPARAM msg, LPARAM data) noexcept {
    if (code == HC_ACTION && active && (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN ||
        msg == WM_MBUTTONDOWN || msg == WM_XBUTTONDOWN)) active->invalidateFocus();
    return CallNextHookEx(nullptr, code, msg, data);
}
LRESULT CALLBACK Expander::onKey(int code, WPARAM msg, LPARAM data) noexcept {
    if (code == HC_ACTION && active && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN)) {
        const auto& k = *reinterpret_cast<KBDLLHOOKSTRUCT*>(data);
        const auto vk = k.vkCode;
        auto& self = *active;
        const auto down = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
        if (physical_input::keyboard(physical_input::Consumer::Expansion,k) && vk != VK_LSHIFT && vk != VK_RSHIFT && vk != VK_SHIFT) {
            GUITHREADINFO gui{sizeof(gui)};
            DWORD pid{};
            const auto top = GetForegroundWindow();
            const auto tid = GetWindowThreadProcessId(top, &pid);
            if (!tid || top != self.verifiedTop || pid != self.verifiedPid ||
                !GetGUIThreadInfo(tid, &gui) || gui.hwndFocus != self.verifiedFocus ||
                (nativeEdit(gui.hwndFocus) && (GetWindowLongPtrW(gui.hwndFocus,GWL_STYLE) & ES_PASSWORD))) {
                // Do not enqueue even a virtual key until the process and password checks pass.
                self.invalidateFocus();
            } else if (down(VK_CONTROL) || down(VK_MENU) ||
                down(VK_LWIN) || down(VK_RWIN) || msg == WM_SYSKEYDOWN ||
                (vk >= VK_PRIOR && vk <= VK_DOWN) || vk == VK_ESCAPE || vk == VK_DELETE ||
                vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_LMENU || vk == VK_RMENU ||
                vk == VK_LWIN || vk == VK_RWIN || vk == VK_CONTROL || vk == VK_MENU ||
                self.count == self.pending.size()) {
                self.reset();
            } else {
                const auto slot = (self.head + self.count++) % self.pending.size();
                self.pending[slot] = {top,gui.hwndFocus,vk,k.scanCode,GetKeyboardLayout(tid),
                                      down(VK_SHIFT), (GetKeyState(VK_CAPITAL) & 1) != 0};
                if (!PostMessageW(self.sink, change, 0, 0)) self.reset();
            }
        }
    }
    return CallNextHookEx(nullptr, code, msg, data);
}
void Expander::configure(HWND hwnd, Store& db) {
    stop();
    matcher.setRules(db.load());
    if (!matcher.activeRuleCount()) return;
    check(!active);
    sink = hwnd;
    store = &db;
    const auto module = GetModuleHandleW(nullptr);
    constexpr DWORD hookFlags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, onKey, module, 0);
    mouse = SetWindowsHookExW(WH_MOUSE_LL, onMouse, module, 0);
    foreground = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, onFocus, 0, 0, hookFlags);
    focusChange = SetWinEventHook(EVENT_OBJECT_FOCUS, EVENT_OBJECT_FOCUS, nullptr, onFocus, 0, 0, hookFlags);
    if (!keyboard || !mouse || !foreground || !focusChange) {
        stop();
        check(false);
    }
    active = this;
    invalidateFocus();
}
void Expander::unhook() noexcept {
    if (active == this) active = nullptr;
    if (keyboard) UnhookWindowsHookEx(std::exchange(keyboard, nullptr));
    if (mouse) UnhookWindowsHookEx(std::exchange(mouse, nullptr));
    if (foreground) UnhookWinEvent(std::exchange(foreground, nullptr));
    if (focusChange) UnhookWinEvent(std::exchange(focusChange, nullptr));
}
void Expander::stop() noexcept {
    unhook();
    // Restore can drain a timer and retry OpenClipboard. Keep it off the hook path.
    temporary.stop();
    shutdownUiaProbe();
    store = nullptr;
    sink = nullptr;
    invalidateFocus();
}
void Expander::changed() {
    while (count) {
        const auto stroke = std::exchange(pending[head], Stroke{});
        head = (head + 1) % pending.size();
        --count;
        const auto ticket = generation;
        const auto target = platform_win::CaptureFocusSnapshot();
        if (target.window != stroke.top || target.focus != stroke.focus ||
            !safe(target) || ticket != generation) {
            invalidateFocus();
            return;
        }
        if (stroke.vk == VK_BACK) {
            matcher.backspace();
            continue;
        }
        BYTE state[256]{};
        state[VK_SHIFT] = stroke.shift ? 0x80 : 0;
        state[VK_CAPITAL] = stroke.caps ? 1 : 0;
        wchar_t text[8]{};
        const auto n = ToUnicodeEx(stroke.vk, stroke.scan, state, text, 8, 4, stroke.layout);
        if (n <= 0 || n > 8) { matcher.clear(); continue; }
        for (int i = 0; i < n; ++i) {
            auto result = matcher.pushChar(text[i]);
            // Never backspace over a later physical key while a provider was busy.
            if (result && i + 1 == n && !count) apply(*result, target);
        }
    }
}
}

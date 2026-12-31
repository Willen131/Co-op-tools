// Purpose: Passive, on-demand keyboard and pointer input for presentation overlays
// Entry: PresentationInput
// Layer: L4 present_assist (private)
// Thread: UI message pump, no allocation or rendering in low-level callbacks
// Ownership: UI-owned hooks, fixed ephemeral buffer and message-only window
// License: GPL-3.0
#pragma once
#include "keycast_overlay.h"
#include <coop/PhysicalInput.h>
#include "spotlight_overlay.h"
#include "presentation_monitor.h"
#include <array>
#include <bitset>

namespace coop::present_assist::detail {

struct PresentationEvent {
    UINT message{};
    POINT point{};
    int delta{};
    DWORD vk{}, mods{};
    HWND focus{};
    DWORD time{};
    uint64_t uiaEpoch{};
    bool altGr{};
    bool capturedWhilePassword{};
    HWND foreground{};
    uint64_t modeEpoch{}, focusEpoch{};
    bool repeat{}, alone{};
};

inline DWORD physicalVk(const KBDLLHOOKSTRUCT& k) noexcept {
    const bool extended = (k.flags & LLKHF_EXTENDED) != 0;
    if (k.vkCode == VK_CONTROL) return extended ? VK_RCONTROL : VK_LCONTROL;
    if (k.vkCode == VK_MENU) return extended ? VK_RMENU : VK_LMENU;
    if (k.vkCode == VK_SHIFT) return k.scanCode == 0x36 ? VK_RSHIFT : VK_LSHIFT;
    return k.vkCode;
}

inline KeyEventInfo keyInfo(const PresentationEvent& e) {
    const bool ctrl = (e.mods & MOD_CONTROL) != 0;
    const bool alt = (e.mods & MOD_ALT) != 0;
    const bool shift = (e.mods & MOD_SHIFT) != 0;
    const bool win = (e.mods & MOD_WIN) != 0;
    return {e.vk, ctrl, alt, shift, win, false, {}, e.altGr};
}

template<class Overlay>
void routePointer(Overlay& overlay, const PresentationEvent& e) {
    switch (e.message) {
    case WM_MOUSEMOVE: overlay.onCursorMove(e.point); break;
    case WM_MOUSEWHEEL: if (e.mods & MOD_CONTROL) overlay.onMouseWheelZoom(e.delta); break;
    case WM_LBUTTONDOWN: overlay.onClickRipple(0, e.point); break;
    case WM_RBUTTONDOWN: overlay.onClickRipple(1, e.point); break;
    case WM_MBUTTONDOWN: overlay.onClickRipple(2, e.point); break;
    }
}

class PresentationInput {
public:
    PresentationInput(SpotlightOverlay& spot, KeycastOverlay& keys,
                      decltype(&SetWindowsHookExW) install = SetWindowsHookExW,
                      decltype(&UnhookWindowsHookEx) uninstall = UnhookWindowsHookEx)
        : spot_(spot), keys_(keys), install_(install), uninstall_(uninstall) {}
    PresentationInput(const PresentationInput&) = delete;
    PresentationInput& operator=(const PresentationInput&) = delete;
    ~PresentationInput() {
        syncFocusHooks(false);
        KeycastEngine::setFocusTrackingActive(false);
        enable(false, false);
        if (window_) DestroyWindow(window_);
    }

    std::function<void(POINT)> toggle;
    void setFilterMode(KeycastFilterMode mode) noexcept {
        if (mode == filterMode_) return;
        filterMode_ = mode;
        ++modeEpoch_;
        candidate_ = {};
    }
    void resetGesture() noexcept {
        ++gestureEpoch_;
        ++generation_;
        resetEdges();
        clear();
        overflowed_ = false;
        barrierHwnd_ = nullptr;
        barrierEpoch_ = 0;
        barrierUntilMs_ = 0;
        ctrl_ = {};
        second_ = false;
        shake_.reset();
    }
    void configure(bool keycast, bool doubleCtrl, bool shake, bool wheel = false) noexcept {
        keycast_ = keycast;
        KeycastEngine::setFocusTrackingActive(keycast);
        if (keycast) KeycastEngine::warmFocus();
        syncFocusHooks(keycast, wheel);
        doubleCtrl_ = doubleCtrl;
        shakeEnabled_ = shake;
        wheelEnabled_ = wheel;
        resetGesture();
    }

    bool enable(bool keyboard, bool mouse) noexcept {
        if ((keyboard || mouse) && !ensureWindow()) return false;
        if (keyboard != static_cast<bool>(keyboard_) || mouse != static_cast<bool>(mouse_)) {
            ++generation_;
            resetEdges();
            clear();
        }
        const bool hadKeys = keyboard_ != nullptr;
        PresentationInput* const prevCurrent = current_;
        if (keyboard || mouse) current_ = this;
        if (keyboard && !keyboard_) {
            keyboard_ = install_(WH_KEYBOARD_LL, keyboardProc, GetModuleHandleW(nullptr), 0);
            if (!keyboard_) {
                if (!mouse_) current_ = prevCurrent;
                return false;
            }
        }
        if (mouse && !mouse_) {
            mouse_ = install_(WH_MOUSE_LL, mouseProc, GetModuleHandleW(nullptr), 0);
            if (!mouse_) {
                if (!hadKeys) remove(keyboard_);
                if (!keyboard_) current_ = prevCurrent;
                return false;
            }
        }
        if (!keyboard) remove(keyboard_);
        if (!mouse) remove(mouse_);
        if (!keyboard_) {
            syncFocusHooks(false);
            KeycastEngine::setFocusTrackingActive(false);
        }
        if (!keyboard_ && !mouse_ && current_ == this) current_ = nullptr;
        return true;
    }

private:
    static constexpr UINT wake = WM_APP + 313;
    static constexpr UINT fallback = WM_APP + 316;
    DoubleCtrlMachine ctrl_;
    ShakeDetector shake_;
    unsigned gestureEpoch_{};
    DWORD secondDown_{};
    bool second_{}, keycast_{}, doubleCtrl_{}, shakeEnabled_{}, wheelEnabled_{};
    inline static thread_local PresentationInput* current_{};
    SpotlightOverlay& spot_;
    KeycastOverlay& keys_;
    HWND window_{};
    HHOOK keyboard_{}, mouse_{};
    HWINEVENTHOOK focusHook_{}, fgHook_{};
    HWND barrierHwnd_{};
    uint64_t barrierEpoch_{};
    uint64_t barrierUntilMs_{};
    bool overflowed_{};
    decltype(&SetWindowsHookExW) install_;
    decltype(&UnhookWindowsHookEx) uninstall_;
    unsigned generation_{};
    bool draining_{false};
    static constexpr size_t kMouseMoveCap = 192;
    std::array<PresentationEvent, 256> events_{};
    size_t count_{};
    KeycastFilterMode filterMode_{KeycastFilterMode::ShortcutsAndConfirm};
    uint64_t modeEpoch_{}, focusEpoch_{};
    uint64_t candidatePrivacyEpoch_{};
    std::bitset<256> held_;
    PresentationEvent candidate_{};

    void resetEdges() noexcept {
        ++modeEpoch_;
        candidate_ = {};
        held_.reset();
    }
    void lostEvent() noexcept {
        ++generation_;
        resetEdges();
        overflowed_ = true;
    }

    void remove(HHOOK& hook) noexcept {
        HHOOK h = hook;
        hook = nullptr;
        if (h) uninstall_(h);
    }
    void clear() noexcept {
        SecureZeroMemory(events_.data(), sizeof(events_));
        count_ = 0;
    }
    bool ensureWindow() noexcept {
        if (current_ && current_ != this) return false;
        if (window_) return true;
        WNDCLASSW wc{};
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpfnWndProc = windowProc;
        wc.lpszClassName = L"CoopTools.PresentationInput";
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        window_ = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0,
                                  HWND_MESSAGE, nullptr, wc.hInstance, this);
        return window_ != nullptr;
    }
    void syncFocusHooks(bool active, bool spotlight = false) noexcept {
        if (active) {
            if (!focusHook_) {
                focusHook_ = SetWinEventHook(
                    EVENT_OBJECT_FOCUS, EVENT_OBJECT_FOCUS, nullptr, focusEventProc,
                    0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            }
        } else if (focusHook_) {
            UnhookWinEvent(focusHook_);
            focusHook_ = nullptr;
        }
        if (active || spotlight) {
            if (!fgHook_) {
                fgHook_ = SetWinEventHook(
                    EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, focusEventProc,
                    0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            }
            return;
        }
        if (fgHook_) { UnhookWinEvent(fgHook_); fgHook_ = nullptr; }
    }
    static void CALLBACK focusEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject,
                                        LONG, DWORD, DWORD) noexcept {
        if (!current_ || !hwnd) return;
        if (event == EVENT_SYSTEM_FOREGROUND && current_->wheelEnabled_ &&
            current_->spot_.isShowing() && current_->spot_.shouldBypassFullscreen()) {
            current_->spot_.easeOut();
        }
        if (!current_ || !current_->keycast_) return;
        ++current_->focusEpoch_;
        current_->candidate_ = {};
        if (event == EVENT_OBJECT_FOCUS && idObject != OBJID_CLIENT) return;
        if (event == EVENT_SYSTEM_FOREGROUND && hwnd != current_->barrierHwnd_) {
            current_->barrierHwnd_ = nullptr;
        }
        const HWND fg = GetForegroundWindow();
        if (KeycastEngine::protectedProcess(hwnd) ||
            (KeycastEngine::isNativeEditWindow(hwnd) && (GetWindowLongPtrW(hwnd, GWL_STYLE) & ES_PASSWORD))) {
            KeycastEngine::notifyPasswordObserved(hwnd, fg ? fg : hwnd, GetTickCount());
            current_->keys_.dismiss();
        }
    }
    void enqueue(PresentationEvent event) noexcept {
        if (event.message == WM_MOUSEMOVE) {
            if (count_ && events_[count_ - 1].message == WM_MOUSEMOVE) {
                events_[count_ - 1] = event;
                return;
            }
            // Reserve tail slots for keyboard/click events so high-rate mouse
            // movement cannot starve or overflow Keycast keystrokes.
            if (count_ >= kMouseMoveCap) {
                for (size_t i = count_; i > 0; --i) {
                    if (events_[i - 1].message == WM_MOUSEMOVE) {
                        events_[i - 1] = event;
                        return;
                    }
                }
                return;
            }
        }
        if (count_ == events_.size()) {
            if (keycast_) {
                lostEvent();
                if (window_) PostMessageW(window_, wake, 0, 0);
            }
            return;
        }
        if (!count_ && !PostMessageW(window_, wake, 0, 0)) {
            if (keycast_) lostEvent();
            return;
        }
        events_[count_++] = event;
    }
    static HWND focusForForeground(HWND fg) noexcept {
        if (!fg || !IsWindow(fg)) return nullptr;
        GUITHREADINFO info{sizeof(info)};
        const DWORD tid = GetWindowThreadProcessId(fg, nullptr);
        if (!tid || !GetGUIThreadInfo(tid, &info)) return nullptr;
        return info.hwndFocus ? info.hwndFocus : fg;
    }
    static LRESULT CALLBACK keyboardProc(int code, WPARAM msg, LPARAM lp) noexcept {
        if (code == HC_ACTION && current_ && current_->keyboard_ &&
            (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP)) {
            const auto& k = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
            if (physical_input::keyboard(physical_input::Consumer::Presentation,k)) {
                const HWND fg = current_->keycast_ ? GetForegroundWindow() : nullptr;
                const HWND target = current_->keycast_ ? focusForForeground(fg) : nullptr;
                const auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
                const DWORD physical = physicalVk(k);
                const DWORD family = modifierFamily(physical);
                DWORD mods = family;
                const auto& pressed = current_->held_;
                if (down(VK_CONTROL) || pressed[VK_LCONTROL] || pressed[VK_RCONTROL]) mods |= MOD_CONTROL;
                if (down(VK_MENU) || pressed[VK_LMENU] || pressed[VK_RMENU]) mods |= MOD_ALT;
                if (down(VK_SHIFT) || pressed[VK_LSHIFT] || pressed[VK_RSHIFT]) mods |= MOD_SHIFT;
                if (down(VK_LWIN) || down(VK_RWIN) || pressed[VK_LWIN] || pressed[VK_RWIN]) mods |= MOD_WIN;
                const bool rAlt = down(VK_RMENU) || physical == VK_RMENU || pressed[VK_RMENU];
                const bool altGr = rAlt && (mods & MOD_CONTROL) && !(mods & MOD_WIN);
                const DWORD vk = current_->keycast_ || family == MOD_CONTROL || physical == VK_ESCAPE
                    ? physical : VK_NONAME;
                const uint64_t uiaEpoch = current_->keycast_ ? KeycastEngine::currentFocusEpoch() : 0;
                const bool inPwd = current_->keycast_ && KeycastEngine::isCurrentlyInPasswordStateFor(target, fg);
                PresentationEvent event{static_cast<UINT>(msg), {}, 0, vk, mods, target, k.time,
                    uiaEpoch, altGr, inPwd, fg, current_->modeEpoch_, current_->focusEpoch_};
                if (current_->keycast_ && vk && vk < 256) {
                    auto& held = current_->held_;
                    const bool press = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
                    const bool prior = held[vk];
                    // LL hooks run before the async state update. Also suppress a
                    // key already down when we installed or recovered the hook.
                    event.repeat = press && (prior || down(static_cast<int>(vk)));
                    held[vk] = false;
                    const bool sameFamilyHeld = press && family && (
                        (family == MOD_CONTROL && down(VK_CONTROL)) ||
                        (family == MOD_ALT && down(VK_MENU)) ||
                        (family == MOD_SHIFT && down(VK_SHIFT)) ||
                        (family == MOD_WIN && (down(VK_LWIN) || down(VK_RWIN))));
                    event.alone = held.none() && !(mods & ~family) && (press || prior) &&
                                  (!sameFamilyHeld || prior);
                    held[vk] = press;
                }
                current_->enqueue(event);
            }
        }
        return CallNextHookEx(nullptr, code, msg, lp);
    }
    static LRESULT CALLBACK mouseProc(int code, WPARAM msg, LPARAM lp) noexcept {
        if (code == HC_ACTION && current_ && current_->mouse_ &&
            (msg == WM_MOUSEMOVE || msg == WM_MOUSEWHEEL || msg == WM_LBUTTONDOWN ||
             msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN)) {
            const auto& m = *reinterpret_cast<const MSLLHOOKSTRUCT*>(lp);
            if (physical_input::mouse(physical_input::Consumer::Presentation,m,msg)) {
                if (msg == WM_MOUSEWHEEL && current_->keys_.forwardWheel(m.pt, m.mouseData)) return 1;
                const bool wheel = msg == WM_MOUSEWHEEL && current_->wheelEnabled_ &&
                    (GetAsyncKeyState(VK_CONTROL) & 0x8000) && current_->spot_.isMagApiAvailable();
                if (wheel || msg != WM_MOUSEWHEEL) {
                    current_->enqueue({static_cast<UINT>(msg), m.pt, GET_WHEEL_DELTA_WPARAM(m.mouseData), 0,
                        wheel ? DWORD{MOD_CONTROL} : 0u, nullptr, m.time});
                    if (wheel) return 1;
                }
            }
        }
        return CallNextHookEx(nullptr, code, msg, lp);
    }
    void handleKey(const PresentationEvent& e) {
        const bool down = e.message == WM_KEYDOWN || e.message == WM_SYSKEYDOWN;
        const bool ctrl = e.vk == VK_CONTROL || e.vk == VK_LCONTROL || e.vk == VK_RCONTROL;
        if (down && (!ctrl || (e.mods & ~MOD_CONTROL))) second_ = false;
        if (doubleCtrl_ && ctrl_.feed(e.vk, down, e.time) && !(e.mods & ~MOD_CONTROL)) {
            second_ = true;
            secondDown_=e.time;
        }
        if (!down && ctrl && second_) {
            second_ = false;
            // Host posts its toggle on release. Give it first refusal in either hook order.
            const int32_t ctrlDelta = static_cast<int32_t>(e.time - secondDown_);
            if (ctrlDelta >= 0 && ctrlDelta <= 250) PostMessageW(window_, fallback, gestureEpoch_, 0);
        }
        if (down && e.vk == VK_ESCAPE && keys_.isRepositionMode()) {
            keys_.setRepositionMode(false);
            return;
        }
        if (down && e.vk == VK_ESCAPE && spot_.isShowing()) spot_.easeOut();
        if (!keycast_ || e.modeEpoch != modeEpoch_) return;
        const bool modifier = modifierFamily(e.vk) != 0;
        const bool match = modifier && candidate_.vk == e.vk && e.alone && !e.altGr &&
            candidatePrivacyEpoch_ == keys_.privacyEpoch() &&
            candidate_.foreground == e.foreground && candidate_.focus == e.focus &&
            candidate_.uiaEpoch == e.uiaEpoch && candidate_.focusEpoch == e.focusEpoch;
        if (!match || !down) candidate_ = {};
        if (!down && !match && !e.capturedWhilePassword) return;
        auto key = keyInfo(e);
        key.singleModifierRelease = !down && match;
        const bool altGr = KeycastEngine::isAltGr(key);
        const bool quick = KeycastEngine::shortcut(key) && !altGr;
        const HWND fg = GetForegroundWindow();
        const HWND curFocus = focusForForeground(fg);
        const bool nativeLeaf = e.focus && KeycastEngine::isNativeLeafFocusWindow(e.focus);
        const bool isFocusNav = e.vk == VK_TAB || e.vk == VK_RETURN || e.vk == VK_F6 ||
                                (key.alt && e.vk == 'D') || (key.ctrl && e.vk == 'L');
        if (!e.focus || e.capturedWhilePassword || KeycastEngine::protectedProcess(e.focus) ||
            (modifier && (e.focusEpoch != focusEpoch_ || fg != e.foreground ||
                          e.uiaEpoch != KeycastEngine::currentFocusEpoch())) ||
            KeycastEngine::isPasswordExitStale(fg, e.time) ||
            (!nativeLeaf && e.uiaEpoch != 0 && KeycastEngine::currentFocusEpoch() != e.uiaEpoch) ||
            (!quick && curFocus != e.focus)) {
            candidate_ = {};
            keys_.dismiss();
            return;
        }
        const uint64_t now64 = GetTickCount64();
        if (!nativeLeaf && fg && barrierHwnd_ && barrierHwnd_ == fg) {
            if (KeycastEngine::currentFocusEpoch() != barrierEpoch_) {
                barrierHwnd_ = nullptr;
            } else if (now64 < barrierUntilMs_) {
                candidate_ = {};
                keys_.dismiss();
                return;
            } else {
                barrierHwnd_ = nullptr;
            }
        }
        if (isFocusNav && !nativeLeaf && fg) {
            barrierHwnd_ = fg;
            barrierEpoch_ = e.uiaEpoch ? e.uiaEpoch : KeycastEngine::currentFocusEpoch();
            barrierUntilMs_ = now64 + 120;
        }
        const int32_t ageMs = static_cast<int32_t>(GetTickCount() - e.time);
        if (ageMs >= 500 || ageMs < -5000 || e.modeEpoch != modeEpoch_) {
            candidate_ = {};
            return;
        }
        if (e.repeat) return;
        if (modifier && down) {
            if (!e.alone || altGr || filterMode_ != KeycastFilterMode::WithSingleModifiers) return;
            // Even an empty overlay must verify the press. A later release
            // must never turn an unknown/password press into a visible key.
            const auto privacyEpoch = keys_.privacyEpoch();
            if (KeycastEngine::isFocusedControlPasswordBox(fg) ||
                privacyEpoch != keys_.privacyEpoch() ||
                fg != GetForegroundWindow() || focusForForeground(fg) != e.focus ||
                e.uiaEpoch != KeycastEngine::currentFocusEpoch() ||
                e.focusEpoch != focusEpoch_ || e.modeEpoch != modeEpoch_) {
                candidate_ = {};
                keys_.dismiss();
                return;
            }
            candidate_ = e;
            candidatePrivacyEpoch_ = privacyEpoch;
            return;
        }
        if (!down && (!key.singleModifierRelease || filterMode_ != KeycastFilterMode::WithSingleModifiers ||
                      e.focusEpoch != focusEpoch_)) return;
        keys_.pushKeyEvent(key, e.focus, e.uiaEpoch);
    }
    void drain() {
        // Rendering and accessibility calls may pump nested messages.
        // Serialize reentrant wakes so queued events preserve strict FIFO order.
        if (draining_) return;
        draining_ = true;
        struct DrainGuard { bool& f; ~DrainGuard() { f = false; } } guard{draining_};
        while (count_ || overflowed_) {
            if (overflowed_) {
                overflowed_ = false;
                resetEdges();
                clear();
                keys_.dismiss();
                break;
            }
            const auto epoch = generation_;
            const size_t n = count_;
            auto batch = events_;
            struct Erase {
                void* data;
                size_t size;
                ~Erase() { SecureZeroMemory(data, size); }
            } erase{batch.data(), sizeof(batch)};
            clear();
            for (size_t i = 0; i < n && epoch == generation_; ++i) {
                const auto& e = batch[i];
                if (e.vk) {
                    if (keyboard_) handleKey(e);
                } else if (mouse_) {
                    if (e.message != WM_MOUSEMOVE) candidate_ = {};
                    if (keycast_ && (e.message == WM_LBUTTONDOWN || e.message == WM_RBUTTONDOWN)) {
                        const HWND fg = GetForegroundWindow();
                        const HWND cur = focusForForeground(fg);
                        if (fg && (!cur || !KeycastEngine::isNativeLeafFocusWindow(cur))) {
                            barrierHwnd_ = fg;
                            barrierEpoch_ = KeycastEngine::currentFocusEpoch();
                            barrierUntilMs_ = GetTickCount64() + 120;
                        }
                    }
                    if (shakeEnabled_ && e.message == WM_MOUSEMOVE &&
                        shake_.feed(e.point.x, e.point.y, monitorScaleForPoint(e.point), e.time) &&
                        !spot_.isShowing() && toggle) toggle(e.point);
                    if (!spot_.isShowing()) continue;
                    if (e.message != WM_MOUSEMOVE && e.message != WM_MOUSEWHEEL &&
                        spot_.getSettings().mode == SpotlightMode::Spotlight) spot_.easeOut();
                    else routePointer(spot_, e);
                }
            }
            if (epoch != generation_) break;
        }
    }
    static LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
        if (msg == WM_NCCREATE) SetWindowLongPtrW(hwnd, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        if (msg == WM_NCDESTROY) {
            auto* self = reinterpret_cast<PresentationInput*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            if (self && self->window_ == hwnd) self->window_ = nullptr;
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        if (msg == fallback) {
            auto* self = reinterpret_cast<PresentationInput*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            POINT pt{};
            if (self && self == current_ && wp == self->gestureEpoch_ && self->toggle && GetCursorPos(&pt)) {
                try { self->toggle(pt); } catch (...) {}
            }
            return 0;
        }
        if (msg == wake) {
            auto* self = reinterpret_cast<PresentationInput*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (self && self == current_) {
                try { self->drain(); } catch (...) {
                    self->resetEdges();
                    self->clear();
                    self->keys_.dismiss();
                }
            }
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};
} // namespace coop::present_assist::detail

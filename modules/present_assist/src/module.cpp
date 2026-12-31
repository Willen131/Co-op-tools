// Purpose: CommandBus integration for present_assist domain (Spotlight=16, Keycast=17)
// Entry: coop::present_assist::Register
// Layer: L4 present_assist
// Thread: UI thread
// Ownership: CommandBus owns registered modules; shared domain state via shared_ptr
// License: GPL-3.0
#include "../register.h"
#include "presentation_input.h"
#include <charconv>
#include <cmath>
#include <memory>
#include <string>

namespace coop::present_assist {
namespace {
using namespace detail;

std::string trimA(std::string_view sv) {
    size_t a = 0, b = sv.size();
    while (a < b && static_cast<unsigned char>(sv[a]) <= ' ') ++a;
    while (b > a && static_cast<unsigned char>(sv[b - 1]) <= ' ') --b;
    return std::string(sv.substr(a, b - a));
}

bool parseThemePayload(std::string_view payload,
                       coop::ui_d2d::ThemeAccent& outAccent,
                       coop::ui_d2d::ThemeMode& outMode) noexcept {
    if (!payload.starts_with("theme ")) return false;
    std::string rest(payload.substr(6));
    const size_t sp = rest.find(' ');
    if (sp == std::string::npos) return false;
    std::string a = trimA(std::string_view(rest).substr(0, sp));
    std::string m = trimA(std::string_view(rest).substr(sp + 1));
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
    SpotlightOverlay spotlight;
    KeycastOverlay keycast;
    PresentationInput input;
    bool keysEnabled{}, privacy{}, mouseEnabled{};
    bool shakeArmed{}, ctrlArmed{}, suspended{}, doubleCtrlEnabled{true};
    bool hooksStopped{};
    bool keycastToastActive_{}, spotlightToastActive_{};
    uint64_t keycastToastMs_{}, spotlightToastMs_{};

    static void clearOwnedToast(bool& active, uint64_t& ms) noexcept {
        if (!active) return;
        active = false;
        if (GetTickCount64() - ms < 2400) {
            coop::ui_d2d::GlobalToastHud().Hide();
        }
        ms = 0;
    }

    bool syncHooks(bool keys, bool active) noexcept {
        if (hooksStopped) return true;
        const bool ctrl = !suspended && (active || ctrlArmed);
        const bool shake = !suspended && shakeArmed;
        const bool positioning = keycast.isRepositionMode();
        if (!input.enable(keys || ctrl || positioning, active || shake || positioning)) return false;
        input.configure(keys && !positioning, ctrl && doubleCtrlEnabled, shake, active);
        return true;
    }

    Status toggleSpotlight(POINT point) {
        input.resetGesture();
        if (!mouseEnabled) return showSpotlight(point);
        spotlight.easeOut();
        return Status::Ok;
    }

    DomainState(decltype(&SetWindowsHookExW) install = SetWindowsHookExW,
                decltype(&UnhookWindowsHookEx) uninstall = UnhookWindowsHookEx)
        : input(spotlight, keycast, install, uninstall) {
        keycast.onRepositionEnd = [this]() noexcept {
            (void)syncHooks(keysEnabled && !privacy, mouseEnabled);
        };
        input.toggle = [this](POINT point) { (void)toggleSpotlight(point); };
        spotlight.setOnDismissed([this]() {
            if (!mouseEnabled) return;
            mouseEnabled = false;
            (void)syncHooks(keysEnabled && !privacy, false);
        });
    }

    ~DomainState() { keycast.onRepositionEnd = {}; }

    void shutdownHooks(bool deferOverlays = false) noexcept {
        if (hooksStopped) return;
        hooksStopped = true;
        keysEnabled = privacy = mouseEnabled = false;
        shakeArmed = ctrlArmed = doubleCtrlEnabled = false;
        (void)input.enable(false, false);
        input.configure(false, false, false, false);
        // Overlay dismissal may join the zoom worker. During bus shutdown the
        // dismissal sweep owns that work, even if a second stop arrives first.
        if (!deferOverlays) {
            spotlight.dismiss();
            keycast.dismiss();
        }
    }

    Status reposition(bool active) {
        if (active && privacy) return Status::Unsupported;
        if (active == keycast.isRepositionMode()) return Status::Ok;
        if (!keycast.setRepositionMode(active)) return Status::Failed;
        if (active && !syncHooks(keysEnabled && !privacy, mouseEnabled)) {
            keycast.dismiss();
            return Status::Failed;
        }
        return Status::Ok;
    }

    Status setKeys(bool enabled, bool paused, bool allowToast = false) {
        const bool wasEnabled = keysEnabled;
        auto settings = keycast.getSettings();
        settings.enabled = enabled;
        if (!enabled || paused) {
            keycast.dismiss();
            keysEnabled = enabled;
            privacy = paused;
            keycast.setSettings(settings);
            keycast.setPrivacyPaused(paused);
            if (!enabled) clearOwnedToast(keycastToastActive_, keycastToastMs_);
            if (!syncHooks(false, mouseEnabled)) {
                (void)coop::ui_d2d::ShowGlobalToastKey("common.failed", {coop::ui_d2d::ToastTone::Error});
                return Status::Failed;
            }
            return Status::Ok;
        }
        if (!syncHooks(true, mouseEnabled)) {
            (void)coop::ui_d2d::ShowGlobalToastKey("common.failed", {coop::ui_d2d::ToastTone::Error});
            return Status::Failed;
        }
        keysEnabled = true;
        privacy = false;
        keycast.setSettings(settings);
        keycast.setPrivacyPaused(false);
        if (allowToast && !wasEnabled) {
            if (coop::ui_d2d::ShowGlobalToastKey("toast.keycast.on", {coop::ui_d2d::ToastTone::Accent})) {
                keycastToastActive_ = true;
                keycastToastMs_ = GetTickCount64();
            }
        }
        return Status::Ok;
    }
    void stopKeys() noexcept {
        keycast.dismiss();
        if (hooksStopped) return;
        keysEnabled = false;
        try {
            auto settings = keycast.getSettings();
            settings.enabled = false;
            keycast.setSettings(settings);
        } catch (...) {}
        clearOwnedToast(keycastToastActive_, keycastToastMs_);
        (void)syncHooks(false, mouseEnabled);
    }
    void stopSpotlight() noexcept {
        spotlight.dismiss();
        if (hooksStopped) return;
        mouseEnabled = false;
        clearOwnedToast(spotlightToastActive_, spotlightToastMs_);
        (void)syncHooks(keysEnabled && !privacy, false);
    }
    Status showSpotlight(POINT point) {
        if (spotlight.shouldBypassFullscreen()) {
            if (mouseEnabled) stopSpotlight();
            return Status::Ok;
        }
        if (!syncHooks(keysEnabled && !privacy, true)) {
            (void)coop::ui_d2d::ShowGlobalToastKey("common.failed", {coop::ui_d2d::ToastTone::Error});
            return Status::Failed;
        }
        mouseEnabled = true;
        try {
            if (spotlight.trigger(point)) {
                if (coop::ui_d2d::ShowGlobalToastKey("toast.spotlight.on", {coop::ui_d2d::ToastTone::Accent})) {
                    spotlightToastActive_ = true;
                    spotlightToastMs_ = GetTickCount64();
                }
                return Status::Ok;
            }
        } catch (...) {}
        stopSpotlight();
        (void)coop::ui_d2d::ShowGlobalToastKey("common.failed", {coop::ui_d2d::ToastTone::Error});
        return Status::Failed;
    }

    void applyTheme(coop::ui_d2d::ThemeAccent a, coop::ui_d2d::ThemeMode m) noexcept {
        spotlight.setTheme(a, m);
        keycast.setTheme(a, m);
    }
};

class SpotlightModule final : public IToolModule {
public:
    explicit SpotlightModule(std::shared_ptr<DomainState> s) : state_(std::move(s)) {}

    void OnUnhook() noexcept override { state_->shutdownHooks(true); }
    Status OnSummon(const Summon& cmd) noexcept override {
        if (cmd.payload == "stop") { state_->shutdownHooks(); return Status::Ok; }
        if (state_->hooksStopped) return Status::Busy;
        try {
            if (cmd.payload.size() > 4096 || cmd.payload.find('\0') != std::string_view::npos) {
                return Status::InvalidArgument;
            }
            const std::string p = trimA(cmd.payload);
            coop::ui_d2d::ThemeAccent a{};
            coop::ui_d2d::ThemeMode m{};
            if (parseThemePayload(p, a, m)) { state_->applyTheme(a, m); return Status::Ok; }
            POINT pt{}; GetCursorPos(&pt);
            if (p.empty() || p == "toggle") return state_->toggleSpotlight(pt);
            if (p == "shake on" || p == "shake off" || p == "double_ctrl on" || p == "double_ctrl off") {
                const bool shake = p.starts_with("shake ");
                bool& armed = shake ? state_->shakeArmed : state_->ctrlArmed;
                const bool before = armed;
                armed = p.ends_with(" on");
                const bool previousCtrl = state_->doubleCtrlEnabled;
                if (!shake) state_->doubleCtrlEnabled = armed;
                if (!state_->syncHooks(state_->keysEnabled && !state_->privacy, state_->mouseEnabled)) {
                    armed = before;
                    state_->doubleCtrlEnabled = previousCtrl;
                    return Status::Failed;
                }
                auto settings = state_->spotlight.getSettings();
                if (shake) settings.triggerShakeMouse = armed;
                else settings.triggerDoubleCtrl = armed;
                state_->spotlight.setSettings(settings);
                return Status::Ok;
            }
            if (p == "ripple on" || p == "ripple off") {
                auto settings = state_->spotlight.getSettings();
                settings.clickRippleEnabled = p == "ripple on";
                state_->spotlight.setSettings(settings);
                return Status::Ok;
            }
            if (p == "hide" || p == "dismiss") { state_->stopSpotlight(); return Status::Ok; }
            if (p == "show" || p == "spotlight") {
                auto s = state_->spotlight.getSettings();
                s.mode = SpotlightMode::Spotlight;
                state_->spotlight.setSettings(s);
                return state_->showSpotlight(pt);
            }
            if (p == "zoom" || p == "cinema_zoom") {
                auto s = state_->spotlight.getSettings();
                s.mode = SpotlightMode::CinemaZoom;
                state_->spotlight.setSettings(s);
                return state_->showSpotlight(pt);
            }
            if (p == "zoom_ring") {
                auto s = state_->spotlight.getSettings();
                s.mode = SpotlightMode::CinemaZoomRing;
                state_->spotlight.setSettings(s);
                return state_->showSpotlight(pt);
            }
            if (p.starts_with("zoom ")) {
                const std::string arg = trimA(std::string_view(p).substr(5));
                float factor = 0.0f;
                const auto [ptr, ec] = std::from_chars(arg.data(), arg.data() + arg.size(), factor);
                if (ec != std::errc{} || ptr != arg.data() + arg.size() || !std::isfinite(factor) ||
                    factor < 1.0f || factor > 8.0f) {
                    return Status::InvalidArgument;
                }
                auto s = state_->spotlight.getSettings();
                s.zoomLevel = SpotlightEngine::sanitizeZoomLevel(factor);
                state_->spotlight.setSettings(s);
                return Status::Ok;
            }
            return Status::InvalidArgument;
        } catch (...) { return Status::Failed; }
    }

    void OnDismiss() noexcept override { state_->stopSpotlight(); }
    void OnTrimMemory(TrimLevel level) noexcept override {
        if (level == TrimLevel::Critical) {
            state_->stopSpotlight();
            state_->spotlight.releaseDeviceResources();
        }
    }
    void OnPowerStateChange(PowerState state) noexcept override {
        if (state == PowerState::Suspend) {
            state_->suspended = true;
            state_->stopSpotlight();
        } else if (state == PowerState::Resume) {
            state_->suspended = false;
            state_->syncHooks(state_->keysEnabled && !state_->privacy, false);
        }
    }

private:
    std::shared_ptr<DomainState> state_;
};

class KeycastModule final : public IToolModule {
public:
    explicit KeycastModule(std::shared_ptr<DomainState> s) : state_(std::move(s)) {}

    void OnUnhook() noexcept override { state_->shutdownHooks(true); }
    Status OnSummon(const Summon& cmd) noexcept override {
        if (cmd.payload == "stop") { state_->shutdownHooks(); return Status::Ok; }
        if (state_->hooksStopped) return Status::Busy;
        try {
            if (cmd.payload.size() > 4096 || cmd.payload.find('\0') != std::string_view::npos) {
                return Status::InvalidArgument;
            }
            const std::string p = trimA(cmd.payload);
            coop::ui_d2d::ThemeAccent a{};
            coop::ui_d2d::ThemeMode m{};
            if (parseThemePayload(p, a, m)) { state_->applyTheme(a, m); return Status::Ok; }
            auto s = state_->keycast.getSettings();
            if (p.empty() || p == "toggle") {
                return state_->setKeys(!state_->keysEnabled, state_->privacy, !state_->keysEnabled);
            }
            if (p == "show" || p == "enable") return state_->setKeys(true, state_->privacy, false);
            if (p == "hide" || p == "disable" || p == "dismiss") {
                return state_->setKeys(false, state_->privacy, false);
            }
            if (p == "preview" || p.starts_with("preview ")) {
                if (state_->privacy) return Status::Unsupported;
                const auto combo = p == "preview" ? "Ctrl+Shift+K" : trimA(std::string_view(p).substr(8));
                if (KeycastEngine::splitComboTokens(combo).empty()) return Status::InvalidArgument;
                return state_->keycast.preview(combo) ? Status::Ok : Status::Failed;
            }
            if (p == "reposition on" || p == "reposition off" || p == "reposition toggle") {
                return state_->reposition(p == "reposition toggle" ? !state_->keycast.isRepositionMode()
                                                                   : p == "reposition on");
            }
            if (p.starts_with("push ")) {
                const std::string combo = trimA(std::string_view(p).substr(5));
                if (combo.empty()) return Status::InvalidArgument;
                if (!state_->keysEnabled || state_->privacy) return Status::Unsupported;
                state_->keycast.pushCombo(combo);
                return Status::Ok;
            }
            if (p.starts_with("mode ")) {
                const std::string md = trimA(std::string_view(p).substr(5));
                if (md == "shortcuts_and_confirm" || md == "smart_shortcuts")
                    s.filterMode = KeycastFilterMode::ShortcutsAndConfirm;
                else if (md == "shortcuts_only") s.filterMode = KeycastFilterMode::ShortcutsOnly;
                else if (md == "with_single_modifiers") s.filterMode = KeycastFilterMode::WithSingleModifiers;
                else if (md == "all_keys") s.filterMode = KeycastFilterMode::AllKeys;
                else return Status::InvalidArgument;
                state_->input.setFilterMode(s.filterMode);
                state_->keycast.setSettings(s);
                return Status::Ok;
            }
            if (p.starts_with("pos ")) {
                s.position = trimA(std::string_view(p).substr(4));
                if (!validKeycastPosition(s.position)) return Status::InvalidArgument;
                state_->keycast.setSettings(s);
                return Status::Ok;
            }
            if (p.starts_with("custom_pos ")) {
                const auto args = trimA(std::string_view(p).substr(11));
                const auto sep = args.find_first_of(" \t");
                const auto percent = [](std::string_view value, float& out) {
                    const auto end = value.data() + value.size();
                    const auto [ptr, ec] = std::from_chars(value.data(), end, out);
                    return ec == std::errc{} && ptr == end && std::isfinite(out) && out >= 0 && out <= 100;
                };
                if (sep == args.npos || !percent(std::string_view(args).substr(0, sep), s.customXPct) ||
                    !percent(trimA(std::string_view(args).substr(sep + 1)), s.customYPct))
                    return Status::InvalidArgument;
                s.hasCustomPosition = true;
                state_->keycast.setSettings(s);
                return Status::Ok;
            }
            if (p == "merge on" || p == "merge off" ||
                p == "fullscreen_bypass on" || p == "fullscreen_bypass off") {
                if (p.starts_with("merge ")) s.mergeRecentKeys = p.ends_with(" on");
                else s.autoBypassFullscreen = p.ends_with(" on");
                state_->keycast.setSettings(s);
                return Status::Ok;
            }
            const auto integer = [&](size_t offset, int& field, int low, int high) {
                const auto arg = trimA(std::string_view(p).substr(offset));
                const auto end = arg.data() + arg.size();
                const auto [ptr, ec] = std::from_chars(arg.data(), end, field);
                if (ec != std::errc{} || ptr != end || field < low || field > high)
                    return Status::InvalidArgument;
                state_->keycast.setSettings(s);
                return Status::Ok;
            };
            if (p.starts_with("opacity ")) return integer(8, s.opacity, 20, 100);
            if (p.starts_with("font ")) return integer(5, s.fontSize, 14, 64);
            if (p.starts_with("duration ")) return integer(9, s.displayDurationMs, 600, 10000);
            if (p.starts_with("merge_timeout ")) return integer(14, s.mergeTimeoutMs, 200, 5000);
            if (p == "privacy on") return state_->setKeys(state_->keysEnabled, true);
            if (p == "privacy off") return state_->setKeys(state_->keysEnabled, false);
            if (p == "ppt_safe on") { s.pptFullscreenSafe = true; state_->keycast.setSettings(s); return Status::Ok; }
            if (p == "ppt_safe off") { s.pptFullscreenSafe = false; state_->keycast.setSettings(s); return Status::Ok; }
            return Status::InvalidArgument;
        } catch (...) { return Status::Failed; }
    }

    void OnDismiss() noexcept override { state_->stopKeys(); }
    void OnTrimMemory(TrimLevel level) noexcept override {
        state_->keycast.trimDevice();
        if (level == TrimLevel::Critical) {
            state_->stopKeys();
            state_->keycast.releaseDeviceResources();
        }
    }
    void OnPowerStateChange(PowerState state) noexcept override {
        if (state == PowerState::Suspend) state_->stopKeys();
    }

private:
    std::shared_ptr<DomainState> state_;
};

} // namespace

Status Register(CommandBus& bus) noexcept {
    try {
        auto state = std::make_shared<DomainState>();
        const Status s1 = bus.Register(ToolId::Spotlight, std::make_unique<SpotlightModule>(state));
        if (s1 != Status::Ok) return s1;
        const Status s2 = bus.Register(ToolId::Keycast, std::make_unique<KeycastModule>(state));
        if (s2 != Status::Ok) {
            (void)bus.Unregister(ToolId::Spotlight);
            return s2;
        }
        return Status::Ok;
    } catch (...) {
        return Status::Failed;
    }
}

} // namespace coop::present_assist

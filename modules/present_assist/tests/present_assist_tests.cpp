// Purpose: Automated sandbox assertions for present_assist (Spotlight 2.2x zoom & Keycast)
// Entry: main
// Layer: L4 present_assist tests
// Thread: Main thread
// Ownership: In-memory state machines + CommandBus dispatch; zero desktop interference
// License: GPL-3.0
#include "../register.h"
#include "keycast_sandbox.h"
#include <filesystem>
#include "../src/spotlight_core.h"
#include <cassert>
#include <cmath>
#include <iostream>

using namespace coop;
using namespace coop::present_assist::detail;
namespace fixture = keycast_sandbox::coop::present_assist;
using fixture::detail::KeycastOverlay;
using fixture::detail::PresentationInput;
using fixture::detail::keyInfo;
using fixture::detail::routePointer;

static int g_checks = 0;
#define CHECK(expr) do { ++g_checks; if (!(expr)) { std::cerr << "FAIL line " << __LINE__ << ": " #expr "\n"; return 1; } } while (0)

static int installs{}, removals{}, keyboardRemovals{}, mouseRemovals{};
static bool failMouse{};
static HOOKPROC keyboardHook{}, pointerHook{};
static HHOOK WINAPI installTestHook(int type, HOOKPROC callback, HINSTANCE, DWORD) {
    if (!callback || (type == WH_MOUSE_LL && failMouse)) return nullptr;
    (type == WH_MOUSE_LL ? pointerHook : keyboardHook) = callback;
    ++installs;
    return reinterpret_cast<HHOOK>(static_cast<ULONG_PTR>(type));
}
static BOOL WINAPI removeTestHook(HHOOK hook) {
    if (reinterpret_cast<ULONG_PTR>(hook) == WH_KEYBOARD_LL) ++keyboardRemovals;
    if (reinterpret_cast<ULONG_PTR>(hook) == WH_MOUSE_LL) ++mouseRemovals;
    ++removals;
    return TRUE;
}

static int checkShutdownHooks() {
    // Either adapter can stop the shared hooks. The bus can also do so on its own.
    for (auto first : {ToolId::Spotlight, ToolId::Keycast, ToolId::Invalid}) {
        const int before = installs, removed = removals;
        const int keyboards = keyboardRemovals, mice = mouseRemovals;
        auto state = std::make_shared<fixture::DomainState>(installTestHook, removeTestHook);
        CommandBus bus;
        CHECK(bus.Register(ToolId::Spotlight, std::make_unique<fixture::SpotlightModule>(state)) == Status::Ok);
        CHECK(bus.Register(ToolId::Keycast, std::make_unique<fixture::KeycastModule>(state)) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Spotlight, "double_ctrl on"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Spotlight, "shake on"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "enable"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "opacity 73"}) == Status::Ok);
        CHECK(installs == before + 2 && removals == removed);
        CHECK(state->ctrlArmed && state->shakeArmed && state->keysEnabled);
        if (first == ToolId::Invalid) {
            CHECK(bus.Unhook() == Status::Ok && bus.Unhook() == Status::Ok);
            CHECK(bus.Dispatch(Summon{ToolId::Keycast, "enable"}) == Status::Busy);
        } else {
            CHECK(bus.Dispatch(Summon{first, "stop"}) == Status::Ok);
        }
        CHECK(!state->ctrlArmed && !state->shakeArmed && !state->keysEnabled && !state->mouseEnabled);
        CHECK(keyboardRemovals == keyboards + 1 && mouseRemovals == mice + 1);
        CHECK(bus.Dispatch(Summon{ToolId::Spotlight, "stop"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "stop"}) == Status::Ok);
        CHECK(bus.Shutdown() == Status::Ok);
        const auto spot = state->spotlight.getSettings();
        const auto keys = state->keycast.getSettings();
        CHECK(spot.triggerDoubleCtrl && spot.triggerShakeMouse && keys.enabled && keys.opacity == 73);
        state.reset();
        CHECK(installs == before + 2 && removals == removed + 2);
    }
    // Keep the domain alive to distinguish the bus fallback from ~PresentationInput.
    const int keyboards = keyboardRemovals, mice = mouseRemovals;
    auto state = std::make_shared<fixture::DomainState>(installTestHook, removeTestHook);
    {
        CommandBus bus;
        CHECK(bus.Register(ToolId::Spotlight, std::make_unique<fixture::SpotlightModule>(state)) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Spotlight, "double_ctrl on"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Spotlight, "shake on"}) == Status::Ok);
    }
    CHECK(keyboardRemovals == keyboards + 1 && mouseRemovals == mice + 1);
    CHECK(!state->ctrlArmed && !state->shakeArmed);
    return 0;
}

static DWORD workerId{};
static int resets{}, uninitCount{};
static bool wrongThread{}, failTransform{};
static BOOL WINAPI initializeZoom() {
    workerId = GetCurrentThreadId();
    return TRUE;
}
static BOOL WINAPI setZoom(float factor, int x, int y) {
    wrongThread |= workerId != GetCurrentThreadId();
    if (factor == 1.0f && !x && !y) ++resets;
    else if (failTransform) return FALSE;
    return TRUE;
}
static BOOL WINAPI stopZoom() {
    wrongThread |= workerId != GetCurrentThreadId();
    ++uninitCount;
    return TRUE;
}

using Mode = KeycastFilterMode;
static constexpr struct {
    const char* name;
    Mode mode;
} filters[] = {
    {"all_keys", Mode::AllKeys},
    {"shortcuts_and_confirm", Mode::ShortcutsAndConfirm},
    {"smart_shortcuts", Mode::ShortcutsAndConfirm},
    {"shortcuts_only", Mode::ShortcutsOnly},
    {"with_single_modifiers", Mode::WithSingleModifiers},
};

static int checkFilterMatrix() {
    enum class Visibility { Text, Confirm, Shortcut };
    using enum Visibility;
    struct Case {
        DWORD vk, mods;
        std::vector<std::string> tokens;
        Visibility visibility;
        bool altGr{};
    };
    std::vector<Case> cases{
        {'A', 0, {"A"}, Text}, {VK_SPACE, 0, {"Space"}, Text},
        {'A', MOD_SHIFT, {"Shift", "A"}, Text},
        {VK_F10, MOD_SHIFT, {"Shift", "F10"}, Confirm},
        {VK_TAB, MOD_SHIFT, {"Shift", "Tab"}, Confirm},
        {VK_ESCAPE, 0, {"Esc"}, Shortcut}, {VK_ESCAPE, MOD_SHIFT, {"Shift", "Esc"}, Confirm},
        {VK_RETURN, 0, {"Enter"}, Confirm}, {VK_BACK, 0, {"Backspace"}, Confirm},
        {VK_CAPITAL, 0, {"Caps"}, Confirm}, {VK_NUMLOCK, 0, {"NumLock"}, Confirm},
        {VK_SCROLL, 0, {"ScrLk"}, Confirm}, {VK_SNAPSHOT, 0, {"PrtSc"}, Confirm},
        {VK_PAUSE, 0, {"Pause"}, Confirm}, {VK_APPS, 0, {"Menu"}, Confirm},
        {VK_F5, 0, {"F5"}, Confirm}, {'C', MOD_CONTROL, {"Ctrl", "C"}, Shortcut},
        {'H', MOD_ALT, {"Alt", "H"}, Shortcut}, {'V', MOD_WIN, {"Win", "V"}, Shortcut},
        {'H', MOD_CONTROL | MOD_ALT, {"Ctrl", "Alt", "H"}, Shortcut},
        {'Q', MOD_CONTROL | MOD_ALT, {"Ctrl", "Alt", "Q"}, Shortcut},
        {'Q', MOD_CONTROL | MOD_ALT, {"AltGr", "Q"}, Text, true},
        {VK_MULTIPLY, 0, {"Num*"}, Text}, {VK_ADD, 0, {"Num+"}, Text},
        {VK_SUBTRACT, 0, {"Num-"}, Text}, {VK_DECIMAL, 0, {"Num."}, Text},
        {VK_DIVIDE, 0, {"Num/"}, Text}, {VK_CLEAR, 0, {"Clear"}, Text},
    };
    for (DWORD digit = 0; digit < 10; ++digit)
        cases.push_back({VK_NUMPAD0 + digit, 0, {"Num" + std::to_string(digit)}, Text});

    auto state = std::make_shared<fixture::DomainState>();
    fixture::KeycastModule module(state);
    for (const auto& [name, mode] : filters) {
        CHECK(module.OnSummon({ToolId::Keycast, std::string("mode ") + name}) == Status::Ok);
        const auto settings = state->keycast.getSettings();
        CHECK(settings.filterMode == mode);
        for (const auto& c : cases) {
            fixture::detail::PresentationEvent event{WM_KEYDOWN, {}, 0, c.vk, c.mods};
            event.altGr = c.altGr;
            const auto key = keyInfo(event);
            const bool expected = mode == Mode::AllKeys || c.visibility == Shortcut ||
                                  (c.visibility == Confirm && mode != Mode::ShortcutsOnly);
            KeycastEngine engine;
            engine.setSettings(settings);
            CHECK(KeycastEngine::formatKeyTokens(key) == c.tokens);
            CHECK(engine.pushKeyEvent(key, 100) == expected);
            CHECK(engine.hasVisibleContent() == expected);
            if (expected) CHECK(engine.rows().front().items.front().tokens == c.tokens);
        }
    }
    return 0;
}

static int checkModifierReplay() {
    using keycast_sandbox::draws;
    struct Leaf {
        ~Leaf() { DestroyWindow(keycast_sandbox::focus); keycast_sandbox::focus = nullptr; }
    } leaf;
    keycast_sandbox::focus = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 8, 8,
                                            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(keycast_sandbox::focus);
    SpotlightOverlay spot;
    KeycastOverlay keys;
    PresentationInput input(spot, keys, installTestHook, removeTestHook);
    CHECK(input.enable(true, false));
    input.configure(true, false, false);
    const HWND receiver = FindWindowExW(HWND_MESSAGE, nullptr, L"CoopTools.PresentationInput", nullptr);
    CHECK(receiver);
    auto send = [receiver](DWORD vk, UINT message, DWORD flags = 0) {
        KBDLLHOOKSTRUCT key{vk};
        key.time = GetTickCount();
        key.flags = flags | (message == WM_KEYUP ? LLKHF_UP : 0u);
        keyboardHook(HC_ACTION, message, reinterpret_cast<LPARAM>(&key));
        MSG msg{};
        while (PeekMessageW(&msg, receiver, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    };
    for (const auto& filter : filters) {
        auto settings = keys.getSettings();
        settings.filterMode = filter.mode;
        input.setFilterMode(filter.mode);
        keys.setSettings(settings);
        for (bool chord : {false, true}) {
            draws.clear();
            for (int i = 0; i < 12; ++i) {
                send(VK_LCONTROL, WM_KEYDOWN);
                CHECK(draws.empty() && !keys.hasVisibleContent());
            }
            if (chord) {
                send('C', WM_KEYDOWN);
                CHECK(draws.size() == 1 && draws.front().shortcut == L"Ctrl+C");
                send('C', WM_KEYUP);
                send(VK_LCONTROL, WM_KEYDOWN); // repeat cannot re-arm after C
            }
            send(VK_LCONTROL, WM_KEYUP);
            send(VK_LCONTROL, WM_KEYUP); // unmatched up cannot emit a second pill
            const bool visible = chord || filter.mode == Mode::WithSingleModifiers;
            CHECK(keys.hasVisibleContent() == visible);
            CHECK(draws.size() == (visible ? 1u : 0u));
            if (visible) {
                CHECK(draws.front().shortcut == (chord ? L"Ctrl+C" : L"Ctrl"));
                CHECK(draws.front().label.empty());
            }
            keys.dismiss();
        }
        for (const bool rightAlt : {false, true}) {
            draws.clear();
            const DWORD flags = rightAlt ? LLKHF_EXTENDED : 0u;
            send(VK_CONTROL, WM_KEYDOWN);
            send(VK_MENU, WM_KEYDOWN, flags);
            send('H', WM_KEYDOWN);
            send('H', WM_KEYUP);
            send(VK_MENU, WM_KEYUP, flags);
            send(VK_CONTROL, WM_KEYUP);
            if (rightAlt && filter.mode != Mode::AllKeys) {
                CHECK(draws.empty() && !keys.hasVisibleContent());
            } else {
                CHECK(draws.size() == 1);
                CHECK(draws.front().shortcut == (rightAlt ? L"AltGr+H" : L"Ctrl+Alt+H"));
            }
            keys.dismiss();
        }
    }
    // Verify high-rate mouse moves interleaved with keys never drop keystrokes, and slight tick skew survives.
    {
        auto settings = keys.getSettings();
        settings.filterMode = Mode::ShortcutsAndConfirm;
        input.setFilterMode(Mode::ShortcutsAndConfirm);
        keys.setSettings(settings);
        CHECK(input.enable(true, true));
        input.configure(true, false, true);
        draws.clear();
        const DWORD now = GetTickCount();
        for (int i = 0; i < 64; ++i) {
            MSLLHOOKSTRUCT mv{};
            mv.pt = {i * 3, i};
            mv.time = now;
            pointerHook(HC_ACTION, WM_MOUSEMOVE, reinterpret_cast<LPARAM>(&mv));
            KBDLLHOOKSTRUCT ignored{'X'};
            ignored.time = now;
            keyboardHook(HC_ACTION, WM_KEYDOWN, reinterpret_cast<LPARAM>(&ignored));
            ignored.flags = LLKHF_UP;
            keyboardHook(HC_ACTION, WM_KEYUP, reinterpret_cast<LPARAM>(&ignored));
        }
        for (DWORD k = 0; k < 3; ++k) {
            MSLLHOOKSTRUCT mv{};
            mv.pt = {300 + static_cast<LONG>(k), 50};
            mv.time = now;
            pointerHook(HC_ACTION, WM_MOUSEMOVE, reinterpret_cast<LPARAM>(&mv));
            KBDLLHOOKSTRUCT fn{VK_F1 + k};
            fn.time = now + 8; // Slight positive clock skew must not wrap unsigned age >= 500ms.
            keyboardHook(HC_ACTION, WM_KEYDOWN, reinterpret_cast<LPARAM>(&fn));
            fn.flags = LLKHF_UP;
            keyboardHook(HC_ACTION, WM_KEYUP, reinterpret_cast<LPARAM>(&fn));
        }
        MSG msg{};
        while (PeekMessageW(&msg, receiver, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        CHECK(keys.hasVisibleContent() && draws.size() >= 3);
        const size_t n = draws.size();
        CHECK(draws[n - 3].shortcut == L"F1" && draws[n - 2].shortcut == L"F2" && draws[n - 1].shortcut == L"F3");
        keys.dismiss();
    }
    return 0;
}

static int checkPositions() {
    using keycast_sandbox::draws;
    auto state = std::make_shared<fixture::DomainState>();
    CommandBus bus;
    CHECK(bus.Register(ToolId::Keycast, std::make_unique<fixture::KeycastModule>(state)) == Status::Ok);
    auto dispatch = [&](std::string_view payload) { return bus.Dispatch(Summon{ToolId::Keycast, payload}); };
    auto& keys = state->keycast;
    CHECK(keys.getSettings().position == "top_left");
    CHECK(keys.getSettings().filterMode == Mode::ShortcutsAndConfirm);
    for (const auto& filter : filters) {
        CHECK(dispatch(std::string("mode ") + filter.name) == Status::Ok);
        CHECK(keys.getSettings().filterMode == filter.mode);
    }
    auto settings = keys.getSettings();
    settings.privacyPauseOnPassword = false; // synthetic combos, no real foreground
    keys.setSettings(settings);
    keys.pushCombo("Esc");
    keys.pushCombo("Ctrl+Alt+Shift+Backspace");
    keys.pushCombo("Alt+Tab");
    for (std::string_view pos : {"top_left", "top_center", "top_right",
                                 "bottom_left", "bottom_center", "bottom_right"}) {
        draws.clear();
        CHECK(dispatch("pos " + std::string(pos)) == Status::Ok);
        CHECK(keys.getSettings().position == pos);
        CHECK(draws.size() == 3 && draws[0].width < draws[1].width && draws[2].width < draws[1].width);
        const float width = draws[1].width + 16.f;
        CHECK(keycast_sandbox::extent.cx == static_cast<LONG>(std::ceil(width)));
        const LONG room = 1920 - keycast_sandbox::extent.cx;
        CHECK(keycast_sandbox::destination.x == (pos.ends_with("_left") ? 24 :
              pos.ends_with("_right") ? room - 24 : room / 2));
        CHECK(keycast_sandbox::destination.y == (pos.starts_with("top_") ? 28 : 1080 - 28 - keycast_sandbox::extent.cy));
        for (const auto& pill : draws) {
            if (pos.ends_with("_left")) CHECK(pill.x == 8.f);
            else if (pos.ends_with("_right")) CHECK(std::abs(pill.x + pill.width - (width - 8.f)) < 0.001f);
            else CHECK(std::abs(pill.x + pill.width / 2 - width / 2) < 0.001f);
        }
    }
    for (auto bad : {"pos ", "pos   ", "pos top_lfet", "pos middle_left", "pos bottom_right extra",
                     "mode ", "mode   ", "mode shortcut_only", "mode unknown", "mode all_keys extra"}) {
        CHECK(dispatch(bad) == Status::InvalidArgument);
        CHECK(keys.getSettings().position == "bottom_right");
        CHECK(keys.getSettings().filterMode == Mode::WithSingleModifiers);
    }
    CHECK(dispatch("pos custom") == Status::Ok);
    constexpr std::pair<int, std::string_view> positions[]{
        {10, "left"}, {35, "center"}, {65, "center"}, {90, "right"}};
    for (const auto& [pct, side] : positions) {
        draws.clear();
        CHECK(dispatch("custom_pos " + std::to_string(pct) + " 50") == Status::Ok);
        CHECK(draws.size() == 3);
        const float width = draws[1].width + 16.f;
        if (side == "left") CHECK(draws.front().x == 8.f);
        else if (side == "right") CHECK(draws.front().x + draws.front().width == width - 8.f);
        else CHECK(draws.front().x * 2.f + draws.front().width == width);
    }
    settings = keys.getSettings();
    settings.customAlign = "left";
    draws.clear();
    keys.setSettings(settings);
    CHECK(draws.size() == 3 && draws.front().x == 8.f);
    return 0;
}

static int checkKeycastOptions() {
    KeycastSettings raw;
    raw.customXPct = -1.f;
    raw.customYPct = 105.f;
    raw.fontSize = 13;
    raw.mergeTimeoutMs = 9;
    raw.opacity = 101;
    raw.displayDurationMs = 10001;
    auto s = KeycastEngine::sanitizeSettings(raw);
    CHECK(s.customXPct == 0 && s.customYPct == 100 && s.fontSize == 14);
    CHECK(s.mergeTimeoutMs == 200 && s.opacity == 100 && s.displayDurationMs == 10000);
    KeycastEngine engine;
    s.filterMode = Mode::AllKeys;
    engine.setSettings(s);
    for (DWORD i = 0; i < 10; ++i) CHECK(engine.pushKeyEvent({'A' + i}, i * 200));
    CHECK(engine.rows().size() == 1 && engine.rows()[0].items.size() == 10);
    CHECK(engine.pushKeyEvent({'J'}, 2000) && engine.rows()[0].items.back().repeatCount == 2);
    CHECK(engine.pushKeyEvent({'K'}, 2001) && engine.rows().size() == 2);
    CHECK(engine.pushKeyEvent({'K'}, 2202) && engine.rows().size() == 3);
    engine.clear();
    s.mergeRecentKeys = false;
    engine.setSettings(s);
    CHECK(engine.pushKeyEvent({'A'}, 100) && engine.pushKeyEvent({'A'}, 110) && engine.pushKeyEvent({'B'}, 120));
    CHECK(engine.rows().size() == 3 && engine.rows()[0].items.front().repeatCount == 1);
    engine.clear();
    CHECK(engine.pushCombo("Ctrl+A", 130) && engine.pushCombo("Ctrl+A", 140) && engine.rows().size() == 2);

    using keycast_sandbox::draws;
    auto state = std::make_shared<fixture::DomainState>(installTestHook, removeTestHook);
    fixture::KeycastModule module(state);
    auto send = [&](std::string_view payload) { return module.OnSummon({ToolId::Keycast, payload}); };
    auto& keys = state->keycast;
    for (auto bad : {"custom_pos -1 20", "custom_pos 20 101", "custom_pos 10", "custom_pos 5 8 8",
                     "custom_pos nan 0", "custom_pos 50 inf", "custom_pos 4 5%", "font 13", "font 65",
                     "merge_timeout 199", "merge_timeout 5001", "opacity 101", "merge true",
                     "fullscreen_bypass 1", "reposition", "reposition yes", "duration 10001"})
        CHECK(send(bad) == Status::InvalidArgument);
    for (auto good : {"merge off", "merge_timeout 5000", "duration 10000", "fullscreen_bypass off",
                      "custom_pos 0 100", "font 14", "opacity 20", "hide", "preview"})
        CHECK(send(good) == Status::Ok);
    s = keys.getSettings();
    CHECK(!s.enabled && !s.autoBypassFullscreen && !s.mergeRecentKeys && s.mergeTimeoutMs == 5000);
    CHECK(s.position == "top_left" && s.hasCustomPosition && s.customXPct == 0 && s.customYPct == 100);
    CHECK(!draws.empty() && draws.back().shortcut == L"Ctrl+Shift+K" && draws.back().font == 14);
    const auto minExtent = keycast_sandbox::extent;
    CHECK(draws.back().textAlpha == 1 && draws.back().tileAlpha <= .2f);
    draws.clear();
    CHECK(send("font 64") == Status::Ok && keycast_sandbox::extent.cy > minExtent.cy);
    CHECK(send("opacity 100") == Status::Ok && draws.size() == 2 && draws.back().tileAlpha > .2f);
    CHECK(send("pos custom") == Status::Ok);
    CHECK(keycast_sandbox::destination.x == 0 && keycast_sandbox::destination.y == 1080 - keycast_sandbox::extent.cy);
    CHECK(send("preview Alt+Tab") == Status::Ok && draws.back().shortcut == L"Alt+Tab");
    CHECK(send("custom_pos 37.5 66.25") == Status::Ok);
    CHECK(keycast_sandbox::destination.x == std::lround(static_cast<float>(1920 - keycast_sandbox::extent.cx) * .375f));
    CHECK(keycast_sandbox::destination.y == std::lround(static_cast<float>(1080 - keycast_sandbox::extent.cy) * .6625f));
    CHECK(send("privacy on") == Status::Ok && !keys.hasVisibleContent());
    CHECK(send("preview") == Status::Unsupported && send("reposition on") == Status::Unsupported);
    CHECK(send("privacy off") == Status::Ok && send("merge on") == Status::Ok);
    CHECK(send("merge_timeout 200") == Status::Ok && send("duration 600") == Status::Ok);
    CHECK(send("fullscreen_bypass on") == Status::Ok && send("mode all_keys") == Status::Ok);
    CHECK(send("font 28") == Status::Ok && send("show") == Status::Ok);
    keycast_sandbox::focus = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 8, 8,
                                            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(keycast_sandbox::focus);
    keycast_sandbox::fullscreen = true;
    draws.clear();
    keys.pushKeyEvent({'A'});
    CHECK(draws.empty());
    CHECK(send("preview") == Status::Ok && !draws.empty());
    keys.dismiss();
    CHECK(send("fullscreen_bypass off") == Status::Ok && send("merge_timeout 5000") == Status::Ok);
    keys.pushKeyEvent({'A'});
    draws.clear();
    keys.pushKeyEvent({'B'});
    CHECK(draws.size() == 2 && std::abs(draws[1].x - draws[0].x - draws[0].width - 6.f) < .001f);
    keycast_sandbox::fullscreen = false;
    DestroyWindow(keycast_sandbox::focus);
    keycast_sandbox::focus = nullptr;
    return 0;
}

static int checkReposition(const std::filesystem::path& sandbox) {
    namespace fs = std::filesystem;
    namespace sim = keycast_sandbox;
    using namespace winrt::Windows::Data::Json;
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    struct Apartment { ~Apartment() { winrt::uninit_apartment(); } } apartment;
    const auto root = sandbox / (L"keycast-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                  std::to_wstring(GetTickCount64()));
    CHECK(fs::create_directory(root));
    sim::testData = root / L"data";
    struct Cleanup {
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(keycast_sandbox::testData.parent_path(), ec);
            keycast_sandbox::testData.clear();
        }
    } cleanup;
    CHECK(fs::create_directory(sim::testData));
    std::ofstream(root / L"portable.flag") << "test";
    CHECK(fixture::detail::keycastDataDirectory() == sim::testData);
    const auto runtime = sim::testData / L"runtime_settings.json";
    const auto config = sim::testData / L"config.json";
    auto read = [](const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>{});
    };
    std::ofstream(config) << R"({"unrelated":true})";
    CHECK(!fixture::detail::saveKeycastPosition(sim::testData, {}) && !fs::exists(runtime));
    CHECK(read(config) == R"({"unrelated":true})");
    std::ofstream(runtime) << "{invalid";
    CHECK(!fixture::detail::saveKeycastPosition(sim::testData, {}) && read(runtime) == "{invalid");
    std::ofstream(runtime) << R"({"other":{"keep":123},"keycast_position":1})";

    auto state = std::make_shared<fixture::DomainState>(installTestHook, removeTestHook);
    fixture::KeycastModule module(state);
    auto send = [&](std::string_view payload) { return module.OnSummon({ToolId::Keycast, payload}); };
    auto& keys = state->keycast;
    CHECK(send("disable") == Status::Ok && send("reposition on") == Status::Ok);
    CHECK(!keys.getSettings().enabled && keys.isRepositionMode());
    const HWND h = sim::testOverlay;
    CHECK(h && !(GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TRANSPARENT));
    CHECK(!sim::draws.empty() && sim::draws.back().shortcut == L"Ctrl+C" && !sim::draws.back().label.empty());
    SendMessageW(h, WM_APP + 312, 0, 0);
    CHECK(keys.isRepositionMode() && keys.hasVisibleContent());
    SendMessageW(h, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(20, 20));
    CHECK(sim::captured == h);
    SendMessageW(h, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(120, 220));
    CHECK(sim::destination.x == 124 && sim::destination.y == 228);
    CHECK(keys.getSettings().position == "custom" && read(runtime).find("custom") == std::string::npos);
    SendMessageW(h, WM_LBUTTONUP, 0, MAKELPARAM(20, 20));
    CHECK(!sim::captured && keys.isRepositionMode());
    const auto saved = JsonObject::Parse(winrt::to_hstring(read(runtime)));
    CHECK(saved.GetNamedString(L"keycast_position") == L"custom");
    CHECK(saved.GetNamedObject(L"other").GetNamedNumber(L"keep") == 123);
    CHECK(std::abs(saved.GetNamedNumber(L"keycast_custom_x") - keys.getSettings().customXPct) < .0001);
    CHECK(std::abs(saved.GetNamedNumber(L"keycast_custom_y") - keys.getSettings().customYPct) < .0001);
    SendMessageW(h, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
    CHECK(keys.getSettings().fontSize == 30 && sim::draws.back().font == 30);
    const auto second = JsonObject::Parse(winrt::to_hstring(read(config)));
    CHECK(second.GetNamedBoolean(L"unrelated") && second.GetNamedNumber(L"keycast_font_size") == 30);
    CHECK(JsonObject::Parse(winrt::to_hstring(read(runtime))).GetNamedNumber(L"keycast_font_size") == 30);
    SendMessageW(h, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(20, 20));
    SendMessageW(h, WM_LBUTTONUP, 0, MAKELPARAM(21, 21));
    CHECK(!keys.isRepositionMode() && (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TRANSPARENT));
    CHECK(send("reposition toggle") == Status::Ok && keys.isRepositionMode());
    SendMessageW(h, WM_RBUTTONUP, 0, 0);
    CHECK(!keys.isRepositionMode());
    CHECK(send("reposition on") == Status::Ok);
    SendMessageW(h, WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(!keys.isRepositionMode());
    CHECK(send("reposition on") == Status::Ok && send("reposition off") == Status::Ok);
    CHECK(!keys.isRepositionMode());
    CHECK(send("reposition on") == Status::Ok && send("font 64") == Status::Ok);
    SendMessageW(h, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
    CHECK(keys.getSettings().fontSize == 64);
    CHECK(send("font 14") == Status::Ok);
    SendMessageW(h, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), 0);
    CHECK(keys.getSettings().fontSize == 14);
    sim::secondary = true;
    SendMessageW(h, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(12, 12));
    SendMessageW(h, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(-2000, 1500));
    CHECK(sim::destination.x == -1600 && sim::destination.y + sim::extent.cy == 860);
    SendMessageW(h, WM_LBUTTONUP, 0, MAKELPARAM(12, 12));
    CHECK(keys.isRepositionMode() && keys.getSettings().customXPct == 0 && keys.getSettings().customYPct == 100);
    sim::secondary = false;
    KBDLLHOOKSTRUCT escape{VK_ESCAPE};
    escape.time = GetTickCount();
    keyboardHook(HC_ACTION, WM_KEYDOWN, reinterpret_cast<LPARAM>(&escape));
    const HWND receiver = FindWindowExW(HWND_MESSAGE, nullptr, L"CoopTools.PresentationInput", nullptr);
    CHECK(receiver);
    MSG msg{};
    while (PeekMessageW(&msg, receiver, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    CHECK(!keys.isRepositionMode() && !state->keysEnabled);
    CHECK(JsonObject::Parse(winrt::to_hstring(read(runtime))).GetNamedNumber(L"keycast_font_size") == 14);
    const auto savedRuntime = read(runtime), savedConfig = read(config);
    CHECK(send("enable") == Status::Ok && send("reposition on") == Status::Ok);
    const HWND moving = sim::testOverlay;
    SendMessageW(moving, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(20, 20));
    SendMessageW(moving, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(140, 160));
    CHECK(sim::captured == moving && keys.hasVisibleContent());
    CHECK(send("stop") == Status::Ok && send("stop") == Status::Ok);
    CHECK(!sim::captured && !keys.isRepositionMode() && !keys.hasVisibleContent());
    CHECK(keys.getSettings().enabled && read(runtime) == savedRuntime && read(config) == savedConfig);
    for (const auto& file : fs::directory_iterator(sim::testData)) CHECK(file.path().extension() == L".json");
    return 0;
}

int main() {
    wchar_t exe[32768]{};
    CHECK(GetModuleFileNameW(nullptr, exe, 32768));
    CHECK(std::filesystem::exists(std::filesystem::path(exe).parent_path() / L"portable.flag"));

    // Use the actual message-only receiver with inert hook handles.
    {
        SpotlightOverlay spot;
        KeycastOverlay keys;
        PresentationInput input(spot, keys, installTestHook, removeTestHook);
        CHECK(input.enable(false, false) && !installs);
        failMouse = true;
        CHECK(!input.enable(true, true) && installs == 1 && removals == 1);
        failMouse = false;
        CHECK(input.enable(true, false) && installs == 2);
        CHECK(input.enable(true, false) && installs == 2);
        CHECK(input.enable(true, true) && installs == 3);
        int toggles{};
        input.configure(false, true, true);
        input.toggle = [&](POINT) { ++toggles; };
        auto drain = [] {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        };
        KBDLLHOOKSTRUCT key{VK_LCONTROL};
        for (const auto msg : {WM_KEYDOWN, WM_KEYUP, WM_KEYDOWN, WM_KEYUP}) {
            key.time += 70;
            keyboardHook(HC_ACTION, msg, reinterpret_cast<LPARAM>(&key));
            drain();
        }
        CHECK(toggles == 1);
        for (int i = 0; i < 6; ++i) {
            MSLLHOOKSTRUCT move{};
            move.pt.x = (i % 2) * 600;
            move.time = i * 40;
            pointerHook(HC_ACTION, WM_MOUSEMOVE, reinterpret_cast<LPARAM>(&move));
            drain();
        }
        CHECK(toggles == 2);
        // Both hooks observe Ctrl on the UI thread. Model the host posting its
        // toggle either before or after the receiver queues the release wake.
        constexpr UINT hostToggle = WM_APP + 500;
        for (const bool hostFirst : {true, false}) {
            input.resetGesture();
            const auto before = toggles;
            for (const auto msg : {WM_KEYDOWN, WM_KEYUP, WM_KEYDOWN}) {
                key.time += 70;
                keyboardHook(HC_ACTION, msg, reinterpret_cast<LPARAM>(&key));
                drain();
            }
            if (hostFirst) CHECK(PostThreadMessageW(GetCurrentThreadId(), hostToggle, 0, 0));
            key.time += 70;
            keyboardHook(HC_ACTION, WM_KEYUP, reinterpret_cast<LPARAM>(&key));
            if (!hostFirst) CHECK(PostThreadMessageW(GetCurrentThreadId(), hostToggle, 0, 0));
            MSG msg{};
            bool handled{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (!msg.hwnd && msg.message == hostToggle) {
                    handled = true;
                    input.resetGesture(); // DomainState::toggleSpotlight
                    ++toggles;
                } else {
                    DispatchMessageW(&msg);
                }
            }
            CHECK(handled && toggles == before + 1);
        }
        // Dispatch only the message-only hook receiver. No overlay paint or system zoom.
        auto settings = spot.getSettings();
        settings.mode = SpotlightMode::Spotlight;
        // Exercise dismissal even when another application occupies the full screen.
        settings.autoBypassFullscreen = false;
        spot.setSettings(settings);
        const HWND receiver = FindWindowExW(HWND_MESSAGE, nullptr, L"CoopTools.PresentationInput", nullptr);
        CHECK(receiver);
        auto drainInput = [receiver] {
            MSG msg{};
            while (PeekMessageW(&msg, receiver, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        };
        CHECK(spot.trigger({100, 100}) && spot.isShowing());
        key.vkCode = VK_ESCAPE;
        keyboardHook(HC_ACTION, WM_KEYDOWN, reinterpret_cast<LPARAM>(&key));
        drainInput();
        CHECK(!spot.isShowing());
        spot.dismiss();
        CHECK(spot.trigger({100, 100}) && spot.isShowing());
        MSLLHOOKSTRUCT click{};
        pointerHook(HC_ACTION, WM_LBUTTONDOWN, reinterpret_cast<LPARAM>(&click));
        drainInput();
        CHECK(!spot.isShowing());
        spot.dismiss();
        CHECK(input.enable(false, true) && removals == 2);
        failMouse = true;
        CHECK(input.enable(true, false) && installs == 4 && removals == 3);
        CHECK(!input.enable(false, true) && installs == 4 && removals == 3);
        failMouse = false;
    }
    CHECK(removals == installs);
    CHECK(checkShutdownHooks() == 0);
    CHECK(checkFilterMatrix() == 0);
    CHECK(checkModifierReplay() == 0);
    CHECK(removals == installs);
    CHECK(checkPositions() == 0);
    CHECK(checkKeycastOptions() == 0);
    CHECK(checkReposition(std::filesystem::path(exe).parent_path()) == 0);
    CHECK(removals == installs);
    CHECK(UnregisterClassW(L"CoopTools.PresentationInput", GetModuleHandleW(nullptr)));
    CHECK(UnregisterClassW(L"CoopTools.KeycastOverlay", GetModuleHandleW(nullptr)));

    {
        const FullscreenZoom::Api api{initializeZoom, setZoom, stopZoom};
        SpotlightSettings settings;
        settings.zoomFollowCursor = false;
        {
            FullscreenZoom worker;
            CHECK(worker.start({100, 100}, settings, nullptr, 0, &api));
            const auto deadline = GetTickCount64() + 2000;
            while (worker.factor() < 2.19f && GetTickCount64() < deadline) Sleep(8);
            CHECK(worker.ready() && std::abs(worker.factor() - 2.2f) < 0.011f);
            worker.easeOut();
            while (worker.ready() && GetTickCount64() < deadline) Sleep(8);
            CHECK(!worker.ready() && worker.factor() == 1.0f);
            worker.stop();
            CHECK(resets == 1 && uninitCount == 1 && !wrongThread && workerId != GetCurrentThreadId());
            failTransform = true;
            CHECK(!worker.start({}, settings, nullptr, 0, &api));
            worker.stop();
            CHECK(resets == 2 && uninitCount == 2);
            failTransform = false;
            CHECK(worker.start({}, settings, nullptr, 0, &api));
        }
        CHECK(resets == 3 && uninitCount == 3 && !wrongThread);
    }

    // Exercise the production event mapper without installing a desktop hook.
    {
        struct PointerTarget {
            SpotlightEngine engine;
            void onCursorMove(POINT pt) { engine.updateCursor(pt, 1.0f, 1300); }
            void onMouseWheelZoom(int delta) { engine.adjustZoomByWheel(delta); }
            void onClickRipple(int button, POINT pt) { engine.pushClickRipple(button, pt, 1300); }
        } target;
        auto settings = target.engine.settings();
        settings.clickRippleEnabled = true;
        target.engine.setSettings(settings);
        target.engine.activate({0, 0}, 1000);
        CHECK(target.engine.needsFrame());
        CHECK(target.engine.step(0.016f, 1300) && !target.engine.needsFrame());
        routePointer(target, {WM_MOUSEMOVE, {-15, 20}});
        routePointer(target, {WM_MOUSEWHEEL, {}, -120});
        CHECK(std::fabs(target.engine.currentZoom() - 2.2f) < 0.001f);
        routePointer(target, {WM_MOUSEWHEEL, {}, -120, 0, MOD_CONTROL});
        routePointer(target, {WM_RBUTTONDOWN, {-15, 20}});
        CHECK(target.engine.targetPos().x == -15 && target.engine.targetPos().y == 20);
        CHECK(std::fabs(target.engine.currentZoom() - 2.0f) < 0.001f);
        CHECK(target.engine.needsFrame() && target.engine.ripples().size() == 1);
        CHECK(target.engine.ripples().front().color == settings.rightClickColor);
        target.engine.step(0.016f, 1800);
        CHECK(!target.engine.needsFrame());
        target.engine.reset();
        CHECK(!target.engine.isActive());
        KeycastEngine engine;
        auto key = keyInfo({WM_SYSKEYDOWN, {}, 0, 'C', MOD_CONTROL | MOD_SHIFT});
        CHECK(key.ctrl && key.shift && !key.alt && !key.win && engine.pushKeyEvent(key, 1));
        engine.setPrivacyPaused(true);
        CHECK(!engine.hasVisibleContent() && !engine.pushKeyEvent(key, 2));
        CHECK(KeycastEngine::isFocusedControlPasswordBox(nullptr));
        CHECK(KeycastEngine::protectedProcess(nullptr));
        CHECK(!KeycastEngine::isNativeLeafFocusWindow(nullptr));
        CHECK(KeycastEngine::shortcut(key));
        CHECK(KeycastEngine::shortcut(KeyEventInfo{VK_F24}));
        CHECK(KeycastEngine::shortcut(KeyEventInfo{VK_ESCAPE}));
        CHECK(!KeycastEngine::shortcut(KeyEventInfo{'K'}));
        fixture::detail::PresentationEvent q{WM_KEYDOWN, {}, 0, 'Q', MOD_CONTROL | MOD_ALT};
        CHECK(!KeycastEngine::isAltGr(keyInfo(q)));
        CHECK(!KeycastEngine::isAltGr(keyInfo({WM_KEYDOWN, {}, 0, 'H', MOD_CONTROL | MOD_ALT})));
        q.altGr = true;
        const auto altGrKey = keyInfo(q);
        const auto winCtrlAlt = keyInfo({WM_KEYDOWN, {}, 0, 'X', MOD_CONTROL | MOD_ALT | MOD_WIN});
        CHECK(altGrKey.altGr && KeycastEngine::isAltGr(altGrKey));
        CHECK(!KeycastEngine::isAltGr(key) && !KeycastEngine::isAltGr(winCtrlAlt));
        {
            struct HwndGuard {
                HWND h{};
                ~HwndGuard() { if (h) DestroyWindow(h); }
            };
            HINSTANCE inst = GetModuleHandleW(nullptr);
            HwndGuard staticLeaf{CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, nullptr)};
            HwndGuard editLeaf{CreateWindowExW(0, L"EDIT", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, nullptr)};
            HwndGuard container{CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, inst, nullptr)};
            HWND childEdit = container.h
                ? CreateWindowExW(0, L"EDIT", L"", WS_CHILD, 0, 0, 4, 4, container.h, nullptr, inst, nullptr)
                : nullptr;
            CHECK(staticLeaf.h && KeycastEngine::isNativeLeafFocusWindow(staticLeaf.h));
            CHECK(editLeaf.h && KeycastEngine::isNativeLeafFocusWindow(editLeaf.h));
            CHECK(container.h && childEdit && !KeycastEngine::isNativeLeafFocusWindow(container.h));
            CHECK(!KeycastEngine::protectedProcess(staticLeaf.h));
            const uint64_t ep0 = KeycastEngine::currentFocusEpoch();
            KeycastEngine::notifyPasswordObserved(editLeaf.h, container.h, 1000);
            CHECK(KeycastEngine::currentFocusEpoch() > ep0);
            CHECK(KeycastEngine::isCurrentlyInPasswordStateFor(editLeaf.h, container.h));
            CHECK(!KeycastEngine::isCurrentlyInPasswordStateFor(staticLeaf.h, staticLeaf.h));
            KeycastEngine::setFocusTrackingActive(false);
            CHECK(!KeycastEngine::isCurrentlyInPasswordStateFor(editLeaf.h, container.h));
        }
        engine.setPrivacyPaused(false);
        CHECK(!engine.pushKeyEvent(keyInfo({WM_KEYDOWN, {}, 0, 'C'}), 3));
    }

    // 1. Double-Ctrl state machine (rejects hold/repeat/interleaved key)
    {
        DoubleCtrlMachine m{};
        CHECK(!m.feed(VK_LCONTROL, true, 100));
        CHECK(!m.feed(VK_LCONTROL, true, 140)); // auto-repeat ignored
        CHECK(!m.feed(VK_LCONTROL, false, 180));
        CHECK(m.feed(VK_LCONTROL, true, 300)); // second tap within 380ms
        // Interleaved key cancels double tap
        CHECK(!m.feed(VK_LCONTROL, true, 500));
        CHECK(!m.feed(VK_LCONTROL, false, 540));
        CHECK(!m.feed('C', true, 580));
        CHECK(!m.feed(VK_LCONTROL, true, 620));
        // Long hold cancels double tap
        CHECK(!m.feed(VK_RCONTROL, true, 1000));
        CHECK(!m.feed(VK_RCONTROL, false, 1500));
        CHECK(!m.feed(VK_RCONTROL, true, 1600));
    }

    // 2. Shake detector
    {
        ShakeDetector sd{};
        sd.reversalThreshold = 3;
        sd.minDistanceDip = 200;
        CHECK(!sd.feed(0, 0, 1.0f, 0));
        CHECK(!sd.feed(100, 0, 1.0f, 40));
        CHECK(!sd.feed(0, 0, 1.0f, 80));
        CHECK(!sd.feed(100, 0, 1.0f, 120));
        CHECK(sd.feed(0, 0, 1.0f, 160));
    }

    // 3. Spotlight 2.2x default zoom + spatial hysteresis + 4-rect clip + viewport clamp
    {
        SpotlightEngine se;
        CHECK(std::fabs(se.settings().zoomLevel - 2.2f) < 0.001f);
        se.activate({100, 100}, 1000);
        CHECK(se.step(0.016f, 950) && se.animState() == SpotlightAnimState::FadeIn);
        CHECK(se.isShowing());
        CHECK(std::fabs(se.currentZoom() - 2.2f) < 0.001f);
        se.adjustZoomByWheel(120);
        CHECK(std::fabs(se.currentZoom() - 2.4f) < 0.001f);
        for (int i = 0; i < 20; ++i) se.adjustZoomByWheel(-120);
        CHECK(std::fabs(se.currentZoom() - 1.25f) < 0.001f);
        for (int i = 0; i < 20; ++i) se.adjustZoomByWheel(120);
        CHECK(std::fabs(se.currentZoom() - 4.0f) < 0.001f);
        se.step(0.016f, 1300);
        CHECK(se.animState() == SpotlightAnimState::Holding);
        se.dismiss(1400);
        se.step(0.016f, 1700);
        CHECK(!se.isActive());

        const RECT mon{0, 0, 1920, 1080};
        const auto zv = SpotlightEngine::computeZoomViewport(mon, {0, 0}, 2.2f);
        CHECK(zv.sourceRect.left >= 0 && zv.sourceRect.top >= 0);
        CHECK(zv.sourceRect.right <= 1920 && zv.sourceRect.bottom <= 1080);
        CHECK(std::fabs(zv.effectiveZoom - 2.2f) < 0.001f);

        const auto clip = SpotlightEngine::computeFourRectClipGeometry(1920, 1080, 960, 540, 150);
        CHECK(clip.outerStripCount == 4);
        CHECK(clip.centerBox.right - clip.centerBox.left == 300.0f);

        ViewportBounds sticky{200, 200, 512, 512, false};
        const auto same = SpotlightEngine::applySpatialHysteresisViewport(sticky, 250, 250, 400, 400, mon, 64);
        CHECK(same.x == sticky.x && same.y == sticky.y && same.w == sticky.w);
    }

    // 4. Keycast smart filter, password suppression, burst merge & PPT fullscreen detection
    {
        KeycastSettings raw{};
        raw.displayDurationMs = -50;
        raw.opacity = 5;
        raw.fontSize = 200;
        const auto clean = KeycastEngine::sanitizeSettings(raw);
        CHECK(clean.displayDurationMs >= 600);
        CHECK(clean.opacity >= 20);
        CHECK(clean.fontSize == 64);

        KeycastEngine kc;
        CHECK(KeycastEngine::isPowerPointSlideshowClass(L"PPTFrameClass"));
        CHECK(KeycastEngine::isPowerPointSlideshowClass(L"screenClass"));
        CHECK(!KeycastEngine::isPowerPointSlideshowClass(L"Notepad"));

        // Ctrl+Alt+Shift+C chord token integrity
        const auto tok = KeycastEngine::splitComboTokens("Ctrl+Alt+Shift+C");
        CHECK(tok.size() == 4 && tok[0] == "Ctrl" && tok[3] == "C");
        // Ctrl++ zoom shortcut keeps literal '+'
        const auto plusTok = KeycastEngine::splitComboTokens("Ctrl++");
        CHECK(plusTok.size() == 2 && plusTok[0] == "Ctrl" && plusTok[1] == "+");

        // Password box MUST suppress display
        KeyEventInfo pwd{'A', true, false, false, false, true, {}};
        CHECK(!kc.pushKeyEvent(pwd, 100));
        CHECK(kc.isPrivacySuppressed());
        CHECK(!kc.hasVisibleContent());

        // Merge repeated shortcut burst
        CHECK(kc.pushCombo("Ctrl+C", 200));
        CHECK(kc.pushCombo("Ctrl+C", 350));
        CHECK(kc.rows().size() == 1 && kc.rows()[0].items[0].repeatCount == 2);
        bool stillActive = true;
        for (int f = 0; f < 30; ++f) stillActive = kc.step(0.016f, 5000 + static_cast<uint64_t>(f * 16));
        CHECK(!stillActive && !kc.hasVisibleContent()); // smoothly faded out -> idle 0% CPU
    }

    // 5. CommandBus registration, theme switching & clean lifecycle
    {
        CommandBus bus;
        CHECK(coop::present_assist::Register(bus) == Status::Ok);
        CHECK(bus.Contains(ToolId::Spotlight));
        CHECK(bus.Contains(ToolId::Keycast));
        for (const char* t : {"theme clay light", "theme clay dark", "theme blue light", "theme blue dark"}) {
            CHECK(bus.Dispatch(Summon{ToolId::Spotlight, t}) == Status::Ok);
            CHECK(bus.Dispatch(Summon{ToolId::Keycast, t}) == Status::Ok);
        }
        CHECK(bus.Dispatch(Summon{ToolId::Spotlight, "zoom 2.2"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Spotlight, "zoom 99.0"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::Spotlight, "zoom 2.2garbage"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::Spotlight, "zoom nan"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::Spotlight, "zoom inf"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, std::string_view("opacity 80\0", 11)}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "privacy on"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "enable"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "push Ctrl+C"}) == Status::Unsupported);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "dismiss"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "privacy off"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "push Ctrl+C"}) == Status::Unsupported);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "privacy on"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "enable"}) == Status::Ok);
        CHECK(bus.Dispatch(Dismiss{ToolId::Keycast}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "privacy off"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "push Ctrl+C"}) == Status::Unsupported);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "disable"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Spotlight, "ripple on"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "ppt_safe on"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "opacity 80"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "opacity 80px"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "opacity 5"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "font 16"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "font 16px"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "font 999"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "duration 1400"}) == Status::Ok);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "duration 1400ms"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Summon{ToolId::Keycast, "duration 100"}) == Status::InvalidArgument);
        CHECK(bus.Dispatch(Dismiss{ToolId::Spotlight}) == Status::Ok);
        CHECK(bus.Dispatch(Dismiss{ToolId::Keycast}) == Status::Ok);
        CHECK(bus.Dispatch(TrimMemory{TrimLevel::Critical}) == Status::Ok);
        CHECK(bus.Dispatch(PowerStateChange{PowerState::Suspend}) == Status::Ok);
    }

    std::cout << "present_assist_tests PASSED (" << g_checks << " checks)\n";
    return 0;
}

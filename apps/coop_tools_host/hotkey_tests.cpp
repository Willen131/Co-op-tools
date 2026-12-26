// Purpose: Offline hotkey policy and diagnostic privacy regression tests
// Entry: coop_host_hotkey_tests
// Layer: L5 tests
// Thread: Test thread and diagnostic writer only
// Ownership: Dedicated portable fixture, no desktop, registration or hooks
// License: GPL-3.0
#include "host.h"
#include <fstream>

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)
namespace coop::host {
struct HotkeyTest {
    static int settings(const fs::path& data) {
        Hotkeys keys(nullptr);
        keys.slots_ = {
            {{ToolId::Ocr, MOD_ALT, 'O', "show"}, false, true},
            {{ToolId::ColorPicker, MOD_WIN|MOD_SHIFT, 'C', "pick"}, false, true, true},
            {{ToolId::DialogJump, MOD_CONTROL|MOD_SHIFT, 'G', "reverse"}},
            {{ToolId::FileSearch, MOD_ALT, VK_SPACE}, false, true},
            {{ToolId::Spotlight, 0, VK_CONTROL}, false, true}};
        const auto json = keys.effective();
        CHECK(json == R"({"ocr":["Alt","O"],"color_picker":["Ctrl","Alt","Shift","C"],"dialog_jump.reverse":[],"file_search":["Alt","Space"],"spotlight":["Ctrl","Ctrl"]})" "\n");
        keys.release();
        CHECK(keys.effective() == R"({"ocr":[],"color_picker":[],"dialog_jump.reverse":[],"file_search":[],"spotlight":[]})" "\n");
        keys.active_ = true;
        CHECK(keys.registrationFailed());
        CHECK(!keys.hasConflict());
        keys.slots_[0].conflict = true;
        CHECK(keys.hasConflict());
        keys.scope_ = {true};
        CHECK(!keys.registrationFailed() && !keys.hasConflict());
        keys.scope_ = {};
        keys.release();
        CHECK(!keys.hasConflict());
        for (auto& slot : keys.slots_) slot.enabled = slot.binding.tool == ToolId::DialogJump;
        CHECK(!keys.registrationFailed());
        keys.scope_.dialog = true;
        CHECK(keys.registrationFailed());
        keys.slots_[2].fallback = true;
        CHECK(!keys.registrationFailed());
        SettingsWatch watcher;
        CHECK(watcher.start(data));
        auto observe = [&](unsigned expected) {
            for (int i = 0; i < 12; ++i) {
                if (WaitForSingleObject(watcher.signal(), 1000) != WAIT_OBJECT_0) return false;
                const auto changes = watcher.consume();
                // A previous close can emit a second LAST_WRITE notification.
                if (expected ? (changes & expected) != 0 : changes == 0) return true;
            }
            return false;
        };
        CHECK(publish_shortcuts(data, json));
        CHECK(observe(0));
        {
            UniqueHandle locked(CreateFileW((data/L"hotkeys.effective.json").c_str(), GENERIC_READ,
                FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
            CHECK(locked && !publish_shortcuts(data, keys.effective()));
        }
        CHECK(setting_bytes(data/L"hotkeys.effective.json", 512) == json);
        CHECK(!setting_bytes(data/L"hotkeys.effective.json", 5));
        CHECK(publish_shortcuts(data, keys.effective()));
        CHECK(setting_bytes(data/L"hotkeys.effective.json", 512) == keys.effective());
        std::ofstream(data/L"hotkeys.tmp", std::ios::binary) << "[ocr]\r\nenabled=0\r\n";
        CHECK(MoveFileExW((data/L"hotkeys.tmp").c_str(), (data/L"hotkeys.ini").c_str(), MOVEFILE_REPLACE_EXISTING));
        CHECK(observe(shortcuts));
        CHECK(setting_bytes(data/L"hotkeys.ini", 512) == "[ocr]\r\nenabled=0\r\n");
        std::ofstream(data/L"appearance.txt", std::ios::binary) << "blue dark zh\n";
        CHECK(observe(appearance));
        CHECK(setting_bytes(data/L"appearance.txt", 512) == "blue dark zh\n");
        std::ofstream(data/L"runtime.tmp") << R"({"enabled_tools":{"dialog_jump":false}})";
        CHECK(MoveFileExW((data/L"runtime.tmp").c_str(), (data/L"runtime_settings.json").c_str(),
                          MOVEFILE_REPLACE_EXISTING));
        CHECK(observe(runtime));
        auto config = RuntimeSettings::parse(*setting_bytes(data/L"runtime_settings.json", 1024));
        CHECK(config && !config->allows("dialog_jump") && config->allows("ocr"));
        CHECK(!RuntimeSettings::parse(R"({"dimmer_percent":96})"));
        CHECK(!RuntimeSettings::parse(R"({"awake_minutes":12.5})"));
        CHECK(!RuntimeSettings::parse(R"({"port_confirm_kill":"false"})"));
        CHECK(!RuntimeSettings::parse(R"({"enabled_tools":{"ocr":1}})"));
        CHECK(!RuntimeSettings::parse("{"));
        for (int i = 0; i < 20; ++i) CHECK(publish_shortcuts(data, json));
        CHECK(setting_bytes(data/L"hotkeys.effective.json", 512) == json);
        return 0;
    }
    static int ini_and_location() {
        struct Stub final : IToolModule {
            Status OnSummon(const Summon&) noexcept override { return Status::Ok; }
            void OnDismiss() noexcept override {}
            void OnTrimMemory(TrimLevel) noexcept override {}
            void OnPowerStateChange(PowerState) noexcept override {}
        };
        CommandBus bus;
        for (auto tool : {ToolId::Snip, ToolId::Pin, ToolId::Ocr, ToolId::DialogJump, ToolId::AudioCleanPaste})
            CHECK(bus.Register(tool, std::make_unique<Stub>()) == Status::Ok);
        Hotkeys keys(nullptr);
        struct Sentinel {
            Hotkeys& target;
            ~Sentinel() { target.foreground_ = nullptr; }
        } sentinel{keys};
        keys.foreground_ = reinterpret_cast<HWINEVENTHOOK>(1);
        const std::string ini =
            "\xEF\xBB\xBF; comment\r\n"
            "# hash comment\n"
            " [OCR] \r\n"
            "  Key = \"0x4B\" \r\n"
            "  MODS = 7\r\n"
            "  Enabled =\r\n"
            "[dialog_jump.reverse]\n"
            "enabled=0\n"
            "[snip]\n"
            "key=76\n"
            "mods=8\n"
            "[pin]\n"
            "key=135\n"
            "mods=1\n";
        keys.install(bus, std::string_view(ini));
        auto findSlot = [&](ToolId id, std::string_view payload = {}) -> const Hotkeys::Slot* {
            for (const auto& s : keys.slots_)
                if (s.binding.tool == id && s.binding.payload == payload) return &s;
            return nullptr;
        };
        const auto* ocr = findSlot(ToolId::Ocr, "show");
        CHECK(ocr && ocr->enabled && ocr->binding.key == 'K' && ocr->binding.mods == 7u);
        const auto* rev = findSlot(ToolId::DialogJump, "reverse");
        CHECK(rev && !rev->enabled);
        const auto* snip = findSlot(ToolId::Snip);
        CHECK(snip && snip->enabled && snip->binding.key == VK_F1 && snip->binding.mods == 0u);
        const auto* pin = findSlot(ToolId::Pin);
        CHECK(pin && pin->enabled && pin->binding.key == VK_F24 && pin->binding.mods == MOD_ALT);
        Hotkeys fmt(nullptr);
        fmt.slots_ = {
            {{ToolId::Snip, 0, VK_F1}, false, true},
            {{ToolId::Pin, 0, VK_F3}, false, true},
            {{ToolId::Ocr, MOD_ALT, VK_F24, "show"}, false, true}};
        CHECK(fmt.effective() == R"({"snip":["F1"],"pin":["F3"],"ocr":["Alt","F24"]})" "\n");
        fmt.location_thread_ = 4242;
        CHECK(fmt.watch_location(nullptr, false) && fmt.location_thread_ == 4242u);
        CHECK(fmt.watch_location(nullptr, true) && fmt.location_thread_ == 0u);
        return 0;
    }
    static int keycast_settings() {
        static_assert(noexcept(RuntimeSettings::parse(std::string_view{})));
        const RuntimeSettings defaults;
        CHECK(defaults.keycastPosition == "top_left" && defaults.keycastFilterMode == "shortcuts_and_confirm");
        const auto empty = RuntimeSettings::parse("{}");
        CHECK(empty && empty->keycastPosition == defaults.keycastPosition &&
              empty->keycastFilterMode == defaults.keycastFilterMode && empty->keycastDuration == 2500);
        constexpr std::string_view legacy[]{"bottom_center", "bottom_left", "bottom_right"};
        for (size_t i = 0; i < std::size(legacy); ++i) {
            for (bool shortcutsOnly : {false, true}) {
                const auto config = RuntimeSettings::parse(
                    R"({"keycast_position":)" + std::to_string(i) +
                    R"(,"keycast_shortcuts_only":)" + (shortcutsOnly ? "true}" : "false}"));
                CHECK(config && config->keycastPosition == legacy[i]);
                CHECK(config->keycastFilterMode == (shortcutsOnly ? "shortcuts_and_confirm" : "all_keys"));
            }
        }
        for (const char* position : {"top_left", "top_center", "top_right",
                                     "bottom_left", "bottom_center", "bottom_right"}) {
            for (const char* mode : {"shortcuts_and_confirm", "all_keys", "shortcuts_only",
                                     "with_single_modifiers", "smart_shortcuts"}) {
                const auto config = RuntimeSettings::parse(
                    std::string(R"({"keycast_position":")") + position + R"(","keycast_filter_mode":")" + mode + R"("})");
                CHECK(config && config->keycastPosition == position);
                CHECK(config->keycastFilterMode == (std::string_view(mode) == "smart_shortcuts"
                                                    ? "shortcuts_and_confirm" : mode));
            }
        }
        auto mixed = RuntimeSettings::parse(
            R"({"keycast_shortcuts_only":true,"keycast_filter_mode":"all_keys","keycast_position":1})");
        CHECK(mixed && mixed->keycastFilterMode == "all_keys" && mixed->keycastPosition == "bottom_left");
        mixed = RuntimeSettings::parse(R"({"keycast_filter_mode":"shortcuts_only","keycast_shortcuts_only":false})");
        CHECK(mixed && mixed->keycastFilterMode == "shortcuts_only");
        mixed = RuntimeSettings::parse(R"({"keycast_shortcuts_only":1,"keycast_filter_mode":"smart_shortcuts"})");
        CHECK(mixed && mixed->keycastFilterMode == "shortcuts_and_confirm");
        for (const char* invalid : {
                 R"({"keycast_position":"middle"})", R"({"keycast_position":"1"})",
                 R"({"keycast_position":true})", R"({"keycast_position":null})",
                 R"({"keycast_position":-1})", R"({"keycast_position":3})",
                 R"({"keycast_position":0.5})", R"({"keycast_position":2.1})",
                 R"({"keycast_position":1e100})", R"({"keycast_shortcuts_only":"true"})",
                 R"({"keycast_shortcuts_only":0})", R"({"keycast_filter_mode":false})",
                 R"({"keycast_filter_mode":"unknown","keycast_shortcuts_only":true})",
                 R"({"keycast_duration":599})", R"({"keycast_duration":10001})",
                 R"({"keycast_duration":2500.5})"}) {
            CHECK(RuntimeSettings::parse(invalid) == std::nullopt);
        }
        return 0;
    }
    static int preferences() {
        struct Probe : IToolModule {
            std::string last;
            bool active{};
            unsigned starts{}, stops{};
            Status OnSummon(const Summon& cmd) noexcept override {
                last = cmd.payload;
                if (last=="stop") ++stops; else ++starts;
                if (cmd.tool == ToolId::PortProcessKiller) return Status::InvalidArgument;
                if (last.starts_with("status ")) return active ? Status::Ok : Status::Unsupported;
                return Status::Ok;
            }
            void OnDismiss() noexcept override { ++stops; }
            void OnTrimMemory(TrimLevel) noexcept override {}
            void OnPowerStateChange(PowerState) noexcept override {}
        };
        CommandBus bus;
        auto clipboard=std::make_unique<Probe>();
        auto& resident=*clipboard;
        CHECK(bus.Register(ToolId::Clipboard,std::move(clipboard))==Status::Ok);
        constexpr auto power = ToolId::AwakeNightDimmer;
        auto module = std::make_unique<Probe>();
        auto& state = *module;
        CHECK(bus.Register(power, std::move(module)) == Status::Ok);
        RuntimeSettings current;
        auto next = RuntimeSettings::parse(R"({"dimmer_percent":55,"awake_minutes":15,
            "color_picker_format":"rgb","clean_paste_strip_utm":false})");
        CHECK(next && current.update(bus, *next) == Status::Ok);
        CHECK(state.last == "status awake");
        CHECK(resident.starts==1 && resident.last=="start");
        CHECK(!current.allows("keycast") && !current.allows("keyboard_remap"));
        CHECK(current.update(bus,*next)==Status::Ok && resident.starts==1);
        next->enabled["clipboard"]=false;
        CHECK(current.update(bus,*next)==Status::Ok && resident.stops==1);
        next->enabled["clipboard"]=true;
        CHECK(current.update(bus,*next)==Status::Ok && resident.starts==2);
        CHECK(current.dispatch(bus, {power}) == Status::Ok && state.last == "awake 15");
        state.active = true;
        next->dimmer = 65;
        CHECK(current.update(bus, *next) == Status::Ok && state.last == "dim 65");
        CHECK(current.dispatch(bus, {power, "awake"}) == Status::Ok && state.last == "awake");
        CHECK(current.dispatch(bus, {power, "bind 99"}) == Status::Ok);
        next->minutes = 30;
        CHECK(current.update(bus, *next) == Status::Ok && state.last == "bind 99");
        CHECK(bus.Register(ToolId::PortProcessKiller, std::make_unique<Probe>()) == Status::Ok);
        next->confirmKill = false;
        CHECK(current.update(bus, *next) == Status::Unsupported && current.confirmKill);
        for (auto tool : {ToolId::ColorPicker, ToolId::AudioCleanPaste}) {
            auto fake = std::make_unique<Probe>();
            auto& result = *fake;
            CHECK(bus.Register(tool, std::move(fake)) == Status::Ok);
            const bool pick = tool == ToolId::ColorPicker;
            CHECK(current.dispatch(bus, {tool, pick ? "pick" : "paste"}) == Status::Ok);
            CHECK(result.last == (pick ? "rgb" : "paste plain"));
        }
        return 0;
    }
    static int exercise() {
        const Binding clip{ToolId::Clipboard, MOD_ALT, 'V', "private-test-payload"};
        CHECK(fallback_for(clip) == Fallback::Conflict);
        for (UINT mods : {MOD_CONTROL, MOD_CONTROL | MOD_SHIFT}) {
            const Binding jump{ToolId::DialogJump, mods, 'G'};
            CHECK(fallback_for(jump) == Fallback::Hook);
            CHECK(!eligible(jump, {}) && eligible(jump, {false,true}) && !eligible(jump, {true,true}));
        }
        CHECK(fallback_for({ToolId::Snip, 0, VK_F1}) == Fallback::Hook);
        CHECK(eligible(clip, {}) && eligible(clip, {false, true}) && !eligible(clip, {true}));
        CHECK(view_tool(View::Clipboard) == clip.tool);
        Hotkeys keys(nullptr);
        keys.slots_.push_back({clip});
        keys.spotlight_=1;
        auto edge=[&](DWORD flags,DWORD ms){return keys.handle_key({VK_LCONTROL,0,flags,ms,0},[]()->UINT{return 0;});};
        CHECK(!edge(0,100) && !edge(0,300) && !edge(LLKHF_UP,351) && !keys.last_ctrl_);
        CHECK(!edge(0,400) && !edge(LLKHF_UP,650) && keys.last_ctrl_==650u);
        keys.spotlight_=0;
        // A repeat or keyup queued after focus left a dialog must pass through.
        keys.held_['G'] = true;
        keys.dialogHeld_['G'] = HWND_MESSAGE;
        CHECK(!keys.handle_key({'G', 0, 0, 0, 0}, []() -> UINT { return MOD_CONTROL; }));
        CHECK(!keys.held_['G']);
        keys.scope_ = {true};
        CHECK(keys.awaitingForeground());
        keys.pause();
        CHECK(!keys.awaitingForeground());
        keys.pause();
        keys.suspend(true);
        CHECK(!keys.awaitingForeground());
        keys.suspend(false);
        keys.lock(true);
        CHECK(!keys.awaitingForeground());
        keys.lock(false);
        CHECK(keys.awaitingForeground());
        // Unregistered and wrong-source messages are rejected before sampling the desktop.
        CHECK(!keys.lookup(1, false) && !keys.lookup(1, true));
        keys.scope_ = {};
        CHECK(!keys.awaitingForeground());
        return 0;
    }
};
}

int main() {
    using namespace coop;
    using namespace coop::host;
    const auto dir = fs::current_path();
    CHECK(dir.filename() == L"hotkey-sandbox" && fs::is_regular_file(dir/L"portable.flag"));
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
    struct Cleanup { ~Cleanup() { CoUninitialize(); } } apartment;
    if (const int error = HotkeyTest::keycast_settings()) return error;
    if (const int error = HotkeyTest::preferences()) return error;
    if (const int error = HotkeyTest::ini_and_location()) return error;
    const auto link = dir/L"Co-op Tools.lnk";
    std::ofstream(dir/L"CoopTools.exe") << "fixture";
    for (bool startup : {false, true}) {
        CHECK(syncLink(dir, dir, startup, false));
        CHECK(fs::exists(link) && syncLink(dir, dir, startup, false));
        CHECK(!syncLink(dir, dir, !startup, true));
        CHECK(!syncLink(dir/L"other", dir, startup, true));
        CHECK(syncLink(dir, dir, startup, true) && !fs::exists(link));
        CHECK(syncLink(dir, dir, startup, true));
    }
    std::ofstream(link) << "unrelated";
    CHECK(!syncLink(dir, dir, false, false) && !syncLink(dir, dir, false, true));
    CHECK(setting_bytes(link, 1024) == "unrelated");
    fs::remove(link);
    fs::remove(dir/L"CoopTools.exe");
    Paths paths{dir, dir/L"data", true};
    const auto log = paths.data/L"hotkey-diag.log";
    CHECK(!fs::is_symlink(paths.data));
    fs::remove(log);
    if (const int error = HotkeyTest::settings(paths.data)) return error;
    constexpr auto name = L"COOP_HOTKEY_DIAG";
    for (auto value : {L"", L"0", L"10", L"true", L"1 "}) {
        CHECK(SetEnvironmentVariableW(name, value));
        HotkeyDiag diag(paths);
        CHECK(!HotkeyDiag::enabled());
        HotkeyDiag::mark(Stage::dispatch, ToolId::Clipboard);
    }
    CHECK(SetEnvironmentVariableW(name, L"1"));
    {
        HotkeyDiag diag({dir, paths.data, false});
        CHECK(!HotkeyDiag::enabled());
    }
    CHECK(!fs::exists(log));
    {
        HotkeyDiag diag(paths);
        CHECK(HotkeyDiag::enabled());
        if (const int error = HotkeyTest::exercise()) return error;
        const auto start = HotkeyDiag::now();
        std::thread worker([start] {
            HotkeyDiag::mark(Stage::pipe_done, ToolId::Clipboard, 0, start);
        });
        worker.join();
    }
    CHECK(!HotkeyDiag::enabled());
    std::ifstream input(log);
    uint64_t previous{};
    for (auto stage : {"message", "reject", "hook_message", "reject", "pipe_done"}) {
        std::string line;
        CHECK(std::getline(input, line));
        unsigned long long stamp{}, elapsed{};
        unsigned tool{}, status{};
        char label[32]{};
        int consumed{};
        CHECK(sscanf_s(line.c_str(), "t_us=%llu tool=%u stage=%31s elapsed_us=%llu status=%u%n",
                       &stamp, &tool, label, 32u, &elapsed, &status, &consumed) == 5);
        CHECK(static_cast<size_t>(consumed) == line.size());
        CHECK(stamp >= previous && stamp > 0 && elapsed <= stamp);
        CHECK(tool == 20 && std::string_view(label) == stage);
        CHECK(status == (std::string_view(stage) == "reject" ? 1u : 0u));
        previous = stamp;
    }
    CHECK(input.peek() == EOF);
    return 0;
}

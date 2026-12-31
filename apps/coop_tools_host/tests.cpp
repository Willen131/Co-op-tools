// Purpose: Portable multi-process host acceptance with disposable peers
// Entry: coop_host_tests, also copied as GPUI and viewer fixtures
// Layer: L5
// Thread: Test main, synchronous pipe client under CTest timeout
// Ownership: Only the unique sandbox and processes created by this test
// License: GPL-3.0
#include "host.h"
#include <coop/PhysicalInput.h>
#include <shellapi.h>
#include <fstream>
#include <iostream>
#include <stdexcept>

#include <chrono>
#include <exception>

// Desktop and Tray live in the entry translation unit. Use its sandbox path
// with observable launcher registrations and no calls to the real tray.
namespace {
struct ShutdownLog {
    std::chrono::steady_clock::time_point trayDeleted{};
    bool (*panel)() noexcept {};
    bool (*phrases)() noexcept {};
    bool (*preview)(std::wstring_view) noexcept {};
    void (*ocr)(std::wstring_view) noexcept {};
    unsigned deletes{};
    HWND deletedWindow{};
    UINT deletedId{};
    bool attached() const { return panel && phrases && preview && ocr; }
    bool detached() const { return !panel && !phrases && !preview && !ocr; }
};
thread_local ShutdownLog shutdownLog;
BOOL record_tray_call(DWORD operation, NOTIFYICONDATAW* data) noexcept {
    if (operation == NIM_DELETE) {
        shutdownLog.trayDeleted = std::chrono::steady_clock::now();
        ++shutdownLog.deletes;
        shutdownLog.deletedWindow = data->hWnd;
        shutdownLog.deletedId = data->uID;
    }
    return TRUE;
}
}
namespace coop::window_gesture {
void SetSuperPanelLauncher(bool (*fn)() noexcept) noexcept { shutdownLog.panel = fn; }
}
namespace coop::clipboard_input {
void SetPhraseLauncher(bool (*fn)() noexcept) noexcept { shutdownLog.phrases = fn; }
}
namespace coop::search_omni {
void SetPreviewLauncher(bool (*fn)(std::wstring_view) noexcept) noexcept { shutdownLog.preview = fn; }
}
namespace coop::ocr_translate {
void SetWorkspaceLauncher(void (*fn)(std::wstring_view) noexcept) noexcept { shutdownLog.ocr = fn; }
}
#define COOP_HOST_SANDBOX
#define COOP_HOST_HAS_window_gesture
#define COOP_HOST_HAS_clipboard_input
#define COOP_HOST_HAS_search_omni
#define COOP_HOST_OCR
#define Shell_NotifyIconW record_tray_call
#define wWinMain sandbox_entry
#include "main.cpp"
#undef wWinMain
#undef Shell_NotifyIconW
#undef COOP_HOST_OCR
#undef COOP_HOST_HAS_search_omni
#undef COOP_HOST_HAS_clipboard_input
#undef COOP_HOST_HAS_window_gesture
#undef COOP_HOST_SANDBOX

using namespace coop;
using namespace coop::host;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

namespace coop::host {
struct ShellTest {
    static void shortHandshake(Shell& shell, DWORD ms) noexcept { shell.handshakeWarningMs_ = ms; }
    static void visibility(Shell& shell, std::function<bool(DWORD)> probe) {
        shell.visibilityProbe_ = std::move(probe);
    }
    static UniqueHandle process(Shell& shell) {
        std::lock_guard guard(shell.mutex_);
        HANDLE copy{};
        if (shell.liveProcess_ && DuplicateHandle(GetCurrentProcess(), shell.liveProcess_,
            GetCurrentProcess(), &copy, SYNCHRONIZE, FALSE, 0)) return UniqueHandle(copy);
        return UniqueHandle{};
    }
    static std::string lastEvent(Shell& shell) {
        std::lock_guard guard(shell.mutex_);
        return shell.hotkeyEvent_;
    }
    static bool stopping(const Shell& shell) noexcept {
        return WaitForSingleObject(shell.stop_.get(), 0) == WAIT_OBJECT_0;
    }
};
struct HotkeyTest {
    struct Observer final : IToolModule {
        Status OnSummon(const Summon&) noexcept override { return Status::Unsupported; }
        void OnDismiss() noexcept override {}
        void OnTrimMemory(TrimLevel) noexcept override {}
        void OnPowerStateChange(PowerState) noexcept override {}
    };
    static void conflicts(HWND window, const fs::path& dir) {
        CHECK(!GetShellWindow() && !GetForegroundWindow());
        std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> rival(
            CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE,
                            nullptr, GetModuleHandleW(nullptr), nullptr), DestroyWindow);
        CHECK(rival && RegisterHotKey(rival.get(), 1, MOD_ALT, 'X'));
        CHECK(RegisterHotKey(rival.get(), 2, MOD_CONTROL|MOD_ALT, 'M'));
        const auto data = dir/L"conflicts";
        CHECK(fs::create_directory(data));
        const auto endpoint = L"Kernel.v1.Test.Conflicts." + std::to_wstring(GetCurrentProcessId());
        Desktop app(window, {dir, data, true}, endpoint);
        for (auto id : {ToolId::Ocr, ToolId::AudioCleanPaste})
            CHECK(app.bus.Register(id, std::make_unique<Observer>()) == Status::Ok);
        const auto ini = data/L"hotkeys.ini";
        const auto file = data/L"hotkeys.effective.json";
        const auto base = "[cli_mcp]\nenabled=0\n[photo_viewer]\nenabled=0\n";
        std::ofstream(ini) << base;
        CHECK(app.reload(shortcuts));
        auto& keys = app.keys;
        const auto both = keys.effective();
        CHECK(keys.registrationFailed() && keys.hasConflict());
        CHECK(both.find(R"("ocr":[])") != std::string::npos);
        CHECK(both.find(R"("audio_clean_paste.audio":[])") != std::string::npos);
        CHECK(both.find(R"("audio_clean_paste":["Ctrl","Shift","V"])") != std::string::npos);
        CHECK(both.ends_with(R"("@conflict:audio_clean_paste.audio":["Ctrl","Alt","M"],"@conflict:ocr":["Alt","X"]})" "\n"));
        CHECK(setting_bytes(file, 4096) == both);
        CHECK(ShellTest::lastEvent(app.shell) == "hotkeys conflict " + both);

        keys.lock(true);
        app.refresh(true);
        CHECK(!keys.hasConflict() && !keys.registrationFailed());
        CHECK(keys.effective().find("@conflict:") == std::string::npos);
        CHECK(setting_bytes(file, 4096) == keys.effective());
        CHECK(ShellTest::lastEvent(app.shell) == "hotkeys\n");
        keys.lock(false);
        app.refresh(true);
        CHECK(keys.hasConflict() && keys.effective() == both);

        // Deny replacement while registration changes. A settings replay must use live data.
        UniqueHandle locked(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        CHECK(locked && UnregisterHotKey(rival.get(), 2));
        app.refresh(false, true);
        const auto one = keys.effective();
        CHECK(app.publicationFailures && keys.hasConflict());
        CHECK(one.find(R"("audio_clean_paste.audio":["Ctrl","Alt","M"])") != std::string::npos);
        CHECK(one.find("@conflict:audio_clean_paste.audio") == std::string::npos);
        CHECK(one.ends_with(R"("@conflict:ocr":["Alt","X"]})" "\n"));
        CHECK(app.reload(runtime) && setting_bytes(file, 4096) == both);
        CHECK(ShellTest::lastEvent(app.shell) == "hotkeys conflict " + one);
        CHECK(UnregisterHotKey(rival.get(), 1));
        CHECK(app.reload(shortcuts)); // Same INI retries failed registrations.
        CHECK(!keys.hasConflict() && !keys.registrationFailed());
        CHECK(keys.effective().find(R"("ocr":["Alt","X"])") != std::string::npos);
        CHECK(keys.effective().find("@conflict:") == std::string::npos);
        CHECK(ShellTest::lastEvent(app.shell) == "hotkeys live " + keys.effective());
        locked.reset();
        app.publishKeys();
        CHECK(!app.publicationFailures && setting_bytes(file, 4096) == keys.effective());
        CHECK(ShellTest::lastEvent(app.shell) == "hotkeys\n");

        // Recheck also acknowledges an already healthy host after a missed notification.
        app.shell.hotkeysChanged("hotkeys conflict " + both);
        CHECK(app.reload(runtime | shortcuts, true));
        CHECK(ShellTest::lastEvent(app.shell) == "hotkeys\n");

        std::ofstream(ini) << base << "[ocr]\nenabled=0\n";
        CHECK(app.reload(shortcuts) && RegisterHotKey(rival.get(), 1, MOD_ALT, 'X'));
        app.refresh(true);
        CHECK(!keys.hasConflict() && keys.effective().find(R"("ocr":[])") != std::string::npos);
        CHECK(app.shutdown() == Status::Ok);
        CHECK(RemovePropW(window, closingProperty) == window);

        CHECK(RegisterHotKey(rival.get(), 3, 0, VK_F1));
        // Some Windows builds already reserve this chord even on a fresh desktop.
        CHECK(RegisterHotKey(rival.get(), 4, MOD_WIN|MOD_SHIFT, 'C') ||
              GetLastError() == ERROR_HOTKEY_ALREADY_REGISTERED);
        Hotkeys fallback(window);
        fallback.slots_ = {{{ToolId::Snip, 0, VK_F1}}, {{ToolId::ColorPicker, MOD_WIN|MOD_SHIFT, 'C'}}};
        CHECK(fallback.refresh().empty() && fallback.hook_);
        CHECK(!fallback.hasConflict() && !fallback.registrationFailed());
        CHECK(fallback.effective() == R"({"snip":["F1"],"color_picker":["Ctrl","Alt","Shift","C"]})" "\n");
        fallback.release();
        CHECK(RegisterHotKey(rival.get(), 5, MOD_CONTROL|MOD_ALT|MOD_SHIFT, 'C'));
        CHECK(fallback.refresh(true).empty() && fallback.hasConflict());
        CHECK(fallback.effective() == R"({"snip":["F1"],"color_picker":[],"@conflict:color_picker":["Shift","Win","C"]})" "\n");
        fallback.shutdown();

        // A destroyed registration target fails for a reason unrelated to occupancy.
        Hotkeys invalid(rival.get());
        rival.reset();
        invalid.slots_ = {{{ToolId::Ocr, MOD_ALT, 'Y'}}};
        CHECK(invalid.refresh().empty() && invalid.registrationFailed());
        CHECK(!invalid.hasConflict() && invalid.effective() == R"({"ocr":[]})" "\n");
    }
    static bool stopped(const Hotkeys& keys) noexcept {
        return keys.stopped_ && !keys.active_ && keys.paused_ && keys.scope_.silent &&
               !Hotkeys::owner_ && !keys.hook_ && !keys.foreground_ && !keys.location_ &&
               !keys.location_thread_ && keys.slots_.empty() && !keys.held_[VK_SPACE] &&
               !keys.dialogHeld_[VK_SPACE];
    }
    static void shutdown_order(HWND window, const fs::path& dir) {
        using Clock = std::chrono::steady_clock;
        const auto endpoint = L"Kernel.v1.Test.Order." + std::to_wstring(GetCurrentProcessId());
        struct Observation {
            bool valid{true};
            unsigned unhooks{}, stops{}, dismissed{}, destroyed{};
            std::array<Clock::time_point, kTools.size()+1> released{};
            Clock::time_point blocking{}, finished{};
        } observed;
        Desktop app(window, {dir, dir/L"data", true}, endpoint);
        CHECK(Desktop::Workspace::owner == &app && shutdownLog.attached());
        const auto saved = shutdownLog;
        struct Input final : IToolModule {
            Desktop& host;
            Observation& seen;
            ToolId id;
            Input(Desktop& target, Observation& log, ToolId tool) : host(target), seen(log), id(tool) {}
            void observe(bool fast) noexcept {
                seen.valid &= host.closing && GetPropW(host.window, closingProperty) == host.window &&
                    !GetWindowLongPtrW(host.window, GWLP_USERDATA) && HotkeyTest::stopped(host.keys) &&
                    ShellTest::stopping(host.shell) == !fast &&
                    (fast ? host.tray.identity.hWnd == host.window && !shutdownLog.deletes
                          : !host.tray.identity.hWnd && shutdownLog.deletes == 1) &&
                    Desktop::Workspace::owner == &host && shutdownLog.attached() &&
                    !shutdownLog.panel() && host.kernel.has_value() && host.settings.signal();
            }
            void OnUnhook() noexcept override {
                auto& time = seen.released[static_cast<size_t>(id)];
                seen.valid &= time == Clock::time_point{} && !seen.dismissed && !seen.destroyed;
                time = Clock::now();
                observe(true);
                ++seen.unhooks;
            }
            Status OnSummon(const Summon& cmd) noexcept override {
                observe(true);
                constexpr ToolId expected[]{ToolId::Spotlight, ToolId::Keycast, ToolId::TextExpander};
                seen.valid &= seen.unhooks == 6 && seen.stops < std::size(expected) &&
                    id == expected[seen.stops] && cmd.tool == id &&
                    cmd.payload == (id == ToolId::TextExpander ? "unhook" : "stop");
                ++seen.stops;
                return Status::Ok;
            }
            void OnDismiss() noexcept override {
                observe(false);
                seen.valid &= seen.stops == 3 && !seen.destroyed && host.bus.Contains(ToolId::FileSearch);
                ++seen.dismissed;
            }
            ~Input() override {
                observe(false);
                seen.valid &= seen.dismissed == 6;
                if (id == ToolId::DialogJump) {
                    seen.blocking = Clock::now();
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    seen.finished = Clock::now();
                }
                ++seen.destroyed;
            }
            void OnTrimMemory(TrimLevel) noexcept override {}
            void OnPowerStateChange(PowerState) noexcept override {}
        };
        for (auto id : {ToolId::DialogJump, ToolId::Spotlight, ToolId::Keycast, ToolId::Clipboard,
                        ToolId::TextExpander, ToolId::FileSearch})
            CHECK(app.bus.Register(id, std::make_unique<Input>(app, observed, id)) == Status::Ok);
        CHECK(app.settings.start(app.data));
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&app));
        app.kernel->start(window);
        auto& tray = app.tray;
        tray.identity.hWnd = window;
        tray.identity.uID = 17;
        tray.installed = tray.legacy = tray.suppressClick = true;
        auto& keys = app.keys;
        keys.install(app.bus, std::string_view{});
        CHECK(keys.refresh().empty() && keys.watch_location(window));
        const auto keyboardHook = keys.hook_;
        const auto foreground = keys.foreground_, location = keys.location_;
        CHECK(keyboardHook && foreground && location && Hotkeys::owner_ == &keys);
        CHECK(keys.effective().find(R"("clipboard":["Alt","V"])") != std::string::npos);
        keys.held_[VK_SPACE] = true;
        keys.dialogHeld_[VK_SPACE] = window;
        const bool measure = GetEnvironmentVariableW(L"COOP_MEASURE_EXIT", nullptr, 0) != 0;
        if (!measure) CHECK(SetEnvironmentVariableW(L"COOP_MEASURE_EXIT", L"1"));
        const auto start = Clock::now();
        CHECK(app.shutdown() == Status::Ok);
        if (!measure) CHECK(SetEnvironmentVariableW(L"COOP_MEASURE_EXIT", nullptr));
        const auto unhookUs = reinterpret_cast<ULONG_PTR>(RemovePropW(window, L"CoopTools.Host.UnhookUs"));
        const auto trayUs = reinterpret_cast<ULONG_PTR>(RemovePropW(window, L"CoopTools.Host.TrayUs"));
        CHECK(unhookUs && trayUs >= unhookUs);
        CHECK(GetPropW(window, closingProperty) == window);
        CHECK(RemovePropW(window, closingProperty) == window);
        CHECK(observed.valid && observed.unhooks == 6 && observed.stops == 3);
        CHECK(observed.dismissed == 6 && observed.destroyed == 6);
        for (auto id : {ToolId::Spotlight, ToolId::Keycast, ToolId::TextExpander}) {
            const auto released = observed.released[static_cast<size_t>(id)];
            CHECK(start <= released && released < shutdownLog.trayDeleted && released < observed.blocking);
        }
        CHECK(shutdownLog.trayDeleted <= observed.blocking);
        CHECK(observed.finished - observed.blocking >= std::chrono::milliseconds(250));
        CHECK(!app.kernel && !app.settings.signal() && !Desktop::Workspace::owner && shutdownLog.detached());
        CHECK(!saved.panel() && !saved.phrases() && !saved.preview(L"test"));
        saved.ocr(L"test");
        for (const auto& tool : kTools) CHECK(!app.bus.Contains(tool.id));
        CHECK(!tray.identity.hWnd && !tray.identity.uID && !tray.installed && !tray.legacy && !tray.suppressClick);
        CHECK(shutdownLog.deletedWindow == window && shutdownLog.deletedId == 17);
        CHECK(stopped(keys) && !UnhookWindowsHookEx(keyboardHook));
        CHECK(!UnhookWinEvent(foreground) && !UnhookWinEvent(location));
        CHECK(RegisterHotKey(window, 400, MOD_ALT, 'V'));
        CHECK(UnregisterHotKey(window, 400));
        keys.shutdown();
        keys.install(app.bus, std::string_view{});
        CHECK(keys.refresh(true).empty() && stopped(keys));
        tray.detach();
        app.workspace.detach();
        CHECK(app.shutdown() == Status::Ok && shutdownLog.deletes == 1 && shutdownLog.detached());
        CHECK(platform_win::create_user_pipe(endpoint));
    }
    static void without_shell(HWND window, const fs::path& dir) {
        CHECK(!GetShellWindow() && !GetForegroundWindow());
        Hotkeys keys(window);
        keys.slots_.push_back({{ToolId::Clipboard, MOD_CONTROL|MOD_ALT|MOD_SHIFT, 'K', "show"}});
        CHECK(keys.refresh().empty() && keys.slots_.front().registered);
        CHECK(keys.lookup(1, false).value().tool == ToolId::Clipboard);
        keys.lock(true);
        CHECK(keys.refresh().empty() && !keys.slots_.front().registered);
        keys.lock(false);
        CHECK(keys.refresh().empty() && keys.slots_.front().registered);

        // Exercise registration and override reload only on the private desktop.
        CommandBus bus;
        CHECK(bus.Register(ToolId::Ocr, std::make_unique<Observer>()) == Status::Ok);
        const auto config = dir/L"fixture";
        CHECK(fs::create_directory(config));
        keys.install(bus, config);
        CHECK(keys.refresh().empty());
        CHECK(keys.effective().find(R"("ocr":["Alt","X"])") != std::string::npos);
        auto command = keys.lookup(keys.slots_.size(), false);
        CHECK(command && command->tool == ToolId::Ocr && command->payload == "show");
        std::ofstream(config/L"hotkeys.ini") << "[ocr]\nkey=75\nmods=7\n";
        keys.install(bus, config);
        CHECK(keys.refresh().empty());
        CHECK(keys.effective().find(R"("ocr":["Ctrl","Alt","Shift","K"])") != std::string::npos);
        std::ofstream(config/L"hotkeys.next") << "[ocr]\nenabled=0\n";
        CHECK(MoveFileExW((config/L"hotkeys.next").c_str(), (config/L"hotkeys.ini").c_str(),
                          MOVEFILE_REPLACE_EXISTING));
        keys.install(bus, config);
        CHECK(keys.refresh().empty() && !keys.lookup(keys.slots_.size(), false));
        CHECK(keys.effective().find(R"("ocr":[])") != std::string::npos);
    }
    static void exercise(HWND window) {
        Hotkeys keys(window);
        keys.slots_.push_back({{ToolId::Spotlight, 0, VK_CONTROL}});
        keys.slots_.push_back({{ToolId::Snip, 0, VK_F1}});
        keys.slots_.push_back({{ToolId::FileSearch, MOD_ALT, VK_SPACE}});
        // Supply the active fallback slots directly. No desktop hooks or keystrokes.
        auto activate = [&] {
            keys.scope_ = {};
            keys.spotlight_ = 1;
            for (auto& slot : keys.slots_) slot.fallback = true;
        };
        auto key = [&](DWORD vk, DWORD time, DWORD flags = 0) {
            return keys.handle_key({vk, 0, flags, time, 0}, []() -> UINT { return 0; });
        };
        auto tap = [&](DWORD vk, DWORD time) {
            CHECK(!key(vk, time));
            CHECK(!key(vk, time + 10, LLKHF_UP));
        };
        auto expect = [&](WPARAM id) {
            MSG msg{};
            if (id) {
                CHECK(PeekMessageW(&msg, window, key_pressed, key_pressed, PM_REMOVE));
                CHECK(msg.wParam == id);
            }
            CHECK(!PeekMessageW(&msg, window, key_pressed, key_pressed, PM_REMOVE));
        };
        activate();
        tap(VK_CONTROL, 10);
        expect(0);
        CHECK(!key(VK_CONTROL, 100));
        CHECK(!key(VK_CONTROL, 120)); // auto-repeat
        expect(0);
        CHECK(!key(VK_CONTROL, 130, LLKHF_UP));
        expect(1);
        tap(VK_LCONTROL, 200);
        tap(VK_RCONTROL, 551);
        expect(0);
        tap(VK_LCONTROL, 901);
        expect(1);
        CHECK(!key(VK_LCONTROL, 950));
        tap('C', 960);
        CHECK(!key(VK_LCONTROL, 980, LLKHF_UP));
        tap(VK_LCONTROL, 1000);
        expect(0);

        auto pause_resume = [&](DWORD vk, DWORD time) {
            keys.pause();
            CHECK(keys.refresh(true).empty() && keys.scope_.silent);
            CHECK(!key(vk, time, LLKHF_UP));
            keys.pause();
            activate();
        };
        CHECK(!key(VK_CONTROL, 1050));
        pause_resume(VK_CONTROL, 1100);
        tap(VK_CONTROL, 1150);
        expect(0);
        tap(VK_CONTROL, 1170);
        expect(1);
        CHECK(key(VK_F1, 1190));
        CHECK(key(VK_F1, 1200));
        expect(2);
        pause_resume(VK_F1, 1210);
        CHECK(key(VK_F1, 1220));
        CHECK(key(VK_F1, 1230, LLKHF_UP));
        expect(2);

        // Simulate SendInput after dismissing the command palette. Never inject
        // input into the desktop or install a global keyboard hook in this test.
        auto injected = [&](DWORD vk, DWORD flags = 0) {
            return key(vk, 1240, LLKHF_INJECTED | flags);
        };
        for (DWORD vk : {VK_LCONTROL, int('K'), VK_ESCAPE, VK_F1}) {
            CHECK(!injected(vk));
            CHECK(!injected(vk, LLKHF_UP));
        }
        CHECK(!injected(VK_SPACE));
        CHECK(!injected(VK_SPACE, LLKHF_ALTDOWN | LLKHF_LOWER_IL_INJECTED));
        CHECK(!keys.handle_key({VK_SPACE, 0, LLKHF_INJECTED | LLKHF_ALTDOWN, 1250, 0},
                               []() -> UINT { return MOD_CONTROL | MOD_ALT; }));
        expect(0);
        for (int i = 0; i < 2; ++i) {
            CHECK(!injected(VK_SPACE, LLKHF_ALTDOWN));
            CHECK(!injected(VK_SPACE, LLKHF_ALTDOWN));
            CHECK(!key(VK_SPACE, 1260, LLKHF_UP));
            CHECK(!injected(VK_SPACE, LLKHF_UP));
            expect(0);
        }
        CHECK(keys.handle_key({VK_SPACE, 0, 0, 1270, 0}, []() -> UINT { return MOD_ALT; }));
        CHECK(!injected(VK_SPACE, LLKHF_UP));
        CHECK(key(VK_SPACE, 1280, LLKHF_UP));
        expect(3);
    }
};
}

namespace {
UniqueHandle open_pipe(const std::wstring& path, DWORD pid) {
    for (int attempt = 0; attempt < 20; ++attempt) {
        UniqueHandle h(CreateFileW(path.c_str(), GENERIC_READ|GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                    SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION, nullptr));
        if (h) {
            ULONG server_pid{};
            CHECK(GetNamedPipeServerProcessId(h.get(), &server_pid) && server_pid == pid);
            return h;
        }
        CHECK(GetLastError() == ERROR_PIPE_BUSY);
        WaitNamedPipeW(path.c_str(), 250);
    }
    throw std::runtime_error("connect timeout");
}
void write_bytes(HANDLE h, const uint8_t* data, DWORD count) {
    DWORD n{};
    CHECK(WriteFile(h, data, count, &n, nullptr) && n == count);
}
void send_frame(HANDLE pipe, uint32_t seq, const Command& cmd) {
    std::vector<uint8_t> bytes(COOP_HEADER_BYTES + COOP_MAX_PAYLOAD);
    auto length = EncodeCommand({seq, cmd}, bytes);
    CHECK(length >= COOP_HEADER_BYTES);
    write_bytes(pipe, bytes.data(), 7);
    write_bytes(pipe, bytes.data()+7, static_cast<DWORD>(length-7));
}
void read_ack(HANDLE pipe, uint32_t seq, Status expected) {
    DWORD n{};
    uint8_t ack[20]{};
    CHECK(ReadFile(pipe, ack, 20, &n, nullptr) && n == 20);
    CHECK(!memcmp(ack, "COOP\1\0\0\x80\0\0", 10) && !memcmp(ack+12, &seq, 4));
    CHECK(ack[10] == static_cast<uint8_t>(expected) && ack[11] == 0);
}
void exchange_frame(HANDLE pipe, uint32_t seq, const Command& cmd, Status expected) {
    send_frame(pipe, seq, cmd);
    read_ack(pipe, seq, expected);
}
void check_kernel_startup(HWND window) {
    const auto pid = GetCurrentProcessId();
    const auto endpoint = L"Kernel.v1.Test.Start." + std::to_wstring(pid);
    CommandBus bus;
    UniqueHandle client;
    ULONGLONG closing{};
    {
        Kernel kernel(endpoint);
        client = open_pipe(pipe_name(endpoint), pid);
        send_frame(client.get(), 41, Summon{ToolId::Snip, "early"});
        bool rejected = false;
        try { kernel.start(window); }
        catch (const std::logic_error&) { rejected = true; }
        CHECK(rejected);
        MSG msg{};
        CHECK(!PeekMessageW(&msg, window, frame_ready, frame_ready, PM_REMOVE));
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&bus));
        kernel.start(window);
        CHECK(GetMessageW(&msg, window, frame_ready, frame_ready) > 0);
        kernel.dispatch(bus);
        read_ack(client.get(), 41, Status::NotRegistered);
        send_frame(client.get(), 42, TrimMemory{TrimLevel::Idle});
        CHECK(GetMessageW(&msg, window, frame_ready, frame_ready) > 0);
        // Deliberately discard the second wakeup as the window shuts down.
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        closing = GetTickCount64();
    }
    CHECK(GetTickCount64() - closing < 2000);
}
std::string line(HANDLE pipe) {
    std::string result;
    while (result.size() < 64) {
        DWORD n{};
        char ch{};
        CHECK(ReadFile(pipe, &ch, 1, &n, nullptr) && n == 1);
        if (ch == '\n') return result;
        result += ch;
    }
    throw std::runtime_error("event too long");
}
void mark(const wchar_t* name) {
    std::ofstream out(fs::current_path()/name);
    out << "ok";
    CHECK(out.good());
}
void await_file(const fs::path& file) {
    for (int i = 0; i < 1000 && !fs::exists(file); ++i) Sleep(10);
    CHECK(fs::exists(file));
}
std::wstring handoff_name(const std::wstring& id, const wchar_t* phase) {
    return L"Local\\CoopTools.Handoff." + id + L"." + phase;
}
int handoff_client(const std::wstring& kernel, HANDLE notifications) {
    const auto prefix = pipe_name(L"Kernel.v1.Test.");
    CHECK(kernel.starts_with(prefix));
    const auto id = kernel.substr(prefix.size());
    auto channel = [&](const wchar_t* phase) {
        UniqueHandle handle(OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, handoff_name(id, phase).c_str()));
        CHECK(handle);
        return handle;
    };
    auto ready = channel(L"ready"), woke = channel(L"woke"), quit = channel(L"quit"), drain = channel(L"drain");
    // A newly connected pipe can precede removal of the initial "show home".
    // Round-trip a distinct view before signaling wake so it cannot coalesce.
    ULONG pid{};
    CHECK(GetNamedPipeServerProcessId(notifications, &pid));
    const auto windowClass = L"CoopTools.Host.v1.Test." + id;
    HWND target{};
    DWORD owner{};
    do {
        target = FindWindowExW(nullptr, target, windowClass.c_str(), L"Co-op Tools");
        CHECK(target && GetWindowThreadProcessId(target, &owner));
    } while (owner != pid);
    CHECK(PostMessageW(target, tray_event, 0, MAKELPARAM(NIN_KEYSELECT, 1)));
    CHECK(line(notifications) == "show tray");
    CHECK(SetEvent(ready.get()));
    CHECK(line(notifications) == "show home" && SetEvent(woke.get()));
    CHECK(line(notifications) == "quit" && SetEvent(quit.get()));
    // Hold the outgoing host in ~Shell until the successor owns both names.
    CHECK(WaitForSingleObject(drain.get(), 2000) == WAIT_OBJECT_0);
    return 0;
}
constexpr char conflictEvent[] = R"(hotkeys conflict {"ocr":[],"@conflict:ocr":["Alt","X"]})";
std::wstring handshake_event(DWORD host, const wchar_t* phase) {
    return L"Local\\CoopTools.Test.Prewarm." + std::to_wstring(host) + L"." + phase;
}
int client(int count, wchar_t** args) {
    if (count >= 10 && args[4] == pipe_name(L"Kernel.v1.Test.HiddenTimeout")) {
        const auto host = std::stoul(args[2]);
        auto signal = [&](const wchar_t* phase) {
            UniqueHandle e(OpenEventW(EVENT_MODIFY_STATE, FALSE, handshake_event(host, phase).c_str()));
            CHECK(e && SetEvent(e.get()));
        };
        UniqueHandle permit(OpenEventW(SYNCHRONIZE, FALSE, handshake_event(host, L"permit").c_str()));
        CHECK(permit);
        if (std::wstring_view(args[count - 1]) == L"--start-hidden") {
            signal(L"stalled");
            // Never opens the event pipe. The host-owned job must reap this peer.
            (void)WaitForSingleObject(permit.get(), 10000);
            return 24;
        }
        CHECK(std::wstring_view(args[8]) == L"search");
        signal(L"restarted");
        CHECK(WaitForSingleObject(permit.get(), 10000) == WAIT_OBJECT_0);
        auto notifications = open_pipe(args[6], host);
        CHECK(line(notifications.get()) == "show clipboard");
        signal(L"delivered");
        CHECK(line(notifications.get()) == "quit");
        return 0;
    }
    const auto visibilityKernel = pipe_name(L"Kernel.v1.Test.HiddenVisibility.");
    if (count >= 10 && std::wstring_view(args[4]).starts_with(visibilityKernel)) {
        const auto scenario = std::wstring_view(args[4]).substr(visibilityKernel.size());
        const auto host = std::stoul(args[2]);
        auto signal = [&](const wchar_t* phase) {
            UniqueHandle e(OpenEventW(EVENT_MODIFY_STATE, FALSE, handshake_event(host, phase).c_str()));
            CHECK(e && SetEvent(e.get()));
        };
        UniqueHandle permit(OpenEventW(SYNCHRONIZE, FALSE, handshake_event(host, L"permit").c_str()));
        CHECK(permit);
        const bool hidden = std::wstring_view(args[count - 1]) == L"--start-hidden";
        if (hidden) {
            signal(L"stalled");
            CHECK(WaitForSingleObject(permit.get(), 10000) == WAIT_OBJECT_0);
            if (scenario == L"exit") return 0;
            CHECK(scenario == L"connect");
        } else {
            CHECK(scenario == L"recover" && std::wstring_view(args[8]) == L"search");
            signal(L"restarted");
            CHECK(WaitForSingleObject(permit.get(), 10000) == WAIT_OBJECT_0);
        }
        auto notifications = open_pipe(args[6], host);
        signal(L"connected");
        if (hidden) CHECK(line(notifications.get()) == "show search");
        CHECK(line(notifications.get()) == "show clipboard");
        CHECK(line(notifications.get()) == "show home");
        CHECK(line(notifications.get()) == "show clipboard");
        signal(L"delivered");
        CHECK(line(notifications.get()) == "quit");
        return 0;
    }
    if (count == 13 && std::wstring_view(args[12]) == L"--surface=search") {
        CHECK(fs::is_regular_file(L"portable.flag"));
        CHECK(std::wstring_view(args[8]) == L"search");
        // Simulate closing the shell independently, before or after connecting.
        if (fs::exists(L"exit-before-connect")) return 42;
        auto notifications = open_pipe(args[6], std::stoul(args[2]));
        return 0;
    }
    if (count == 13 && std::wstring_view(args[12]) == L"--start-hidden") {
        CHECK(fs::is_regular_file(L"data/destroy_ui.flag"));
        if (fs::exists(L"exit-before-connect")) return 42;
        auto notifications = open_pipe(args[6], std::stoul(args[2]));
        CHECK(line(notifications.get()) == "show ocr F:\\测试.png");
        return 0;
    }
    CHECK(count == 13 || count == 14);
    CHECK(std::wstring_view(args[12]) == L"--warm-standby");
    if (count == 14) CHECK(std::wstring_view(args[13]) == L"--start-hidden");
    CHECK(std::wstring_view(args[1]) == L"--host-pid");
    CHECK(std::wstring_view(args[3]) == L"--kernel-pipe");
    CHECK(std::wstring_view(args[5]) == L"--event-pipe");
    CHECK(std::wstring_view(args[7]) == L"--view" && std::wstring_view(args[8]) == L"home");
    CHECK(std::wstring_view(args[9]) == L"--data-dir" && args[10] == fs::current_path()/L"data");
    CHECK(args[11] == L"--portable-dir=" + fs::current_path().native());
    DWORD pid = std::stoul(args[2]);
    if (fs::exists(L"sandbox.exe"))
        CHECK(std::wstring_view(args[4]).starts_with(pipe_name(L"Kernel.v1.Test.")));
    else CHECK(args[4] == pipe_name(L"Kernel.v1"));
    CHECK(args[6] == pipe_name(L"Events.v1." + std::to_wstring(pid)));
    auto notifications = open_pipe(args[6], pid);
    if (fs::exists(L"handoff")) return handoff_client(args[4], notifications.get());
    if (count == 14) {
        if (fs::exists(L"event-test")) {
            CHECK(line(notifications.get()) == conflictEvent);
            notifications.reset();
            notifications = open_pipe(args[6], pid);
            CHECK(line(notifications.get()) == conflictEvent);
            mark(L"event-standby.ok");
            CHECK(line(notifications.get()) == "hotkeys");
            CHECK(line(notifications.get()) == "show ocr F:\\合成 图.png");
            mark(L"event-ocr.ok");
            CHECK(line(notifications.get()) == "show clipboard");
            mark(L"event-clipboard.ok");
            CHECK(line(notifications.get()) == "show search");
            mark(L"event-search.ok");
            CHECK(line(notifications.get()) == "quit");
            mark(L"event-quit.ok");
            return 0;
        }
        mark(L"standby.ok");
        CHECK(line(notifications.get()) == "show home");
    }
    auto kernel = open_pipe(args[4], pid);
    // The full host registers Snip and OCR. The NotRegistered assertions
    // below are for the stripped sandbox peer only.
    if (fs::exists(L"tray-test")) {
        CHECK(count == 14);
        exchange_frame(kernel.get(), 1, TrimMemory{TrimLevel::Idle}, Status::Ok);
        mark(L"ready.ok");
        CHECK(line(notifications.get()) == "show home");
        mark(L"wake.ok");
        write_bytes(kernel.get(), reinterpret_cast<const uint8_t*>("CO"), 2);
        CHECK(line(notifications.get()) == "quit");
        mark(L"quit.ok");
        return 0;
    }
    std::string large(COOP_MAX_PAYLOAD, 's');
    exchange_frame(kernel.get(), 0xdeadbeef, Summon{ToolId::Snip, large}, Status::NotRegistered);
    exchange_frame(kernel.get(), 2, Summon{ToolId::CliMcp, "&& invalid"}, Status::Unsupported);
    exchange_frame(kernel.get(), 3, Summon{ToolId::CliMcp}, Status::Failed);
    exchange_frame(kernel.get(), 4, Summon{ToolId::PhotoViewer, "relative.jpg"}, Status::InvalidArgument);
    auto path = (fs::current_path()/L"示例 图.png").u8string();
    std::string image(path.begin(), path.end());
    exchange_frame(kernel.get(), 5, Summon{ToolId::PhotoViewer, image}, Status::Ok);
    await_file(L"viewer.ok");
    exchange_frame(kernel.get(), 6, Dismiss{ToolId::PhotoViewer}, Status::Ok);
    exchange_frame(kernel.get(), 7, TrimMemory{TrimLevel::Pressure}, Status::Ok);
    exchange_frame(kernel.get(), 8, PowerStateChange{PowerState::Resume}, Status::Ok);
    for (int i = 0; i < 2; ++i) {
        uint8_t invalid[20]{};
        CHECK(EncodeCommand({9, Summon{ToolId::Snip}}, invalid) == 20);
        if (i == 0) invalid[19] = 1;
        else invalid[0] = 'X';
        write_bytes(kernel.get(), invalid, 20);
        DWORD n{};
        CHECK(!ReadFile(kernel.get(), invalid, 20, &n, nullptr) || !n);
        kernel.reset();
        kernel = open_pipe(args[4], pid);
    }
    // A same-user pipe client is not an attached physical verifier. Even the
    // exact legacy/new requests must close without an ACK or nonce. Check just
    // the existing sandbox transport; no actual input or desktop operation.
    const std::array<DWORD,4> chord{VK_MENU,VK_SPACE,VK_SPACE|0x10000u,VK_MENU|0x10000u};
    for (unsigned which=0;which<4;++which) {
        physical_input::Header request{};
        request.command=which==0?WORD(0x701):WORD(0x702);
        request.sequence=which==2?0u:100u+which;
        request.length=DWORD(sizeof(chord));
        auto keys=chord;
        if (which==3) keys[1]='A';
        std::array<uint8_t,sizeof(request)+sizeof(keys)> frame{};
        memcpy(frame.data(),&request,sizeof(request));
        memcpy(frame.data()+sizeof(request),keys.data(),sizeof(keys));
        write_bytes(kernel.get(),frame.data(),DWORD(frame.size()));
        BYTE unexpected{};
        DWORD received{};
        CHECK(!ReadFile(kernel.get(),&unexpected,1,&received,nullptr) || !received);
        kernel.reset();
        kernel=open_pipe(args[4],pid);
    }
    exchange_frame(kernel.get(),104,TrimMemory{TrimLevel::Idle},Status::Ok);

    exchange_frame(kernel.get(), 10, Summon{ToolId::Ocr}, Status::NotRegistered);
    mark(L"ready.ok");
    CHECK(line(notifications.get()) == "show home");
    mark(L"wake.ok");
    write_bytes(kernel.get(), reinterpret_cast<const uint8_t*>("CO"), 2);
    CHECK(line(notifications.get()) == "quit");
    mark(L"quit.ok");
    return 0;
}
void success(const UniqueHandle& process) {
    CHECK(process && WaitForSingleObject(process.get(), 5000) == WAIT_OBJECT_0);
    DWORD code{};
    CHECK(GetExitCodeProcess(process.get(), &code));
    if (code) throw std::runtime_error("child exit " + std::to_string(code));
}
void check_busy_shutdown(HWND window, const fs::path& dir) {
    const auto endpoint = L"Kernel.v1.Test.Busy." + std::to_wstring(GetCurrentProcessId());
    Desktop app(window, {dir, dir/L"data", true}, endpoint);
    struct Nested final : IToolModule {
        Desktop& target;
        explicit Nested(Desktop& app) : target(app) {}
        Status OnSummon(const Summon&) noexcept override { return target.shutdown(); }
        void OnDismiss() noexcept override {}
        void OnTrimMemory(TrimLevel) noexcept override {}
        void OnPowerStateChange(PowerState) noexcept override {}
    };
    CHECK(app.bus.Register(ToolId::Snip, std::make_unique<Nested>(app)) == Status::Ok);
    CHECK(app.bus.Dispatch(Summon{ToolId::Snip}) == Status::Busy);
    CHECK(app.closing && app.kernel && app.bus.Contains(ToolId::Snip));
    CHECK(Desktop::Workspace::owner == &app && shutdownLog.attached() && !shutdownLog.panel());
    CHECK(!platform_win::create_user_pipe(endpoint));
    CHECK(app.shutdown() == Status::Ok);
    CHECK(!app.kernel && !app.bus.Contains(ToolId::Snip) && platform_win::create_user_pipe(endpoint));
    CHECK(!Desktop::Workspace::owner && shutdownLog.detached());
}
void check_shutdown_order(const fs::path& dir) {
    // Never install the keyboard hook on the user's input desktop.
    const auto name = L"CoopTools.Shutdown." + std::to_wstring(GetCurrentProcessId());
    std::unique_ptr<std::remove_pointer_t<HDESK>, decltype(&CloseDesktop)> desktop(
        CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr), CloseDesktop);
    CHECK(desktop);
    std::exception_ptr error;
    std::thread worker([&] {
        try {
            CHECK(SetThreadDesktop(desktop.get()));
            CHECK(!GetShellWindow() && !GetForegroundWindow());
            std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> window(
                CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE,
                                nullptr, GetModuleHandleW(nullptr), nullptr), DestroyWindow);
            CHECK(window);
            check_busy_shutdown(window.get(), dir);
            HotkeyTest::conflicts(window.get(), dir);
            HotkeyTest::shutdown_order(window.get(), dir);
            CHECK(shutdownLog.deletes == 1 && shutdownLog.detached() && !Desktop::Workspace::owner);
        } catch (...) { error = std::current_exception(); }
    });
    worker.join();
    if (error) std::rethrow_exception(error);
}
// No real UI: both children are this executable acting as an event-pipe peer.
void check_stalled_prewarm(const fs::path& dir) {
    auto make = [](const wchar_t* phase) {
        return UniqueHandle(CreateEventW(nullptr, TRUE, FALSE, handshake_event(GetCurrentProcessId(), phase).c_str()));
    };
    auto stalled = make(L"stalled"), restarted = make(L"restarted");
    auto permit = make(L"permit"), delivered = make(L"delivered");
    CHECK(stalled && restarted && permit && delivered);
    UniqueHandle stuck, slow;
    std::exception_ptr failure;
    {
        coop::host::Shell shell(nullptr, {dir, dir/L"data", true}, L"Kernel.v1.Test.HiddenTimeout");
        constexpr DWORD interval = 800;
        ShellTest::shortHandshake(shell, interval);
        try {
            CHECK(shell.prewarm() && WaitForSingleObject(stalled.get(), 5000) == WAIT_OBJECT_0);
            stuck = ShellTest::process(shell);
            CHECK(stuck && shell.show(View::Search));
            CHECK(WaitForSingleObject(restarted.get(), 5000) == WAIT_OBJECT_0);
            CHECK(WaitForSingleObject(stuck.get(), 2000) == WAIT_OBJECT_0);
            // Unlike a hidden prewarm, a visible first launch must survive delayed IPC.
            slow = ShellTest::process(shell);
            CHECK(slow && WaitForSingleObject(slow.get(), interval * 3) == WAIT_TIMEOUT);
            CHECK(shell.show(View::Clipboard) && SetEvent(permit.get()));
            CHECK(WaitForSingleObject(delivered.get(), 5000) == WAIT_OBJECT_0);
        } catch (...) {
            failure = std::current_exception();
            if (!slow) slow = ShellTest::process(shell);
        }
    }
    // Shell closed its job, but Windows terminates job members asynchronously.
    // Both handles are duplicates of Shell's own children, not fresh PID lookups.
    const auto reaped = [](const UniqueHandle& child) {
        return !child || WaitForSingleObject(child.get(), 2000) == WAIT_OBJECT_0;
    };
    const bool reapedStuck = reaped(stuck), reapedSlow = reaped(slow);
    if (failure) {
        if (!reapedStuck || !reapedSlow) std::cerr << "prewarm test child did not exit" << std::endl;
        std::rethrow_exception(failure);
    }
    CHECK(reapedStuck && reapedSlow);
}
void check_visibility_prewarm(const fs::path& dir, std::wstring_view scenario) {
    auto make = [](const wchar_t* phase) {
        return UniqueHandle(CreateEventW(nullptr, TRUE, FALSE, handshake_event(GetCurrentProcessId(), phase).c_str()));
    };
    auto stalled = make(L"stalled"), recovered = make(L"restarted"), permit = make(L"permit");
    auto connected = make(L"connected"), delivered = make(L"delivered");
    auto observed = event();
    CHECK(stalled && recovered && permit && connected && delivered);
    UniqueHandle child, successor;
    std::exception_ptr failure;
    std::atomic<bool> hidden{}, probeOk{true};
    std::atomic<unsigned> probes{};
    DWORD pid{};
    {
        coop::host::Shell shell(nullptr, {dir, dir/L"data", true},
            L"Kernel.v1.Test.HiddenVisibility." + std::wstring(scenario));
        constexpr DWORD interval = 250;
        ShellTest::shortHandshake(shell, interval);
        ShellTest::visibility(shell, [&](DWORD target) {
            ++probes;
            if (!SetEvent(observed.get())) probeOk = false;
            // Model an inconclusive/visible window until the test explicitly
            // permits recovery; no actual windows or foreground input.
            if (!hidden.load()) return false;
            if (target != pid) {
                probeOk = false;
                return false;
            }
            // Complete the relevant signal while the visibility check is in
            // progress. A real connection/exit/stop must win over recovery.
            if (scenario == L"connect") {
                if (!SetEvent(permit.get()) ||
                    WaitForSingleObject(connected.get(), 2000) != WAIT_OBJECT_0) probeOk = false;
            } else if (scenario == L"exit") {
                if (!SetEvent(permit.get()) ||
                    WaitForSingleObject(child.get(), 2000) != WAIT_OBJECT_0) probeOk = false;
            } else if (scenario == L"stop") {
                shell.requestStop();
            }
            return probeOk.load();
        });
        try {
            CHECK(shell.prewarm() && WaitForSingleObject(stalled.get(), 5000) == WAIT_OBJECT_0);
            child = ShellTest::process(shell);
            pid = shell.livePid();
            CHECK(child && pid);
            if (scenario != L"exit") {
                CHECK(shell.show(View::Search));
                CHECK(shell.show(View::Clipboard));
                CHECK(shell.show(View::Home));
                CHECK(shell.show(View::Clipboard));
            }
            CHECK(WaitForSingleObject(observed.get(), 5000) == WAIT_OBJECT_0);
            CHECK(WaitForSingleObject(child.get(), interval * 2) == WAIT_TIMEOUT);
            CHECK(WaitForSingleObject(recovered.get(), 0) == WAIT_TIMEOUT);
            hidden = true;
            if (scenario == L"recover") {
                CHECK(WaitForSingleObject(recovered.get(), 5000) == WAIT_OBJECT_0);
                successor = ShellTest::process(shell);
                CHECK(successor && shell.livePid() != pid);
                CHECK(WaitForSingleObject(child.get(), 2000) == WAIT_OBJECT_0);
                CHECK(SetEvent(permit.get()));
                CHECK(WaitForSingleObject(delivered.get(), 5000) == WAIT_OBJECT_0);
            } else if (scenario == L"connect") {
                CHECK(WaitForSingleObject(delivered.get(), 5000) == WAIT_OBJECT_0);
                CHECK(shell.livePid() == pid && WaitForSingleObject(child.get(), 0) == WAIT_TIMEOUT);
                CHECK(WaitForSingleObject(recovered.get(), 0) == WAIT_TIMEOUT);
            } else if (scenario == L"exit") {
                CHECK(WaitForSingleObject(child.get(), 5000) == WAIT_OBJECT_0);
                auto outcome = ShellExit::Stale;
                for (int i = 0; i < 500 && outcome == ShellExit::Stale; ++i) {
                    outcome = shell.exited(pid);
                    if (outcome == ShellExit::Stale) Sleep(10);
                }
                CHECK(outcome == ShellExit::Clean);
            } else {
                CHECK(scenario == L"stop");
                CHECK(WaitForSingleObject(child.get(), 5000) == WAIT_OBJECT_0);
                CHECK(WaitForSingleObject(recovered.get(), 0) == WAIT_TIMEOUT);
            }
            CHECK(probeOk && probes >= 2);
        } catch (...) {
            failure = std::current_exception();
            if (!successor) successor = ShellTest::process(shell);
        }
    }
    const auto reaped = [](const UniqueHandle& peer) {
        return !peer || WaitForSingleObject(peer.get(), 2000) == WAIT_OBJECT_0;
    };
    const bool reapedChild = reaped(child), reapedSuccessor = reaped(successor);
    if (failure) {
        if (!reapedChild || !reapedSuccessor) std::cerr << "visibility test child did not exit" << std::endl;
        std::rethrow_exception(failure);
    }
    CHECK(reapedChild && reapedSuccessor);
}
void check_prewarm(const fs::path& dir) {
    for (auto scenario : {L"recover", L"connect", L"exit", L"stop"})
        check_visibility_prewarm(dir, scenario);
    check_stalled_prewarm(dir);
}
void check_window_services(const fs::path& dir) {
    HWND window = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0,
                                  HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(window);
    HotkeyTest::exercise(window);
    check_kernel_startup(window);
    check_prewarm(dir);
    std::ofstream(dir/L"event-test") << "ok";
    {
        coop::host::Shell shell(window, {dir, dir/L"data", true}, L"Kernel.v1.Test.Events");
        CHECK(!shell.show(View::Ocr, L"relative.png"));
        CHECK(!shell.show(View::Ocr, L"F:\\test.png\nquit"));
        CHECK(!shell.show(View::Ocr, L"\\\\.\\device"));
        shell.hotkeysChanged(std::string(conflictEvent) + "\n");
        CHECK(shell.prewarm());
        await_file(dir/L"event-standby.ok");
        shell.hotkeysChanged();
        CHECK(shell.show(View::Ocr, L"F:\\合成 图.png"));
        await_file(dir/L"event-ocr.ok");
        CHECK(shell.show(View::Clipboard));
        await_file(dir/L"event-clipboard.ok");
        CHECK(shell.show(View::Search));
        await_file(dir/L"event-search.ok");
    }
    CHECK(fs::exists(dir/L"event-quit.ok"));
    fs::remove(dir/L"event-test");
    std::ofstream(dir/L"data/destroy_ui.flag") << "1";
    {
        coop::host::Shell shell(window, {dir, dir/L"data", true}, L"Kernel.v1.Test.Exit");
        CHECK(shell.prewarm());
        CHECK(shell.show(View::Ocr, L"F:\\测试.png"));
        MSG ocr{};
        CHECK(GetMessageW(&ocr, window, shell_exit, shell_exit) > 0);
        CHECK(shell.exited(static_cast<DWORD>(ocr.wParam)) == ShellExit::Clean);
        DWORD baseline{};
        for (int i = 0; i < 4; ++i) {
            if (i == 2) std::ofstream(dir/L"exit-before-connect") << "ok";
            CHECK(i == 3 ? shell.show(View::Ocr) : shell.show(View::Search));
            MSG msg{};
            CHECK(GetMessageW(&msg, window, shell_exit, shell_exit) > 0);
            CHECK(msg.message == shell_exit && msg.wParam);
            CHECK(shell.exited(0) == ShellExit::Stale);
            CHECK(shell.exited(static_cast<DWORD>(msg.wParam)) ==
                  (i >= 2 ? ShellExit::Failed : ShellExit::Clean));
            CHECK(shell.exited(static_cast<DWORD>(msg.wParam)) == ShellExit::Stale);
            DWORD handles{};
            CHECK(GetProcessHandleCount(GetCurrentProcess(), &handles));
            if (!i) baseline = handles;
            CHECK(handles == baseline);
        }
    }
    fs::remove(dir/L"data/destroy_ui.flag");
    CHECK(DestroyWindow(window));
}
fs::path portable_fixture(const fs::path& me, const fs::path& production) {
    CHECK(fs::is_regular_file(production.parent_path()/L"portable.flag"));
    auto dir = me.parent_path()/(L"host test 便携 " + std::to_wstring(GetCurrentProcessId()) +
                                 L"-" + std::to_wstring(GetTickCount64()));
    CHECK(fs::create_directory(dir));
    fs::copy_file(production.parent_path()/L"portable.flag", dir/L"portable.flag");
    fs::copy_file(production, dir/L"CoopTools.exe");
    fs::copy_file(me, dir/L"CoopTools_GpuiShell.exe");
    fs::copy_file(me, dir/L"CoopTools_PhotoViewer.exe");
    return dir;
}
void discard_fixture(const fs::path& me, const fs::path& dir) {
    CHECK(dir.filename().native().starts_with(L"host test 便携 "));
    CHECK(fs::canonical(dir) == fs::canonical(me.parent_path()) / dir.filename());
    for (const auto& item : fs::recursive_directory_iterator(dir))
        CHECK(!(GetFileAttributesW(item.path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT));
    CHECK(fs::remove_all(dir) > 0);
}
UniqueHandle test_job() {
    UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    CHECK(job && SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
                                          &limits, sizeof(limits)));
    return job;
}
// Run the controller and all its children on a new, non-interactive desktop.
void private_desktop(const fs::path& me, const fs::path& production) {
    auto name = L"CoopTools.Test." + std::to_wstring(GetCurrentProcessId()) +
                L"." + std::to_wstring(GetTickCount64());
    std::unique_ptr<std::remove_pointer_t<HDESK>, decltype(&CloseDesktop)> desktop(
        CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr), CloseDesktop);
    CHECK(desktop);
    STARTUPINFOW info{sizeof(info)};
    info.lpDesktop = name.data();
    PROCESS_INFORMATION pi{};
    auto cmd = L"\"" + me.native() + L"\" --private-child \"" + production.native() + L"\"";
    CHECK(CreateProcessW(me.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                         me.parent_path().c_str(), &info, &pi));
    CloseHandle(pi.hThread);
    UniqueHandle controller(pi.hProcess);
    if (WaitForSingleObject(controller.get(), 20000) == WAIT_TIMEOUT) {
        TerminateProcess(controller.get(), 1); // Closing its job releases only the test peers.
    }
    success(controller);
}
// Exercise actual queue activation only on the non-interactive desktop.
void check_tray_deactivation(HWND owner) {
    const auto tid = GetWindowThreadProcessId(owner, nullptr);
    CHECK(tid);
    auto tracking = [&] {
        GUITHREADINFO info{sizeof(info)};
        CHECK(GetGUIThreadInfo(tid, &info));
        if (!(info.flags & GUI_INMENUMODE)) return false;
        CHECK(info.hwndMenuOwner == owner);
        return true;
    };
    std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> sink(
        CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", nullptr, WS_POPUP, 0, 0, 32, 32,
                        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr), DestroyWindow);
    CHECK(sink);
    ShowWindow(sink.get(), SW_SHOWNOACTIVATE);
    constexpr LPARAM context = MAKELPARAM(WM_CONTEXTMENU, 1);
    CHECK(PostMessageW(owner, WM_APP + 10, 0, context));
    for (int i = 0; i < 200 && !tracking(); ++i) Sleep(5);
    CHECK(tracking());
    // A repeated tray callback must leave the original menu usable.
    CHECK(SendMessageTimeoutW(owner, WM_APP + 10, 0, context, SMTO_ABORTIFHUNG, 1000, nullptr));
    CHECK(AttachThreadInput(GetCurrentThreadId(), tid, TRUE));
    struct Detach {
        DWORD tid;
        ~Detach() { AttachThreadInput(GetCurrentThreadId(), tid, FALSE); }
    } detach{tid};
    GUITHREADINFO active{sizeof(active)};
    // Joining input queues can change which window is active. Establish the
    // owner as the source of the transition before timing the switch.
    if (GetActiveWindow() != owner) SetActiveWindow(owner);
    CHECK(GetGUIThreadInfo(tid, &active));
    CHECK(tracking());
    CHECK(active.hwndActive == owner);
    const auto deadline = GetTickCount64() + 250;
    SetActiveWindow(sink.get());
    SetFocus(sink.get());
    CHECK(GetActiveWindow() == sink.get() && GetFocus() == sink.get());
    while (tracking() && GetTickCount64() < deadline) Sleep(1);
    CHECK(!tracking() && GetTickCount64() <= deadline);
}
// Opt-in standalone tests. The production executable owns the session-wide names.
void check_tray(const fs::path& me, const fs::path& production, bool explorer) {
    CHECK((FindWindowW(L"Shell_TrayWnd", nullptr) != nullptr) == explorer);
    CHECK(!OpenEventW(SYNCHRONIZE, FALSE, L"Local\\CoopTools.Host.v1") &&
          GetLastError() == ERROR_FILE_NOT_FOUND);
    auto endpoint = pipe_name(L"Kernel.v1");
    CHECK(!WaitNamedPipeW(endpoint.c_str(), 1) && GetLastError() == ERROR_FILE_NOT_FOUND);
    auto dir = portable_fixture(me, production);
    std::ofstream(dir/L"tray-test") << "1";
    // Exercise the registration fixture before the host takes Alt+X on this desktop.
    if (!explorer) {
        auto target = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0,
                                      HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
        CHECK(target);
        HotkeyTest::without_shell(target, dir);
        CHECK(DestroyWindow(target));
    }
    auto job = test_job();
    auto host = start(dir/L"CoopTools.exe", {L"--tray"}, job.get());
    CHECK(host);
    const DWORD pid = GetProcessId(host.get());
    for (int i = 0; i < 500 && !WaitNamedPipeW(endpoint.c_str(), 1); ++i)
        CHECK(WaitForSingleObject(host.get(), 10) == WAIT_TIMEOUT);
    auto hwnd = FindWindowW(L"CoopTools.Host.v1", L"Co-op Tools");
    DWORD owner{};
    CHECK(hwnd && GetWindowThreadProcessId(hwnd, &owner) && owner == pid);
    CHECK(WaitNamedPipeW(endpoint.c_str(), 1000));
    await_file(dir/L"standby.ok");
    const UINT created = RegisterWindowMessageW(L"TaskbarCreated");
    CHECK(created);
    NOTIFYICONIDENTIFIER icon{sizeof(icon), hwnd, 1, {}};
    RECT rect{};
    auto present = [&] { return SUCCEEDED(Shell_NotifyIconGetRect(&icon, &rect)); };
    CHECK(present() == explorer);
    if (explorer) {
        NOTIFYICONDATAW data{sizeof(data)};
        data.hWnd = hwnd;
        data.uID = 1;
        CHECK(Shell_NotifyIconW(NIM_DELETE, &data) && !present());
    } else {
        check_tray_deactivation(hwnd);
        CHECK(PostMessageW(hwnd, ipc_error, 1, 0));
    }
    {
        auto pipe = open_pipe(endpoint, pid);
        for (uint32_t seq = 1; seq <= 3; ++seq) {
            CHECK(PostMessageW(hwnd, created, 0, 0));
            exchange_frame(pipe.get(), seq, TrimMemory{TrimLevel::Idle}, Status::Ok);
            CHECK(present() == explorer);
        }
    }
    CHECK(!fs::exists(dir/L"ready.ok"));
    CHECK(PostMessageW(hwnd, WM_APP + 11, 0, 0));
    await_file(dir/L"ready.ok");
    CHECK(PostMessageW(hwnd, WM_APP + 11, 0, 0));
    await_file(dir/L"wake.ok");
    CHECK(PostMessageW(hwnd, WM_CLOSE, 0, 0));
    success(host);
    CHECK(fs::exists(dir/L"quit.ok") && !present());
    CHECK(!WaitNamedPipeW(endpoint.c_str(), 1) && GetLastError() == ERROR_FILE_NOT_FOUND);
    discard_fixture(me, dir);
    std::cout << "tray, taskbar events, IPC, wake, quit OK; Explorer=" << explorer << std::endl;
}
void check_instant_restart(const fs::path& dir, const std::wstring& id, HANDLE job) {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    const auto executable = dir/L"sandbox.exe";
    const std::vector<std::wstring> args{id};
    const auto windowClass = L"CoopTools.Host.v1.Test." + id;
    const auto wakeName = L"Local\\" + windowClass;
    const auto pipePath = pipe_name(L"Kernel.v1.Test." + id);
    auto channel = [&](const wchar_t* phase) {
        UniqueHandle handle(CreateEventW(nullptr, FALSE, FALSE, handoff_name(id, phase).c_str()));
        CHECK(handle && GetLastError() != ERROR_ALREADY_EXISTS);
        return handle;
    };
    auto ready = channel(L"ready"), woke = channel(L"woke"), quit = channel(L"quit"), drain = channel(L"drain");
    std::ofstream(dir/L"handoff") << "1";
    auto verify = [&](const UniqueHandle& host) {
        CHECK(host);
        HANDLE signals[]{host.get(), ready.get()};
        CHECK(WaitForMultipleObjects(2, signals, FALSE, 3000) == WAIT_OBJECT_0 + 1);
        const auto pid = GetProcessId(host.get());
        // No retry on a conflicting endpoint. Prove the responding server is the successor.
        UniqueHandle pipe(CreateFileW(pipePath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                      OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
        ULONG serverPid{};
        CHECK(pipe && GetNamedPipeServerProcessId(pipe.get(), &serverPid) && serverPid == pid);
        exchange_frame(pipe.get(), pid, TrimMemory{TrimLevel::Idle}, Status::Ok);
        UniqueHandle wake(OpenEventW(EVENT_MODIFY_STATE, FALSE, wakeName.c_str()));
        CHECK(wake && SetEvent(wake.get()));
        CHECK(WaitForSingleObject(woke.get(), 1000) == WAIT_OBJECT_0);
    };
    // Keep a retiring controller alive across the successor's first election.
    WNDCLASSW retiringClass{};
    retiringClass.lpfnWndProc = DefWindowProcW;
    retiringClass.hInstance = GetModuleHandleW(nullptr);
    retiringClass.lpszClassName = windowClass.c_str();
    CHECK(RegisterClassW(&retiringClass));
    auto retiring = CreateWindowExW(0, windowClass.c_str(), title, WS_POPUP, 0, 0, 0, 0,
                                    nullptr, nullptr, retiringClass.hInstance, nullptr);
    CHECK(retiring && SetPropW(retiring, closingProperty, retiring));
    bool exists{}, ownerOk{};
    auto reservation = create_instance_event(wakeName, exists, ownerOk);
    CHECK(reservation && !exists && ownerOk);
    auto host = start(executable, args, job);
    CHECK(host && WaitForSingleObject(host.get(), 150) == WAIT_TIMEOUT);
    CHECK(WaitForSingleObject(reservation.get(), 0) == WAIT_TIMEOUT);
    reservation.reset();
    CHECK(RemovePropW(retiring, closingProperty) == retiring);
    CHECK(DestroyWindow(retiring));
    CHECK(UnregisterClassW(windowClass.c_str(), retiringClass.hInstance));
    verify(host);
    for (int round = 0; round <= 4; ++round) {
        auto hwnd = FindWindowW(windowClass.c_str(), L"Co-op Tools");
        DWORD owner{};
        CHECK(hwnd && GetWindowThreadProcessId(hwnd, &owner) && owner == GetProcessId(host.get()));
        const auto closing = Clock::now();
        CHECK(PostMessageW(hwnd, WM_CLOSE, 0, 0));
        // Never retain a wake handle across probes. It would extend the reservation.
        for (;;) {
            UniqueHandle held(OpenEventW(SYNCHRONIZE, FALSE, wakeName.c_str()));
            if (!held) {
                CHECK(GetLastError() == ERROR_FILE_NOT_FOUND);
                break;
            }
            held.reset();
            CHECK(Clock::now() - closing <= 10ms);
            SwitchToThread();
        }
        CHECK(!WaitNamedPipeW(pipePath.c_str(), 1) && GetLastError() == ERROR_FILE_NOT_FOUND);
        CHECK(WaitForSingleObject(host.get(), 0) == WAIT_TIMEOUT);
        CHECK(Clock::now() - closing <= 10ms);
        UniqueHandle next;
        if (round < 4) {
            next = start(executable, args, job);
            verify(next);
            CHECK(Clock::now() - closing < 600ms);
        }
        CHECK(WaitForSingleObject(quit.get(), 1000) == WAIT_OBJECT_0);
        CHECK(WaitForSingleObject(host.get(), 0) == WAIT_TIMEOUT);
        CHECK(SetEvent(drain.get()));
        success(host);
        host = std::move(next);
    }
}
void exercise(const fs::path& me, const fs::path& production, const fs::path& sandbox) {
    const std::wstring id = std::to_wstring(GetCurrentProcessId());
    auto dir = portable_fixture(me, production);
    fs::copy_file(sandbox, dir/L"sandbox.exe");
    const auto image = LoadLibraryExW(production.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
    CHECK(image && LoadIconW(image, MAKEINTRESOURCEW(101)));
    CHECK(FreeLibrary(image));
    DWORD unused{};
    CHECK(GetFileVersionInfoSizeW(production.c_str(), &unused) > 0);
    success(start(dir/L"CoopTools.exe", {L"--verify-portable"}));
    CHECK(fs::is_directory(dir/L"data"));
    check_shutdown_order(dir);
    check_window_services(dir);
    CHECK(!eligible({ToolId::DialogJump, MOD_CONTROL, 'G'}, {}));
    CHECK(eligible({ToolId::DialogJump, MOD_CONTROL, 'G'}, {false,true}));
    CHECK(!eligible({ToolId::Snip, 0, VK_F1}, {true}));
    CHECK(eligible({ToolId::Snip, 0, VK_F1}, {}));
    CHECK(fallback_for({ToolId::ColorPicker, MOD_WIN|MOD_SHIFT, 'C'}) == Fallback::PickerChord);
    CHECK(fallback_for({ToolId::ColorPicker, MOD_CONTROL|MOD_ALT, 'K'}) == Fallback::Conflict);
    CHECK(fallback_for({ToolId::Snip, 0, VK_F1}) == Fallback::Hook);
    CHECK(fallback_for({ToolId::Pin, 0, VK_F3}) == Fallback::Hook);
    CHECK(fallback_for({ToolId::FileSearch, MOD_ALT, VK_SPACE}) == Fallback::Hook);
    CHECK(fallback_for({ToolId::AudioCleanPaste, MOD_CONTROL|MOD_SHIFT, 'V'}) == Fallback::Conflict);
    auto job = test_job();
    auto host = start(dir/L"sandbox.exe", {id}, job.get());
    CHECK(host);
    await_file(dir/L"ready.ok");
    success(start(dir/L"sandbox.exe", {id}, job.get()));
    await_file(dir/L"wake.ok");
    auto hwnd = FindWindowW((L"CoopTools.Host.v1.Test." + id).c_str(), L"Co-op Tools");
    DWORD owner{};
    CHECK(hwnd && GetWindowThreadProcessId(hwnd, &owner) && owner == GetProcessId(host.get()));
    const auto bigIcon = SendMessageW(hwnd, WM_GETICON, ICON_BIG, 0);
    const auto smallIcon = SendMessageW(hwnd, WM_GETICON, ICON_SMALL, 0);
    CHECK(bigIcon && static_cast<ULONG_PTR>(bigIcon) == GetClassLongPtrW(hwnd, GCLP_HICON));
    CHECK(smallIcon && static_cast<ULONG_PTR>(smallIcon) == GetClassLongPtrW(hwnd, GCLP_HICONSM));
    CHECK(PostMessageW(hwnd, WM_CLOSE, 0, 0));
    success(host);
    check_instant_restart(dir, id, job.get());
    CHECK(fs::exists(dir/L"quit.ok"));
    discard_fixture(me, dir);
    std::wcout << L"portable IPC and lifecycle OK " << dir << std::endl;
}
}
int wmain(int count, wchar_t** args) try {
    auto me = fs::absolute(args[0]);
    if (me.filename() == L"CoopTools_GpuiShell.exe") return client(count, args);
    if (me.filename() == L"CoopTools_PhotoViewer.exe") {
        CHECK(count == 2 && args[1] == fs::current_path()/L"示例 图.png");
        mark(L"viewer.ok");
        return 0;
    }
    CHECK(count == 3);
    if (std::wstring_view(args[1]) == L"--check-prewarm") {
        const auto dir = portable_fixture(me, fs::absolute(args[2]));
        try {
            CHECK(fs::create_directory(dir/L"data"));
            check_prewarm(dir);
        } catch (...) {
            const auto failure = std::current_exception();
            try { discard_fixture(me, dir); }
            catch (const std::exception& cleanup) {
                std::cerr << "prewarm fixture cleanup: " << cleanup.what() << std::endl;
            }
            std::rethrow_exception(failure);
        }
        discard_fixture(me, dir);
        return 0;
    }
    if (std::wstring_view(args[1]) == L"--check-no-shell") {
        private_desktop(me, fs::absolute(args[2]));
        return 0;
    }
    if (std::wstring_view(args[1]) == L"--check-tray" ||
        std::wstring_view(args[1]) == L"--private-child") {
        check_tray(me, fs::absolute(args[2]), std::wstring_view(args[1]) == L"--check-tray");
        return 0;
    }
    exercise(me, args[1], args[2]);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    if (fs::exists(L"portable.flag")) std::ofstream("host-test-failure.txt") << e.what();
    return 1;
}

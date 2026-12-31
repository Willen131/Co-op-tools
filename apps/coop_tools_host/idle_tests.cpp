// Purpose: Verify one-shot cleanup and request storage after UI handoff
// Entry: main
// Layer: L5 tests
// Thread: Test thread and worker, no desktop access
// Ownership: In-process event pipe and portable fixture
// License: GPL-3.0
#include "host.h"
#include <cstdio>
#include <filesystem>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#expr); return __LINE__; } } while (false)
namespace coop::host {
struct ShellTest {
    static int deliver() {
        // A real SID-restricted byte pipe with both ends in this process.
        const auto endpoint = L"Events.v1.Test." + std::to_wstring(GetCurrentProcessId());
        auto pipe = server(endpoint);
        auto client = platform_win::open_user_pipe(endpoint, false);
        CHECK(client);
        auto ready = event();
        // Match the real child handle used by the multi-object wait.
        UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                                         FALSE, GetCurrentProcessId()));
        CHECK(process);
        Shell shell(nullptr, {}, {});
        shell.worker_ = std::thread([&] {
            HANDLE signals[]{shell.stop_.get(), ready.get()};
            if (WaitForMultipleObjects(2, signals, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) return;
            auto owner = std::move(shell.opening_);
            owner.activate();
            UniqueHandle childProcess(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                                                  FALSE, GetCurrentProcessId()));
            if (childProcess) shell.serve(pipe.get(), childProcess.get(), GetCurrentProcessId(), owner);
        });
        CHECK(shell.prewarm());
        CHECK(shell.show(View::Ocr, LR"(C:\a.png)"));
        CHECK(shell.show(View::Ocr, LR"(C:\a.png)"));
        CHECK(shell.show(View::Ocr, LR"(C:\b.png)"));
        CHECK(shell.show(View::Clipboard));
        CHECK(shell.show(View::Tray));
        CHECK(shell.show(View::Phrases));
        CHECK(!shell.show(View::QuickLook));
        CHECK(!shell.show(View::QuickLook, L"relative.txt"));
        CHECK(!shell.show(View::QuickLook, L"F:\\bad\nquit"));
        CHECK(shell.show(View::QuickLook, LR"(F:\季度 汇报.pdf)"));
        CHECK(SetEvent(ready.get()));
        constexpr std::string_view expected = "show ocr C:\\a.png\nshow ocr C:\\b.png\nshow clipboard\n"
                                              "show tray\nshow phrases\nshow quicklook F:\\季度 汇报.pdf\n";
        std::string received;
        while (received.size() < expected.size()) {
            char bytes[128]{};
            DWORD n{};
            CHECK(ReadFile(client.value().get(), bytes, sizeof(bytes), &n, nullptr) && n);
            received.append(bytes, n);
        }
        CHECK(received == expected);
        CHECK(shell.gate_.state() == Shell::Gate::State::Active);
        client.value().reset();
        shell.worker_.join();
        CHECK(shell.pending_.empty() && shell.gate_.state() == Shell::Gate::State::Idle);
        return 0;
    }
    static int burst() {
        // Hold the worker before its first dequeue, as during a cold GPUI launch.
        Shell shell(nullptr, {}, {});
        shell.worker_ = std::thread([&] { WaitForSingleObject(shell.stop_.get(), INFINITE); });
        CHECK(shell.show(View::Ocr, LR"(C:\a.png)"));
        CHECK(shell.show(View::Ocr, LR"(C:\b.png)"));
        CHECK(shell.pending_.front().line == "show ocr C:\\a.png\n");
        CHECK(shell.pending_.back().line == "show ocr C:\\b.png\n");
        for (int i = 0; i < 1000; ++i) CHECK(shell.show(View::Ocr, LR"(C:\b.png)"));
        CHECK(shell.pending_.size() == 2);
        CHECK(shell.opening_ && shell.gate_.state() == Shell::Gate::State::Opening);
        CHECK(shell.show(View::Ocr, LR"(C:\a.png)"));
        CHECK(shell.pending_.size() == 3);
        CHECK(shell.show(View::Search));
        CHECK(shell.show(View::Clipboard));
        CHECK(shell.pending_.size() == 5);
        while (shell.pending_.size() < Shell::maxPending)
            CHECK(shell.show(shell.pending_.size() % 2 ? View::Search : View::Clipboard));
        CHECK(!shell.show(View::Home));
        CHECK(shell.pending_.size() == Shell::maxPending);
        return 0;
    }
    static int unicode_and_stop() {
        Shell shell(nullptr, {}, {});
        shell.worker_ = std::thread([&] { WaitForSingleObject(shell.stop_.get(), INFINITE); });
        CHECK(!shell.show(View::Ocr, std::wstring(L"F:\\bad") + L'\xD83D' + L".png"));
        CHECK(!shell.show(View::Ocr, std::wstring(L"F:\\bad") + L'\xDCF8' + L".png"));
        CHECK(shell.show(View::Ocr, std::wstring(L"F:\\") + L'\xD83D' + L'\xDCF8' + L".png"));
        CHECK(shell.pending_.back().line == "show ocr F:\\\xF0\x9F\x93\xB8.png\n");
        CHECK(shell.show(View::Translate, std::wstring(L"ok") + L'\xD83D'));
        CHECK(shell.pending_.back().line == "show translator 006f006b\n");
        CHECK(shell.show(View::Translate, std::wstring(L"a") + L'\xD83D' + L"b"));
        CHECK(shell.pending_.back().line == "show translator 0061fffd0062\n");
        CHECK(shell.show(View::Translate, std::wstring(1, L'\xD83D') + L'\xDCF8'));
        CHECK(shell.pending_.back().line == "show translator d83ddcf8\n");
        shell.requestStop();
        shell.worker_.join();
        shell.opening_.reset();
        CHECK(!shell.show(View::Home) && !shell.prewarm());
        CHECK(shell.gate_.state() == Shell::Gate::State::Idle);
        return 0;
    }
};
}
int main() {
    using namespace coop;
    CHECK(std::filesystem::is_regular_file("portable.flag"));
    const auto root = std::filesystem::current_path();
    std::filesystem::create_directory(root/L"data");
    CHECK(!host::install_crash_capture({root, root/L"data", false}));
    CHECK(host::install_crash_capture({root, root/L"data", true}));
    CHECK(std::filesystem::is_directory(root/L"data/crash"));
    CHECK(host::ShellTest::burst() == 0);
    CHECK(host::ShellTest::unicode_and_stop() == 0);
    CHECK(host::ShellTest::deliver() == 0);
    host::IdleReturn idle;
    CHECK(idle.timeout(0) == INFINITE);
    idle.request(0x100000000ULL);
    CHECK(idle.timeout(0) == INFINITE - 1);
    idle = {};
    ULONGLONG now = 0xfffffff0ULL;
    idle.trayStarted(now);
    CHECK(idle.trayPending() && idle.timeout(now) == 2500);
    idle.activity(now + 500);
    CHECK(!idle.consume(now + 2500) && idle.consume(now + 3000));
    CHECK(idle.takeTrayReturn() && !idle.takeTrayReturn());
    idle.trayStarted(now + 4000);
    idle.shellOpened();
    CHECK(!idle.trayPending() && idle.timeout(now + 7000) == INFINITE);
    now += 8000;
    for (int i = 0; i < 1000; ++i) {
        idle.request(now);
        CHECK(idle.timeout(now) == 2500);
        now += 100;
        CHECK(!idle.consume(now));
    }
    CHECK(idle.timeout(now + 2399) == 1);
    CHECK(idle.consume(now + 2400));
    CHECK(!idle.consume(now + 10000) && idle.timeout(now + 10000) == INFINITE);
    idle.request(now + 11000);
    CHECK(idle.consume(now + 14000));
    CHECK(!idle.takeTrayReturn());

    now += 15000;
    idle.shellClosed(now);
    CHECK(idle.timeout(now) == 0 && idle.consume(now));
    CHECK(idle.takeTrayReturn() && !idle.takeTrayReturn());
    CHECK(idle.timeout(now) == INFINITE);

    // Input just before exit or during a nested callback extends the quiet period.
    idle.activity(now);
    CHECK(idle.timeout(now) == INFINITE);
    idle.shellClosed(now + 100);
    CHECK(idle.timeout(now + 100) == 2400 && !idle.takeTrayReturn());
    CHECK(idle.consume(now + 2500));
    idle.activity(now + 2500);
    CHECK(!idle.takeTrayReturn());
    idle.shellOpened();
    CHECK(!idle.trayPending() && !idle.consume(now + 5000));

    // A visible tool vetoes cleanup. Only its eventual close wakes the pump again.
    now += 6000;
    idle.shellClosed(now);
    CHECK(idle.consume(now) && idle.trayPending());
    CHECK(idle.timeout(now + 10000) == INFINITE);
    idle.request(now + 11000);
    CHECK(idle.consume(now + 13500) && idle.takeTrayReturn());
    idle.request(now + 14000);
    CHECK(idle.consume(now + 16500) && !idle.takeTrayReturn());

    host::TransferActivity transfer;
    CHECK(!transfer.defer());
    transfer.begin();
    CHECK(!transfer.end());
    transfer.begin();
    CHECK(transfer.defer() && transfer.defer());
    CHECK(transfer.end() && !transfer.defer());

    std::vector<std::uint8_t> frame(COOP_HEADER_BYTES);
    const auto initialCapacity = frame.capacity();
    host::releaseLargeFrame(frame);
    CHECK(frame.capacity() == initialCapacity);
    frame.resize(COOP_HEADER_BYTES + COOP_MAX_PAYLOAD);
    const std::string payload(COOP_MAX_PAYLOAD, 'x');
    CHECK(EncodeCommand({1, Summon{ToolId::Snip, payload}}, frame) == frame.size());
    {
        auto req = DecodeCommand(frame);
        CHECK(req && std::get<Summon>(req->command).payload == payload);
    }
    host::releaseLargeFrame(frame);
    CHECK(frame.capacity() == 0);
    {
        std::vector<std::uint8_t> transient(2 * 1024 * 1024, 0x5Au);
        CHECK(transient.back() == 0x5Au);
    }
    CHECK(host::reclaimFreeBlocks());
    CHECK(host::trimTrayWorkingSet());
    for (int i = 0; i < 8; ++i) {
        CHECK(host::setTrayEcoQoS(true));
        CHECK(host::setTrayEcoQoS(true));
        CHECK(host::setTrayEcoQoS(false));
        CHECK(host::setTrayEcoQoS(false));
    }
    CHECK(payload.size() == COOP_MAX_PAYLOAD && payload.back() == 'x');
    frame.resize(COOP_HEADER_BYTES);
    CHECK(EncodeCommand({2, TrimMemory{TrimLevel::Idle}}, frame) == frame.size());
    CHECK(DecodeCommand(frame));
    return 0;
}

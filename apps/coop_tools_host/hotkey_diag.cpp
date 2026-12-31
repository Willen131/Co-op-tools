// Purpose: Bounded diagnostic queue with a fixed, payload-free record format
// Entry: HotkeyDiag::mark
// Layer: L5
// Thread: A single worker writes records outside the producer lock
// Ownership: One diagnostic session per host, joined on shutdown
// License: GPL-3.0
#include "host.h"
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>

namespace coop::host {
namespace {
void enable_thread_eco_qos() noexcept {
    if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll")) {
        using SetThreadInfoFn = BOOL(WINAPI*)(HANDLE, THREAD_INFORMATION_CLASS, LPVOID, DWORD);
        if (auto setInfo = reinterpret_cast<SetThreadInfoFn>(
                GetProcAddress(k32, "SetThreadInformation"))) {
            THREAD_POWER_THROTTLING_STATE state{};
            state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
            state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
            state.StateMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
            (void)setInfo(GetCurrentThread(), ThreadPowerThrottling,
                          &state, static_cast<DWORD>(sizeof(state)));
        }
    }
}
}
struct HotkeyDiag::Writer {
    struct Record {
        uint64_t time, elapsed;
        Stage stage;
        ToolId tool;
        unsigned status;
    };
    UniqueHandle file;
    std::mutex mutex;
    std::condition_variable changed;
    std::array<Record, 256> queue{};
    size_t head{}, count{};
    bool stopping{};
    std::thread thread;

    void drain() noexcept {
        enable_thread_eco_qos();
        constexpr const char* names[]{
            "foreground", "yield", "resume", "registered", "fallback", "conflict", "registration_failed",
            "message", "hook_message", "reject", "dispatch", "dispatched", "show",
            "signaled", "pipe_write", "pipe_done", "dismissed", "shell_grant_denied"
        };
        static_assert(std::size(names) == static_cast<size_t>(Stage::shell_grant_denied) + 1);
        for (;;) {
            std::unique_lock lock(mutex);
            changed.wait(lock, [this] { return stopping || count; });
            if (!count) return;
            const auto row = queue[head];
            head = (head + 1) % queue.size();
            --count;
            lock.unlock();
            char line[160];
            const int n = sprintf_s(line, "t_us=%llu tool=%u stage=%s elapsed_us=%llu status=%u\n",
                row.time, static_cast<unsigned>(row.tool), names[static_cast<size_t>(row.stage)],
                row.elapsed, row.status);
            DWORD written{};
            if (n <= 0 || !WriteFile(file.get(), line, static_cast<DWORD>(n), &written, nullptr)
                || written != static_cast<DWORD>(n)) return;
        }
    }
};

HotkeyDiag::HotkeyDiag(const Paths& paths) noexcept {
    wchar_t value[2]{};
    if (!paths.portable || GetEnvironmentVariableW(L"COOP_HOTKEY_DIAG", value, 2) != 1 ||
        value[0] != L'1') return;
    try {
        auto writer = std::make_unique<Writer>();
        writer->file.reset(CreateFileW((paths.data / L"hotkey-diag.log").c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!writer->file) return;
        BY_HANDLE_FILE_INFORMATION fileInfo{};
        if (GetFileType(writer->file.get()) != FILE_TYPE_DISK ||
            !GetFileInformationByHandle(writer->file.get(), &fileInfo) ||
            (fileInfo.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return;
        writer->thread = std::thread([ptr = writer.get()] { ptr->drain(); });
        writer_ = std::move(writer);
        active_.store(writer_.get(), std::memory_order_release);
    } catch (...) {
        OutputDebugStringW(L"Co-op Tools: hotkey diagnostics unavailable.\n");
    }
}
HotkeyDiag::~HotkeyDiag() {
    if (!writer_) return;
    active_.store(nullptr, std::memory_order_release);
    {
        std::lock_guard lock(writer_->mutex);
        writer_->stopping = true;
    }
    writer_->changed.notify_one();
    writer_->thread.join();
}
uint64_t HotkeyDiag::now() noexcept {
    using namespace std::chrono;
    return enabled() ? duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count() : 0;
}
void HotkeyDiag::queued(Stage stage, ToolId tool, uint32_t tick) noexcept {
    // Message and WinEvent timestamps use the wrapping millisecond tick clock.
    const auto age = GetTickCount() - tick;
    const uint64_t delay = tick && tick != MAXDWORD && age <= MAXLONG ?
        static_cast<uint64_t>(age) * 1000 : 0;
    const auto stamp = now();
    mark(stage, tool, 0, stamp > delay ? stamp - delay : 0);
}
void HotkeyDiag::mark(Stage stage, ToolId tool, unsigned status, uint64_t started) noexcept {
    auto* w = active_.load(std::memory_order_acquire);
    if (!w) return;
    {
        std::lock_guard lock(w->mutex);
        if (w->count == w->queue.size()) return;
        const auto stamp = now();
        const uint64_t elapsed = (started && stamp >= started) ? stamp - started : 0;
        w->queue[(w->head + w->count) % w->queue.size()] =
            {stamp, elapsed, stage, tool, status};
        ++w->count;
    }
    w->changed.notify_one();
}
}

// Purpose: Preserve native clipboard data during a private phrase paste
// Entry: ClipboardBackup, TemporaryPaste
// Layer: L4
// Thread: host message pump, restore from one-shot notification or stop
// Ownership: snapshots retain duplicate handles until transferred or discarded
// License: GPL-3.0
#pragma once
#include "core.h"
#include <mutex>
namespace coop::clipboard_input {
// Explicit actions run on the pump, outside low-level hooks. The listener
// uses a single attempt and its own asynchronous retry timer instead.
// Native calls remain unchanged unless an acceptance fixture explicitly installs a lease.
struct ClipboardTestFence {
    bool (*opened)(HWND) noexcept;
    void (*closing)() noexcept;
    void (*closed)(bool) noexcept{};
    void (*published)(UINT,HANDLE,HANDLE) noexcept{};
};
void setClipboardTestFence(const ClipboardTestFence* fence) noexcept;
bool openClipboardFenced(HWND owner) noexcept;
bool closeClipboardFenced() noexcept;
HANDLE setClipboardExplicit(UINT format,HANDLE data) noexcept;
bool openForActionLocked(HWND owner, std::unique_lock<std::recursive_mutex>& lock) noexcept;

// UI owns the ticket. The callback only posts it, and is drained before rearm.
class PasteWake {
    PTP_TIMER timer{};
    HWND receiver{};
    UINT message{};
    WPARAM ticket{};
    static void CALLBACK notify(PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) noexcept;
public:
    PasteWake() = default;
    PasteWake(const PasteWake&) = delete;
    PasteWake& operator=(const PasteWake&) = delete;
    ~PasteWake();
    bool prepare() noexcept;
    bool arm(HWND window, UINT msg, DWORD ms) noexcept;
    void cancel() noexcept;
    bool consume(WPARAM token) noexcept;
};

// Keep the first seven delays (4064 ms total), then retry once per 2048 ms,
// capped at 18 total attempts or 30 s elapsed to break external clipboard deadlocks.
constexpr unsigned maxRestoreStep = 6;
constexpr unsigned maxRestoreAttempts = 18;
constexpr ULONGLONG maxRestoreElapsedMs = 30'000;
constexpr DWORD unconsumedPasteDelayMs = 1500;
constexpr DWORD postRenderRestoreDelayMs = 45;
constexpr DWORD restoreDelay(unsigned step) noexcept {
    return 32u << std::min(step, maxRestoreStep);
}
constexpr bool restoreBudgetExceeded(unsigned attempts, ULONGLONG elapsedMs) noexcept {
    return attempts >= maxRestoreAttempts || elapsedMs >= maxRestoreElapsedMs;
}

class ClipboardBackup {
    struct Part {
        UINT format;
        HANDLE handle;
        ~Part();
        Part(UINT f, HANDLE h) : format(f), handle(h) {}
        Part(const Part&) = delete;
    };
    std::deque<Part> parts;
public:
    // Caller holds OpenClipboard for both operations.
    bool save();
    bool put() noexcept;
    void clear() noexcept { parts.clear(); }
    size_t count() const noexcept { return parts.size(); }
};

class TemporaryPaste {
    ClipboardBackup backup;
    PasteWake wake;
    std::wstring pendingText;
    GUID nonce{};
    HWND owner{};
    ULONGLONG startedAt{};
    ULONGLONG due{};
    unsigned retryStep{};
    unsigned restoreAttempts{};
    UINT format{};
    DWORD sequence{};
    bool rendered{};
    enum class Restore { Timer, Explicit, Stop, Shutdown };
    void abandon() noexcept;
    bool tryRestore(Restore reason) noexcept;
public:
    static constexpr UINT ready = WM_APP + 25;
    bool begin(HWND, const std::wstring&);
    void renderFormat(UINT fmt) noexcept;
    void renderAllFormats() noexcept;
    bool current() const noexcept;
    bool active() const noexcept { return owner != nullptr; }
    bool wasRendered() const noexcept { return rendered; }
    size_t backupParts() const noexcept { return backup.count(); }
    bool restore(WPARAM token) noexcept;
    bool stop() noexcept { wake.cancel(); return tryRestore(Restore::Stop); }
    void shutdown() noexcept {
        wake.cancel();
        if (owner) {
            tryRestore(Restore::Shutdown);
            abandon();
        }
    }
    ~TemporaryPaste() { shutdown(); }
};
}

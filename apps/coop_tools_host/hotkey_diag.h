// Purpose: Portable-only structured timing for hotkey routing
// Entry: HotkeyDiag lifetime around Desktop
// Layer: L5
// Thread: UI and event-pipe producers, one file writer
// Ownership: Construct before producers start and destroy after they join
// License: GPL-3.0
#pragma once
#include <coop/ToolId.h>
#include <memory>

namespace coop::host {
struct Paths;
enum class Stage {
    foreground, yield, resume, registered, fallback, conflict, message, hook_message,
    reject, dispatch, dispatched, show, signaled, pipe_write, pipe_done, dismissed
};
class HotkeyDiag {
    struct Writer;
    std::unique_ptr<Writer> writer_;
    static inline Writer* active_{};
public:
    explicit HotkeyDiag(const Paths&) noexcept;
    ~HotkeyDiag();
    static bool enabled() noexcept { return active_ != nullptr; }
    static uint64_t now() noexcept;
    static void queued(Stage, ToolId, uint32_t tick) noexcept;
    static void mark(Stage, ToolId = ToolId::Invalid, unsigned status = 0,
                     uint64_t started = 0) noexcept;
};
}

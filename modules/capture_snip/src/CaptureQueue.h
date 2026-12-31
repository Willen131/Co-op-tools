// Purpose: Worker lifetime, bounded hot retention and capture result delivery
// Entry: CaptureQueue
// Layer: L4 capture_snip
// Thread: serial GPU worker plus bounded GDI fallback
// Ownership: queue-local resources; one UI lease
// License: GPL-3.0
#pragma once
#include "Image.h"
#include "CaptureTrace.h"
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>
namespace coop::capture_snip {
inline constexpr UINT captureReadyMessage = WM_APP + 72;
inline constexpr UINT warmReadyMessage = WM_APP + 76;
inline constexpr UINT warmExpireMessage = WM_APP + 77;
struct DpiScope {
    DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiScope() {
        if (old)
            SetThreadDpiAwarenessContext(old);
    }
};
class DeviceCache;
struct FrozenFrame;
struct FrameBudget;
struct WarmPresentation;
enum class TrimMode : uint8_t { None, Soft, Hard };
// At most one GPU call and one GDI call in flight. Each lane coalesces
// pending jobs; only the first complete frame for the live token may publish.
class CaptureQueue {
    using Capture = Image (*)(RECT, const FrameBudget &, DeviceCache &);
    struct Job {
        HWND window;
        RECT bounds;
        Capture fn;
        std::stop_token stop;
        CaptureTrace trace;
        CaptureTrace::Clock::time_point queued;
    };
    std::mutex mutex;
    std::condition_variable wake;
    std::optional<Job> next[2];
    std::thread workers[2];
    std::optional<Image> completed;
    std::shared_ptr<FrozenFrame> frozen;
    std::stop_source current{std::nostopstate};
    CaptureTrace active;
    bool exiting{}, softTrimmed{};
    TrimMode pendingTrim{TrimMode::None};
    using Prepare = void (*)(DeviceCache &, const FrameBudget &);
    Prepare warming{};
    std::optional<CaptureTrace::Clock::time_point> warmUntil;
    std::stop_source warmStop{std::nostopstate};
    HWND warmWindow{};
    WPARAM warmGen{};
    std::shared_ptr<WarmPresentation> warmReady;
    unsigned outstanding{};
    void run(unsigned lane);
public:
    ~CaptureQueue();
    void warmup();
    void warmup(HWND targetWindow, WPARAM generation);
    void warmup(Prepare, std::chrono::milliseconds);
    void clearWarmTarget() noexcept;
    std::shared_ptr<WarmPresentation> takeWarmPresentation();
    void start(HWND, RECT, Capture, Capture backup = nullptr, CaptureTrace = {});
    void cancel();
    void trim(TrimMode mode = TrimMode::Hard, bool unusedOnly = false);
    std::optional<Image> take(std::shared_ptr<FrozenFrame> *direct = nullptr);
};
} // namespace coop::capture_snip

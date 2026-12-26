// Purpose: Native fullscreen magnification session with critically damped cursor tracking
// Entry: FullscreenZoom::start, easeOut, stop
// Layer: L4 present_assist (private)
// Thread: UI manages lifetime, dedicated worker owns the Magnification API
// Ownership: One joinable worker per active zoom, no synthetic input
// License: GPL-3.0
#pragma once
#include "spotlight_core.h"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace coop::present_assist::detail {

struct ZoomSpring {
    double value{}, velocity{};
    double advance(double target, double omega, double dt) noexcept {
        const double offset = value - target;
        const double slope = velocity + omega * offset;
        const double decay = std::exp(-omega * dt);
        velocity = (velocity - omega * slope * dt) * decay;
        return value = target + (offset + slope * dt) * decay;
    }
    [[nodiscard]] bool settled(double target, double posEps, double velEps) const noexcept {
        return std::abs(value - target) <= posEps && std::abs(velocity) <= velEps;
    }
};

struct ZoomAxis {
    ZoomSpring center;
    double desired;
    explicit ZoomAxis(long anchor) : center{static_cast<double>(anchor)}, desired(anchor) {}
    int update(double dt, double zoom, int origin, int extent, long cursor, bool follow) noexcept {
        const double half = extent / (2.0 * zoom);
        if (follow) desired = std::clamp(desired, cursor - 0.24 * half, cursor + 0.24 * half);
        const double min = origin + half;
        const double max = (std::max)(min, origin + extent - half);
        const double position = std::clamp(center.advance(desired, 14.5, dt), min, max);
        return static_cast<int>(std::lround(position - half));
    }
};

class FullscreenZoom {
public:
    using Transform = BOOL(WINAPI*)(float, int, int);
    struct Api {
        BOOL(WINAPI* init)();
        Transform apply;
        BOOL(WINAPI* uninit)();
        BOOL(WINAPI* smooth)(BOOL){};
    };
    static constexpr UINT viewportChanged = WM_APP + 317;
    struct View {
        RECT monitor{};
        POINT origin{};
        float scale{1.f};
    };
    View view() const noexcept {
        std::lock_guard lock(viewMutex_);
        return view_;
    }
    void wakeOnCursorMove() noexcept {
        if (!ready() || !follow_ || closing_) return;
        {
            std::lock_guard lock(wakeMutex_);
            cursorPending_ = true;
        }
        wakeCv_.notify_one();
    }
    ~FullscreenZoom() { stop(); }
    bool start(POINT anchor, const SpotlightSettings& settings, HWND owner, UINT failure,
               const Api* overrideApi = nullptr);
    void configure(const SpotlightSettings& settings) noexcept {
        follow_ = settings.zoomFollowCursor;
        target_ = SpotlightEngine::sanitizeZoomLevel(settings.zoomLevel);
        wakeWorker();
    }
    void easeOut() noexcept {
        closing_ = true;
        wakeWorker();
    }
    void stop() noexcept {
        stop_ = true;
        wakeWorker();
        if (worker_.joinable()) worker_.join();
    }
    bool ready() const noexcept { return state_ == 1; }
    float factor() const noexcept { return factor_.load(); }

private:
    void wakeWorker() noexcept {
        {
            std::lock_guard lock(wakeMutex_);
            ++configEpoch_;
        }
        wakeCv_.notify_all();
    }
    void run(POINT anchor, HWND owner, UINT failure, const Api* overrideApi) noexcept;
    std::thread worker_;
    mutable std::mutex viewMutex_;
    View view_{};
    std::mutex wakeMutex_;
    std::condition_variable wakeCv_;
    uint64_t configEpoch_{0};
    bool cursorPending_{};
    std::atomic<float> target_{2.2f}, factor_{1.0f};
    std::atomic<bool> stop_{}, closing_{}, follow_{true};
    std::atomic<int> state_{};
};
} // namespace coop::present_assist::detail

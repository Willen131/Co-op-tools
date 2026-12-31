// Purpose: Drive the Windows desktop transform and restore identity on every session exit
// Entry: FullscreenZoom::run
// Layer: L4 present_assist (private)
// Thread: Magnification worker, chained unhandled exception filter
// Ownership: Process-lifetime system DLL, session-scoped initialization and reset
// License: GPL-3.0
#include "fullscreen_zoom.h"
#include "presentation_monitor.h"

namespace coop::present_assist::detail {
namespace {
std::atomic<FullscreenZoom::Transform> emergencyReset{};
std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> previous{};
LONG WINAPI resetOnCrash(EXCEPTION_POINTERS* exception) noexcept {
    if (auto reset = emergencyReset.load()) reset(1.0f, 0, 0);
    const auto next = previous.load();
    return next && next != resetOnCrash ? next(exception) : EXCEPTION_CONTINUE_SEARCH;
}

const FullscreenZoom::Api& systemApi() noexcept {
    // The filter can race a worker exit, so its code pointers must stay valid.
    static const auto api = []() noexcept -> FullscreenZoom::Api {
        const auto dll = LoadLibraryExW(L"Magnification.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) return {};
        previous = SetUnhandledExceptionFilter(resetOnCrash);
        return {reinterpret_cast<BOOL(WINAPI*)()>(GetProcAddress(dll, "MagInitialize")),
                reinterpret_cast<FullscreenZoom::Transform>(GetProcAddress(dll, "MagSetFullscreenTransform")),
                reinterpret_cast<BOOL(WINAPI*)()>(GetProcAddress(dll, "MagUninitialize")),
                reinterpret_cast<BOOL(WINAPI*)(BOOL)>(GetProcAddress(dll, "MagSetFullscreenUseBitmapSmoothing"))};
    }();
    return api;
}
}

bool FullscreenZoom::start(POINT anchor, const SpotlightSettings& settings, HWND owner,
                           UINT failure, const Api* overrideApi) {
    stop();
    configure(settings);
    closing_ = false;
    stop_ = false;
    state_ = 0;
    worker_ = std::thread(&FullscreenZoom::run, this, anchor, owner, failure, overrideApi);
    state_.wait(0);
    return ready();
}

void FullscreenZoom::run(POINT anchor, HWND owner, UINT failure, const Api* overrideApi) noexcept {
    const Api api = overrideApi ? *overrideApi : systemApi();
    if (!api.init || !api.apply || !api.uninit || !api.init()) {
        state_ = -1;
        state_.notify_one();
        return;
    }
    if (!overrideApi) emergencyReset = api.apply;
    if (api.smooth) (void)api.smooth(TRUE);
    ZoomSpring zoom{1.0};
    ZoomAxis x(anchor.x), y(anchor.y);
    using Clock = std::chrono::steady_clock;
    auto previousFrame = Clock::now() - std::chrono::milliseconds(8);
    POINT lastCursor{anchor};
    RECT monitor = monitorRectForPoint(anchor);
    int left{}, top{}, stationaryFrames{};
    bool failed{};
    uint64_t seenEpoch{};
    {
        std::lock_guard lock(wakeMutex_);
        seenEpoch = configEpoch_;
    }
    while (!stop_) {
        const auto now = Clock::now();
        const double dt = std::clamp(std::chrono::duration<double>(now - previousFrame).count(), 0.001, 0.05);
        previousFrame = now;
        const bool closing = closing_.load();
        const double goal = closing ? 1.0 : static_cast<double>(target_.load());
        const double scale = std::clamp(zoom.advance(goal, closing ? 24.0 : 20.0, dt), 1.0, 4.0);
        if (closing && scale <= 1.001) break;
        POINT cursor{};
        const bool follow = !closing && follow_.load() && GetCursorPos(&cursor);
        const bool cursorMoved = follow && (cursor.x != lastCursor.x || cursor.y != lastCursor.y);
        if (follow) lastCursor = cursor;
        const RECT bounds = monitorRectForPoint(lastCursor);
        const bool crossed = !EqualRect(&monitor, &bounds);
        if (crossed) {
            monitor = bounds;
            x = ZoomAxis(lastCursor.x);
            y = ZoomAxis(lastCursor.y);
        }
        const int nx = x.update(dt, scale, bounds.left, bounds.right - bounds.left, cursor.x, follow);
        const int ny = y.update(dt, scale, bounds.top, bounds.bottom - bounds.top, cursor.y, follow);
        const bool changed = !ready() || crossed || nx != left || ny != top || std::abs(scale - factor()) >= 0.0005;
        if (changed) {
            // Fullscreen offsets are relative to the desktop origin. The
            // source visible at a monitor edge also includes edge / scale.
            const int dx = nx - static_cast<int>(std::lround(bounds.left / scale));
            const int dy = ny - static_cast<int>(std::lround(bounds.top / scale));
            if (!api.apply(static_cast<float>(scale), dx, dy)) {
                failed = true;
                break;
            }
            left = nx;
            top = ny;
            factor_ = static_cast<float>(scale);
            {
                std::lock_guard lock(viewMutex_);
                view_ = {bounds, {nx, ny}, static_cast<float>(scale)};
            }
            if (!ready()) {
                state_ = 1;
                state_.notify_one();
            }
            if (owner) PostMessageW(owner, viewportChanged, 0, 0);
        }
        const bool zoomSettled = !closing && zoom.settled(goal, 0.0005, 0.005);
        const bool axesSettled = !follow || (x.center.settled(x.desired, 0.25, 0.5) &&
                                             y.center.settled(y.desired, 0.25, 0.5));
        if (!changed && ready() && zoomSettled && axesSettled && !cursorMoved) {
            if (stationaryFrames < 100) ++stationaryFrames;
        } else {
            stationaryFrames = 0;
        }
        std::unique_lock lock(wakeMutex_);
        auto woken = [&]() noexcept {
            return stop_.load() || configEpoch_ != seenEpoch || (!closing && closing_.load());
        };
        if (!closing && ready() && zoomSettled && axesSettled && (!follow_.load() || goal <= 1.0005)) {
            wakeCv_.wait(lock, woken);
            seenEpoch = configEpoch_;
            stationaryFrames = 0;
            previousFrame = Clock::now() - std::chrono::milliseconds(8);
            continue;
        }
        if (stationaryFrames >= 6) {
            const auto idleDelay = stationaryFrames >= 20
                ? std::chrono::milliseconds(120)
                : std::chrono::milliseconds(50);
            if (wakeCv_.wait_for(lock, idleDelay, [&] { return cursorPending_ || woken(); })) {
                seenEpoch = configEpoch_;
                stationaryFrames = 0;
            }
            cursorPending_ = false;
            previousFrame = Clock::now() - std::chrono::milliseconds(8);
            continue;
        }
        if (wakeCv_.wait_until(lock, now + std::chrono::milliseconds(8), woken)) {
            seenEpoch = configEpoch_;
            stationaryFrames = 0;
        }
        cursorPending_ = false;
    }
    if (!api.apply(1.0f, 0, 0)) api.apply(1.0f, 0, 0);
    if (!overrideApi) emergencyReset = nullptr;
    api.uninit();
    factor_ = 1.0f;
    state_ = -1;
    state_.notify_one();
    if (failed && owner) PostMessageW(owner, failure, 0, 0);
}
} // namespace coop::present_assist::detail

// Purpose: Cancellable dual-lane capture with event-driven idle retention
// Entry: CaptureQueue::start
// Layer: L4 capture_snip
// Thread: GPU and GDI worker lanes
// Ownership: pixel-bearing resources do not survive the request
// License: GPL-3.0
#include "CaptureQueue.h"
#include "Backend.h"
#include <roapi.h>
#include <utility>
namespace coop::capture_snip {
namespace {
constexpr auto hotLifetime = std::chrono::seconds(25);
constexpr auto coldLifetime = std::chrono::seconds(60);
}
CaptureQueue::~CaptureQueue() {
    cancel();
    {
        std::lock_guard lock(mutex);
        exiting = true;
    }
    wake.notify_all();
    for (auto &worker : workers)
        if (worker.joinable()) worker.join();
}
void CaptureQueue::warmup() {
    warmup([](DeviceCache &cache, const FrameBudget &budget) { cache.warmup(budget); }, hotLifetime);
}
void CaptureQueue::warmup(HWND targetWindow, WPARAM generation) {
    {
        std::lock_guard lock(mutex);
        if (current.stop_possible() && !current.stop_requested()) return;
        warmWindow = targetWindow;
        warmGen = generation;
        warmReady.reset();
        if (warmUntil) {
            if (!warming) warming = [](DeviceCache &cache, const FrameBudget &budget) { cache.warmup(budget); };
            wake.notify_all();
            return;
        }
    }
    warmup();
}
void CaptureQueue::warmup(Prepare prepare, std::chrono::milliseconds lifetime) {
    std::lock_guard lock(mutex);
    if (warmUntil || (current.stop_possible() && !current.stop_requested())) return;
    if (!workers[0].joinable()) workers[0] = std::thread(&CaptureQueue::run, this, 0);
    if (!workers[1].joinable()) workers[1] = std::thread(&CaptureQueue::run, this, 1);
    warmStop = std::stop_source{};
    warmUntil = CaptureTrace::Clock::now() + lifetime;
    warming = prepare;
    wake.notify_all();
}
void CaptureQueue::clearWarmTarget() noexcept {
    std::lock_guard lock(mutex);
    warmWindow = nullptr;
    warmReady.reset();
}
std::shared_ptr<WarmPresentation> CaptureQueue::takeWarmPresentation() {
    std::lock_guard lock(mutex);
    return std::exchange(warmReady, nullptr);
}
void CaptureQueue::start(HWND window, RECT bounds, Capture fn, Capture backup, CaptureTrace trace) {
    cancel();
    std::lock_guard lock(mutex);
    if (!workers[0].joinable()) workers[0] = std::thread(&CaptureQueue::run, this, 0);
    if (backup && !workers[1].joinable()) workers[1] = std::thread(&CaptureQueue::run, this, 1);
    current = std::stop_source{};
    active = trace;
    outstanding = backup ? 2 : 1;
    const auto queued = CaptureTrace::Clock::now();
    next[0] = Job{window, bounds, fn, current.get_token(), trace, queued};
    if (backup) next[1] = Job{window, bounds, backup, current.get_token(), trace, queued};
    trace.log("queued");
    wake.notify_all();
}
void CaptureQueue::cancel() {
    std::lock_guard lock(mutex);
    warmStop.request_stop();
    if (warming) warmUntil.reset(); // Queued, never started.
    warming = nullptr;
    warmWindow = nullptr;
    warmReady.reset();
    if (current.request_stop()) active.log("cancel", E_ABORT);
    for (auto &job : next) job.reset();
    completed.reset();
    frozen.reset();
    wake.notify_all();
}
void CaptureQueue::trim(TrimMode mode, bool unusedOnly) {
    std::lock_guard lock(mutex);
    if (unusedOnly && current.stop_possible() && !current.stop_requested()) return;
    warmUntil.reset();
    warmStop.request_stop();
    warming = nullptr;
    warmWindow = nullptr;
    warmReady.reset();
    if (mode == TrimMode::Hard || pendingTrim != TrimMode::Hard) pendingTrim = mode;
    wake.notify_all();
}
std::optional<Image> CaptureQueue::take(std::shared_ptr<FrozenFrame> *direct) {
    std::lock_guard lock(mutex);
    if (direct) *direct = std::move(frozen);
    else if (frozen) { frozen.reset(); completed.reset(); } // A GPU-only result requires its lease.
    return std::exchange(completed, std::nullopt);
}
void CaptureQueue::run(unsigned lane) {
    using namespace std::chrono_literals;
    DpiScope dpiWorker;
    // Keep the MTA alive for the GPU worker, including device teardown.
    const auto apartment = lane ? E_NOTIMPL : RoInitialize(RO_INIT_MULTITHREADED);
    DeviceCache devices;
    CaptureTrace last;
    std::unique_lock lock(mutex);
    auto &pending = next[lane];
    while (!exiting) {
        auto readyToRun = [&] { return exiting || pending || (!lane && (pendingTrim != TrimMode::None || warming)); };
        if (!lane && warmUntil) {
            // Warmup creates no staging texture. Count driver time against the
            // original deadline, even if it returns after cancellation.
            const auto deadline = *warmUntil;
            if (!wake.wait_until(lock, deadline, readyToRun)) {
                warmUntil.reset();
                warmReady.reset();
                const HWND expireTarget = std::exchange(warmWindow, nullptr);
                const WPARAM expireGen = warmGen;
                if (pendingTrim != TrimMode::Hard) pendingTrim = TrimMode::Soft;
                if (expireTarget) {
                    lock.unlock();
                    PostMessageW(expireTarget, warmExpireMessage, expireGen, 0);
                    lock.lock();
                }
            }
        } else if (!lane && !softTrimmed && (!devices.empty())) {
            if (!wake.wait_for(lock, hotLifetime, readyToRun)) {
                softTrimmed = true;
                lock.unlock();
                devices.softTrim(last);
                lock.lock();
                continue;
            }
        } else if (!lane && softTrimmed && (!devices.empty())) {
            if (!wake.wait_for(lock, coldLifetime, readyToRun)) {
                softTrimmed = false;
                lock.unlock();
                devices.clear(last);
                lock.lock();
                continue;
            }
        } else {
            wake.wait(lock, readyToRun);
        }
        if (exiting) break;
        if (!lane && pendingTrim != TrimMode::None) {
            const auto mode = std::exchange(pendingTrim, TrimMode::None);
            softTrimmed = mode == TrimMode::Soft;
            lock.unlock();
            if (mode == TrimMode::Hard) devices.clear(last);
            else devices.softTrim(last);
            lock.lock();
            continue;
        }
        if (!lane && warming && !pending) {
            const FrameBudget budget{warmStop.get_token(), *warmUntil};
            auto prepare = std::exchange(warming, nullptr);
            softTrimmed = false;
            lock.unlock();
            try {
                if (budget.remaining(1)) prepare(devices, budget);
            } catch (...) { devices.clear({}); }
            WarmPresentation readySurface;
            if (!budget.stop.stop_requested() && budget.remaining(1))
                readySurface = devices.warmPresentation();
            lock.lock();
            if (readySurface.device && readySurface.factory && warmWindow && !warmStop.stop_requested()) {
                warmReady = std::make_shared<WarmPresentation>(std::move(readySurface));
                const HWND target = warmWindow;
                const WPARAM gen = warmGen;
                lock.unlock();
                if (!PostMessageW(target, warmReadyMessage, gen, 0)) {
                    lock.lock();
                    warmReady.reset();
                    continue;
                }
                lock.lock();
            }
            continue;
        }
        if (!lane) { warmUntil.reset(); softTrimmed = false; }
        auto job = std::move(*pending);
        pending.reset();
        const bool parallelBackup = !lane && job.fn == captureDesktop && outstanding > 1;
        if (lane && outstanding > 1) {
            // Never race full-screen BitBlt(CAPTUREBLT) against an active DXGI acquire.
            // Wake immediately on GPU failure, or after the 192ms hang safeguard.
            wake.wait_until(lock, job.queued + 192ms, [&] {
                return job.stop.stop_requested() || outstanding < 2;
            });
            if (job.stop.stop_requested()) continue;
        }
        lock.unlock();
        last = job.trace;
        last.log(lane ? "gdi.queue" : "gpu.queue", S_OK, job.queued);
        Image image;
        std::shared_ptr<FrozenFrame> direct;
        bool definitive = false;
        {
            CaptureSpan work(last, lane ? "gdi" : "gpu");
            try {
                FrameBudget budget{job.stop, job.queued + 192ms, last};
                budget.concurrentGdi = parallelBackup;
                if (job.window && job.fn == captureDesktop) budget.direct = &direct;
                if (!job.stop.stop_requested()) {
                    image = job.fn(job.bounds, budget, devices);
                    definitive = (job.fn == captureDesktop && !parallelBackup) ||
                                 (job.fn == captureGdi);
                }
            } catch (...) {
                // Only report failure when both paths have failed.
            }
            work.hr = job.stop.stop_requested() ? E_ABORT : image.w ? S_OK : E_FAIL;
        }
        lock.lock();
        if (job.stop.stop_requested()) {
            last.log(lane ? "gdi.discard" : "gpu.discard", E_ABORT);
            lock.unlock();
            direct.reset();
            devices.renderer.release(last);
            devices.discardFrameBuffers();
            lock.lock();
            continue;
        }
        if (!image.w) {
            lock.unlock();
            devices.discardFrameBuffers();
            lock.lock();
            if (job.stop.stop_requested()) continue;
        }
        if (!image.w && !definitive && --outstanding) {
            wake.notify_all();
            continue;
        }
        completed.emplace(std::move(image));
        frozen = std::move(direct);
        current.request_stop();
        for (auto &other : next) other.reset();
        wake.notify_all();
        last.log(lane ? "gdi.publish" : "gpu.publish", completed->w ? S_OK : E_FAIL);
        if (job.window) {
            BOOL posted = PostMessageW(job.window, captureReadyMessage, 0, 0);
            if (!posted) posted = SendNotifyMessageW(job.window, captureReadyMessage, 0, 0);
            last.log("post", posted ? S_OK : HRESULT_FROM_WIN32(GetLastError()));
            if (!posted) frozen.reset();
        }
        lock.unlock();
        // No immediate-context calls while the UI holds the borrowed frame.
        // Both cancel() and take() without a presenter release the lease.
        devices.renderer.release(last);
        devices.discardFrameBuffers();
        lock.lock();
    }
    lock.unlock();
    devices.clear(last);
    if (SUCCEEDED(apartment)) RoUninitialize();
}
} // namespace coop::capture_snip

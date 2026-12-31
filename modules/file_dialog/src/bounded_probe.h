// Purpose: Deadline-limited synchronous filesystem queries with bounded slots and I/O cancel
// Entry: boundedProbe, boundedProbeEx
// Layer: L4 file_dialog (private)
// Thread: Caller waits only for its deadline, Windows pool owns blocking I/O
// Ownership: Bounded callbacks per query site with CancelSynchronousIo self-heal
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace coop::file_dialog::detail {

enum class ProbeStatus : uint8_t { Ok, TimedOut, Saturated };

template<class Value>
struct ProbeResult {
    ProbeStatus status{ProbeStatus::Saturated};
    std::optional<Value> value;
};

// Capture only values. An unresponsive driver can outlive both the deadline and
// the module instance. Bound concurrent workers per call site and try
// CancelSynchronousIo on timeout so cancelable IRPs self-heal their slots.
template<size_t MaxInFlight, class Query>
auto boundedProbeEx(Query query, DWORD timeoutMs)
    -> ProbeResult<std::invoke_result_t<Query>> {
    static_assert(MaxInFlight >= 1);
    using Value = std::invoke_result_t<Query>;
    static std::atomic<size_t> inFlight{0};
    struct Work {
        explicit Work(Query&& q) : query(std::in_place, std::move(q)) {}
        std::optional<Query> query;
        std::promise<std::optional<Value>> reply;
        std::mutex threadMutex;
        HANDLE workerThread{nullptr};
        bool workerDone{false};
    };
    auto work = std::make_shared<Work>(std::move(query));
    auto result = work->reply.get_future();
    auto holder = std::make_unique<std::shared_ptr<Work>>(work);
    size_t current = inFlight.load(std::memory_order_acquire);
    while (current < MaxInFlight) {
        if (inFlight.compare_exchange_weak(
                current, current + 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
            break;
        }
    }
    if (current >= MaxInFlight) return {ProbeStatus::Saturated, std::nullopt};
    auto callback = [](PTP_CALLBACK_INSTANCE, void* context) noexcept {
        std::unique_ptr<std::shared_ptr<Work>> keep(static_cast<std::shared_ptr<Work>*>(context));
        auto task = std::move(*keep);
        keep.reset();
        HANDLE dupThread = nullptr;
        if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(),
                            GetCurrentProcess(), &dupThread,
                            THREAD_TERMINATE | SYNCHRONIZE, FALSE, 0)) {
            std::lock_guard lock(task->threadMutex);
            task->workerThread = dupThread;
        }
        std::optional<Value> value;
        try {
            if (task->query) value.emplace((*task->query)());
        } catch (...) {}
        HANDLE toClose = nullptr;
        {
            std::lock_guard lock(task->threadMutex);
            task->workerDone = true;
            toClose = task->workerThread;
            task->workerThread = nullptr;
        }
        if (toClose) CloseHandle(toClose);
        // Close any duplicated handle captured by query before releasing the slot.
        task->query.reset();
        inFlight.fetch_sub(1, std::memory_order_acq_rel);
        try { task->reply.set_value(std::move(value)); } catch (...) {}
    };
    auto* raw = holder.release();
    if (!TrySubmitThreadpoolCallback(callback, raw, nullptr)) {
        holder.reset(raw);
        inFlight.fetch_sub(1, std::memory_order_acq_rel);
        return {ProbeStatus::Saturated, std::nullopt};
    }
    if (result.wait_for(std::chrono::milliseconds(timeoutMs)) == std::future_status::ready) {
        return {ProbeStatus::Ok, result.get()};
    }
    bool cancelRequested = false;
    {
        std::lock_guard lock(work->threadMutex);
        if (!work->workerDone && work->workerThread) {
            cancelRequested = CancelSynchronousIo(work->workerThread) != FALSE;
        }
    }
    if (cancelRequested &&
        result.wait_for(std::chrono::milliseconds(15)) == std::future_status::ready) {
        (void)result.get();
    }
    return {ProbeStatus::TimedOut, std::nullopt};
}

template<class Query>
auto boundedProbe(Query query, DWORD timeoutMs) -> std::optional<std::invoke_result_t<Query>> {
    auto res = boundedProbeEx<1>(std::move(query), timeoutMs);
    return res.status == ProbeStatus::Ok ? std::move(res.value) : std::nullopt;
}
} // namespace coop::file_dialog::detail

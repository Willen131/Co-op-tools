// Purpose: Coordinate WinML device, model and session construction
// Entry: ModelInitGate
// Layer: L4 ocr_translate
// Thread: OCR inference and prewarm workers
// Ownership: one lexical lease per initialization
// License: GPL-3.0
#pragma once
#include <condition_variable>
#include <mutex>
#include <stop_token>
#include <utility>

namespace coop::ocr_translate {
class ModelInitGate {
  public:
    class Lease {
      public:
        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;
        Lease(Lease &&other) noexcept : owner(std::exchange(other.owner, nullptr)) {}
        ~Lease() { if (owner) owner->leave(); }
        explicit operator bool() const noexcept { return owner != nullptr; }
      private:
        friend class ModelInitGate;
        explicit Lease(ModelInitGate *gate) noexcept : owner(gate) {}
        ModelInitGate *owner;
    };
    Lease tryEnter(std::stop_token stop = {}) {
        std::lock_guard lock(mutex);
        if (stop.stop_requested() || busy) return Lease(nullptr);
        busy = true;
        return Lease(this);
    }
    Lease enter(std::stop_token stop) {
        if (auto lease = tryEnter(stop)) return lease;
        std::unique_lock lock(mutex);
        if (!available.wait(lock, stop, [this] { return !busy; }) || stop.stop_requested())
            return Lease(nullptr);
        busy = true;
        return Lease(this);
    }
  private:
    void leave() noexcept {
        { std::lock_guard lock(mutex); busy = false; }
        available.notify_all();
    }
    std::mutex mutex;
    std::condition_variable_any available;
    bool busy = false;
};
} // namespace coop::ocr_translate

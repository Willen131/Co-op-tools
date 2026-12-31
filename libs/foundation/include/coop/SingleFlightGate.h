// Purpose: Hold exclusive ownership across asynchronous startup and teardown
// Entry: SingleFlightGate::try_open
// Layer: L0
// Thread: Concurrent admission, one owner per lease
// Ownership: The gate must outlive its move-only lease
// License: GPL-3.0
#pragma once
#include <atomic>
#include <utility>

namespace coop::foundation {
class SingleFlightGate final {
public:
    enum class State : unsigned char { Idle, Opening, Active, Closing };
    class Lease final {
        friend class SingleFlightGate;
        SingleFlightGate* gate_{};
        explicit Lease(SingleFlightGate& gate) noexcept : gate_(&gate) {}
    public:
        Lease() noexcept = default;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&& other) noexcept : gate_(std::exchange(other.gate_, nullptr)) {}
        Lease& operator=(Lease&& other) noexcept {
            if (this != &other) {
                reset();
                gate_ = std::exchange(other.gate_, nullptr);
            }
            return *this;
        }
        ~Lease() { reset(); }
        explicit operator bool() const noexcept { return gate_ != nullptr; }
        bool activate() noexcept {
            State expected = State::Opening;
            return gate_ && gate_->state_.compare_exchange_strong(expected, State::Active);
        }
        bool begin_close() noexcept {
            return gate_ && gate_->state_.exchange(State::Closing) != State::Closing;
        }
        void reset() noexcept {
            if (!gate_) return;
            begin_close();
            std::exchange(gate_, nullptr)->state_.store(State::Idle, std::memory_order_release);
        }
    };
    [[nodiscard]] Lease try_open() noexcept {
        State expected = State::Idle;
        if (!state_.compare_exchange_strong(expected, State::Opening)) return {};
        return Lease(*this);
    }
    [[nodiscard]] State state() const noexcept { return state_.load(std::memory_order_acquire); }
private:
    std::atomic<State> state_{State::Idle};
    static_assert(std::atomic<State>::is_always_lock_free);
};
}

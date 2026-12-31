// Purpose: Verify exclusive and cancellable OCR initialization without GPU or clipboard
// Entry: modelInitGateTests
// Layer: L4 ocr_translate tests
// Thread: Controlled prewarm, inference and cancellation threads
// Ownership: lexical leases and joined workers
// License: GPL-3.0
#pragma once
#include "../src/model_init_gate.h"
#include "../src/core.h"
#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <thread>

namespace coop::ocr_translate::tests {
inline void fileOnlyLifecycleTests() {
    using namespace std::chrono_literals;
    // Missing models exercise public prewarm/demand/cancel/reopen without COM device
    // construction, desktop images, user data or filesystem writes.
    const auto missing = fs::absolute("c22-nonexistent-ocr-functional-input");
    if (fs::exists(missing)) throw std::runtime_error("missing-model fixture not isolated");
    struct End { ~End() { releasePrewarm(); } } cleanup;
    const Image input{1, 1, {255, 255, 255, 255}};
    for (unsigned round = 0; round < 12; ++round) {
        startPrewarm(missing, false);
        std::promise<void> submitting;
        std::exception_ptr unexpected;
        std::string result;
        std::jthread demand([&](std::stop_token stop) {
            try {
                Options options{missing, "auto", "cpu", "small", stop};
                std::this_thread::sleep_for(std::chrono::milliseconds((round % 3) * 10));
                submitting.set_value();
                (void)recognize(input, options);
                result = "unexpected_success";
            } catch (const std::runtime_error &e) { result = e.what(); }
            catch (...) { unexpected = std::current_exception(); }
        });
        submitting.get_future().get();
        if ((round % 2) == 0) demand.request_stop();
        releasePrewarm();
        demand.join();
        if (unexpected) std::rethrow_exception(unexpected);
        if (result != "model_missing" && (result != "cancelled" || (round % 2) != 0))
            throw std::runtime_error("incorrect demand result during release: " + result);
        startPrewarm(missing, false);
        const auto state = waitPrewarm(3000);
        if (state.state != PrewarmState::FallbackWindows || state.backend != "windows")
            throw std::runtime_error("reopened prewarm failed to publish");
        releasePrewarm();
        const auto idle = prewarmSnapshot();
        if (idle.state != PrewarmState::Idle || !idle.modelsDir.empty() || !idle.backend.empty())
            throw std::runtime_error("release retained stale generation");
    }
}

inline bool cancellationLeavesSurvivor(ModelInitGate &gate, unsigned round) {
    using namespace std::chrono_literals;
    std::promise<bool> firstBlocked, secondBlocked, survivorEntered;
    auto survivorResult = survivorEntered.get_future();
    std::jthread first, second, canceller;
    bool bothStartedBehindOwner = false;
    {
        auto held = gate.enter({});
        if (!held) return false;
        first = std::jthread([&](std::stop_token stop) {
            { auto attempted = gate.tryEnter(stop); firstBlocked.set_value(!attempted); }
            auto acquired = gate.enter(stop);
            (void)acquired; // Cancellation racing release may linearize on either side.
        });
        second = std::jthread([&](std::stop_token stop) {
            { auto attempted = gate.tryEnter(stop); secondBlocked.set_value(!attempted); }
            auto acquired = gate.enter(stop);
            survivorEntered.set_value(bool(acquired));
        });
        const bool a = firstBlocked.get_future().get();
        const bool b = secondBlocked.get_future().get();
        bothStartedBehindOwner = a && b;
        if (round % 2 == 0) first.request_stop();
        else canceller = std::jthread([&] { first.request_stop(); });
    }
    if (canceller.joinable()) canceller.join();
    const bool ready = survivorResult.wait_for(2s) == std::future_status::ready;
    if (!ready) second.request_stop(); // bounded cleanup even if the release notification was lost
    first.join();
    second.join();
    return bothStartedBehindOwner && ready && survivorResult.get();
}

inline void modelInitGateTests() {
    using namespace std::chrono_literals;
    ModelInitGate gate;
    auto need = [](bool ok, const char *message) { if (!ok) throw std::runtime_error(message); };
    for (unsigned round = 0; round < 64; ++round) {
        std::atomic<bool> cacheReady = false, reused = false;
        std::promise<bool> collision;
        std::jthread request;
        {
            auto prewarm = gate.enter({});
            need(bool(prewarm), "prewarm must enter idle gate");
            auto prewarmLease = std::move(prewarm);
            need(!prewarm && bool(prewarmLease), "move must transfer exactly one lease");
            request = std::jthread([&](std::stop_token stop) {
                // Rendezvous with the held prewarm lease. Neither timing nor OS scheduling
                // can turn this into a sequential non-overlapping test.
                { auto other = gate.tryEnter(stop); collision.set_value(bool(other)); }
                auto lease = gate.enter(stop);
                reused = bool(lease) && cacheReady.load();
            });
            const bool bothEntered = collision.get_future().get();
            cacheReady = true;
            need(!bothEntered, "second WinML initializer admitted while prewarm lease held");
        }
        request.join();
        need(reused, "request must acquire after prewarm publication");

        std::promise<void> contending;
        std::promise<bool> cancelled;
        std::jthread closing;
        bool stoppedWhileHeld = false;
        {
            auto held = gate.enter({});
            need(bool(held), "fresh close test lease");
            closing = std::jthread([&](std::stop_token stop) {
                contending.set_value();
                auto lease = gate.enter(stop);
                cancelled.set_value(!lease);
            });
            contending.get_future().get();
            closing.request_stop();
            auto result = cancelled.get_future();
            stoppedWhileHeld = result.wait_for(3s) == std::future_status::ready && result.get();
        }
        closing.join();
        need(stoppedWhileHeld, "cancelled waiter retained or admitted while another initializer active");
        need(cancellationLeavesSurvivor(gate, round), "cancelled waiter stranded another initializer");
        try { auto lease = gate.enter({}); need(bool(lease), "exception path lease"); throw 1; } catch (int) {}
        need(bool(gate.tryEnter()), "initializer exception left gate occupied");
    }
    fileOnlyLifecycleTests();
}
} // namespace coop::ocr_translate::tests

// Purpose: Opt-in capture timing without image, geometry or payload data
// Entry: CaptureTrace::begin
// Layer: L4 capture_snip
// Thread: UI and capture workers
// Ownership: Process log, copyable request identity
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <chrono>
#include <exception>
namespace coop::capture_snip {
struct CaptureTrace {
    using Clock = std::chrono::steady_clock;
    unsigned id{};
    Clock::time_point start{};
    static CaptureTrace begin() noexcept;
    void log(const char *stage, HRESULT hr = S_OK, Clock::time_point since = {}) const noexcept;
};
struct CaptureSpan {
    CaptureTrace trace;
    const char *stage;
    CaptureTrace::Clock::time_point start;
    HRESULT hr = S_OK;
    CaptureSpan(CaptureTrace t, const char *s) noexcept : trace(t), stage(s) {
        if (trace.id) {
            start = CaptureTrace::Clock::now();
            trace.log(stage, E_PENDING);
        }
    }
    ~CaptureSpan() {
        if (trace.id)
            trace.log(stage, std::uncaught_exceptions() && SUCCEEDED(hr) ? E_FAIL : hr, start);
    }
    HRESULT result(HRESULT code) noexcept { return hr = code; }
};
} // namespace coop::capture_snip

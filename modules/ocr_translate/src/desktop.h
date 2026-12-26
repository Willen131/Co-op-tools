// Purpose: Host-thread region selection and completed screenshot handoff
// Entry: Desktop::select, Desktop::post
// Layer: L4 ocr_translate
// Thread: UI-Thread, worker posts immutable completions
// Ownership: Shared by both modules until all jobs stop
// License: GPL-3.0
#pragma once
#include "../register.h"
#include "core.h"
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <winrt/base.h>
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>

namespace coop::ocr_translate {
struct Desktop {
    explicit Desktop(CommandBus &owner) : bus(owner) {}
    ~Desktop();
    bool select(std::function<void(Rect)> submit);
    void cancel() noexcept;
    void prepare();
    void post(std::function<void()> fn);
    fs::path transfer(const Image &, Rect);
    void adoptPinLease(const fs::path &);
    void releaseUnused(bool immediate = false);
    void tryTeardownSink() noexcept;
    void beginAsync() noexcept;
    void endAsync() noexcept;
    std::optional<Rect> origin(const fs::path &) const;
    void pin(const fs::path &, Rect, bool position);
  private:
    CommandBus &bus;
    HWND picker{}, sink{};
    POINT anchor{}, pointer{};
    bool dragging{};
    // One premultiplied bitmap and device context per selection session.
    HDC canvas{};
    HBITMAP pixels{};
    HGDIOBJ previousBitmap{};
    winrt::com_ptr<ID2D1DCRenderTarget> target;
    winrt::com_ptr<IDWriteTextFormat> dimensions;
    bool preparePicker();
    bool drawPicker();
    std::function<void(Rect)> selected;
    struct Shot {
        fs::path path;
        Rect area;
        winrt::handle file;
        ULONGLONG created;
    };
    std::deque<Shot> shots;
    std::atomic<int> activeJobs{0};
    mutable std::mutex mutex;
    std::deque<std::function<void()>> ready;
    static LRESULT CALLBACK procedure(HWND, UINT, WPARAM, LPARAM) noexcept;
};
} // namespace coop::ocr_translate

// Purpose: Composition, event-driven frame pacing, low-level input, local IPC
// Layer: L1
// Thread: UI for composition, installing pump for hooks, worker for VSync
// Ownership: Borrowed HWND and callbacks, owned COM and kernel objects
// Entry: coop::platform_win
// Contract: Stop producers before releasing callback state

#pragma once
#include <coop/foundation.h>
#include <d2d1_3.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dxgi1_3.h>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace coop::platform_win {
using foundation::ComPtr;
using foundation::UniqueHandle;
using foundation::Result;

// The owner supplies a top-level HWND. Unsupported backdrops return their HRESULT.
HRESULT apply_mica(HWND window, bool dark) noexcept;
// Call when suspending rendering. The caller retains ownership of the device.
HRESULT TrimDxgiDevice(IUnknown* device) noexcept;

// Record only keys owned by the interceptor/injector, never passive HookBus traffic.
// Quiesce producers before draining. A failed/partial SendInput retains unsent keys.
class HeldKeyLedger {
    static_assert(std::atomic_uint64_t::is_always_lock_free);
    std::array<std::atomic_uint64_t,4> words_{};
public:
    using Sender = decltype(&::SendInput);
    void MarkDown(UINT vk) noexcept;
    void MarkUp(UINT vk) noexcept;
    bool IsHeld(UINT vk) const noexcept;
    bool ReleaseAllHeldKeys(Sender send = ::SendInput, ULONG_PTR extra = 0) noexcept;
};

struct FocusSnapshot {
    HWND window{}, focus{}, caret{};
    DWORD thread{}, process{}, focus_thread{}, focus_process{};
    RECT caret_rect{}; // Client coordinates of caret.
    POINT cursor{};    // Screen coordinates.
    bool has_cursor{}, has_selection{};
    DWORD selection_start{}, selection_end{};
    wchar_t window_class[256]{}, focus_class[256]{};
    explicit operator bool() const noexcept { return window && thread; }
};

enum class PasteShortcut { CtrlV, CtrlShiftV, ShiftInsert };
PasteShortcut ClassifyPasteShortcut(std::wstring_view window_class) noexcept;
FocusSnapshot CaptureFocusSnapshot() noexcept;
// Call outside hooks after dismissing the transient UI. Only ledger-owned
// modifiers may be released. Unrelated foreground or held keys veto input.
bool RestoreFocusAndSettle(const FocusSnapshot&, HeldKeyLedger* owned = nullptr,
                           ULONG_PTR extra = 0) noexcept;
// Restores, rechecks the target and inserts one chord. Keep the ledger for
// retrying cleanup on a blocked desktop. Does not access the clipboard.
bool SendPasteShortcut(const FocusSnapshot&, HeldKeyLedger& owned, ULONG_PTR extra = 0) noexcept;

class CompositionHost {
    HWND window_{};
    ComPtr<ID3D11Device> gpu_;
    ComPtr<IDWriteFactory> text_;
    ComPtr<ID2D1DeviceContext5> dc_;
    ComPtr<IDXGISwapChain1> swap_;
    ComPtr<IDCompositionDevice> composition_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> visual_;
    UINT width_{}, height_{}, dpi_{};
    bool rendering_{}, invalidated_{};
    std::uint64_t generation_{};
    HRESULT create(UINT width, UINT height, UINT dpi) noexcept;
    HRESULT attach_buffer(UINT dpi) noexcept;
    void release() noexcept;
public:
    explicit CompositionHost(HWND window) noexcept : window_(window) {}
    ~CompositionHost() noexcept { release(); }
    CompositionHost(const CompositionHost&) = delete;
    CompositionHost& operator=(const CompositionHost&) = delete;
    using Draw = void (*)(ID2D1DeviceContext5*, IDWriteFactory*, std::uint64_t generation, void*) noexcept;
    // Draw can be replayed once. Refresh device resources whenever generation changes.
    // Nested renders fail with D2DERR_WRONG_STATE. Invalidate during Draw requests replay.
    HRESULT render(UINT width, UINT height, UINT dpi, Draw draw, void* state) noexcept;
    void trim() noexcept;
    void invalidate() noexcept {
        if (rendering_) invalidated_ = true;
        else release();
    }
    std::uint64_t generation() const noexcept { return generation_; }
};

class VSyncClock {
public:
    using Tick = void (*)(void*) noexcept;
    VSyncClock(Tick tick, void* state);
    ~VSyncClock();
    // One-shot. Requests coalesce. With no pending frame the worker waits indefinitely.
    void request();
    // Cancel pending work and drain an active tick unless called by that tick.
    // Stop external callers before destruction. A tick may destroy its own clock.
    void cancel();
private:
    struct State;
    std::shared_ptr<State> state_;
    std::thread worker_;
};

struct InputEvent {
    DWORD message{}, time{}, flags{}, vk{}, scan{}, mouse_data{};
    POINT point{};
    ULONG_PTR extra{};
};

class HookBus {
    foundation::SpscQueue<InputEvent,4096> queue_;
    std::atomic_uint64_t dropped_{};
public:
    HookBus() = default;
    ~HookBus() = default;
    bool publish(const InputEvent& event) noexcept {
        if (queue_.try_push(event)) return true;
        dropped_.fetch_add(1,std::memory_order_relaxed);
        return false;
    }
    bool read(InputEvent& event) noexcept { return queue_.try_pop(event); }
    std::uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }
};

// One server instance per endpoint. The caller drives ConnectNamedPipe and I/O.
// Use a separate restricted client handle and SECURITY_IDENTIFICATION.
Result<UniqueHandle> create_user_pipe(std::wstring_view endpoint, bool overlapped = true);
Result<UniqueHandle> open_user_pipe(std::wstring_view endpoint, bool overlapped = true);
}

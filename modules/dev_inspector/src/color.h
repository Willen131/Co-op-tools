// Purpose: Color readout, DXGI frame work and desktop rotation
// Entry: colorText, FrameWork, contrast, sourcePoint
// Layer: L4 dev_inspector
// Thread: UI owns lifecycle, pool callback signals frame completion
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#pragma once
#include "internal.h"
#include <coop/ui_d2d/Acrylic.h>
#include <dxgi1_2.h>
#include <d3d11.h>
#include <atomic>
namespace coop::dev_inspector {
// One outstanding DXGI request. The UI can retire it without waiting for
// DuplicateOutput or AcquireNextFrame. Only the completion or teardown joins.
class FrameWork {
    using Task = void (*)(void *, const std::atomic<bool> &) noexcept;
    Task task;
    void *owner;
    PTP_WORK work{};
    HWND target{};
    UINT_PTR ticket{};
    std::atomic<bool> stop{};
    std::atomic<bool> finished{};
    static void CALLBACK invoke(PTP_CALLBACK_INSTANCE, void *context, PTP_WORK) noexcept {
        auto &self = *static_cast<FrameWork *>(context);
        if (!self.stop.load())
            self.task(self.owner, self.stop);
        self.finished = true;
        PostMessageW(self.target, arrived, self.ticket, 0);
    }
  public:
    static constexpr UINT arrived = WM_APP + 482;
    FrameWork(Task fn, void *object) : task(fn), owner(object) {}
    ~FrameWork() { close(); }
    bool submit(HWND window) noexcept {
        if (target || !window)
            return false;
        if (!work)
            work = CreateThreadpoolWork(invoke, this, nullptr);
        if (!work)
            return false;
        target = window;
        ++ticket;
        stop = false;
        finished = false;
        SubmitThreadpoolWork(work);
        return true;
    }
    void cancel() noexcept {
        if (target)
            stop = true;
    }
    bool retiring() const noexcept { return target && stop.load(); }
    bool complete(WPARAM id) noexcept {
        if (!target || ticket != id || !finished.load())
            return false;
        WaitForThreadpoolWorkCallbacks(work, FALSE);
        target = nullptr;
        return true;
    }
    void close() noexcept {
        if (work) {
            cancel();
            WaitForThreadpoolWorkCallbacks(work, TRUE);
            CloseThreadpoolWork(work);
            work = nullptr;
            target = nullptr;
        }
    }
};
using Grid = std::array<unsigned, 121>;
bool sampleScreen(POINT point, Grid &grid);
inline bool hasColor(const Grid &grid) noexcept {
    return std::ranges::any_of(grid, [](unsigned c) { return (c & 0xffffff) != 0; });
}
// A clamped 11x11 top-down BGRA patch may put the cursor off center at a display edge.
inline void centerPatch(const unsigned *bits, POINT cursor, Grid &grid) noexcept {
    for (int j = 0; j < 11; ++j)
        for (int i = 0; i < 11; ++i) {
            const auto row = std::clamp(cursor.y + j - 5, 0L, 10L);
            const auto col = std::clamp(cursor.x + i - 5, 0L, 10L);
            grid[j * 11 + i] = bits[row * 11 + col] & 0xffffff;
        }
}
std::array<std::wstring, 4> describe(unsigned rgb);
std::wstring colorText(unsigned rgb, size_t format);
inline PCWSTR wcagGrade(double ratio) noexcept {
    return ratio >= 7 ? L"AAA" : ratio >= 4.5 ? L"AA" : ratio >= 3 ? L"AA Large" : L"Fail";
}
double contrast(unsigned a, unsigned b);
enum class PickResult { Continue, Cancelled, Failed, Copied };
template<class Copy, class Notify>
PickResult finishPick(UINT msg, WPARAM key, unsigned rgb, unsigned reference, size_t format, POINT anchor,
                      Copy copy, Notify notify) {
    if (msg == WM_RBUTTONDOWN || (msg == WM_KEYDOWN && key == VK_ESCAPE))
        return PickResult::Cancelled;
    if (msg != WM_LBUTTONDOWN && !(msg == WM_KEYDOWN && key == VK_RETURN))
        return PickResult::Continue;
    const auto value = colorText(rgb, format);
    const auto ratio = contrast(rgb, reference);
    const auto summary = std::format(L"{}  ·  WCAG {}  {:.2f}:1", value, wcagGrade(ratio), ratio);
    if (!copy(value))
        return PickResult::Failed;
    ui_d2d::ToastOptions options;
    options.tone = ui_d2d::ToastTone::Success;
    options.dotSrgb = rgb & 0xffffffu;
    options.anchorScreenPx = ui_d2d::PointF{static_cast<float>(anchor.x), static_cast<float>(anchor.y)};
    notify(summary, options);
    return PickResult::Copied;
}
POINT sourcePoint(POINT local, LONG width, LONG height, DXGI_MODE_ROTATION rotation);
HRESULT readGrid(ID3D11DeviceContext *context, ID3D11Texture2D *image, ID3D11Texture2D *staging, POINT local,
                 DXGI_MODE_ROTATION rotation, Grid &grid);
} // namespace coop::dev_inspector

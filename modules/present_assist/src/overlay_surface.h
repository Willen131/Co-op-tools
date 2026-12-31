// Purpose: Reusable premultiplied BGRA backing for layered presentation windows
// Entry: OverlaySurface::ensure
// Layer: L4 present_assist (private)
// Thread: Owned and resized by the overlay UI thread
// Ownership: One memory DC and selected DIB per visible overlay
// License: GPL-3.0
#pragma once
#include <windows.h>

namespace coop::present_assist::detail {
class OverlaySurface {
public:
    OverlaySurface() = default;
    OverlaySurface(const OverlaySurface&) = delete;
    OverlaySurface& operator=(const OverlaySurface&) = delete;
    ~OverlaySurface() { reset(); }

    void reset() noexcept {
        if (dc_) {
            if (previous_) SelectObject(dc_, previous_);
            DeleteDC(dc_);
        }
        if (bitmap_) DeleteObject(bitmap_);
        previous_ = nullptr;
        bitmap_ = nullptr;
        dc_ = nullptr;
    }
    HDC ensure(HDC screen, int width, int height) noexcept {
        if (dc_ && width == width_ && height == height_) return dc_;
        reset();
        if (!screen || !(dc_ = CreateCompatibleDC(screen))) return nullptr;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap_ || !(previous_ = SelectObject(dc_, bitmap_))) {
            reset();
            return nullptr;
        }
        width_ = width;
        height_ = height;
        return dc_;
    }
private:
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ previous_{};
    int width_{}, height_{};
};
} // namespace coop::present_assist::detail

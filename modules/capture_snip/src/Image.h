// Purpose: Owned BGRA surfaces and half-open physical rectangles
// Entry: Image
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <vector>
namespace coop::capture_snip {
using Pixel = std::uint32_t;
inline int width(RECT r) { return r.right - r.left; }
inline int height(RECT r) { return r.bottom - r.top; }
inline float f(int x) { return static_cast<float>(x); }
inline RECT clip(RECT a, RECT b) {
    RECT r{};
    IntersectRect(&r, &a, &b);
    return r;
}
inline RECT local(RECT a, RECT b) {
    OffsetRect(&a, -b.left, -b.top);
    return a;
}
struct Image {
    int w{}, h{};
    std::vector<Pixel> data;
    Image() = default;
    // Dimensions can precede CPU storage only for a leased direct GPU frame.
    static Image extent(int x, int y) {
        if (x <= 0 || y <= 0 || x > 65536 || y > 65536 || size_t(x) * y > 134217728)
            throw std::length_error("Invalid capture size");
        Image result;
        result.w = x;
        result.h = y;
        return result;
    }
    Image(int x, int y) : Image(extent(x, y)) { ensureStorage(); }
    bool hasPixels() const noexcept {
        return w > 0 && h > 0 && data.size() == size_t(w) * h;
    }
    void ensureStorage() {
        if (!hasPixels()) data.resize(size_t(w) * h);
    }
    RECT bounds() const { return {0, 0, w, h}; }
    Pixel *row(int y) { return data.data() + size_t(y) * w; }
    const Pixel *row(int y) const { return data.data() + size_t(y) * w; }
    Image crop(RECT r) const {
        if (!hasPixels()) throw std::logic_error("Unmaterialized capture");
        r = clip(r, bounds());
        Image out(width(r), height(r));
        for (int y = 0; y < out.h; ++y)
            std::copy_n(row(r.top + y) + r.left, out.w, out.row(y));
        return out;
    }
};
} // namespace coop::capture_snip

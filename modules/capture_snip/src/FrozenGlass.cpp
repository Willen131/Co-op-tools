// Purpose: Render the same frosted backdrop from raster or frozen GPU pixels
// Entry: blurPatch, frozenBlurPatch
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: local, bounded readback and blur scratch
// License: GPL-3.0
#include "Hud.h"
#include "Backend.h"
#include <array>
#include <cmath>
namespace coop::capture_snip {
namespace {
struct BlurGrid {
    int step, pad;
    explicit BlurGrid(float scale) : step(std::max(1, int(2 * scale))),
        pad(std::max(2, int(12 * scale)) / step + 1) {}
};
constexpr std::array<uint8_t, 256> makeGlassDimLut() noexcept {
    std::array<uint8_t, 256> lut{};
    for (int i = 0; i < 256; ++i) {
        const float v = static_cast<float>(i) * (1.f - 0.46f) + 17.f * 0.46f + 0.5f;
        lut[size_t(i)] = static_cast<uint8_t>(v < 0.f ? 0.f : (v > 255.f ? 255.f : v));
    }
    return lut;
}
constexpr auto kGlassDim = makeGlassDimLut();
inline Pixel dimPixel(Pixel p) noexcept {
    return 0xff000000u | (Pixel(kGlassDim[(p >> 16) & 255u]) << 16) |
           (Pixel(kGlassDim[(p >> 8) & 255u]) << 8) | Pixel(kGlassDim[p & 255u]);
}
std::vector<uint32_t> gaussianWeights16(int pad) {
    const double sigma = std::max(0.5, pad * 0.5);
    const double inv2Var = 0.5 / (sigma * sigma);
    std::vector<double> raw(size_t(pad) + 1);
    double total = 1.0;
    raw[0] = 1.0;
    for (int k = 1; k <= pad; ++k) {
        raw[size_t(k)] = std::exp(-double(k * k) * inv2Var);
        total += 2.0 * raw[size_t(k)];
    }
    std::vector<uint32_t> w(size_t(pad) + 1);
    int sum = 0;
    for (int k = 0; k <= pad; ++k) {
        w[size_t(k)] = static_cast<uint32_t>(std::lround(raw[size_t(k)] / total * 65536.0));
        sum += k == 0 ? int(w[0]) : 2 * int(w[size_t(k)]);
    }
    w[0] = static_cast<uint32_t>(int(w[0]) + (65536 - sum));
    return w;
}
}
// Sample only the visible neighborhood of the glass. The dimmer and preview are
// reconstructed in scratch memory so the overlay can never reach an exported pixel.
Image blurPatch(const Image &source, RECT selection, const Image *preview, RECT region, float scale) {
    if (!source.hasPixels() || IsRectEmpty(&region)) return {};
    const auto [step, pad] = BlurGrid(scale);
    const int w = (width(region) + step - 1) / step, h = (height(region) + step - 1) / step;
    if (w <= 0 || h <= 0) return {};
    const int selW = width(selection), selH = height(selection);
    const bool usePreview = preview && preview->hasPixels() && selW > 0 && selH > 0;
    const int sw = w + 2 * pad, sh = h + 2 * pad;
    const size_t swSz = static_cast<size_t>(sw);
    Image scratch(sw, sh);
    std::vector<int> sxMap(swSz);
    std::vector<int> uMap(usePreview ? swSz : size_t{0});
    std::vector<uint8_t> inSelX(swSz);
    for (int x = 0; x < sw; ++x) {
        const int sx = std::clamp<int>(region.left + (x - pad) * step, 0, source.w - 1);
        sxMap[size_t(x)] = sx;
        const bool inside = sx >= selection.left && sx < selection.right;
        inSelX[size_t(x)] = static_cast<uint8_t>(inside);
        if (usePreview && inside) {
            uMap[size_t(x)] = std::clamp<int>(int(int64_t(sx - selection.left) * preview->w / selW), 0, preview->w - 1);
        }
    }
    for (int y = 0; y < sh; ++y) {
        const int sy = std::clamp<int>(region.top + (y - pad) * step, 0, source.h - 1);
        const bool syInSel = sy >= selection.top && sy < selection.bottom;
        const Pixel *srcRow = source.row(sy);
        const Pixel *prevRow = (usePreview && syInSel)
            ? preview->row(std::clamp<int>(int(int64_t(sy - selection.top) * preview->h / selH), 0, preview->h - 1))
            : nullptr;
        Pixel *dstRow = scratch.row(y);
        for (int x = 0; x < sw; ++x) {
            Pixel pixel = srcRow[sxMap[size_t(x)]];
            if (!syInSel || !inSelX[size_t(x)]) pixel = dimPixel(pixel);
            else if (prevRow) {
                const Pixel p = prevRow[uMap[size_t(x)]];
                pixel = (p >> 24) == 255 ? p : blend(dimPixel(pixel), p, channel(p, 24) / 255.f);
            }
            dstRow[x] = pixel | 0xff000000u;
        }
    }
    const auto weights = gaussianWeights16(pad);
    const uint32_t w0 = weights[0];
    Image horiz(w, sh);
    for (int y = 0; y < sh; ++y) {
        const Pixel *srcRow = scratch.row(y) + pad;
        Pixel *dstRow = horiz.row(y);
        for (int x = 0; x < w; ++x) {
            const Pixel c = srcRow[x];
            uint32_t sb = (c & 255u) * w0, sg = ((c >> 8) & 255u) * w0, sr = ((c >> 16) & 255u) * w0;
            for (int k = 1; k <= pad; ++k) {
                const Pixel a = srcRow[x - k], b = srcRow[x + k];
                const uint32_t wk = weights[size_t(k)];
                sb += ((a & 255u) + (b & 255u)) * wk;
                sg += (((a >> 8) & 255u) + ((b >> 8) & 255u)) * wk;
                sr += (((a >> 16) & 255u) + ((b >> 16) & 255u)) * wk;
            }
            dstRow[x] = 0xff000000u | (((sr + 32768u) >> 16) << 16) | (((sg + 32768u) >> 16) << 8) | ((sb + 32768u) >> 16);
        }
    }
    Image out(w, h);
    for (int y = 0; y < h; ++y) {
        const Pixel *center = horiz.row(y + pad);
        Pixel *dstRow = out.row(y);
        for (int x = 0; x < w; ++x) {
            const Pixel c = center[x];
            uint32_t sb = (c & 255u) * w0, sg = ((c >> 8) & 255u) * w0, sr = ((c >> 16) & 255u) * w0;
            for (int k = 1; k <= pad; ++k) {
                const Pixel a = horiz.row(y + pad - k)[x], b = horiz.row(y + pad + k)[x];
                const uint32_t wk = weights[size_t(k)];
                sb += ((a & 255u) + (b & 255u)) * wk;
                sg += (((a >> 8) & 255u) + ((b >> 8) & 255u)) * wk;
                sr += (((a >> 16) & 255u) + ((b >> 16) & 255u)) * wk;
            }
            dstRow[x] = 0xff000000u | (((sr + 32768u) >> 16) << 16) | (((sg + 32768u) >> 16) << 8) | ((sb + 32768u) >> 16);
        }
    }
    return out;
}
Image frozenBlurPatch(FrozenFrame &frame, const Image &source, RECT selection, RECT region, float scale) {
    if (source.w <= 0 || source.h <= 0 || IsRectEmpty(&region)) return {};
    const BlurGrid grid(scale);
    // Include every texel sampled by the Gaussian kernel. Clamp both ends
    // separately so a hint beyond an edge still replicates its edge pixel.
    const LONG halo = grid.step * grid.pad;
    const RECT input{std::clamp<LONG>(region.left - halo, 0, source.w - 1),
                     std::clamp<LONG>(region.top - halo, 0, source.h - 1),
                     std::clamp<LONG>(region.right + halo - 1, 0, source.w - 1) + 1,
                     std::clamp<LONG>(region.bottom + halo - 1, 0, source.h - 1) + 1};
    Image pixels;
    if (!frame.readRegion(input, pixels)) return {};
    OffsetRect(&region, -input.left, -input.top);
    OffsetRect(&selection, -input.left, -input.top);
    return blurPatch(pixels, selection, nullptr, region, scale);
}
} // namespace coop::capture_snip

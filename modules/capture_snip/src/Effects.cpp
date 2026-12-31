// Purpose: Selection-local reconstruction, magnification and filters
// Entry: effect
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#include "Markup.h"
#include "MarkupInpaintPipeline.h"
#include "TextReplaceEngine.h"
#include "Refiner.h"
#include "SnipColor.h"
#include <array>
#include <cmath>
namespace coop::capture_snip {
namespace {
constexpr std::array<uint8_t, 256> makeChannelLut(float scale, float bias) noexcept {
    std::array<uint8_t, 256> lut{};
    for (int i = 0; i < 256; ++i) {
        const float v = static_cast<float>(i) * scale + bias + 0.5f;
        lut[size_t(i)] = static_cast<uint8_t>(v < 0.f ? 0.f : (v > 255.f ? 255.f : v));
    }
    return lut;
}
constexpr auto kSpotRgb = makeChannelLut(1.f - 0.60f, 0.f);
constexpr auto kSpotAlpha = makeChannelLut(1.f - 0.60f, 255.f * 0.60f);
constexpr auto kHighlightG = makeChannelLut(0.91f, 0.f);
constexpr auto kHighlightB = makeChannelLut(0.26f, 0.f);
inline Pixel packOpaque(uint32_t sumB, uint32_t sumG, uint32_t sumR, uint32_t half, uint64_t recip) noexcept {
    const uint32_t b = static_cast<uint32_t>((uint64_t(sumB + half) * recip) >> 32);
    const uint32_t g = static_cast<uint32_t>((uint64_t(sumG + half) * recip) >> 32);
    const uint32_t r = static_cast<uint32_t>((uint64_t(sumR + half) * recip) >> 32);
    return 0xff000000u | (r << 16) | (g << 8) | b;
}
void boxBlurH(const Pixel *srcBase, int srcStride, Pixel *dstBase, int w, int h, int rad) noexcept {
    const uint32_t win = static_cast<uint32_t>(2 * rad + 1);
    const uint32_t half = win >> 1;
    const uint64_t recip = ((1ULL << 32) + win - 1) / win;
    const uint32_t initMult = static_cast<uint32_t>(rad + 1);
    for (int y = 0; y < h; ++y) {
        const Pixel *src = srcBase + size_t(y) * size_t(srcStride);
        Pixel *dst = dstBase + size_t(y) * size_t(w);
        const Pixel p0 = src[0];
        uint32_t sumB = (p0 & 255u) * initMult;
        uint32_t sumG = ((p0 >> 8) & 255u) * initMult;
        uint32_t sumR = ((p0 >> 16) & 255u) * initMult;
        for (int i = 1; i <= rad; ++i) {
            const Pixel p = src[std::min(i, w - 1)];
            sumB += p & 255u;
            sumG += (p >> 8) & 255u;
            sumR += (p >> 16) & 255u;
        }
        auto step = [&](int x, Pixel outPx, Pixel inPx) noexcept {
            dst[x] = packOpaque(sumB, sumG, sumR, half, recip);
            sumB = sumB + (inPx & 255u) - (outPx & 255u);
            sumG = sumG + ((inPx >> 8) & 255u) - ((outPx >> 8) & 255u);
            sumR = sumR + ((inPx >> 16) & 255u) - ((outPx >> 16) & 255u);
        };
        if (w > 2 * rad + 1) {
            const Pixel leftEdge = src[0], rightEdge = src[w - 1];
            for (int x = 0; x < rad; ++x) step(x, leftEdge, src[x + rad + 1]);
            for (int x = rad, end = w - rad - 1; x < end; ++x) step(x, src[x - rad], src[x + rad + 1]);
            for (int x = w - rad - 1; x < w - 1; ++x) step(x, src[x - rad], rightEdge);
            dst[w - 1] = packOpaque(sumB, sumG, sumR, half, recip);
        } else {
            for (int x = 0; x < w; ++x) {
                dst[x] = packOpaque(sumB, sumG, sumR, half, recip);
                if (x + 1 < w) {
                    const Pixel outPx = src[std::max(0, x - rad)];
                    const Pixel inPx = src[std::min(w - 1, x + rad + 1)];
                    sumB = sumB + (inPx & 255u) - (outPx & 255u);
                    sumG = sumG + ((inPx >> 8) & 255u) - ((outPx >> 8) & 255u);
                    sumR = sumR + ((inPx >> 16) & 255u) - ((outPx >> 16) & 255u);
                }
            }
        }
    }
}
void boxBlurV(const Pixel *srcBase, Pixel *dstBase, int dstStride, int w, int h, int rad,
              std::vector<uint32_t> &colSum) noexcept {
    const uint32_t win = static_cast<uint32_t>(2 * rad + 1);
    const uint32_t half = win >> 1;
    const uint64_t recip = ((1ULL << 32) + win - 1) / win;
    const uint32_t initMult = static_cast<uint32_t>(rad + 1);
    const size_t wSz = static_cast<size_t>(w);
    for (int x = 0; x < w; ++x) {
        const Pixel p = srcBase[x];
        colSum[size_t(x) * 3] = (p & 255u) * initMult;
        colSum[size_t(x) * 3 + 1] = ((p >> 8) & 255u) * initMult;
        colSum[size_t(x) * 3 + 2] = ((p >> 16) & 255u) * initMult;
    }
    for (int i = 1; i <= rad; ++i) {
        const Pixel *ri = srcBase + size_t(std::min(i, h - 1)) * wSz;
        for (int x = 0; x < w; ++x) {
            const Pixel p = ri[x];
            colSum[size_t(x) * 3] += p & 255u;
            colSum[size_t(x) * 3 + 1] += (p >> 8) & 255u;
            colSum[size_t(x) * 3 + 2] += (p >> 16) & 255u;
        }
    }
    for (int y = 0; y < h; ++y) {
        Pixel *dst = dstBase + size_t(y) * size_t(dstStride);
        const bool advance = y + 1 < h;
        const Pixel *outRow = srcBase + size_t(std::max(0, y - rad)) * wSz;
        const Pixel *inRow = srcBase + size_t(std::min(h - 1, y + rad + 1)) * wSz;
        for (int x = 0; x < w; ++x) {
            uint32_t *cs = colSum.data() + size_t(x) * 3;
            dst[x] = packOpaque(cs[0], cs[1], cs[2], half, recip);
            if (advance) {
                const Pixel outPx = outRow[x], inPx = inRow[x];
                cs[0] = cs[0] + (inPx & 255u) - (outPx & 255u);
                cs[1] = cs[1] + ((inPx >> 8) & 255u) - ((outPx >> 8) & 255u);
                cs[2] = cs[2] + ((inPx >> 16) & 255u) - ((outPx >> 16) & 255u);
            }
        }
    }
}
void repair(Image &im, RECT r, const Mark &m, Refiner *refiner, RECT *caret) {
    const cv::Rect roi(r.left, r.top, width(r), height(r));
    if (roi.width == im.w && roi.height == im.h) {
        if (m.interactive)
            return;
        throw std::invalid_argument("No background outside selection");
    }
    cv::Mat canvas(im.h, im.w, CV_8UC4, im.data.data());
    if (m.tool == Tool::TextReplace) {
        TextReplaceRenderSpec spec;
        spec.sourceRect = roi;
        spec.originalText = m.originalText;
        spec.newText = m.text;
        spec.reflowRightTail = true;
        cv::Rect cursor;
        if (TextReplaceEngine::renderReplacement(canvas, spec, caret ? &cursor : nullptr).empty())
            throw std::runtime_error("No visible replacement");
        if (caret) *caret = {cursor.x, cursor.y, cursor.br().x, cursor.br().y};
        return;
    }
    const bool allowAi = refiner && !m.interactive && refiner->available();
    auto context = [&](bool ai) {
        int pad = computeInpaintContextPadding(roi.width, roi.height, m.weight, ai);
        return (roi + cv::Size(2 * pad, 2 * pad) - cv::Point(pad, pad)) & cv::Rect(0, 0, im.w, im.h);
    };
    cv::Mat bgr, mask, repaired;
    cv::Rect inner;
    auto extract = [&](cv::Rect bounds) {
        inner = roi - bounds.tl();
        convertSnipColor(canvas(bounds), bgr, cv::COLOR_BGRA2BGR);
        mask = cv::Mat::zeros(bounds.size(), CV_8UC1);
        mask(inner).setTo(255);
    };
    extract(context(false));
    const auto scene = analyzeInpaintBackground(bgr, mask);
    if (scene.sceneKind == InpaintSceneKind::CleanSolidOrGradient)
        renderCleanPlaneInpaint(bgr, mask, scene, repaired);
    else if (allowAi && scene.sceneKind == InpaintSceneKind::ComplexTexture) {
        extract(context(true));
        repaired = refiner->lookup(bgr, mask, m);
    }
    if (repaired.empty() && !renderFastPyramidTelea(bgr, mask, m.weight, m.interactive, repaired))
        throw std::runtime_error("Inpaint failed");
    convertSnipColor(repaired(inner), canvas(roi), cv::COLOR_BGR2BGRA);
}
void blur(Image &im, RECT r, int radius) {
    const int w = width(r), h = height(r);
    if (w <= 0 || h <= 0) return;
    radius = std::clamp(radius, 1, 1024);
    const double sigma = radius * 0.5;
    int wl = static_cast<int>(std::floor(std::sqrt(4.0 * sigma * sigma + 1.0)));
    if ((wl & 1) == 0) --wl;
    if (wl < 1) wl = 1;
    const int wu = wl + 2;
    const double mIdeal = (12.0 * sigma * sigma - 3.0 * wl * wl - 12.0 * wl - 9.0) / (-4.0 * wl - 4.0);
    const int m = std::clamp(static_cast<int>(std::lround(mIdeal)), 0, 3);
    std::array<int, 3> rads{};
    for (int i = 0; i < 3; ++i) rads[size_t(i)] = ((i < m ? wl : wu) - 1) / 2;
    if (rads[0] == 0 && rads[1] == 0 && rads[2] == 0) rads[2] = 1;
    Image tmp(w, h);
    std::vector<uint32_t> colSum(size_t(w) * 3);
    Pixel *roiBase = im.row(r.top) + r.left;
    for (int rad : rads) {
        if (rad <= 0) continue;
        boxBlurH(roiBase, im.w, tmp.data.data(), w, h, rad);
        boxBlurV(tmp.data.data(), roiBase, im.w, w, h, rad, colSum);
    }
}
} // namespace
void clearTextCache() noexcept {
    TextReplaceEngine::clearPatchCache();
}
Pixel effect(Image &im, const Mark &m, Refiner *refiner, RECT *caret) {
    RECT r = clip(m.box(), im.bounds());
    if (IsRectEmpty(&r))
        return m.ink;
    if (m.tool == Tool::TextReplace || m.tool == Tool::Inpaint)
        repair(im, r, m, refiner, caret);
    if (m.tool == Tool::Blur)
        blur(im, r, m.weight * 2 + 2);
    if (m.tool == Tool::Mosaic) {
        const int step = std::max(1, m.weight * 3 + 3);
        for (int y = r.top; y < r.bottom; y += step) {
            const int bh = std::min<int>(step, r.bottom - y);
            for (int x = r.left; x < r.right; x += step) {
                const int bw = std::min<int>(step, r.right - x);
                uint32_t sumB = 0, sumG = 0, sumR = 0;
                for (int j = 0; j < bh; ++j) {
                    const Pixel *row = im.row(y + j) + x;
                    for (int i = 0; i < bw; ++i) {
                        const Pixel p = row[i];
                        sumB += p & 255u;
                        sumG += (p >> 8) & 255u;
                        sumR += (p >> 16) & 255u;
                    }
                }
                const uint32_t area = static_cast<uint32_t>(bw * bh);
                const uint32_t denom = area * 2u;
                const Pixel px = 0xff000000u | (((sumR * 2u + area) / denom) << 16) |
                                 (((sumG * 2u + area) / denom) << 8) | ((sumB * 2u + area) / denom);
                for (int j = 0; j < bh; ++j)
                    std::fill_n(im.row(y + j) + x, bw, px);
            }
        }
    }
    if (m.tool == Tool::Spotlight) {
        auto dimBand = [&](int y0, int y1, int x0, int x1) noexcept {
            for (int y = y0; y < y1; ++y) {
                Pixel *row = im.row(y);
                for (int x = x0; x < x1; ++x) {
                    const Pixel p = row[x];
                    row[x] = (Pixel(kSpotAlpha[(p >> 24) & 255u]) << 24) |
                             (Pixel(kSpotRgb[(p >> 16) & 255u]) << 16) |
                             (Pixel(kSpotRgb[(p >> 8) & 255u]) << 8) | Pixel(kSpotRgb[p & 255u]);
                }
            }
        };
        dimBand(0, r.top, 0, im.w);
        dimBand(r.top, r.bottom, 0, r.left);
        dimBand(r.top, r.bottom, r.right, im.w);
        dimBand(r.bottom, im.h, 0, im.w);
    }
    if (m.tool == Tool::Magnifier) {
        const int mw = width(r), mh = height(r);
        const int x0 = mw / 4, y0 = mh / 4;
        const RECT sub{r.left + x0, r.top + y0, r.left + (mw - 1 + mw / 2) / 2 + 1,
                       r.top + (mh - 1 + mh / 2) / 2 + 1};
        const Image src = im.crop(sub);
        const float invW = 1.f / f(mw), invH = 1.f / f(mh);
        for (int y = 0; y < mh; ++y) {
            const float v = (f(y) + 0.5f) * invH - 0.5f;
            const float vv = v * v;
            if (vv > 0.25f) continue;
            const Pixel *srcRow = src.row((y + mh / 2) / 2 - y0);
            Pixel *dstRow = im.row(r.top + y) + r.left;
            for (int x = 0; x < mw; ++x) {
                const float u = (f(x) + 0.5f) * invW - 0.5f;
                if (u * u + vv <= 0.25f)
                    dstRow[x] = srcRow[(x + mw / 2) / 2 - x0];
            }
        }
    }
    if (m.tool == Tool::Highlight) {
        for (int y = r.top; y < r.bottom; ++y) {
            Pixel *row = im.row(y);
            for (int x = r.left; x < r.right; ++x) {
                const Pixel p = row[x];
                row[x] = 0xff000000u | (p & 0x00ff0000u) |
                         (Pixel(kHighlightG[(p >> 8) & 255u]) << 8) | Pixel(kHighlightB[p & 255u]);
            }
        }
    }
    return m.ink;
}
} // namespace coop::capture_snip

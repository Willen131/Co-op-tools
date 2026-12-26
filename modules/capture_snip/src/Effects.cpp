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
namespace coop::capture_snip {
namespace {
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
    Image src = im.crop(r), tmp(src.w, src.h);
    std::vector<float> kernel;
    float total = 0;
    for (int i = -radius; i <= radius; ++i) {
        float a = std::exp(-2.f * f(i * i) / f(radius * radius));
        kernel.push_back(a);
        total += a;
    }
    for (float &k : kernel)
        k /= total;
    for (int pass = 0; pass < 2; ++pass) {
        for (int y = 0; y < src.h; ++y)
            for (int x = 0; x < src.w; ++x) {
                float sum[3]{};
                for (int i = -radius; i <= radius; ++i) {
                    int u = pass ? x : std::clamp(x + i, 0, src.w - 1);
                    int v = pass ? std::clamp(y + i, 0, src.h - 1) : y;
                    Pixel px = src.row(v)[u];
                    for (int k = 0; k < 3; ++k)
                        sum[k] += kernel[i + radius] * channel(px, 8 * k);
                }
                tmp.row(y)[x] = rgb(sum[2], sum[1], sum[0]);
            }
        std::swap(src, tmp);
    }
    for (int y = 0; y < src.h; ++y)
        std::copy_n(src.row(y), src.w, im.row(y + r.top) + r.left);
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
        int step = m.weight * 3 + 3;
        for (int y = r.top; y < r.bottom; y += step)
            for (int x = r.left; x < r.right; x += step) {
                int w = std::min<int>(step, r.right - x), h = std::min<int>(step, r.bottom - y);
                int sum[3]{};
                for (int j = 0; j < h; ++j)
                    for (int i = 0; i < w; ++i)
                        for (int k = 0; k < 3; ++k)
                            sum[k] += int(channel(im.row(y + j)[x + i], 8 * k));
                auto avg = [&](int k) { return f(sum[k]) / f(w * h); };
                auto px = rgb(avg(2), avg(1), avg(0));
                for (int j = 0; j < h; ++j)
                    std::fill_n(im.row(y + j) + x, w, px);
            }
    }
    if (m.tool == Tool::Spotlight) {
        for (int y = 0; y < im.h; ++y)
            for (int x = 0; x < im.w; ++x)
                if (!PtInRect(&r, {x, y}))
                    im.row(y)[x] = blend(im.row(y)[x], 0xff000000, 0.60f);
    }
    if (m.tool == Tool::Magnifier) {
        Image src = im.crop(r);
        for (int y = 0; y < src.h; ++y)
            for (int x = 0; x < src.w; ++x) {
                float u = (f(x) + 0.5f) / f(src.w) - 0.5f, v = (f(y) + 0.5f) / f(src.h) - 0.5f;
                if (u * u + v * v <= 0.25f)
                    im.row(r.top + y)[r.left + x] = src.row((y + src.h / 2) / 2)[(x + src.w / 2) / 2];
            }
    }
    if (m.tool == Tool::Highlight) {
        for (int y = r.top; y < r.bottom; ++y)
            for (int x = r.left; x < r.right; ++x) {
                auto &px = im.row(y)[x];
                px = rgb(channel(px, 16), channel(px, 8) * 0.91f, channel(px, 0) * 0.26f);
            }
    }
    return m.ink;
}
} // namespace coop::capture_snip

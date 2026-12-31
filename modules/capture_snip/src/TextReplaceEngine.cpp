// Purpose: DirectWrite glyph probing, style estimation and in-place text rendering
// Entry: TextReplaceEngine::renderReplacement
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#include "TextBackground.h"
#include "SnipColor.h"
#include <algorithm>
#include <numeric>
#include <unordered_map>
#include <cmath>
#include <deque>
#include "MarkupInpaintPipeline.h"
#include <list>
#include <mutex>
#include <optional>
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
namespace coop::capture_snip {
namespace {
cv::Mat ensureBgr3Mat(const cv::Mat& src) {
    // Style fitting and replacement below read and write byte channels.
    if (src.empty() || src.dims != 2 || src.depth() != CV_8U) return {};
    if (src.channels() == 3) return src;
    cv::Mat out;
    if (src.channels() == 4) {
        convertSnipColor(src, out, cv::COLOR_BGRA2BGR);
    } else if (src.channels() == 1) {
        convertSnipColor(src, out, cv::COLOR_GRAY2BGR);
    }
    return out;
}
bool containsCjkCodepoint(const std::wstring& s) noexcept {
    for (wchar_t ch : s) {
        if ((ch >= 0x4E00 && ch <= 0x9FFF) ||
            (ch >= 0x3400 && ch <= 0x4DBF) ||
            (ch >= 0x3000 && ch <= 0x303F) ||
            (ch >= 0xFF00 && ch <= 0xFFEF)) {
            return true;
        }
    }
    return false;
}
bool containsAsciiAscenderOrDigit(const std::wstring& s) noexcept {
    for (wchar_t ch : s) {
        if ((ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9') ||
            ch == L'b' || ch == L'd' || ch == L'f' || ch == L'h' ||
            ch == L'k' || ch == L'l' || ch == L't') {
            return true;
        }
    }
    return false;
}
uint64_t computeRoiContentHash(const cv::Mat& bgr, const cv::Rect& roi, int bgMode, bool textured) noexcept {
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](uint64_t v) noexcept {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(static_cast<uint64_t>(bgr.cols));
    mix(static_cast<uint64_t>(bgr.rows));
    mix(static_cast<uint64_t>(roi.x));
    mix(static_cast<uint64_t>(roi.y));
    mix(static_cast<uint64_t>(roi.width));
    mix(static_cast<uint64_t>(roi.height));
    mix(static_cast<uint64_t>(bgMode));
    mix(textured ? 1ULL : 0ULL);
    const cv::Rect safe = (roi + cv::Size(160,160) - cv::Point(80,80)) & cv::Rect(0, 0, bgr.cols, bgr.rows);
    if (safe.width > 0 && safe.height > 0) {
        for (int y = safe.y; y < safe.y + safe.height; ++y) {
            for (int x = safe.x; x < safe.x + safe.width; ++x) {
                const auto& p = bgr.at<cv::Vec3b>(y, x);
                mix(static_cast<uint64_t>(p[0]) | (static_cast<uint64_t>(p[1]) << 8) | (static_cast<uint64_t>(p[2]) << 16));
            }
        }
    }
    return h;
}
struct CachedErasedPatch {
    uint64_t key = 0;
    cv::Rect roi;
    cv::Mat cleanPatchBgr;
    int rightProtectedMinX = INT_MAX;
};
std::mutex g_patchCacheMutex;
// Access under g_patchCacheMutex. Closing an unused overlay must not allocate a list.
auto& patchCache() {
    static std::optional<std::list<CachedErasedPatch>> cache;
    return cache;
}
constexpr size_t kMaxCachedPatches = 12;
bool lookupErasedPatchCache(uint64_t key, cv::Rect& outRoi, cv::Mat& outPatch, int* outRightProtectedMinX = nullptr) {
    std::lock_guard<std::mutex> lock(g_patchCacheMutex);
    auto& cache = patchCache();
    if (!cache) return false;
    auto& patches = *cache;
    for (auto it = patches.begin(); it != patches.end(); ++it) {
        const auto& entry = *it;
        if (entry.key == key && !entry.cleanPatchBgr.empty()) {
            outRoi = entry.roi;
            outPatch = entry.cleanPatchBgr;
            patches.splice(patches.begin(), patches, it);
            if (outRightProtectedMinX) *outRightProtectedMinX = entry.rightProtectedMinX;
            return true;
        }
    }
    return false;
}
void storeErasedPatchCache(uint64_t key, const cv::Rect& roi, const cv::Mat& patch, int rightProtectedMinX = INT_MAX) {
    if (patch.empty()) return;
    std::lock_guard<std::mutex> lock(g_patchCacheMutex);
    auto& cache = patchCache();
    auto& patches = cache ? *cache : cache.emplace();
    for (auto it = patches.begin(); it != patches.end(); ++it) {
        if (it->key == key) {
            patches.erase(it);
            break;
        }
    }
    constexpr size_t limit = 16 * 1024 * 1024;
    size_t bytes = patch.total() * patch.elemSize();
    if (bytes > limit) return;
    for (auto& entry : patches) bytes += entry.cleanPatchBgr.total() * entry.cleanPatchBgr.elemSize();
    while (bytes > limit) {
        const auto& last = patches.back().cleanPatchBgr;
        bytes -= last.total() * last.elemSize();
        patches.pop_back();
    }
    patches.push_front(CachedErasedPatch{key, roi, patch.clone(), rightProtectedMinX});
    while (patches.size() > kMaxCachedPatches) {
        patches.pop_back();
    }
}
const wchar_t* resolveFontFamilyName(TextReplaceFontClass fc) noexcept {
    switch (fc) {
        case TextReplaceFontClass::Monospace: return L"Cascadia Mono";
        case TextReplaceFontClass::Serif:     return L"SimSun";
        case TextReplaceFontClass::UiSans:
        default:                              return L"Microsoft YaHei UI";
    }
}
const wchar_t* resolveFallbackFontFamilyName(TextReplaceFontClass fc) noexcept {
    switch (fc) {
        case TextReplaceFontClass::Monospace: return L"Consolas";
        case TextReplaceFontClass::Serif:     return L"Georgia";
        case TextReplaceFontClass::UiSans:
        default:                              return L"Segoe UI";
    }
}
DWRITE_FONT_WEIGHT toDWriteWeight(int weight) noexcept {
    if (weight >= 650) return DWRITE_FONT_WEIGHT_BOLD;
    if (weight >= 550) return DWRITE_FONT_WEIGHT_SEMI_BOLD;
    if (weight >= 460) return DWRITE_FONT_WEIGHT_MEDIUM;
    return DWRITE_FONT_WEIGHT_REGULAR;
}
struct ThreadTextFactories {
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IWICImagingFactory> wic;
    bool initialized = false;
    bool ensure() noexcept {
        if (initialized) return (dwrite && d2d && wic);
        initialized = true;
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()));
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf());
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(wic.GetAddressOf()));
        return (dwrite && d2d && wic);
    }
};
ThreadTextFactories& localFactories() noexcept {
    static thread_local ThreadTextFactories factories;
    return factories;
}
ThreadTextFactories& threadFactories() noexcept {
    auto& factories = localFactories();
    factories.ensure();
    return factories;
}
ComPtr<IDWriteRenderingParams> createPerceptualRenderingParams(IDWriteFactory* dwrite,
                                                               int fontWeight,
                                                               bool darkBackground) {
    ComPtr<IDWriteRenderingParams> params;
    if (!dwrite) return params;
    float gamma = darkBackground ? 1.55f : 1.80f;
    float enhancedContrast = darkBackground ? 0.35f : 0.50f;
    if (fontWeight >= 550 && fontWeight < 650) {
        enhancedContrast = darkBackground ? 0.85f : 1.00f;
        gamma = darkBackground ? 1.35f : 1.60f;
    } else if (fontWeight >= 460 && fontWeight < 550) {
        enhancedContrast = darkBackground ? 0.60f : 0.75f;
        gamma = darkBackground ? 1.45f : 1.70f;
    }
    dwrite->CreateCustomRenderingParams(
        gamma,
        enhancedContrast,
        0.0f, // Grayscale 亚像素平滑（无彩边干扰）
        DWRITE_PIXEL_GEOMETRY_FLAT,
        DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,
        params.GetAddressOf());
    return params;
}
ComPtr<IDWriteTextLayout> buildTextLayout(IDWriteFactory* dwrite,
                                          const std::wstring& text,
                                          TextReplaceFontClass fontClass,
                                          float fontSizePx,
                                          int fontWeight,
                                          float* outBaseline = nullptr,
                                          float* outAdvanceW = nullptr,
                                          float* outLayoutH = nullptr) {
    ComPtr<IDWriteTextLayout> layout;
    if (!dwrite) return layout;
    ComPtr<IDWriteTextFormat> fmt;
    const bool cjk = containsCjkCodepoint(text);
    const wchar_t* fam = cjk ? resolveFontFamilyName(fontClass) : resolveFallbackFontFamilyName(fontClass);
    if (FAILED(dwrite->CreateTextFormat(
            fam, nullptr, toDWriteWeight(fontWeight),
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            fontSizePx, L"zh-CN", fmt.GetAddressOf())) || !fmt) {
        dwrite->CreateTextFormat(
            cjk ? resolveFallbackFontFamilyName(fontClass) : resolveFontFamilyName(fontClass), nullptr, toDWriteWeight(fontWeight),
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            fontSizePx, L"zh-CN", fmt.GetAddressOf());
    }
    if (!fmt) return layout;
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    const std::wstring sample = text.empty() ? L" " : text;
    if (FAILED(dwrite->CreateTextLayout(
            sample.c_str(), static_cast<UINT32>(sample.size()),
            fmt.Get(), 4096.0f, 512.0f, layout.GetAddressOf())) || !layout) {
        return {};
    }
    if (outAdvanceW || outLayoutH) {
        DWRITE_TEXT_METRICS tm{};
        if (SUCCEEDED(layout->GetMetrics(&tm))) {
            if (outAdvanceW) *outAdvanceW = text.empty() ? 2.0f : (std::max)(2.0f, tm.widthIncludingTrailingWhitespace);
            if (outLayoutH) *outLayoutH = (std::max)(fontSizePx, tm.height);
        }
    }
    if (outBaseline) {
        DWRITE_LINE_METRICS lm{};
        UINT32 lineCnt = 0;
        if (SUCCEEDED(layout->GetLineMetrics(&lm, 1, &lineCnt)) && lineCnt >= 1 && lm.baseline > 0.5f) {
            *outBaseline = lm.baseline;
        } else {
            *outBaseline = fontSizePx * 0.82f;
        }
    }
    return layout;
}
struct RenderedGlyphProbe {
    bool valid = false;
    float inkLeft = 0.0f;
    float inkRight = 0.0f;
    float inkTop = 0.0f;
    float inkBottom = 0.0f;
    float inkWidth = 0.0f;
    float inkHeight = 0.0f;
    float inkCenterY = 0.0f;
    float baseline = 0.0f;
    float advanceW = 0.0f;
    float layoutH = 0.0f;
    cv::Mat signature;
    float alphaMass = 0.0f; // sum(alpha / 255.0)
};
struct ProbeCacheEntry {
    uint64_t key = 0;
    RenderedGlyphProbe value;
};
std::mutex g_probeCacheMutex;
auto& probeCache() {
    static std::optional<std::deque<ProbeCacheEntry>> cache;
    return cache;
}
constexpr size_t kMaxProbeCache = 48;
uint64_t hashProbeKey(const std::wstring& text, TextReplaceFontClass fc, float fontSizePx, int fontWeight, bool darkBg) noexcept {
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](uint64_t v) noexcept { h ^= v; h *= 1099511628211ULL; };
    mix(static_cast<uint64_t>(fc));
    mix(static_cast<uint64_t>(std::lround(fontSizePx * 4.0f)));
    mix(static_cast<uint64_t>(fontWeight));
    mix(darkBg ? 1ULL : 0ULL);
    for (wchar_t ch : text) mix(static_cast<uint64_t>(ch));
    return h;
}
RenderedGlyphProbe measureRenderedGlyphInk(const std::wstring& text,
                                           TextReplaceFontClass fontClass,
                                           float fontSizePx,
                                           int fontWeight,
                                           bool darkBackground) {
    RenderedGlyphProbe probe{};
    if (text.empty() || fontSizePx < 6.0f) return probe;
    const uint64_t key = hashProbeKey(text, fontClass, fontSizePx, fontWeight, darkBackground);
    {
        std::lock_guard<std::mutex> lock(g_probeCacheMutex);
        if (const auto& cache = probeCache()) {
            for (const auto& entry : *cache)
                if (entry.key == key) return entry.value;
        }
    }
    auto& fac = threadFactories();
    if (!fac.dwrite || !fac.d2d || !fac.wic) return probe;
    float base = fontSizePx * 0.82f;
    float advW = fontSizePx;
    float layH = fontSizePx * 1.25f;
    auto layout = buildTextLayout(fac.dwrite.Get(), text, fontClass, fontSizePx, fontWeight, &base, &advW, &layH);
    if (!layout) return probe;
    probe.baseline = base;
    probe.advanceW = advW;
    probe.layoutH = layH;
    const int pad = 4;
    const int bmpW = std::clamp(static_cast<int>(std::ceil(advW)) + pad * 2, 8, 1200);
    const int bmpH = std::clamp(static_cast<int>(std::ceil(layH)) + pad * 2, 8, 256);
    ComPtr<IWICBitmap> bmp;
    if (FAILED(fac.wic->CreateBitmap(static_cast<UINT>(bmpW), static_cast<UINT>(bmpH),
                                     GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand,
                                     bmp.GetAddressOf())) || !bmp) {
        return probe;
    }
    const D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    ComPtr<ID2D1RenderTarget> rt;
    if (FAILED(fac.d2d->CreateWicBitmapRenderTarget(bmp.Get(), rtProps, rt.GetAddressOf())) || !rt) {
        return probe;
    }
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    if (auto rp = createPerceptualRenderingParams(fac.dwrite.Get(), fontWeight, darkBackground)) {
        rt->SetTextRenderingParams(rp.Get());
    }
    ComPtr<ID2D1SolidColorBrush> whiteBrush;
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), whiteBrush.GetAddressOf());
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    if (whiteBrush) {
        rt->DrawTextLayout(D2D1::Point2F(static_cast<float>(pad), static_cast<float>(pad)),
                           layout.Get(), whiteBrush.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
    }
    if (FAILED(rt->EndDraw())) return probe;
    WICRect rc{0, 0, bmpW, bmpH};
    ComPtr<IWICBitmapLock> lock;
    if (FAILED(bmp->Lock(&rc, WICBitmapLockRead, lock.GetAddressOf())) || !lock) return probe;
    UINT stride = 0, bufSize = 0;
    BYTE* ptr = nullptr;
    if (FAILED(lock->GetStride(&stride)) || FAILED(lock->GetDataPointer(&bufSize, &ptr)) || !ptr) return probe;
    int minX = bmpW, maxX = -1, minY = bmpH, maxY = -1;
    double alphaSum = 0.0;
    for (int y = 0; y < bmpH; ++y) {
        const auto* row = reinterpret_cast<const cv::Vec4b*>(ptr + static_cast<size_t>(y) * stride);
        for (int x = 0; x < bmpW; ++x) {
            const uint8_t a = row[x][3];
            if (a > 0) {
                alphaSum += static_cast<double>(a) / 255.0;
            }
            if (a >= 96) {
                if (x < minX) minX = x;
                if (x > maxX) maxX = x;
                if (y < minY) minY = y;
                if (y > maxY) maxY = y;
            }
        }
    }
    if (maxX >= minX && maxY >= minY) {
        cv::Mat alpha;
        cv::extractChannel(cv::Mat(bmpH, bmpW, CV_8UC4, ptr, stride), alpha, 3);
        cv::resize(alpha(cv::Rect(minX, minY, maxX-minX+1, maxY-minY+1)), probe.signature, {80, 24}, 0, 0, cv::INTER_AREA);
        probe.valid = true;
        probe.inkLeft = static_cast<float>(minX - pad);
        probe.inkRight = static_cast<float>(maxX - pad + 1);
        probe.inkTop = static_cast<float>(minY - pad);
        probe.inkBottom = static_cast<float>(maxY - pad + 1);
        probe.inkWidth = (std::max)(1.0f, probe.inkRight - probe.inkLeft);
        probe.inkHeight = (std::max)(1.0f, probe.inkBottom - probe.inkTop);
        probe.inkCenterY = (probe.inkTop + probe.inkBottom) * 0.5f;
        probe.alphaMass = static_cast<float>(alphaSum);
    }
    {
        std::lock_guard<std::mutex> lockGuard(g_probeCacheMutex);
        auto& cache = probeCache();
        auto& probes = cache ? *cache : cache.emplace();
        probes.push_front(ProbeCacheEntry{key, probe});
        while (probes.size() > kMaxProbeCache) probes.pop_back();
    }
    return probe;
}
struct ResolvedTextPlacement {
    float drawTextX = 0.0f;
    float drawTextY = 0.0f;
    float measuredTextW = 0.0f;
    float measuredTextH = 0.0f;
    float dwriteBaseline = 0.0f;
    ComPtr<IDWriteTextLayout> newLayout;
};
ResolvedTextPlacement resolveTextPlacement(const ExtractedTextStyle& extracted,
                                           const cv::Rect& origRoi,
                                           const std::wstring& wOrig,
                                           const std::wstring& wNew,
                                           TextReplaceFontClass fontClass,
                                           float fontSizePx,
                                           int fontWeight,
                                           float offsetX,
                                           float offsetY) {
    ResolvedTextPlacement res{};
    auto& fac = threadFactories();
    res.measuredTextW = static_cast<float>(origRoi.width);
    res.measuredTextH = static_cast<float>(origRoi.height);
    res.dwriteBaseline = fontSizePx * 0.82f;
    if (fac.dwrite) {
        res.newLayout = buildTextLayout(
            fac.dwrite.Get(), wNew, fontClass, fontSizePx, fontWeight,
            &res.dwriteBaseline, &res.measuredTextW, &res.measuredTextH);
    }
    const std::wstring alignSample = !wOrig.empty() ? wOrig : (!wNew.empty() ? wNew : L"中");
    const RenderedGlyphProbe alignProbe = measureRenderedGlyphInk(
        alignSample, fontClass, fontSizePx, fontWeight, extracted.darkBackground);
    const float origInkLeft = (extracted.inkRightX > extracted.inkLeftX)
        ? extracted.inkLeftX
        : static_cast<float>(origRoi.x);
    const float origInkCenterY = (extracted.inkBottomY > extracted.inkTopY)
        ? (extracted.inkTopY + extracted.inkBottomY) * 0.5f
        : (static_cast<float>(origRoi.y) + static_cast<float>(origRoi.height) * 0.5f);
    if (alignProbe.valid) {
        const auto replacement = measureRenderedGlyphInk(wNew, fontClass, fontSizePx, fontWeight, extracted.darkBackground);
        res.drawTextX = origInkLeft - (replacement.valid ? replacement.inkLeft : alignProbe.inkLeft) + offsetX;
        const bool origHasCjk = containsCjkCodepoint(alignSample);
        const bool origHasAsc = containsAsciiAscenderOrDigit(alignSample);
        if (origHasCjk || origHasAsc) {
            res.drawTextY = (origInkCenterY - alignProbe.inkCenterY) + offsetY;
        } else {
            res.drawTextY = (extracted.baselineY - alignProbe.baseline) + offsetY;
        }
    } else {
        res.drawTextX = origInkLeft + offsetX;
        res.drawTextY = (extracted.baselineY - res.dwriteBaseline) + offsetY;
    }
    return res;
}
}
ExtractedTextStyle TextReplaceEngine::extractStyle(const cv::Mat& canvas,
                                                   const cv::Rect& sourceRect,
                                                   const std::vector<cv::Rect>& charBoxes,
                                                   const std::wstring& originalText) {
    ExtractedTextStyle st{};
    if (canvas.empty() || canvas.dims != 2 || canvas.depth() != CV_8U ||
        sourceRect.width <= 0 || sourceRect.height <= 0) return st;
    const cv::Rect canvasRc(0, 0, canvas.cols, canvas.rows);
    const cv::Rect fullRoi = sourceRect & canvasRc;
    if (fullRoi.width <= 0 || fullRoi.height <= 0) return st;
    if (canvas.channels() != 3) {
        const cv::Rect subRect = cv::Rect(
            fullRoi.x - 80, fullRoi.y - 80, fullRoi.width + 160, fullRoi.height + 160) & canvasRc;
        const cv::Mat subBgr = ensureBgr3Mat(canvas(subRect));
        if (subBgr.empty()) return st;
        const cv::Point ofs = subRect.tl();
        std::vector<cv::Rect> localBoxes;
        localBoxes.reserve(charBoxes.size());
        for (const auto& b : charBoxes) localBoxes.push_back(b - ofs);
        st = extractStyle(subBgr, fullRoi - ofs, localBoxes, originalText);
        const float fx = static_cast<float>(ofs.x), fy = static_cast<float>(ofs.y);
        st.bgPlane.originX += fx;
        st.bgPlane.originY += fy;
        st.inkLeftX += fx;
        st.inkRightX += fx;
        st.inkTopY += fy;
        st.inkBottomY += fy;
        st.baselineY += fy;
        return st;
    }
    const cv::Mat& bgr = canvas;
    const cv::Rect roi = fullRoi;
    st.bgPlane = fitRobustLinearBgPlane(bgr, roi);
    const cv::Vec3b centerBg = st.bgPlane.evalAt(st.bgPlane.originX, st.bgPlane.originY);
    const float bgLum = (0.114f * centerBg[0] + 0.587f * centerBg[1] + 0.299f * centerBg[2]) / 255.0f;
    st.darkBackground = (bgLum < 0.42f);
    st.complexBackground = (st.bgPlane.complexity > 11.5f);
    cv::Mat diffMap(roi.height, roi.width, CV_8UC1, cv::Scalar(0));
    struct FgCandidate {
        int diff;
        cv::Vec3b bgr;
    };
    std::vector<FgCandidate> fgCands;
    fgCands.reserve(static_cast<size_t>(roi.width * roi.height / 3));
    int maxDiff = 0;
    for (int r = 0; r < roi.height; ++r) {
        const auto* row = bgr.ptr<cv::Vec3b>(roi.y + r) + roi.x;
        uint8_t* dRow = diffMap.ptr<uint8_t>(r);
        for (int c = 0; c < roi.width; ++c) {
            const cv::Vec3b bg = st.bgPlane.evalAt(static_cast<float>(roi.x + c), static_cast<float>(roi.y + r));
            const int d = (std::max)({
                std::abs(static_cast<int>(row[c][0]) - static_cast<int>(bg[0])),
                std::abs(static_cast<int>(row[c][1]) - static_cast<int>(bg[1])),
                std::abs(static_cast<int>(row[c][2]) - static_cast<int>(bg[2]))
            });
            dRow[c] = static_cast<uint8_t>((std::min)(255, d));
            if (d > maxDiff) maxDiff = d;
            if (d >= 24) {
                fgCands.push_back({d, row[c]});
            }
        }
    }
    int coreDiffRef = (std::max)(32, maxDiff);
    if (!fgCands.empty()) {
        const int coreCut = (std::max)(24, (maxDiff * (st.darkBackground ? 56 : 60)) / 100);
        std::vector<uint8_t> tb, tg, tr;
        std::vector<int> coreDiffs;
        tb.reserve(fgCands.size());
        tg.reserve(fgCands.size());
        tr.reserve(fgCands.size());
        coreDiffs.reserve(fgCands.size());
        for (const auto& fc : fgCands) {
            if (fc.diff >= coreCut) {
                tb.push_back(fc.bgr[0]);
                tg.push_back(fc.bgr[1]);
                tr.push_back(fc.bgr[2]);
                coreDiffs.push_back(fc.diff);
            }
        }
        if (tb.size() < 4) {
            std::sort(fgCands.begin(), fgCands.end(), [](const FgCandidate& a, const FgCandidate& b) {
                return a.diff > b.diff;
            });
            tb.clear(); tg.clear(); tr.clear(); coreDiffs.clear();
            const size_t topN = std::min(fgCands.size(), std::max<size_t>(4, fgCands.size() / 3 + 1));
            for (size_t i = 0; i < topN; ++i) {
                tb.push_back(fgCands[i].bgr[0]);
                tg.push_back(fgCands[i].bgr[1]);
                tr.push_back(fgCands[i].bgr[2]);
                coreDiffs.push_back(fgCands[i].diff);
            }
        }
        const size_t m = tb.size() / 2;
        std::nth_element(tb.begin(), tb.begin() + static_cast<ptrdiff_t>(m), tb.end());
        std::nth_element(tg.begin(), tg.begin() + static_cast<ptrdiff_t>(m), tg.end());
        std::nth_element(tr.begin(), tr.begin() + static_cast<ptrdiff_t>(m), tr.end());
        std::nth_element(coreDiffs.begin(), coreDiffs.begin() + static_cast<ptrdiff_t>(m), coreDiffs.end());
        st.textBgr = cv::Vec3b(tb[m], tg[m], tr[m]);
        coreDiffRef = (std::max)(28, coreDiffs[m]);
    } else {
        st.textBgr = st.darkBackground ? cv::Vec3b(214, 218, 224) : cv::Vec3b(30, 41, 59);
    }
    const uint8_t fgThresh = static_cast<uint8_t>(std::clamp(maxDiff * 40 / 100, 22, 92));
    cv::Mat fgMask;
    cv::threshold(diffMap, fgMask, fgThresh, 255, cv::THRESH_BINARY);
    const NeighborGlyphGuardResult styleGuard = buildNeighborGlyphGuard(bgr, roi, st.bgPlane);
    if (styleGuard.hasProtected) {
        const cv::Mat guardInRoi = styleGuard.cropTo(roi);
        cv::Mat cleanedFg = fgMask.clone();
        cleanedFg.setTo(0, guardInRoi);
        if (cv::countNonZero(cleanedFg) >= 4) {
            fgMask = std::move(cleanedFg);
            diffMap.setTo(0, guardInRoi);
        }
    }
    int inkTop = 0;
    int inkBot = roi.height - 1;
    std::vector<int> rowCounts(static_cast<size_t>(roi.height), 0);
    int maxRowCount = 0;
    for (int r = 0; r < roi.height; ++r) {
        const int cnt = cv::countNonZero(fgMask.row(r));
        rowCounts[static_cast<size_t>(r)] = cnt;
        if (cnt > maxRowCount) maxRowCount = cnt;
    }
    if (maxRowCount > 0) {
        const int minRowPixels = (std::max)(1, maxRowCount / 14);
        while (inkTop < roi.height - 1 && rowCounts[static_cast<size_t>(inkTop)] < minRowPixels) ++inkTop;
        while (inkBot > inkTop && rowCounts[static_cast<size_t>(inkBot)] < minRowPixels) --inkBot;
    }
    int inkLeft = 0;
    int inkRight = roi.width - 1;
    std::vector<int> colCounts(static_cast<size_t>(roi.width), 0);
    int maxColCount = 0;
    for (int c = 0; c < roi.width; ++c) {
        const int cnt = cv::countNonZero(fgMask.col(c));
        colCounts[static_cast<size_t>(c)] = cnt;
        if (cnt > maxColCount) maxColCount = cnt;
    }
    if (maxColCount > 0) {
        const int minColPixels = (std::max)(1, maxColCount / 14);
        while (inkLeft < roi.width - 1 && colCounts[static_cast<size_t>(inkLeft)] < minColPixels) ++inkLeft;
        while (inkRight > inkLeft && colCounts[static_cast<size_t>(inkRight)] < minColPixels) --inkRight;
    }
    double actualInkMass = 0.0;
    const float invCoreDiff = 1.0f / static_cast<float>(coreDiffRef);
    for (int r = inkTop; r <= inkBot; ++r) {
        const uint8_t* dRow = diffMap.ptr<uint8_t>(r);
        for (int c = inkLeft; c <= inkRight; ++c) {
            if (dRow[c] >= 16) {
                actualInkMass += static_cast<double>(std::clamp(static_cast<float>(dRow[c]) * invCoreDiff, 0.0f, 1.0f));
            }
        }
    }
    st.inkCoverageSum = static_cast<float>(actualInkMass);
    const std::wstring wOrig = originalText;
    const bool hasCjk = containsCjkCodepoint(wOrig);
    const bool hasAsc = wOrig.empty() || containsAsciiAscenderOrDigit(wOrig);
    int baseRow = inkBot;
    if (!hasCjk && (inkBot - inkTop) >= 8) {
        const int denseThresh = (std::max)(2, maxRowCount / 4);
        int denseBot = inkBot;
        while (denseBot > inkTop + (inkBot - inkTop) / 2 && rowCounts[static_cast<size_t>(denseBot)] < denseThresh) {
            --denseBot;
        }
        baseRow = denseBot;
    }
    st.inkLeftX = static_cast<float>(roi.x + inkLeft);
    st.inkRightX = static_cast<float>(roi.x + inkRight + 1);
    st.inkTopY = static_cast<float>(roi.y + inkTop);
    st.inkBottomY = static_cast<float>(roi.y + inkBot + 1);
    st.baselineY = static_cast<float>(roi.y + baseRow + 1);
    if (!charBoxes.empty()) {
        std::vector<float> widths;
        widths.reserve(charBoxes.size());
        float advSum = 0.0f;
        int advCnt = 0;
        for (size_t i = 0; i < charBoxes.size(); ++i) {
            if (charBoxes[i].width > 1) {
                widths.push_back(static_cast<float>(charBoxes[i].width));
            }
            if (i + 1 < charBoxes.size()) {
                const float adv = static_cast<float>(charBoxes[i + 1].x - charBoxes[i].x);
                if (adv > 1.0f && adv < static_cast<float>(roi.height) * 2.5f) {
                    advSum += adv;
                    ++advCnt;
                }
            }
        }
        if (advCnt > 0) st.avgCharAdvancePx = advSum / static_cast<float>(advCnt);
        if (!hasCjk && widths.size() >= 4) {
            const float mean = std::accumulate(widths.begin(), widths.end(), 0.0f) / static_cast<float>(widths.size());
            float varSum = 0.0f;
            for (float w : widths) varSum += (w - mean) * (w - mean);
            const float cvVal = std::sqrt(varSum / static_cast<float>(widths.size())) / (std::max)(1.0f, mean);
            if (cvVal < 0.145f) {
                st.fontClass = TextReplaceFontClass::Monospace;
            }
        }
    }
    const float actualInkW = (std::max)(1.0f, st.inkRightX - st.inkLeftX);
    const float actualInkH = (std::max)(6.0f, st.inkBottomY - st.inkTopY);
    const float visualInkH = (std::max)(6.0f, static_cast<float>(baseRow - inkTop + 1));
    // Compare normalized glyph coverage, independent of screenshot DPI.
    cv::Mat sample;
    if (charBoxes.empty() && !wOrig.empty() && wOrig.size() <= 64 && maxRowCount >= 3) {
        cv::resize(diffMap(cv::Rect(inkLeft, inkTop, inkRight-inkLeft+1, inkBot-inkTop+1)),
                   sample, {80, 24}, 0, 0, cv::INTER_AREA);
        sample.convertTo(sample, CV_8U, 255.0 / coreDiffRef);
        double best = DBL_MAX;
        for (auto face : {TextReplaceFontClass::UiSans, TextReplaceFontClass::Monospace, TextReplaceFontClass::Serif}) {
            if (face == TextReplaceFontClass::Monospace && hasCjk) continue;
            for (int weight : {400, 700}) {
                auto ref = measureRenderedGlyphInk(wOrig, face, 20, weight, st.darkBackground);
                if (!ref.valid) continue;
                const double score = cv::norm(sample, ref.signature, cv::NORM_L1);
                if (score < best) { best = score; st.fontClass = face; }
            }
        }
    }
    float solvedEm = 0.0f;
    if (!wOrig.empty() && maxRowCount >= 3 && maxColCount >= 2) {
        constexpr float kRefEm = 20.0f;
        const RenderedGlyphProbe refProbe = measureRenderedGlyphInk(
            wOrig, st.fontClass, kRefEm, 400, st.darkBackground);
        if (refProbe.valid && refProbe.inkHeight >= 4.0f) {
            const float emFromH = kRefEm * (actualInkH / refProbe.inkHeight);
            const bool hasMultiSpaces = (wOrig.find(L"  ") != std::wstring::npos || wOrig.find(L'\t') != std::wstring::npos);
            if (wOrig.size() >= 2 && !hasMultiSpaces && refProbe.inkWidth >= 8.0f && actualInkW >= 8.0f) {
                const float emFromW = kRefEm * (actualInkW / refProbe.inkWidth);
                const float ratio = emFromW / (std::max)(1.0f, emFromH);
                if (ratio >= 0.75f && ratio <= 1.32f) {
                    const float wWeight = (wOrig.size() >= 3) ? 0.68f : 0.55f;
                    solvedEm = emFromW * wWeight + emFromH * (1.0f - wWeight);
                } else {
                    solvedEm = emFromH * 0.80f + std::clamp(emFromW, emFromH * 0.78f, emFromH * 1.25f) * 0.20f;
                }
            } else {
                solvedEm = emFromH;
            }
        }
    }
    if (solvedEm <= 1.0f) {
        const float heightToEm = hasCjk ? 0.88f : (hasAsc ? 0.73f : 0.55f);
        const float estEm = visualInkH / heightToEm;
        const float rawBoxEm = static_cast<float>(roi.height) * 0.78f;
        solvedEm = (maxRowCount >= 3) ? (estEm * 0.85f + rawBoxEm * 0.15f) : rawBoxEm;
    }
    st.fontSizePx = std::clamp(std::round(solvedEm * 2.0f) * 0.5f, 9.0f, 128.0f);
    bool weightMatched = false;
    if (!wOrig.empty() && actualInkMass >= 12.0) {
        constexpr std::array<int, 4> kWeights = {{400, 500, 600, 700}};
        int bestW = 400;
        double bestErr = 1e18;
        for (int candW : kWeights) {
            const RenderedGlyphProbe wp = measureRenderedGlyphInk(
                wOrig, st.fontClass, st.fontSizePx, candW, st.darkBackground);
            if (!wp.valid || wp.alphaMass <= 1.0f) continue;
            // Compare coverage per unit of ink area. A wider bold face should not
            // be penalized for the larger box predicted by a regular-weight probe.
            double area = double(wp.inkWidth) * wp.inkHeight;
            double expected = double(actualInkW) * actualInkH;
            double err = std::abs(wp.alphaMass / area - actualInkMass / expected);
            if (!sample.empty()) err += cv::norm(sample, wp.signature, cv::NORM_L1) / (255.0 * sample.total());

            if (err < bestErr) {
                bestErr = err;
                bestW = candW;
                weightMatched = true;
            }
        }
        if (weightMatched) {
            st.fontWeight = bestW;
            const auto fitted = measureRenderedGlyphInk(wOrig, st.fontClass, st.fontSizePx, bestW, st.darkBackground);
            const float correction = 0.65f * actualInkW / fitted.inkWidth + 0.35f * actualInkH / fitted.inkHeight;
            if (correction > 0.8f && correction < 1.2f)
                st.fontSizePx = std::clamp(std::round(2.f * st.fontSizePx * correction) * 0.5f, 9.f, 128.f);
        }
    }
    if (!weightMatched && cv::countNonZero(fgMask) >= 8) {
        cv::Mat distImg;
        cv::distanceTransform(fgMask, distImg, cv::DIST_L2, 3);
        std::vector<float> radii;
        radii.reserve(256);
        for (int r = 0; r < distImg.rows; ++r) {
            const float* dr = distImg.ptr<float>(r);
            for (int c = 0; c < distImg.cols; ++c) {
                if (dr[c] > 0.45f) radii.push_back(dr[c]);
            }
        }
        if (!radii.empty()) {
            const size_t p85 = (radii.size() * 85) / 100;
            std::nth_element(radii.begin(), radii.begin() + static_cast<ptrdiff_t>(p85), radii.end());
            const float strokeW = radii[p85] * 2.0f;
            const float ratio = strokeW / (std::max)(9.0f, st.fontSizePx);
            if (ratio >= 0.165f) st.fontWeight = 700;
            else if (ratio >= 0.132f) st.fontWeight = 600;
            else if (ratio >= 0.105f) st.fontWeight = 500;
            else st.fontWeight = 400;
        }
    }
    return st;
}
void TextReplaceEngine::clearPatchCache() {
    localFactories() = {};
    {
        std::lock_guard<std::mutex> lock(g_patchCacheMutex);
        patchCache().reset();
    }
    {
        std::lock_guard<std::mutex> lock(g_probeCacheMutex);
        probeCache().reset();
    }
}
cv::Rect TextReplaceEngine::renderReplacement(cv::Mat& canvas, const TextReplaceRenderSpec& spec, cv::Rect* caret) {
    if (canvas.empty() || spec.sourceRect.width <= 0 || spec.sourceRect.height <= 0 ||
        (canvas.channels() != 3 && canvas.channels() != 4)) {
        return {};
    }
    const cv::Rect canvasRc(0, 0, canvas.cols, canvas.rows);
    const cv::Rect origRoiFull = spec.sourceRect & canvasRc;
    if (origRoiFull.width <= 0 || origRoiFull.height <= 0) return {};
    cv::Rect workBase = origRoiFull;
    if (!spec.rightTailRect.empty()) {
        const cv::Rect tailClamped = spec.rightTailRect & canvasRc;
        if (tailClamped.width > 0 && tailClamped.height > 0) workBase |= tailClamped;
    }
    constexpr int kWorkMargin = 160;
    const int wx0 = (std::max)(0, workBase.x - kWorkMargin);
    const int wy0 = (std::max)(0, workBase.y - kWorkMargin);
    const int wx1 = spec.reflowRightTail
        ? canvas.cols
        : (std::min)(canvas.cols, workBase.x + workBase.width + kWorkMargin);
    const int wy1 = (std::min)(canvas.rows, workBase.y + workBase.height + kWorkMargin);
    const cv::Rect workRect(wx0, wy0, wx1 - wx0, wy1 - wy0);
    const cv::Point origin = workRect.tl();
    const cv::Mat bgrCanvas = ensureBgr3Mat(canvas(workRect));
    if (bgrCanvas.empty()) return {};
    const cv::Rect origRoi = origRoiFull - origin;
    std::vector<cv::Rect> localCharBoxes;
    localCharBoxes.reserve(spec.charBoxes.size());
    for (const auto& cb : spec.charBoxes) localCharBoxes.push_back(cb - origin);
    const ExtractedTextStyle extracted = extractStyle(bgrCanvas, origRoi, localCharBoxes, spec.originalText);
    const cv::Vec3b inkBgr = spec.styleInitialized ? spec.textBgr : extracted.textBgr;
    const float fontSizePx = std::clamp(spec.styleInitialized ? spec.fontSizePx : extracted.fontSizePx, 8.0f, 160.0f);
    const int fontWeight = spec.styleInitialized ? spec.fontWeight : extracted.fontWeight;
    const TextReplaceFontClass fontClass = spec.styleInitialized ? spec.fontClass : extracted.fontClass;
    const std::wstring wOrig = spec.originalText;
    const std::wstring wNew = spec.newText;
    const ResolvedTextPlacement place = resolveTextPlacement(
        extracted, origRoi, wOrig, wNew, fontClass, fontSizePx, fontWeight, spec.offsetX, spec.offsetY);
    const bool textured =
        (spec.bgMode == TextReplaceBgMode::Texture) ||
        (spec.bgMode == TextReplaceBgMode::Auto && extracted.complexBackground);
    auto probeRowInkCount = [&](int y, int x0, int x1, const LinearBgPlane& plane, int diffThresh) -> int {
        if (y < 0 || y >= bgrCanvas.rows || x1 <= x0) return 0;
        const int cx0 = (std::max)(0, x0);
        const int cx1 = (std::min)(bgrCanvas.cols, x1);
        const auto* row = bgrCanvas.ptr<cv::Vec3b>(y);
        int cnt = 0;
        for (int x = cx0; x < cx1; ++x) {
            const cv::Vec3b bg = plane.evalAt(static_cast<float>(x), static_cast<float>(y));
            const int d = (std::max)({
                std::abs(static_cast<int>(row[x][0]) - static_cast<int>(bg[0])),
                std::abs(static_cast<int>(row[x][1]) - static_cast<int>(bg[1])),
                std::abs(static_cast<int>(row[x][2]) - static_cast<int>(bg[2]))
            });
            if (d >= diffThresh) ++cnt;
        }
        return cnt;
    };
    auto expandVerticalToSafeInkCorridor = [&](const cv::Rect& seedRect,
                                               const LinearBgPlane& plane,
                                               int maxUp,
                                               int maxDown,
                                               int diffThresh) -> cv::Rect {
        if (seedRect.width <= 0 || seedRect.height <= 0) return seedRect;
        const int x0 = seedRect.x;
        const int x1 = seedRect.x + seedRect.width;
        int coreSum = 0;
        int coreNonZeroRows = 0;
        for (int y = seedRect.y; y < seedRect.y + seedRect.height; ++y) {
            const int c = probeRowInkCount(y, x0, x1, plane, diffThresh);
            if (c > 0) {
                coreSum += c;
                ++coreNonZeroRows;
            }
        }
        const int coreMeanInk = (coreNonZeroRows > 0) ? (coreSum / coreNonZeroRows) : (std::max)(8, seedRect.width / 4);
        const int capInkLimit = (std::max)(20, static_cast<int>(std::lround(coreMeanInk * 0.85)));
        auto isHorizontalGridRuleRow = [&](int y) -> bool {
            if (y < 0 || y >= bgrCanvas.rows || x1 - x0 < 24) return false;
            const int cx0 = (std::max)(0, x0);
            const int cx1 = (std::min)(bgrCanvas.cols, x1);
            const int spanW = cx1 - cx0;
            if (spanW < 24) return false;
            const auto* row = bgrCanvas.ptr<cv::Vec3b>(y);
            int mildDiffCnt = 0;
            int strongInkCnt = 0;
            for (int x = cx0; x < cx1; ++x) {
                const cv::Vec3b bg = plane.evalAt(static_cast<float>(x), static_cast<float>(y));
                const int d = (std::max)({
                    std::abs(static_cast<int>(row[x][0]) - static_cast<int>(bg[0])),
                    std::abs(static_cast<int>(row[x][1]) - static_cast<int>(bg[1])),
                    std::abs(static_cast<int>(row[x][2]) - static_cast<int>(bg[2]))
                });
                if (d >= 8 && d <= 68) ++mildDiffCnt;
                if (d > 72) ++strongInkCnt;
            }
            return (mildDiffCnt * 100 >= spanW * 78) && (strongInkCnt * 100 <= spanW * 12);
        };
        auto scanDir = [&](int startY, int step, int maxDist) -> int {
            if (maxDist <= 0) return 0;
            std::vector<int> counts(static_cast<size_t>(maxDist + 2), 0);
            std::vector<bool> isGridWall(static_cast<size_t>(maxDist + 2), false);
            for (int d = 1; d <= maxDist + 1; ++d) {
                const int yy = startY + step * d;
                if (yy < 0 || yy >= bgrCanvas.rows) {
                    counts[static_cast<size_t>(d)] = 0;
                } else if (isHorizontalGridRuleRow(yy)) {
                    counts[static_cast<size_t>(d)] = 0;
                    isGridWall[static_cast<size_t>(d)] = true;
                } else {
                    counts[static_cast<size_t>(d)] = probeRowInkCount(yy, x0, x1, plane, diffThresh);
                }
            }
            int best = 0;
            int minInk = counts[1];
            int minInkDist = 0;
            bool hitZero = false;
            bool hitGridWall = false;
            for (int d = 1; d <= maxDist; ++d) {
                if (isGridWall[static_cast<size_t>(d)]) {
                    hitGridWall = true;
                    break;
                }
                const int c = counts[static_cast<size_t>(d)];
                if (c == 0) {
                    hitZero = true;
                    break;
                }
                if (d >= 3 && c > minInk * 2 + 12 && minInk <= coreMeanInk / 3) {
                    best = minInkDist;
                    return best;
                }
                if (c < minInk) {
                    minInk = c;
                    minInkDist = d;
                }
                best = d;
            }
            if (!hitZero && !hitGridWall && best >= maxDist && counts[static_cast<size_t>(maxDist + 1)] > 0) {
                best = (minInk <= coreMeanInk / 3) ? minInkDist : 0;
                return best;
            }
            if (hitZero && !hitGridWall) {
                for (int gap = 1; gap <= 2; ++gap) {
                    const int dotStart = best + 1 + gap;
                    if (dotStart > maxDist) break;
                    bool crossedWall = false;
                    for (int k = best + 1; k <= dotStart; ++k) {
                        if (isGridWall[static_cast<size_t>(k)]) { crossedWall = true; break; }
                    }
                    if (crossedWall) break;
                    if (counts[static_cast<size_t>(dotStart)] == 0) continue;
                    int dotEnd = dotStart;
                    int maxDotRowInk = counts[static_cast<size_t>(dotStart)];
                    while (dotEnd + 1 <= maxDist && !isGridWall[static_cast<size_t>(dotEnd + 1)] &&
                           counts[static_cast<size_t>(dotEnd + 1)] > 0) {
                        ++dotEnd;
                        maxDotRowInk = (std::max)(maxDotRowInk, counts[static_cast<size_t>(dotEnd)]);
                    }
                    const int dotThickness = dotEnd - dotStart + 1;
                    const bool separatedAfter = (dotEnd + 1 <= maxDist + 1 && counts[static_cast<size_t>(dotEnd + 1)] == 0);
                    if (separatedAfter && dotThickness <= 4 && maxDotRowInk <= capInkLimit) {
                        best = dotEnd;
                    }
                    break;
                }
            }
            return best;
        };
        const int growUp = scanDir(seedRect.y, -1, maxUp);
        const int growDown = scanDir(seedRect.y + seedRect.height - 1, +1, maxDown);
        const int newTop = (std::max)(0, seedRect.y - growUp);
        const int newBot = (std::min)(bgrCanvas.rows, seedRect.y + seedRect.height + growDown);
        return cv::Rect(seedRect.x, newTop, seedRect.width, (std::max)(1, newBot - newTop));
    };
    const cv::Rect effectiveOrigRoi = textured
        ? origRoi
        : expandVerticalToSafeInkCorridor(origRoi, extracted.bgPlane, 3, 3, 22);
    const int padX = textured ? 2 : 1;
    const int padY = textured ? 2 : 1;
    const cv::Rect eraseRoi = cv::Rect(
        effectiveOrigRoi.x - padX, effectiveOrigRoi.y - padY,
        effectiveOrigRoi.width + padX * 2, effectiveOrigRoi.height + padY * 2) & cv::Rect(0, 0, bgrCanvas.cols, bgrCanvas.rows);
    const cv::Rect globalEraseRoi = eraseRoi + origin;
    uint64_t cacheKey = computeRoiContentHash(bgrCanvas, eraseRoi, static_cast<int>(spec.bgMode), textured);
    cacheKey ^= (static_cast<uint64_t>(static_cast<uint32_t>(origin.x)) << 32) |
                 static_cast<uint64_t>(static_cast<uint32_t>(origin.y));
    cacheKey *= 1099511628211ULL;
    cv::Rect cachedRoi;
    cv::Mat cleanPatchBgr;
    int rightProtectedMinX = INT_MAX;
    if (!lookupErasedPatchCache(cacheKey, cachedRoi, cleanPatchBgr, &rightProtectedMinX) || cachedRoi != globalEraseRoi) {
        rightProtectedMinX = INT_MAX;
        cleanPatchBgr = bgrCanvas(eraseRoi).clone();
        cv::Mat inkMask(eraseRoi.height, eraseRoi.width, CV_8UC1, cv::Scalar(0));
        int maxLocalDiff = 0;
        for (int r = 0; r < eraseRoi.height; ++r) {
            const int gy = eraseRoi.y + r;
            const auto* row = bgrCanvas.ptr<cv::Vec3b>(gy) + eraseRoi.x;
            uint8_t* mRow = inkMask.ptr<uint8_t>(r);
            for (int c = 0; c < eraseRoi.width; ++c) {
                const int gx = eraseRoi.x + c;
                if (gx < effectiveOrigRoi.x || gx >= effectiveOrigRoi.x + effectiveOrigRoi.width ||
                    gy < effectiveOrigRoi.y || gy >= effectiveOrigRoi.y + effectiveOrigRoi.height) {
                    continue;
                }
                const cv::Vec3b bg = extracted.bgPlane.evalAt(static_cast<float>(gx), static_cast<float>(gy));
                const int d = (std::max)({
                    std::abs(static_cast<int>(row[c][0]) - static_cast<int>(bg[0])),
                    std::abs(static_cast<int>(row[c][1]) - static_cast<int>(bg[1])),
                    std::abs(static_cast<int>(row[c][2]) - static_cast<int>(bg[2]))
                });
                if (d > maxLocalDiff) maxLocalDiff = d;
                mRow[c] = static_cast<uint8_t>((std::min)(255, d));
            }
        }
        const uint8_t maskCut = static_cast<uint8_t>(std::clamp(maxLocalDiff * 16 / 100, 14, 42));
        cv::threshold(inkMask, inkMask, maskCut, 255, cv::THRESH_BINARY);
        const NeighborGlyphGuardResult eraseGuard = buildNeighborGlyphGuard(bgrCanvas, effectiveOrigRoi, extracted.bgPlane);
        rightProtectedMinX = eraseGuard.rightProtectedMinX;
        const cv::Mat guardProtectInErase = eraseGuard.hasProtected ? eraseGuard.cropTo(eraseRoi) : cv::Mat();
        if (textured) {
            const cv::Mat dilateKernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(5, 5));
            cv::dilate(inkMask, inkMask, dilateKernel);
        } else {
            const cv::Rect innerCore(
                (std::max)(0, effectiveOrigRoi.x - eraseRoi.x),
                (std::max)(0, effectiveOrigRoi.y - eraseRoi.y),
                (std::min)(effectiveOrigRoi.width, eraseRoi.width),
                (std::min)(effectiveOrigRoi.height, eraseRoi.height));
            if (innerCore.width > 0 && innerCore.height > 0) {
                cv::rectangle(inkMask, innerCore, cv::Scalar(255), cv::FILLED);
            }
        }
        if (!guardProtectInErase.empty()) {
            inkMask.setTo(0, guardProtectInErase);
        }
        cv::Mat softMaskF;
        cv::GaussianBlur(inkMask, softMaskF, cv::Size(3, 3), 0.65);
        softMaskF.convertTo(softMaskF, CV_32FC1, 1.0 / 255.0);
        for (int r = 0; r < eraseRoi.height; ++r) {
            const int gy = eraseRoi.y + r;
            const auto* origRow = bgrCanvas.ptr<cv::Vec3b>(gy) + eraseRoi.x;
            const uint8_t* gpRow = guardProtectInErase.empty() ? nullptr : guardProtectInErase.ptr<uint8_t>(r);
            float* aRow = softMaskF.ptr<float>(r);
            for (int c = 0; c < eraseRoi.width; ++c) {
                if (gpRow && gpRow[c] > 0) {
                    aRow[c] = 0.0f;
                    continue;
                }
                const int gx = eraseRoi.x + c;
                const bool insideOrig = (gx >= effectiveOrigRoi.x && gx < effectiveOrigRoi.x + effectiveOrigRoi.width &&
                                         gy >= effectiveOrigRoi.y && gy < effectiveOrigRoi.y + effectiveOrigRoi.height);
                if (!insideOrig) {
                    const cv::Vec3b bg = extracted.bgPlane.evalAt(static_cast<float>(gx), static_cast<float>(gy));
                    const int d = (std::max)({
                        std::abs(static_cast<int>(origRow[c][0]) - static_cast<int>(bg[0])),
                        std::abs(static_cast<int>(origRow[c][1]) - static_cast<int>(bg[1])),
                        std::abs(static_cast<int>(origRow[c][2]) - static_cast<int>(bg[2]))
                    });
                    if (d >= 30) {
                        aRow[c] = 0.0f;
                    }
                } else if (!textured) {
                    const bool onInnerBorder = (gx == effectiveOrigRoi.x || gx == effectiveOrigRoi.x + effectiveOrigRoi.width - 1 ||
                                                gy == effectiveOrigRoi.y || gy == effectiveOrigRoi.y + effectiveOrigRoi.height - 1);
                    bool nearProtected = false;
                    if (gpRow) {
                        const int r0 = (std::max)(0, r - 1);
                        const int r1 = (std::min)(eraseRoi.height - 1, r + 1);
                        const int c0 = (std::max)(0, c - 1);
                        const int c1 = (std::min)(eraseRoi.width - 1, c + 1);
                        for (int rr = r0; rr <= r1 && !nearProtected; ++rr) {
                            const uint8_t* pChk = guardProtectInErase.ptr<uint8_t>(rr);
                            for (int cc = c0; cc <= c1; ++cc) {
                                if (pChk[cc] > 0) { nearProtected = true; break; }
                            }
                        }
                    }
                    if (!onInnerBorder && !nearProtected) {
                        aRow[c] = 1.0f;
                    }
                }
            }
        }
        bool textureFilled = false;
        if (textured) {
            const int ctxMargin = std::clamp(std::max(eraseRoi.width, eraseRoi.height), 48, 80);
            const cv::Rect ctxRoi = cv::Rect(
                eraseRoi.x - ctxMargin, eraseRoi.y - ctxMargin,
                eraseRoi.width + ctxMargin * 2, eraseRoi.height + ctxMargin * 2) &
                cv::Rect(0, 0, bgrCanvas.cols, bgrCanvas.rows);
            cv::Mat ctxMask(ctxRoi.height, ctxRoi.width, CV_8UC1, cv::Scalar(0));
            const cv::Rect relErase(eraseRoi.x - ctxRoi.x, eraseRoi.y - ctxRoi.y, eraseRoi.width, eraseRoi.height);
            inkMask.copyTo(ctxMask(relErase));
            cv::Mat repairedCtx;
            if (renderFastPyramidTelea(bgrCanvas(ctxRoi), ctxMask, 6, false, repairedCtx)) {
                repairedCtx(relErase).copyTo(cleanPatchBgr);
                textureFilled = true;
            }
        }
        if (!textureFilled) {
            for (int r = 0; r < eraseRoi.height; ++r) {
                auto* dstRow = cleanPatchBgr.ptr<cv::Vec3b>(r);
                const auto* origRow = bgrCanvas.ptr<cv::Vec3b>(eraseRoi.y + r) + eraseRoi.x;
                const float* aRow = softMaskF.ptr<float>(r);
                for (int c = 0; c < eraseRoi.width; ++c) {
                    const float a = std::clamp(aRow[c], 0.0f, 1.0f);
                    if (a <= 0.001f) continue;
                    const cv::Vec3b bg = extracted.bgPlane.evalAt(
                        static_cast<float>(eraseRoi.x + c), static_cast<float>(eraseRoi.y + r));
                    dstRow[c][0] = static_cast<uint8_t>(std::lround(bg[0] * a + origRow[c][0] * (1.0f - a)));
                    dstRow[c][1] = static_cast<uint8_t>(std::lround(bg[1] * a + origRow[c][1] * (1.0f - a)));
                    dstRow[c][2] = static_cast<uint8_t>(std::lround(bg[2] * a + origRow[c][2] * (1.0f - a)));
                }
            }
        } else {
            for (int r = 0; r < eraseRoi.height; ++r) {
                auto* dstRow = cleanPatchBgr.ptr<cv::Vec3b>(r);
                const auto* origRow = bgrCanvas.ptr<cv::Vec3b>(eraseRoi.y + r) + eraseRoi.x;
                const float* aRow = softMaskF.ptr<float>(r);
                for (int c = 0; c < eraseRoi.width; ++c) {
                    const float a = std::clamp(aRow[c], 0.0f, 1.0f);
                    dstRow[c][0] = static_cast<uint8_t>(std::lround(dstRow[c][0] * a + origRow[c][0] * (1.0f - a)));
                    dstRow[c][1] = static_cast<uint8_t>(std::lround(dstRow[c][1] * a + origRow[c][1] * (1.0f - a)));
                    dstRow[c][2] = static_cast<uint8_t>(std::lround(dstRow[c][2] * a + origRow[c][2] * (1.0f - a)));
                }
            }
        }
        storeErasedPatchCache(cacheKey, globalEraseRoi, cleanPatchBgr, rightProtectedMinX);
    }
    auto writePatchToCanvas = [&](const cv::Mat& patchBgr, const cv::Rect& dstRectLocal) {
        const cv::Rect dstRect = dstRectLocal + origin;
        if (canvas.channels() == 3) {
            patchBgr.copyTo(canvas(dstRect));
        } else {
            for (int r = 0; r < dstRect.height; ++r) {
                const auto* srcRow = patchBgr.ptr<cv::Vec3b>(r);
                auto* dstRow = canvas.ptr<cv::Vec4b>(dstRect.y + r) + dstRect.x;
                for (int c = 0; c < dstRect.width; ++c) {
                    dstRow[c][0] = srcRow[c][0];
                    dstRow[c][1] = srcRow[c][1];
                    dstRow[c][2] = srcRow[c][2];
                }
            }
        }
    };
    writePatchToCanvas(cleanPatchBgr, eraseRoi);
    int rightLimit = canvas.cols;
    if (spec.reflowRightTail && !textured && place.drawTextX + place.measuredTextW > float(origRoi.br().x) &&
        std::abs(spec.offsetY) <= static_cast<float>(origRoi.height) * 0.65f) {
        const cv::Rect tail = spec.rightTailRect.empty() ? findFollowingText(bgrCanvas, origRoi, extracted) : (spec.rightTailRect - origin);
        const cv::Rect rawTail = tail & cv::Rect(0, 0, bgrCanvas.cols, bgrCanvas.rows);
        if (rawTail.width > 0 && rawTail.height > 0 && rawTail.x >= origRoi.x + origRoi.width - 2) {
            const LinearBgPlane fittedTailBg = fitRobustLinearBgPlane(bgrCanvas, rawTail);
            const LinearBgPlane& tailBgPlane = (fittedTailBg.complexity <= 11.5f) ? fittedTailBg : extracted.bgPlane;
            auto probeColInkCount = [&](int x, int y0, int y1, int diffThresh) -> int {
                if (x < 0 || x >= bgrCanvas.cols || y1 <= y0) return 0;
                const int cy0 = (std::max)(0, y0);
                const int cy1 = (std::min)(bgrCanvas.rows, y1);
                int cnt = 0;
                for (int y = cy0; y < cy1; ++y) {
                    const cv::Vec3b px = bgrCanvas.at<cv::Vec3b>(y, x);
                    const cv::Vec3b bg = tailBgPlane.evalAt(static_cast<float>(x), static_cast<float>(y));
                    const int d = (std::max)({
                        std::abs(static_cast<int>(px[0]) - static_cast<int>(bg[0])),
                        std::abs(static_cast<int>(px[1]) - static_cast<int>(bg[1])),
                        std::abs(static_cast<int>(px[2]) - static_cast<int>(bg[2]))
                    });
                    if (d >= diffThresh) ++cnt;
                }
                return cnt;
            };
            const int probeY0 = (std::max)(0, rawTail.y - 2);
            const int probeY1 = (std::min)(bgrCanvas.rows, rawTail.y + rawTail.height + 2);
            int minAllowedLeft = (std::min)(rawTail.x, effectiveOrigRoi.x + effectiveOrigRoi.width);
            if (rightProtectedMinX < minAllowedLeft) {
                minAllowedLeft = rightProtectedMinX;
            }
            int bestLeft = rawTail.x;
            int leftEmptyRun = 0;
            for (int x = rawTail.x - 1; x >= minAllowedLeft; --x) {
                if (probeColInkCount(x, probeY0, probeY1, 18) > 0) {
                    bestLeft = x;
                    leftEmptyRun = 0;
                } else {
                    ++leftEmptyRun;
                    if (leftEmptyRun >= 3) break;
                }
            }
            const int maxRightGrow = std::clamp(rawTail.height + 6, 12, 26);
            const int rightBase = rawTail.x + rawTail.width;
            std::vector<int> rightCols(static_cast<size_t>(maxRightGrow + 4), 0);
            for (int step = 0; step < maxRightGrow + 4; ++step) {
                if (rightBase + step < bgrCanvas.cols) {
                    rightCols[static_cast<size_t>(step)] = probeColInkCount(rightBase + step, probeY0, probeY1, 18);
                }
            }
            int bestRightOffset = 0; // 相对 rightBase 的偏移长度
            int rightEmptyRun = 0;
            for (int step = 0; step < maxRightGrow; ++step) {
                if (rightCols[static_cast<size_t>(step)] > 0) {
                    bestRightOffset = step + 1;
                    rightEmptyRun = 0;
                } else {
                    ++rightEmptyRun;
                    if (rightEmptyRun >= 3) break;
                }
            }
            const int maxPunctWidth = std::clamp(rawTail.height, 8, 18);
            for (int gap = 3; gap <= 5; ++gap) {
                const int pStart = bestRightOffset + gap;
                if (pStart >= maxRightGrow) break;
                if (rightCols[static_cast<size_t>(pStart)] == 0) continue;
                int pEnd = pStart;
                int innerGap = 0;
                while (pEnd + 1 < maxRightGrow) {
                    if (rightCols[static_cast<size_t>(pEnd + 1)] > 0) {
                        ++pEnd;
                        innerGap = 0;
                    } else if (innerGap == 0 && pEnd + 2 < maxRightGrow && rightCols[static_cast<size_t>(pEnd + 2)] > 0) {
                        ++innerGap;
                        pEnd += 2;
                    } else {
                        break;
                    }
                }
                const int pWidth = pEnd - pStart + 1;
                const bool cleanAfter = (pEnd + 3 < static_cast<int>(rightCols.size())) &&
                                        (rightCols[static_cast<size_t>(pEnd + 1)] == 0) &&
                                        (rightCols[static_cast<size_t>(pEnd + 2)] == 0) &&
                                        (rightCols[static_cast<size_t>(pEnd + 3)] == 0);
                if (cleanAfter && pWidth <= maxPunctWidth) {
                    bestRightOffset = pEnd + 1;
                }
                break;
            }
            const int bestRight = (std::min)(bgrCanvas.cols, rightBase + bestRightOffset);
            const cv::Rect horizExpandedTail(bestLeft, rawTail.y, (std::max)(1, bestRight - bestLeft), rawTail.height);
            const int maxUp = std::clamp(rawTail.height / 2 + 1, 5, 11);
            const int maxDown = std::clamp(rawTail.height / 2 + 1, 5, 10);
            const cv::Rect safeTail = expandVerticalToSafeInkCorridor(horizExpandedTail, tailBgPlane, maxUp, maxDown, 16) &
                                      cv::Rect(0, 0, bgrCanvas.cols, bgrCanvas.rows);
            int tailInkLeftX = safeTail.x;
            {
                const int scanLimit = (std::min)(safeTail.x + safeTail.width, safeTail.x + (std::max)(16, rawTail.height * 2));
                for (int x = safeTail.x; x < scanLimit; ++x) {
                    if (probeColInkCount(x, safeTail.y, safeTail.y + safeTail.height, 22) > 0) {
                        tailInkLeftX = x;
                        break;
                    }
                }
            }
            const float minSafeGap = (std::max)(1.0f, fontSizePx * 0.08f);
            const float maxPreservedGap = (std::max)(3.0f, fontSizePx * 0.65f);
            const float origInkRight = (extracted.inkRightX > extracted.inkLeftX)
                ? extracted.inkRightX
                : static_cast<float>(origRoi.x + origRoi.width);
            const float rawOrigGap = static_cast<float>(tailInkLeftX) - origInkRight;
            const float preservedGap = (rawOrigGap >= -2.0f)
                ? std::clamp(rawOrigGap, minSafeGap, maxPreservedGap)
                : std::clamp(fontSizePx * 0.14f, 1.0f, 3.0f);
            const RenderedGlyphProbe newInkProbe = measureRenderedGlyphInk(
                wNew, fontClass, fontSizePx, fontWeight, extracted.darkBackground);
            float newInkRight = newInkProbe.valid
                ? (place.drawTextX + newInkProbe.inkRight)
                : (place.drawTextX + place.measuredTextW);
            const bool trailingSpace = !wNew.empty() && (wNew.back() == L' ' || wNew.back() == L'\u3000' || wNew.back() == L'\t');
            if (trailingSpace) {
                newInkRight = (std::max)(newInkRight, place.drawTextX + place.measuredTextW);
            }
            const float desiredTailInkLeft = newInkRight + preservedGap;
            const int needShift = static_cast<int>(std::lround(desiredTailInkLeft - static_cast<float>(tailInkLeftX)));
            const int maxShift = (std::max)(0, bgrCanvas.cols - (safeTail.x + safeTail.width) - 2);
            int shiftX = std::clamp(needShift, 0, maxShift);
            const int end = safeTail.x + safeTail.width;
            for (int x = end; x < end + shiftX; ++x) {
                if (probeColInkCount(x, safeTail.y, safeTail.br().y, 16)) {
                    shiftX = x - end;
                    break;
                }
            }
            rightLimit = origin.x + tailInkLeftX + shiftX;
            if (shiftX >= 1 && safeTail.width > 0 && safeTail.height > 0) {
                const cv::Mat tailPixels = bgrCanvas(safeTail).clone();
                cv::Mat clearTail(safeTail.height, safeTail.width, CV_8UC3);
                for (int r = 0; r < safeTail.height; ++r) {
                    auto* dstRow = clearTail.ptr<cv::Vec3b>(r);
                    for (int c = 0; c < safeTail.width; ++c) {
                        dstRow[c] = tailBgPlane.evalAt(
                            static_cast<float>(safeTail.x + c), static_cast<float>(safeTail.y + r));
                    }
                }
                writePatchToCanvas(clearTail, safeTail);
                const cv::Rect movedTail(safeTail.x + shiftX, safeTail.y, safeTail.width, safeTail.height);
                for (int r = 0; r < movedTail.height; ++r) {
                    const int gy = movedTail.y + r;
                    const bool inCoreBand = (gy >= rawTail.y && gy < rawTail.y + rawTail.height);
                    const auto* srcRow = tailPixels.ptr<cv::Vec3b>(r);
                    for (int c = 0; c < movedTail.width; ++c) {
                        const int gx = movedTail.x + c;
                        if (!inCoreBand) {
                            const cv::Vec3b bg = tailBgPlane.evalAt(
                                static_cast<float>(safeTail.x + c), static_cast<float>(gy));
                            const int d = (std::max)({
                                std::abs(static_cast<int>(srcRow[c][0]) - static_cast<int>(bg[0])),
                                std::abs(static_cast<int>(srcRow[c][1]) - static_cast<int>(bg[1])),
                                std::abs(static_cast<int>(srcRow[c][2]) - static_cast<int>(bg[2]))
                            });
                            if (d < 12) continue;
                        }
                        if (canvas.channels() == 3) {
                            canvas.at<cv::Vec3b>(gy + origin.y, gx + origin.x) = srcRow[c];
                        } else {
                            auto& dst = canvas.at<cv::Vec4b>(gy + origin.y, gx + origin.x);
                            dst[0] = srcRow[c][0];
                            dst[1] = srcRow[c][1];
                            dst[2] = srcRow[c][2];
                        }
                    }
                }
            }
        }
    }
    const float drawTextX = place.drawTextX + static_cast<float>(origin.x);
    const float drawTextY = place.drawTextY + static_cast<float>(origin.y);
    const float textWForBox = (std::max)(place.measuredTextW, fontSizePx * 0.6f);
    const int boxX1 = (std::max)(0, static_cast<int>(std::floor(drawTextX)) - 3);
    const int boxY1 = (std::max)(0, static_cast<int>(std::floor(drawTextY)) - 3);
    const int boxX2 = (std::min)(rightLimit, static_cast<int>(std::ceil(drawTextX + textWForBox)) + 4);
    const int boxY2 = (std::min)(canvas.rows, static_cast<int>(std::ceil(drawTextY + place.measuredTextH)) + 4);
    if (boxX1 >= boxX2 || boxY1 >= boxY2) return {};
    const cv::Rect renderRoi(boxX1, boxY1, boxX2 - boxX1, boxY2 - boxY1);
    bool rendered = false;
    auto& fac = threadFactories();
    if (fac.d2d && fac.wic && fac.dwrite && place.newLayout && !wNew.empty() &&
        renderRoi.width > 0 && renderRoi.height > 0) {
        ComPtr<IWICBitmap> wicBmp;
        if (SUCCEEDED(fac.wic->CreateBitmap(static_cast<UINT>(renderRoi.width), static_cast<UINT>(renderRoi.height),
                                            GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand,
                                            wicBmp.GetAddressOf())) && wicBmp) {
            const D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f, 96.0f);
            ComPtr<ID2D1RenderTarget> rt;
            if (SUCCEEDED(fac.d2d->CreateWicBitmapRenderTarget(wicBmp.Get(), rtProps, rt.GetAddressOf())) && rt) {
                rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                if (auto rp = createPerceptualRenderingParams(fac.dwrite.Get(), fontWeight, extracted.darkBackground)) {
                    rt->SetTextRenderingParams(rp.Get());
                }
                const float localTextX = drawTextX - static_cast<float>(renderRoi.x);
                const float localTextY = drawTextY - static_cast<float>(renderRoi.y);
                rt->BeginDraw();
                rt->Clear(D2D1::ColorF(0, 0, 0, 0));
                ComPtr<ID2D1SolidColorBrush> textBrush;
                rt->CreateSolidColorBrush(
                    D2D1::ColorF(inkBgr[2] / 255.0f, inkBgr[1] / 255.0f, inkBgr[0] / 255.0f, 1.0f),
                    textBrush.GetAddressOf());
                if (textBrush) {
                    rt->DrawTextLayout(D2D1::Point2F(localTextX, localTextY), place.newLayout.Get(),
                                       textBrush.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
                }
                if (SUCCEEDED(rt->EndDraw()) && textBrush) {
                    WICRect wicRc{0, 0, renderRoi.width, renderRoi.height};
                    ComPtr<IWICBitmapLock> bmpLock;
                    if (SUCCEEDED(wicBmp->Lock(&wicRc, WICBitmapLockRead, bmpLock.GetAddressOf())) && bmpLock) {
                        UINT stride = 0, bufSize = 0;
                        BYTE* srcBytes = nullptr;
                        if (SUCCEEDED(bmpLock->GetStride(&stride)) &&
                            SUCCEEDED(bmpLock->GetDataPointer(&bufSize, &srcBytes)) && srcBytes) {
                            rendered = true;
                            const int ch = canvas.channels();
                            for (int r = 0; r < renderRoi.height; ++r) {
                                const auto* sRow = reinterpret_cast<const cv::Vec4b*>(srcBytes + static_cast<size_t>(r) * stride);
                                if (ch == 3) {
                                    auto* dRow = canvas.ptr<cv::Vec3b>(renderRoi.y + r) + renderRoi.x;
                                    for (int c = 0; c < renderRoi.width; ++c) {
                                        const uint32_t a = sRow[c][3];
                                        if (a == 0) continue;
                                        const uint32_t inv = 255u - a;
                                        dRow[c][0] = static_cast<uint8_t>((std::min)(255u, sRow[c][0] + (dRow[c][0] * inv + 127u) / 255u));
                                        dRow[c][1] = static_cast<uint8_t>((std::min)(255u, sRow[c][1] + (dRow[c][1] * inv + 127u) / 255u));
                                        dRow[c][2] = static_cast<uint8_t>((std::min)(255u, sRow[c][2] + (dRow[c][2] * inv + 127u) / 255u));
                                    }
                                } else {
                                    auto* dRow = canvas.ptr<cv::Vec4b>(renderRoi.y + r) + renderRoi.x;
                                    for (int c = 0; c < renderRoi.width; ++c) {
                                        const uint32_t a = sRow[c][3];
                                        if (a == 0) continue;
                                        const uint32_t inv = 255u - a;
                                        dRow[c][0] = static_cast<uint8_t>((std::min)(255u, sRow[c][0] + (dRow[c][0] * inv + 127u) / 255u));
                                        dRow[c][1] = static_cast<uint8_t>((std::min)(255u, sRow[c][1] + (dRow[c][1] * inv + 127u) / 255u));
                                        dRow[c][2] = static_cast<uint8_t>((std::min)(255u, sRow[c][2] + (dRow[c][2] * inv + 127u) / 255u));
                                        dRow[c][3] = static_cast<uint8_t>((std::min)(255u, a + (dRow[c][3] * inv + 127u) / 255u));
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    if (!rendered && !wNew.empty()) throw std::runtime_error("DirectWrite replacement failed");
    if (caret) {
        const float advance = wNew.empty() ? 0.f : place.measuredTextW;
        const int x = std::clamp(cvRound(drawTextX + advance), boxX1, boxX2 - 1);
        *caret = cv::Rect(x, cvRound(drawTextY), 1, cvRound(place.measuredTextH)) & renderRoi;
    }
    return renderRoi;
}
} // namespace coop::capture_snip

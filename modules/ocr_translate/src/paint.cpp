// Purpose: Repair glyph masks and redraw translated text at source resolution
// Entry: paint
// Layer: L4 ocr_translate
// Thread: Worker-Pool
// Ownership: request-scoped values and RAII resources
// License: GPL-3.0
// Based on InPlaceTranslateEngine, copyright (c) 2026 yuan278501381.
#include "table.h"
#include "layout_rules.h"
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <winrt/base.h>
#include <array>
#include <cmath>

namespace coop::ocr_translate {
namespace {
using namespace winrt;
using Color = std::array<int, 3>;

int distance(Color a, Color b) {
    return std::max({abs(a[0] - b[0]), abs(a[1] - b[1]), abs(a[2] - b[2])});
}
Color rgb(const uint8_t *p) {
    return {p[2], p[1], p[0]};
}

Color background(const Image &image, Rect area) {
    Color sum{};
    for (int i = 0; i < 16; ++i) {
        const int x = area.x + (area.width - 1) * i / 15;
        for (int y : {area.y, area.y + area.height - 1}) {
            const auto color = rgb(image.pixel(x, y));
            for (int c = 0; c < 3; ++c) sum[c] += color[c];
        }
    }
    for (int &channel : sum) channel /= 32;
    return sum;
}

bool visualSeam(const Image &image, Rect a, Rect b) {
    const auto above = background(image, a), below = background(image, b);
    if (distance(above, below) > 32) return true;
    const int left = std::max(a.x, b.x), right = std::min(a.x + a.width, b.x + b.width);
    if (right <= left) return true;
    for (int y = a.y + a.height; y < b.y; ++y) {
        int changed = 0;
        for (int x = left; x < right; ++x)
            if (distance(rgb(image.pixel(x, y)), above) > 36) ++changed;
        if (changed * 3 >= (right - left) * 2) return true;
    }
    return false;
}

// Estimate paper along both axes and fill the dilated glyph mask from its clean boundary.
Color repair(Image &patch, int lineHeight) {
    const int w = patch.width, h = patch.height;
    const int radius = std::clamp(lineHeight / 18, 1, 3);
    std::vector<uint8_t> mask(w * h);
    std::array<int, 256> histogram{};
    std::vector<int> delta(w * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            Color p = rgb(patch.pixel(x, y));
            Color a = rgb(patch.pixel(x, 0)), b = rgb(patch.pixel(x, h - 1));
            Color c = rgb(patch.pixel(0, y)), d = rgb(patch.pixel(w - 1, y));
            Color paper{};
            for (int k = 0; k < 3; ++k) {
                int vertical = (a[k] * (h - y) + b[k] * y) / h;
                int horizontal = (c[k] * (w - x) + d[k] * x) / w;
                paper[k] = distance(a, b) <= distance(c, d) ? vertical : horizontal;
            }
            int contrast = distance(p, paper);
            ++histogram[contrast];
            delta[y * w + x] = contrast;
        }
    int threshold = 255, remaining = std::max(1, w * h / 25);
    while (threshold > 0 && (remaining -= histogram[threshold]) > 0)
        --threshold;
    // A sparse glyph may cover less than 4% of the rectangle. Do not
    // average the background into its foreground estimate in that case.
    threshold = std::max(threshold, 10);
    Color ink{};
    int count = 0;
    for (int i = 0; i < w * h; ++i) {
        if (delta[i] >= threshold) {
            auto p = rgb(patch.pixel(i % w, i / w));
            for (int k = 0; k < 3; ++k)
                ink[k] += p[k];
            ++count;
        }
        if (delta[i] < std::max(10, threshold / 5))
            continue;
        for (int y = std::max(0, i / w - radius); y <= std::min(h - 1, i / w + radius); ++y)
            for (int x = std::max(0, i % w - radius); x <= std::min(w - 1, i % w + radius); ++x)
                mask[y * w + x] = 1;
    }
    if (!count && rgb(patch.pixel(0, 0))[1] < 128)
        ink = {255, 255, 255};
    for (auto &channel : ink)
        channel /= std::max(1, count);
    std::vector<int> wave;
    auto visit = [&](int i, auto action) {
        if (i % w)
            action(i - 1);
        if (i % w + 1 < w)
            action(i + 1);
        if (i >= w)
            action(i - w);
        if (i + w < w * h)
            action(i + w);
    };
    auto enqueue = [&](int i) {
        if (mask[i] == 1) {
            mask[i] = 2;
            wave.push_back(i);
        }
    };
    for (int i = 0; i < w * h; ++i)
        if (!mask[i])
            visit(i, enqueue);
    const size_t boundary = wave.size();
    for (size_t j = 0; j < wave.size(); ++j) {
        int i = wave[j], n = 0;
        Color sum{};
        visit(i, [&](int k) {
            if (mask[k]) {
                enqueue(k);
                return;
            }
            ++n;
            for (int c = 0; c < 3; ++c)
                sum[c] += patch.bgra[4 * k + c];
        });
        if (n)
            for (int c = 0; c < 3; ++c) {
                auto &channel = patch.bgra[4 * i + c];
                const int fill = sum[c] / n;
                channel = static_cast<uint8_t>(j < boundary && delta[i] < 10 ?
                                               (fill + channel) / 2 : fill);
            }
        mask[i] = 0;
    }
    return ink;
}

double luminance(Color color) {
    static const auto linear = [] {
        std::array<double, 256> table{};
        for (size_t i = 0; i < table.size(); ++i) {
            const double v = static_cast<double>(i) / 255.;
            table[i] = v <= .04045 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4);
        }
        return table;
    }();
    return .2126 * linear[color[0]] + .7152 * linear[color[1]] + .0722 * linear[color[2]];
}

Color readableInk(Image &patch, Color ink, bool overflow) {
    double low = 1., high = 0.;
    for (size_t i = 0; i < patch.bgra.size(); i += 4) {
        const auto value = luminance(rgb(patch.bgra.data() + i));
        low = std::min(low, value);
        high = std::max(high, value);
    }
    const auto value = luminance(ink);
    constexpr double minimum = 4.5;
    if (!overflow) {
        if ((low + .05) / (value + .05) >= minimum || (value + .05) / (high + .05) >= minimum)
            return ink;
        if ((low + .05) / .05 >= minimum) return {0, 0, 0};
        if (1.05 / (high + .05) >= minimum) return {255, 255, 255};
    }
    // Even on opposite extremes the 80% plate leaves channels <=51 or >=204.
    const int paper = luminance(background(patch, {0, 0, patch.width, patch.height})) < .18 ? 0 : 255;
    for (size_t i = 0; i < patch.bgra.size(); i += 4)
        for (size_t c = 0; c < 3; ++c)
            patch.bgra[i + c] = static_cast<uint8_t>((4 * paper + patch.bgra[i + c]) / 5);
    return paper ? Color{0, 0, 0} : Color{255, 255, 255};
}

struct Font {
    const wchar_t *family;
    const wchar_t *locale;
};
Font chooseFont(std::wstring_view text, std::string_view language) {
    bool han = false;
    for (auto ch : text) {
        if (ch >= 0x3040 && ch <= 0x30ff) return {L"Yu Gothic UI", L"ja-JP"};
        if (ch >= 0xac00 && ch <= 0xd7af) return {L"Malgun Gothic", L"ko-KR"};
        if (ch >= 0x3400 && ch <= 0x9fff) han = true;
    }
    if (han) {
        if (language.starts_with("ja")) return {L"Yu Gothic UI", L"ja-JP"};
        if (language == "zh-TW" || language == "zh-HK" || language == "zh-Hant")
            return {L"Microsoft JhengHei UI", L"zh-TW"};
        return {L"Microsoft YaHei UI", L"zh-CN"};
    }
    return {L"Segoe UI", L""};
}

struct Painter {
    com_ptr<IWICImagingFactory> wic = create_instance<IWICImagingFactory>(CLSID_WICImagingFactory);
    com_ptr<ID2D1Factory> d2d;
    com_ptr<IDWriteFactory> dw;
    Painter() {
        check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.put()));
        check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                          reinterpret_cast<IUnknown **>(dw.put())));
    }
    struct Fit {
        com_ptr<IDWriteTextLayout> layout;
        bool overflow{};
    };
    Fit fit(Rect area, const std::string &text, int lineHeight, std::string_view language) {
        const auto s = to_hstring(text);
        auto font = chooseFont(std::wstring_view(s), language);
        constexpr float minFontPx = 8.0f;
        const float w = static_cast<float>(area.width), h = static_cast<float>(area.height);
        for (float size = std::max(minFontPx, lineHeight * .8f);;
             size = std::max(minFontPx, size * .85f)) {
            com_ptr<IDWriteTextFormat> format;
            check_hresult(dw->CreateTextFormat(font.family, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                               size, font.locale, format.put()));
            check_hresult(format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
            check_hresult(format->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP));
            if (s.size() && s[0] >= 0x590 && s[0] <= 0x8ff)
                check_hresult(format->SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT));
            Fit result;
            check_hresult(dw->CreateTextLayout(s.c_str(), s.size(), format.get(), w, h, result.layout.put()));
            DWRITE_TEXT_METRICS metrics{};
            check_hresult(result.layout->GetMetrics(&metrics));
            if (metrics.height <= h && metrics.width <= w) return result;
            if (size <= minFontPx) {
                result.overflow = true;
                com_ptr<IDWriteInlineObject> ellipsis;
                check_hresult(dw->CreateEllipsisTrimmingSign(format.get(), ellipsis.put()));
                DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                check_hresult(result.layout->SetTrimming(&trim, ellipsis.get()));
                check_hresult(result.layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR));
                return result;
            }
        }
    }
    void draw(Image &patch, const Fit &fitResult, int lineHeight) {
        auto ink = readableInk(patch, repair(patch, lineHeight), fitResult.overflow);
        com_ptr<IWICBitmap> bitmap;
        check_hresult(wic->CreateBitmapFromMemory(patch.width, patch.height, GUID_WICPixelFormat32bppBGR,
                                                  4 * patch.width, static_cast<UINT>(patch.bgra.size()),
                                                  patch.bgra.data(), bitmap.put()));
        auto props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        com_ptr<ID2D1RenderTarget> target;
        check_hresult(d2d->CreateWicBitmapRenderTarget(bitmap.get(), props, target.put()));
        com_ptr<ID2D1SolidColorBrush> brush;
        check_hresult(target->CreateSolidColorBrush(
            D2D1::ColorF(ink[0] / 255.f, ink[1] / 255.f, ink[2] / 255.f), brush.put()));
        const auto &layout = fitResult.layout;
        target->BeginDraw();
        target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        target->DrawTextLayout({0, 0}, layout.get(), brush.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        check_hresult(target->EndDraw());
        target = nullptr;
        check_hresult(bitmap->CopyPixels(nullptr, 4 * patch.width, static_cast<UINT>(patch.bgra.size()),
                                         patch.bgra.data()));
    }
};
} // namespace

Image paint(const Image &source, const std::vector<OcrResult> &blocks, const std::vector<std::string> &lines,
            std::string_view target) {
    if (lines.size() != blocks.size())
        throw std::invalid_argument("translation_count");
    Image out = source;
    Painter painter;
    auto valid = [&](Rect r) {
        return r.width > 0 && r.height > 0 && r.x >= 0 && r.y >= 0 &&
               r.width <= source.width - r.x && r.height <= source.height - r.y &&
               int64_t(r.width) * r.height <= 8000000;
    };
    std::vector<Rect> drawn;
    auto freeArea = [&](Rect candidate, size_t first, size_t last) {
        if (!valid(candidate)) return false;
        auto overlaps = [&](Rect other) {
            return int64_t(other.x) + other.width > candidate.x && other.x < candidate.x + candidate.width &&
                   int64_t(other.y) + other.height > candidate.y && other.y < candidate.y + candidate.height;
        };
        for (size_t j = 0; j < blocks.size(); ++j)
            if ((j < first || j > last) && overlaps(blocks[j].box)) return false;
        return std::ranges::none_of(drawn, overlaps);
    };
    for (size_t i = 0; i < blocks.size(); ++i) {
        if (lines[i].empty() || lines[i] == blocks[i].text || protectedText(blocks[i].text))
            continue;
        const size_t first = i;
        auto area = blocks[i].box;
        if (!valid(area))
            throw std::invalid_argument("translation_bounds");
        const int lineHeight = area.height;
        std::string text = lines[i];
        while (i + 1 < blocks.size() && blocks[i].startsRow && blocks[i + 1].startsRow &&
               (i + 2 == blocks.size() || blocks[i + 2].startsRow) &&
               !lines[i + 1].empty() && lines[i + 1] != blocks[i + 1].text &&
               !protectedText(blocks[i + 1].text) && valid(blocks[i + 1].box) &&
               continuesParagraph(blocks[i], blocks[i + 1]) &&
               !visualSeam(source, blocks[i].box, blocks[i + 1].box)) {
            const auto &next = blocks[i + 1].box;
            const int left = std::min(area.x, next.x);
            Rect merged{left, area.y, std::max(area.x + area.width, next.x + next.width) - left,
                        next.y + next.height - area.y};
            if (!freeArea(merged, first, i + 1)) break;
            area = merged;
            if (static_cast<unsigned char>(text.back()) < 128 &&
                static_cast<unsigned char>(lines[i + 1].front()) < 128)
                text += ' ';
            text += lines[++i];
        }
        auto fit = painter.fit(area, text, lineHeight, target);
        if (fit.overflow) {
            const Color paper = background(source, area);
            auto expand = [&](bool horizontal, int limit) {
                // Collisions are monotone as a rectangle grows. Find the safe extent
                // once, then check each new pixel only for a change in background.
                int safe = 0;
                while (safe < limit) {
                    const int mid = (safe + limit + 1) / 2;
                    Rect trial = area;
                    (horizontal ? trial.width : trial.height) += mid;
                    if (freeArea(trial, first, i)) safe = mid;
                    else limit = mid - 1;
                }
                Rect candidate = area;
                for (int step = 0; step < safe; ++step) {
                    if (horizontal) ++candidate.width;
                    else ++candidate.height;
                    const int span = horizontal ? candidate.height : candidate.width;
                    for (int k = 0; k < span; ++k) {
                        const int px = area.x + (horizontal ? candidate.width - 1 : k);
                        const int py = area.y + (horizontal ? k : candidate.height - 1);
                        if (distance(rgb(source.pixel(px, py)), paper) > 36) return;
                    }
                    area = candidate;
                }
            };
            expand(true, 128);
            fit = painter.fit(area, text, lineHeight, target);
            if (fit.overflow) {
                expand(false, 22);
                fit = painter.fit(area, text, lineHeight, target);
            }
        }
        drawn.push_back(area);
        auto [x, y, w, h] = area;
        Image patch{w, h, std::vector<uint8_t>(w * h * 4)};
        for (int j = 0; j < h; ++j)
            std::copy_n(source.pixel(x, y + j), w * 4, patch.pixel(0, j));
        painter.draw(patch, fit, lineHeight);
        for (int j = 0; j < h; ++j)
            for (int k = 0; k < w; ++k)
                std::copy_n(patch.pixel(k, j), 3, out.pixel(x + k, y + j));
    }
    // OCR padding may overlap the next source box even before layout expands it.
    for (const auto &block : blocks) {
        if (!valid(block.box) || !protectedText(block.text)) continue;
        const auto [x, y, w, h] = block.box;
        for (int j = 0; j < h; ++j)
            std::copy_n(source.pixel(x, y + j), w * 4, out.pixel(x, y + j));
    }
    return out;
}
} // namespace coop::ocr_translate

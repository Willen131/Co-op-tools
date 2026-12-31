// Purpose: Palette bloom, SDF silhouette, contact shadow and adaptive window chrome
// Entry: applyBeautyShell
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#include "Markup.h"
#include "BeautyStore.h"
namespace coop::capture_snip {
namespace {
Pixel color(BeautyRgbColor p) { return rgb(p.r, p.g, p.b); }
// Identical cover crop and gradient sampling for picker, live canvas and export.
class Background {
    BeautyPaletteSpec palette;
    std::shared_ptr<const Image> image;
    float width, height, step = 1.f;
public:
    Background(const BeautyShellOptions &o, int w, int h)
        : palette(o.palette.value_or(resolveBeautyPaletteRgb(o.bgType))),
          image(o.pixels), width(f(w)), height(f(h)) {
        if (!image && o.picture) image = loadBeautyPicture(*o.picture);
        if (image) step = std::min(f(image->w) / width, f(image->h) / height);
    }
    Pixel sample(int x, int y) const {
        if (image) {
            const auto &src = *image;
            const float u = std::clamp((f(x) + .5f - width / 2) * step + f(src.w - 1) / 2, 0.f, f(src.w - 1));
            const float v = std::clamp((f(y) + .5f - height / 2) * step + f(src.h - 1) / 2, 0.f, f(src.h - 1));
            const int i = int(u), j = int(v);
            auto line = [&](int k) {
                const Pixel *row = src.row(k);
                return blend(row[i], row[std::min(i + 1, src.w - 1)], u - f(i));
            };
            return blend(line(j), line(std::min(j + 1, src.h - 1)), v - f(j));
        }
        const float fx = f(x) / width, fy = f(y) / height;
        const float t = fx * .58f + fy * .42f;
        const auto &p = palette;
        const Pixel bg = t < .5f ? blend(color(p.c1), color(p.c2), 2 * t)
                                 : blend(color(p.c2), color(p.c3), 2 * t - 1);
        const float r2 = (fx - .18f) * (fx - .18f) + (fy - .15f) * (fy - .15f);
        const float glow = std::max(0.f, 1 - 2.2f * r2) * p.bloomStrength;
        return rgb(channel(bg, 16) + glow, channel(bg, 8) + glow, channel(bg, 0) + glow);
    }
};

Pixel title(const Image &src, BeautyMacTheme theme) {
    int rows = std::min(src.h, 6);
    if (rows <= 0 || src.w <= 0 || !src.hasPixels())
        return theme == BeautyMacTheme::Dark ? 0xff353537u : 0xfff5f5f5u;
    double sum[3]{};
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < src.w; ++x)
            for (int i = 0; i < 3; ++i)
                sum[i] += channel(src.row(y)[x], i * 8);
    for (double &n : sum)
        n /= rows * src.w;
    bool dark = theme == BeautyMacTheme::Dark ||
                (theme == BeautyMacTheme::Auto && sum[0] * 0.0722 + sum[1] * 0.7152 + sum[2] * 0.2126 < 128);
    return blend(dark ? 0xff353537 : 0xfff5f5f5, rgb(float(sum[2]), float(sum[1]), float(sum[0])), 0.15f);
}
} // namespace
Image beautyThumbnail(const BeautyShellOptions &options) {
    Image card(40, 28);
    Background background(options, card.w, card.h);
    for (int y = 0; y < card.h; ++y)
        for (int x = 0; x < card.w; ++x)
            card.row(y)[x] = background.sample(x, y);
    return card;
}

Image applyBeautyShell(const Image &src, const BeautyShellOptions &o, RECT *caret) {
    if (!o.enabled || !src.hasPixels())
        return src;
    bool mac = o.style == BeautyShellStyle::MacOsWindow;
    int left, top, bottom;
    resolveBeautyMargins(o, src.w, src.h, left, top, bottom);
    int bar = mac ? kBeautyMacTitleBarHeight : 0;
    if (caret) OffsetRect(caret, left, top + bar);
    Image dst(src.w + 2 * left, src.h + top + bottom + bar);
    Background background(o, dst.w, dst.h);
    auto header = title(src, o.macTheme);
    float outer = resolveOuterShellCornerRadius(o.cornerRadius, left);
    float scale = std::clamp(f(left) / 36, 0.42f, 1.f);
    for (int y = 0; y < dst.h; ++y)
        for (int x = 0; x < dst.w; ++x) {
            int i = x - left, j = y - top;
            float u = f(i) + 0.5f, v = f(j) + 0.5f;
            auto distance = [&](float dy) {
                return roundedRectSdf(u, v - dy, f(src.w), f(src.h + bar), o.cornerRadius);
            };
            float d = distance(0);
            Pixel fg = header;
            if (i >= 0 && i < src.w && j >= bar && j < bar + src.h)
                fg = src.row(j - bar)[i];
            else if (mac && j < bar) {
                constexpr Pixel buttons[] = {0xffff605c, 0xffffbd44, 0xff00ca4e};
                for (int k = 0; k < 3; ++k)
                    if (std::hypot(u - f(15 + 18 * k), v - 14) < 5.5f)
                        fg = buttons[k];
            }
            if (d <= -1.6f) {
                dst.row(y)[x] = fg;
                continue;
            }
            auto shadow = [&](float radius, float offset) {
                float sigma = std::max(0.5f, o.shadowRadius * scale * radius * 0.58f);
                return 0.5f * std::erfc(distance(f(o.shadowOffsetY) * scale * offset) / (1.414214f * sigma));
            };
            float a = o.shadowOpacity * (0.56f * shadow(1.38f, 1.1f) + 0.44f * shadow(0.4f, 0.35f));
            float coverage = std::clamp(0.5f - d, 0.f, 1.f);
            if (mac && o.id.empty() && !o.picture && !o.palette) {
                float alpha = std::clamp(coverage + a * (1 - coverage), 0.f, 1.f);
                dst.row(y)[x] = blend(0xff000000, fg, alpha > 0 ? std::clamp(coverage / alpha, 0.f, 1.f) : 0) & 0xffffff;
                dst.row(y)[x] |= Pixel(std::lround(alpha * 255.f)) << 24;
                continue;
            }
            const float fy = f(y) / f(dst.h);
            const Pixel bg = background.sample(x, y);
            auto c = [&](int shift) { return channel(bg, shift) * (1 - a); };
            float ring = std::max(0.f, 1 - std::abs(d + 0.8f) * 1.4f) * 0.3f * (1 - 0.6f * fy);
            Pixel px = blend(rgb(c(16), c(8), c(0)), blend(fg, 0xffffffff, ring), coverage);
            float edge = roundedRectSdf(f(x) + 0.5f, f(y) + 0.5f, f(dst.w), f(dst.h), outer);
            dst.row(y)[x] = (px & 0xffffff) | (Pixel(std::lround(255.f * std::clamp(0.5f - edge, 0.f, 1.f))) << 24);
        }
    return dst;
}
} // namespace coop::capture_snip

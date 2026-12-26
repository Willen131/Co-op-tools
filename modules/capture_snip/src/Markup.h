// Purpose: Vector document with bounded, branching history
// Entry: Document
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#pragma once
#include "Image.h"
#include "BeautyShell.h"
#include <deque>
#include <memory>
namespace coop::capture_snip {
enum class Tool {
    Rectangle,
    Line,
    Arrow,
    Ellipse,
    Pen,
    Highlight,
    Mosaic,
    Text,
    Magnifier,
    Number,
    Spotlight,
    Watermark,
    Inpaint,
    Blur,
    TextReplace,
    Eraser,
    Beauty,
    Undo,
    Redo,
    Save,
    Copy,
    Close,
    Pin,
    Ocr,
    Scroll,
    More,
    Red, Blue, Green, Yellow, Black, White,
    Thinner, Thicker, Translate,
    Count
};
struct Mark {
    Tool tool{};
    std::vector<POINT> points;
    std::wstring text;
    Pixel ink = 0xffe54639;
    int weight = 3;
    std::wstring originalText;
    bool interactive{};
    RECT box() const;
};
struct Scene {
    std::vector<std::shared_ptr<const Mark>> marks;
    BeautyShellOptions shell;
};
struct Document {
    Scene current;
    std::deque<Scene> past, future;
    bool apply(Mark mark);
    bool beauty(BeautyShellOptions options);
    bool undo();
    bool redo();
    void commit(Scene next);
    void rebase(int dx, int dy);
    bool canCrop(RECT selection, RECT original) const;
};
class Refiner;
// Optional caret for the final draft mark, in preview pixels.
Image render(const Image &source, const Scene &scene, Refiner *refiner = nullptr, RECT *caret = nullptr);
void clearTextCache() noexcept;
Image applyBeautyShell(const Image &, const BeautyShellOptions &, RECT *caret = nullptr);
Pixel effect(Image &, const Mark &, Refiner *, RECT *caret = nullptr);
inline Pixel rgb(float red, float green, float blue, float alpha = 255) {
    auto ch = [](float x) { return static_cast<Pixel>(std::clamp(x + 0.5f, 0.f, 255.f)); };
    return ch(alpha) << 24 | ch(red) << 16 | ch(green) << 8 | ch(blue);
}
inline float channel(Pixel p, int shift) { return f((p >> shift) & 255); }
inline Pixel blend(Pixel a, Pixel b, float t) {
    auto mix = [&](int s) { return channel(a, s) * (1 - t) + channel(b, s) * t; };
    return rgb(mix(16), mix(8), mix(0), mix(24));
}
} // namespace coop::capture_snip

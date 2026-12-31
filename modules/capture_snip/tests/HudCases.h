// Purpose: Snip HUD placement regressions on a supplied synthetic render target
// Entry: checkHudCases
// Layer: L4 capture_snip tests
// Thread: UI thread or offline COM STA
// Ownership: borrows the caller's target and factory
// License: GPL-3.0
#pragma once
#include "../src/Hud.h"
#include "FrozenDimCases.h"
namespace coop::capture_snip {
inline int checkHudCasesCore(const Hud &source, const Image &image) {
    Hud hud;
    hud.factory = source.factory;
    hud.target = source.target;
    hud.zh = true;
    RECT desktop{-800, -40, 0, 440};
    ui::RectF screen{-800, -40, 0, 440};
    hud.monitors = {{1, screen, screen, 120, 120, true}};
    auto paint = [&](RECT selection) {
        const auto preview = image.crop(selection);
        hud.editedDirty = true;
        return SUCCEEDED(hud.paint(nullptr, desktop, image, selection, &preview, false));
    };
    auto clear = [&](RECT selection) {
        RECT overlap{};
        return !IsRectEmpty(&hud.tooltip) && !IntersectRect(&overlap, &hud.panel, &hud.tooltip) &&
               !IntersectRect(&overlap, &hud.flyout, &hud.tooltip) &&
               !IntersectRect(&overlap, &selection, &hud.tooltip);
    };
    const RECT center{112, 48, 688, 220};
    hud.hover = Tool::Save;
    if (!paint(center) || !clear(center) || hud.tooltip.top < hud.panel.bottom) return __LINE__;
    hud.expand(Tool::Pen, false);
    hud.hover = Tool::Ocr;
    if (!paint(center) || !clear(center) || IsRectEmpty(&hud.flyout)) return __LINE__;
    const auto ocr = hud.buttons[size_t(Tool::Ocr)];
    const POINT middle{(ocr.left + ocr.right) / 2, (ocr.top + ocr.bottom) / 2};
    if (!PtInRect(&hud.panel, middle) || hud.hit(middle) != Tool::Ocr) return __LINE__;
    hud.hover = Tool::Rectangle;
    if (!paint(center) || !clear(center)) return __LINE__;
    hud.hover = Tool::Save;
    if (!paint(center) || !clear(center)) return __LINE__;
    hud.expand(Tool::Rectangle, true);
    const RECT edge{0, 0, 428, 150};
    if (!paint(edge) || !clear(edge) || hud.flyout.left < 10 || hud.focus != Tool::Line) return __LINE__;
    hud.tab(true);
    if (hud.focus != Tool::Copy) return __LINE__;
    hud.collapse();
    hud.focus = Tool::Save;
    const RECT bottom{80, 290, 720, 480};
    if (!paint(bottom) || !clear(bottom) || hud.tooltip.bottom > hud.panel.top) return __LINE__;
    hud.monitors = {{1, {-800, -40, -400, 440}, {-800, -40, -400, 440}, 96, 96, true},
                    {2, {-400, -40, 0, 440}, {-400, -40, 0, 420}, 144, 144, false}};
    if (!paint({0, 0, 340, 100}) || hud.panel.right > 400) return __LINE__;
    const int first = width(hud.buttons[0]);
    const RECT right{427, 0, 800, 110};
    hud.zh = false;
    if (!paint(right) || !clear(right) || hud.panel.left < 400 || hud.tooltip.right > 800 ||
        hud.tooltip.bottom > 460 || width(hud.buttons[0]) <= first) return __LINE__;
    hud.expand(Tool::Rectangle, true);
    if (!paint({0, 0, 800, 480}) || !IsRectEmpty(&hud.tooltip)) return __LINE__;
    for (auto tool : {Tool::Black, Tool::White, Tool::Thicker, Tool::Copy}) {
        auto r = hud.buttons[size_t(tool)];
        if (IsRectEmpty(&r) || hud.hit({r.left + 1, r.top + 1}) != tool ||
            hud.hit({r.right - 1, r.bottom - 1}) != tool) return __LINE__;
    }
    return 0;
}
inline int checkHudCases(const Hud &source, const Image &image) {
    if (int error = checkFrozenDimCases(source.factory.Get())) {
        std::fprintf(stderr, "FrozenDimCases.h failed at line %d\n", error);
        return error;
    }
    const auto error = checkHudCasesCore(source, image);
    if (error) std::fprintf(stderr, "HudCases.h failed at line %d\n", error);
    return error;
}
} // namespace coop::capture_snip

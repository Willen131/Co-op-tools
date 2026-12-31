// Purpose: Hit-test and resize a frozen screen selection.
// Entry: handles, gripAt, adjust.
// Thread: UI thread, pure geometry.
// Ownership: Coordinates are passed by value.
// Scope: Internal to capture_snip.
// SPDX-License-Identifier: GPL-3.0-only
// Physical-pixel handles shared by hit testing and the overlay renderer.
// License: GPL-3.0
#pragma once
#include "Image.h"
#include <array>

namespace coop::capture_snip {
enum class Grip { NW, N, NE, E, SE, S, SW, W, Move, None };

inline std::array<POINT, 8> handles(RECT r) {
    const LONG x = (r.left + r.right) / 2, y = (r.top + r.bottom) / 2;
    return {{{r.left, r.top}, {x, r.top}, {r.right, r.top}, {r.right, y},
             {r.right, r.bottom}, {x, r.bottom}, {r.left, r.bottom}, {r.left, y}}};
}
inline Grip gripAt(RECT r, POINT p, bool move) {
    auto points = handles(r);
    Grip result = move && PtInRect(&r, p) ? Grip::Move : Grip::None;
    LONG best = 65;
    for (size_t i = 0; i < points.size(); ++i) {
        const LONG x = std::abs(points[i].x - p.x), y = std::abs(points[i].y - p.y);
        if (x <= 8 && y <= 8 && x*x + y*y < best) {
            result = Grip(i);
            best = x*x + y*y;
        }
    }
    return result;
}
inline RECT adjust(RECT r, Grip g, POINT start, POINT p, RECT bounds) {
    LONG dx = p.x - start.x, dy = p.y - start.y;
    if (g == Grip::Move) {
        OffsetRect(&r, std::clamp(dx, bounds.left - r.left, bounds.right - r.right),
                       std::clamp(dy, bounds.top - r.top, bounds.bottom - r.bottom));
        return r;
    }
    if (g == Grip::NW || g == Grip::W || g == Grip::SW)
        r.left = std::clamp(r.left + dx, bounds.left, r.right - 1);
    if (g == Grip::NE || g == Grip::E || g == Grip::SE)
        r.right = std::clamp(r.right + dx, r.left + 1, bounds.right);
    if (g == Grip::NW || g == Grip::N || g == Grip::NE)
        r.top = std::clamp(r.top + dy, bounds.top, r.bottom - 1);
    if (g == Grip::SW || g == Grip::S || g == Grip::SE)
        r.bottom = std::clamp(r.bottom + dy, r.top + 1, bounds.bottom);
    return r;
}
} // namespace coop::capture_snip

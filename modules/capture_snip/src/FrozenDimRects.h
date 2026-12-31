// Purpose: Draw the unchanged frozen selection without shading then copying its interior.
// Entry: drawFrozenBackdrop
// Layer: L4 capture_snip presentation
// Thread: UI thread or an isolated offscreen renderer
// Ownership: borrows one opaque immutable bitmap, target and brush
// License: GPL-3.0
#pragma once
#include <d2d1.h>

namespace coop::capture_snip {
inline bool drawFrozenBackdrop(ID2D1RenderTarget *rt, ID2D1Bitmap *image, ID2D1Brush *dim,
                               RECT frame, RECT selection) {
    D2D1_MATRIX_3X2_F m{};
    FLOAT tx{}, ty{}, ix{}, iy{};
    rt->GetTransform(&m);
    rt->GetDpi(&tx, &ty);
    image->GetDpi(&ix, &iy);
    const auto px = image->GetPixelSize();
    if (m._11 != 1 || m._22 != 1 || m._12 != 0 || m._21 != 0 || m._31 != 0 || m._32 != 0 ||
        tx != 96 || ty != 96 || ix != 96 || iy != 96 || frame.left != 0 || frame.top != 0 ||
        frame.right <= 0 || frame.bottom <= 0 || px.width != UINT32(frame.right) ||
        px.height != UINT32(frame.bottom) || image->GetPixelFormat().alphaMode != D2D1_ALPHA_MODE_IGNORE)
        return false;
    // A clipped source rectangle can be resampled by D2D into its original
    // destination. Preserve that original sampling when a real selection crosses an edge.
    // Empty/inverted rectangles have no second bitmap blit in the original path.
    if (!IsRectEmpty(&selection) &&
        (selection.left < frame.left || selection.top < frame.top ||
         selection.right > frame.right || selection.bottom > frame.bottom))
        return false;
    // At identity/96 DPI, both original in-bounds bitmap blits sample identical texel centers.
    // Non-integer transforms, resampling and non-opaque sources retain the old path.
    rt->DrawBitmap(image);
    auto shade = [&](RECT r) {
        const D2D1_RECT_F box{float(r.left), float(r.top), float(r.right), float(r.bottom)};
        rt->FillRectangle(box, dim);
    };
    RECT cut{};
    if (!IntersectRect(&cut, &frame, &selection)) {
        shade(frame);
        return true;
    }
    const RECT strips[] = {
        {frame.left, frame.top, frame.right, cut.top},
        {frame.left, cut.bottom, frame.right, frame.bottom},
        {frame.left, cut.top, cut.left, cut.bottom},
        {cut.right, cut.top, frame.right, cut.bottom},
    };
    // An exact partition on physical pixel boundaries; no AA state changes for the outline/lens.
    for (const RECT strip : strips)
        if (!IsRectEmpty(&strip)) shade(strip);
    return true;
}
} // namespace coop::capture_snip

// Purpose: Compare old and new D2D selection pixels, including each shared edge.
// Entry: checkFrozenDimCases
// Layer: L4 capture_snip tests
// Thread: offline COM STA; WIC memory render targets only
// Ownership: local synthetic pixels, bitmaps and draw resources
// License: GPL-3.0
#pragma once
#include "../src/FrozenDimRects.h"
#include <array>
#include <cstdio>
#include <wincodec.h>
#include <wrl/client.h>

namespace coop::capture_snip {
inline int checkFrozenDimCases(ID2D1Factory *factory) {
    using Microsoft::WRL::ComPtr;
    constexpr UINT w = 13, h = 11;
    constexpr RECT frame{0, 0, w, h};
    using Buffer = std::array<UINT32, w * h>;
    Buffer input{};
    for (size_t i = 0; i < input.size(); ++i)
        input[i] = 0xff000000u | ((UINT32(i) * 0x024a7dbu) & 0xffffffu);
    ComPtr<IWICImagingFactory> wic;
    const auto wicHr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&wic));
    if (!factory || FAILED(wicHr)) {
        std::fprintf(stderr, "FrozenDimCases: factory=%d WIC hr=%08lx at line %d\n",
                     factory != nullptr, static_cast<unsigned long>(wicHr), __LINE__);
        return __LINE__;
    }
    auto render = [&](RECT selection, bool old, bool expectSplit, Buffer &out) -> bool {
        ComPtr<IWICBitmap> target;
        ComPtr<ID2D1RenderTarget> rt;
        ComPtr<ID2D1Bitmap> bitmap;
        ComPtr<ID2D1SolidColorBrush> dim;
        const auto fmt = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
        auto check = [&](HRESULT hr, const char *step) {
            if (FAILED(hr))
                std::fprintf(stderr, "FrozenDimCases %s (%ld,%ld,%ld,%ld): %s hr=%08lx\n",
                             old ? "old" : "split", selection.left, selection.top, selection.right,
                             selection.bottom, step, static_cast<unsigned long>(hr));
            return SUCCEEDED(hr);
        };
        if (!check(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &target), "WIC bitmap") ||
            !check(factory->CreateWicBitmapRenderTarget(target.Get(),
                D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, fmt, 96, 96), &rt), "RT") ||
            !check(rt->CreateBitmap(D2D1::SizeU(w, h), input.data(), w * sizeof(UINT32),
                D2D1::BitmapProperties(D2D1::PixelFormat(fmt.format, D2D1_ALPHA_MODE_IGNORE), 96, 96), &bitmap), "source") ||
            !check(rt->CreateSolidColorBrush(D2D1::ColorF(0x111111, 0.46f), &dim), "brush")) return false;
        rt->BeginDraw();
        auto drawOld = [&]() {
            rt->DrawBitmap(bitmap.Get());
            rt->FillRectangle(D2D1::RectF(0, 0, float(w), float(h)), dim.Get());
            if (!IsRectEmpty(&selection)) {
                const D2D1_RECT_F b{float(selection.left), float(selection.top),
                                    float(selection.right), float(selection.bottom)};
                rt->DrawBitmap(bitmap.Get(), b, 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, b);
            }
        };
        if (old) {
            drawOld();
        } else {
            rt->SetTransform(D2D1::Matrix3x2F::Translation(.5f, 0));
            if (drawFrozenBackdrop(rt.Get(), bitmap.Get(), dim.Get(), frame, selection))
                return check(E_FAIL, "non-integer transform accepted");
            rt->SetTransform(D2D1::Matrix3x2F::Identity());
            const bool usedSplit = drawFrozenBackdrop(rt.Get(), bitmap.Get(), dim.Get(), frame, selection);
            if (usedSplit != expectSplit)
                return check(E_FAIL, expectSplit ? "identity in-bounds declined" : "out-of-bounds accepted");
            // Match Hud::paint: on rejection, run the unmodified original bitmap path.
            if (!usedSplit) drawOld();
        }
        if (!check(rt->EndDraw(), "EndDraw")) return false;
        dim.Reset(); bitmap.Reset(); rt.Reset();
        return check(target->CopyPixels(nullptr, w * sizeof(UINT32), UINT(sizeof(out)),
                                        reinterpret_cast<BYTE *>(out.data())), "CopyPixels");
    };
    struct Case { RECT selection; bool expectSplit; };
    const Case cases[] = {{{}, true}, {frame, true}, {{3, 2, 8, 7}, true}, {{0, 0, 1, 1}, true},
                          {{12, 10, 13, 11}, true}, {{-3, 2, 6, 14}, false}, {{-1, -1, 14, 12}, false},
                          {{13, 1, 17, 10}, false}, {{7, 7, 4, 3}, true}, {{0, -1, 1, 1}, false},
                          {{0, 1, 14, 3}, false}, {{1, 7, 2, 12}, false}, {{-4, -2, -4, -2}, true}};
    for (const auto &c : cases) {
        const RECT selection = c.selection;
        Buffer old{}, split{};
        if (!render(selection, true, c.expectSplit, old) || !render(selection, false, c.expectSplit, split)) {
            std::fprintf(stderr, "FrozenDimCases: rendering failed at line %d\n", __LINE__);
            return __LINE__;
        }
        if (old != split) {
            size_t differences{};
            for (size_t i = 0; i < old.size(); ++i) {
                if (old[i] == split[i]) continue;
                if (++differences <= 5)
                    std::fprintf(stderr, "FrozenDimCases (%ld,%ld,%ld,%ld) at pixel (%zu,%zu)"
                                 ": source=%08lx old=%08lx split=%08lx\n",
                                 selection.left, selection.top, selection.right, selection.bottom,
                                 i % w, i / w, static_cast<unsigned long>(input[i]),
                                 static_cast<unsigned long>(old[i]), static_cast<unsigned long>(split[i]));
            }
            std::fprintf(stderr, "FrozenDimCases: %zu pixels differ (line %d)\n", differences, __LINE__);
            return __LINE__;
        }
    }
    return 0;
}
} // namespace coop::capture_snip

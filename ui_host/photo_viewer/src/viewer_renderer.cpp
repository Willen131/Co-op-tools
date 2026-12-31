// Purpose: Direct2D rendering of canvas, 360 panorama, shadows and HUD.
// Entry: ViewerRenderer::render.
// Layer: L5 ui_host
// Thread: UI-Thread only.
// Ownership: 100% ComPtr; zero bare Release() calls.
// License: GPL-3.0

#include "viewer_renderer.h"
#include "decoder_common.h"
#include "viewer_constants.h"
#include "viewer_math.h"

#include <coop/ui_d2d/DynamicPillLayout.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cwchar>

namespace coop::viewer {
namespace {

using Microsoft::WRL::ComPtr;

D2D1_RECT_F to_d2d(const RectF& r) noexcept { return D2D1::RectF(r.left, r.top, r.right, r.bottom); }

void create_ui_text_format(
    IDWriteFactory* dw, const wchar_t* preferred, DWRITE_FONT_WEIGHT weight,
    float sizeDip, ComPtr<IDWriteTextFormat>& out) noexcept {
    if (SUCCEEDED(coop::ui_d2d::CreateHudTextFormat(
            dw, L"\u4e2d", preferred, sizeDip, weight, false, out.ReleaseAndGetAddressOf())) && out) {
        return;
    }
    out.Reset();
    (void)dw->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                               DWRITE_FONT_STRETCH_NORMAL, sizeDip, L"zh-CN", out.ReleaseAndGetAddressOf());
}

RectF compute_minimap_rect(const RenderFrameState& st, float infoBottom, float infoLeft) noexcept {
    if (!st.image || !st.image->ok() || st.isPanorama) return {};
    const float iw = static_cast<float>(st.image->width);
    const float ih = static_cast<float>(st.image->height);
    const float scaledW = iw * st.zoom, scaledH = ih * st.zoom;
    if (scaledW <= st.viewW * 1.05f && scaledH <= st.viewH * 1.05f) return {};
    const float s = kMinimapMaxSideDip / (std::max)(iw, ih);
    const float mw = iw * s, mh = ih * s;
    const float lowerEdge = (st.layout.animBar.width() > 0.0f ? st.layout.animBar.top : st.layout.bottomBar.top) - 12.0f;
    float right = st.viewW - kMinimapMarginDip;
    const float top = lowerEdge - mh;
    if (st.showInfo && infoBottom > 0.0f && top - 4.0f < infoBottom + 8.0f) {
        right = (std::max)(mw + 12.0f, infoLeft - 14.0f);
    }
    return RectF{right - mw, top, right, lowerEdge};
}

RectF compute_info_card_rect(const RenderFrameState& st, size_t* outRows = nullptr) noexcept {
    if (!st.image) return {};
    const float lowerAnchor = st.layout.animBar.width() > 0.0f ? st.layout.animBar.top : st.layout.bottomBar.top;
    float reserveBottom = 16.0f;
    if (!st.isPanorama && st.image->ok()) {
        const float iw = static_cast<float>(st.image->width);
        const float ih = static_cast<float>(st.image->height);
        if (iw * st.zoom > st.viewW * 1.05f || ih * st.zoom > st.viewH * 1.05f) {
            const float mh = ih * (kMinimapMaxSideDip / (std::max)(iw, ih));
            if (lowerAnchor - st.layout.topBar.bottom - mh - 40.0f >= 96.0f) {
                reserveBottom = mh + 28.0f;
            }
        }
    }
    const float available = lowerAnchor - st.layout.topBar.bottom - 66.0f - reserveBottom;
    const size_t rows = (std::min)({st.image->exif.size(), size_t(12), size_t((std::max)(0.0f, available / 22.0f))});
    if (outRows) *outRows = rows;
    const float cardW = (std::min)(300.0f, (std::max)(220.0f, st.viewW - 32.0f));
    const float cardH = 56.0f + float(rows) * 22.0f;
    return RectF{st.viewW - cardW - 16.0f, st.layout.topBar.bottom + 10.0f,
                 st.viewW - 16.0f, st.layout.topBar.bottom + 10.0f + cardH};
}

} // namespace

HRESULT ViewerRenderer::render(UINT widthPx, UINT heightPx, UINT dpi, const RenderFrameState& state) noexcept {
    activeState_ = &state;
    const HRESULT hr = host_.render(widthPx, heightPx, dpi, &ViewerRenderer::draw_cb, this);
    activeState_ = nullptr;
    return hr;
}

void ViewerRenderer::trim() noexcept {
    host_.trim();
}

void ViewerRenderer::draw_cb(ID2D1DeviceContext5* dc, IDWriteFactory* dw, uint64_t gen, void* self) noexcept {
    auto* r = static_cast<ViewerRenderer*>(self);
    if (r && r->activeState_) r->draw_impl(dc, dw, gen, *r->activeState_);
}

void ViewerRenderer::sync_device(
    ID2D1DeviceContext5* dc, IDWriteFactory* dw, uint64_t gen,
    const coop::ui_d2d::ThemeTokens& th) noexcept {
    if (cachedGen_ != gen) {
        cachedGen_ = gen;
        brush_.Reset();
        checkerBrush_.Reset();
        blurEffect_.Reset();
        blurAttempted_ = false;
        mainBmp_.Reset(); mainBmpKey_.clear();
        prevBmp_.Reset(); prevBmpKey_.clear();
        panoBmp_.Reset();
        thumbBmpMap_.clear();
        thumbBmpLru_.clear();
        noiseBrush_.Reset();
        ComPtr<ID2D1Factory> factory;
        dc->GetFactory(&factory);
        if (factory) (void)iconCache_.Initialize(factory.Get());
        (void)dc->CreateSolidColorBrush(th.colors.text, &brush_);
    }
    if (!blurAttempted_) {
        blurAttempted_ = true;
        if (SUCCEEDED(dc->CreateEffect(CLSID_D2D1GaussianBlur, &blurEffect_)) && blurEffect_) {
            (void)blurEffect_->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
            (void)blurEffect_->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, D2D1_GAUSSIANBLUR_OPTIMIZATION_SPEED);
        } else {
            blurEffect_.Reset();
        }
    }
    if (cachedMode_ != th.mode) {
        cachedMode_ = th.mode;
        checkerBrush_.Reset();
    }
    if (!checkerBrush_) {
        static constexpr uint32_t kSz = 16;
        std::array<uint8_t, kSz * kSz * 4> px{};
        const uint8_t c0 = (th.mode == coop::ui_d2d::ResolvedThemeMode::Dark) ? 58 : 232;
        const uint8_t c1 = (th.mode == coop::ui_d2d::ResolvedThemeMode::Dark) ? 46 : 214;
        for (uint32_t y = 0; y < kSz; ++y) {
            for (uint32_t x = 0; x < kSz; ++x) {
                const uint8_t v = (((x / 8) ^ (y / 8)) & 1) ? c1 : c0;
                const size_t i = (size_t(y) * kSz + x) * 4u;
                px[i] = px[i + 1] = px[i + 2] = v; px[i + 3] = 255;
            }
        }
        ComPtr<ID2D1Bitmap> bmp;
        const auto bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (SUCCEEDED(dc->CreateBitmap(D2D1::SizeU(kSz, kSz), px.data(), kSz * 4u, &bp, &bmp)) && bmp) {
            D2D1_BITMAP_BRUSH_PROPERTIES bbp{D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR};
            (void)dc->CreateBitmapBrush(bmp.Get(), bbp, &checkerBrush_);
        }
    }
    const auto direction = coop::ui_d2d::IsRtlHudLanguage(coop::ui_d2d::CurrentAppearance().language)
        ? DWRITE_READING_DIRECTION_RIGHT_TO_LEFT : DWRITE_READING_DIRECTION_LEFT_TO_RIGHT;
    // Text formats outlive a live language switch. Rebuild the two localized
    // formats when their reading direction changes so their locale is fresh too.
    if (uiFormat_ && uiFormat_->GetReadingDirection() != direction) uiFormat_.Reset();
    if (titleFormat_ && titleFormat_->GetReadingDirection() != direction) titleFormat_.Reset();
    if (!uiFormat_ && dw) {
        create_ui_text_format(dw, L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_REGULAR, 12.5f, uiFormat_);
        if (uiFormat_) {
            (void)uiFormat_->SetReadingDirection(direction);
            (void)uiFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    }
    if (!percentFormat_ && dw) {
        if (SUCCEEDED(coop::ui_d2d::CreateHudTextFormat(dw, L"100%", th.typography.monoFontFamily,
                12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, true, &percentFormat_))) {
            // Percentages and animation frame counters are fixed numeric fields.
            (void)percentFormat_->SetReadingDirection(DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
            (void)percentFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            (void)percentFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            (void)percentFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    }
    if (!titleFormat_ && dw) {
        create_ui_text_format(dw, L"Segoe UI Variable Display", DWRITE_FONT_WEIGHT_SEMI_BOLD, 15.0f, titleFormat_);
        if (titleFormat_) (void)titleFormat_->SetReadingDirection(direction);
    }
}

ID2D1Bitmap* ViewerRenderer::ensure_bitmap(
    ID2D1DeviceContext5* dc, const DecodedImage& img, size_t frameIdx, bool isPrev) noexcept {
    if (img.frames.empty()) return nullptr;
    const size_t idx = (std::min)(frameIdx, img.frames.size() - 1u);
    auto& slot = isPrev ? prevBmp_ : mainBmp_;
    auto& key = isPrev ? prevBmpKey_ : mainBmpKey_;
    if (slot && key == img.path && (isPrev || mainBmpFrame_ == idx)) return slot.Get();
    const auto& f = img.frames[idx];
    size_t pixels = 0;
    if (validate_image_dimensions(f.width, f.height, &pixels) != DecodeErrorCode::None ||
        f.bgraPremul.size() < pixels * 4u) return nullptr;
    const UINT maxTex = (std::max<UINT>)(2048u, dc->GetMaximumBitmapSize());
    uint32_t uploadW = f.width, uploadH = f.height;
    const uint8_t* uploadPtr = f.bgraPremul.data();
    std::vector<uint8_t> scaled;
    if (f.width > maxTex || f.height > maxTex) {
        if (!downscale_bgra_box(f.bgraPremul, f.width, f.height, maxTex, uploadW, uploadH, scaled)) return nullptr;
        uploadPtr = scaled.data();
    }
    ComPtr<ID2D1Bitmap> bmp;
    const auto bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(dc->CreateBitmap(D2D1::SizeU(uploadW, uploadH), uploadPtr, uploadW * 4u, &bp, &bmp)) || !bmp) {
        return nullptr;
    }
    slot = bmp;
    key = img.path;
    if (!isPrev) mainBmpFrame_ = idx;
    return slot.Get();
}

ID2D1Bitmap* ViewerRenderer::ensure_thumb_bitmap(
    ID2D1DeviceContext5* dc, const std::wstring& path, const ThumbnailBitmap& tb) noexcept {
    if (auto it = thumbBmpMap_.find(path); it != thumbBmpMap_.end() && it->second->bmp) {
        thumbBmpLru_.splice(thumbBmpLru_.begin(), thumbBmpLru_, it->second);
        return it->second->bmp.Get();
    }
    if (tb.width == 0 || tb.height == 0 || tb.bgraPremul.size() < size_t(tb.width) * tb.height * 4u) return nullptr;
    ComPtr<ID2D1Bitmap> bmp;
    const auto bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(dc->CreateBitmap(D2D1::SizeU(tb.width, tb.height), tb.bgraPremul.data(), tb.width * 4u, &bp, &bmp)) || !bmp) {
        return nullptr;
    }
    try {
        if (auto it = thumbBmpMap_.find(path); it != thumbBmpMap_.end()) {
            thumbBmpLru_.erase(it->second);
            thumbBmpMap_.erase(it);
        }
        while (thumbBmpLru_.size() >= kMaxThumbCacheEntries) {
            thumbBmpMap_.erase(thumbBmpLru_.back().path);
            thumbBmpLru_.pop_back();
        }
        thumbBmpLru_.push_front(ThumbGpuEntry{path, bmp});
        thumbBmpMap_[path] = thumbBmpLru_.begin();
    } catch (...) {}
    return bmp.Get();
}

ID2D1Bitmap* ViewerRenderer::ensure_panorama_bitmap(
    ID2D1DeviceContext5* dc, const DecodedImage& img, const RenderFrameState& st) noexcept {
    if (img.frames.empty()) return nullptr;
    const auto& f = img.frames[0];
    size_t pixels = 0;
    if (validate_image_dimensions(f.width, f.height, &pixels) != DecodeErrorCode::None ||
        f.bgraPremul.size() < pixels * 4u) return nullptr;
    const uint32_t outW = std::clamp(static_cast<uint32_t>(st.viewW * 0.75f), 320u, 960u);
    const uint32_t outH = std::clamp(static_cast<uint32_t>(st.viewH * 0.75f), 180u, 540u);
    const size_t bytes = size_t(outW) * outH * 4u;
    if (panoBuf_.size() != bytes) {
        try { panoBuf_.resize(bytes); } catch (...) { return nullptr; }
    }
    const float kDegToRad = 3.14159265358979f / 180.0f;
    const float halfFovY = std::clamp(st.panoFovDeg, 20.0f, 122.0f) * 0.5f * kDegToRad;
    const float focal = 1.0f / std::tan(halfFovY);
    const float aspect = static_cast<float>(outW) / static_cast<float>(outH);
    const float cy = std::cos(st.panoYawRad), sy = std::sin(st.panoYawRad);
    const float cp = std::cos(st.panoPitchRad), sp = std::sin(st.panoPitchRad);
    constexpr float kTwoPi = 6.28318530717958f;
    constexpr float kPi = 3.14159265358979f;
    for (uint32_t y = 0; y < outH; ++y) {
        const float ny = (1.0f - (2.0f * (y + 0.5f) / outH));
        for (uint32_t x = 0; x < outW; ++x) {
            const float nx = (2.0f * (x + 0.5f) / outW - 1.0f) * aspect;
            // Camera ray (nx, ny, focal) -> pitch -> yaw.
            const float ry = ny * cp + focal * sp;
            const float rz0 = -ny * sp + focal * cp;
            const float wx = nx * cy + rz0 * sy;
            const float wz = -nx * sy + rz0 * cy;
            const float invLen = 1.0f / std::sqrt(wx * wx + ry * ry + wz * wz);
            const float dx = wx * invLen, dy = ry * invLen, dz = wz * invLen;
            float u = std::atan2(dx, dz) / kTwoPi + 0.5f;
            u = u - std::floor(u);
            const float v = std::clamp(0.5f - std::asin(std::clamp(dy, -1.0f, 1.0f)) / kPi, 0.0f, 1.0f);
            const uint32_t sx = (std::min)(f.width - 1u, static_cast<uint32_t>(u * f.width));
            const uint32_t syIdx = (std::min)(f.height - 1u, static_cast<uint32_t>(v * f.height));
            const size_t si = (size_t(syIdx) * f.width + sx) * 4u;
            const size_t di = (size_t(y) * outW + x) * 4u;
            std::memcpy(panoBuf_.data() + di, f.bgraPremul.data() + si, 4u);
        }
    }
    const auto bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (!panoBmp_ || panoBmp_->GetPixelSize().width != outW || panoBmp_->GetPixelSize().height != outH) {
        panoBmp_.Reset();
        if (FAILED(dc->CreateBitmap(D2D1::SizeU(outW, outH), panoBuf_.data(), outW * 4u, &bp, &panoBmp_))) return nullptr;
    } else {
        const D2D1_RECT_U rc{0, 0, outW, outH};
        (void)panoBmp_->CopyFromMemory(&rc, panoBuf_.data(), outW * 4u);
    }
    return panoBmp_.Get();
}

void ViewerRenderer::draw_panel(
    ID2D1DeviceContext5* dc, const RectF& r, float radius, const RenderFrameState& st,
    ID2D1Bitmap* backdropBmp, const coop::ui_d2d::AcrylicMaterial& mat,
    const coop::ui_d2d::ThemeTokens& th) noexcept {
    if (!brush_ || r.width() <= 0.0f || r.height() <= 0.0f) return;
    const D2D1_RECT_F dr = to_d2d(r);
    const D2D1_ROUNDED_RECT rr{dr, radius, radius};

    // Draw soft elevation shadow outside the glass clip so it never bleeds into tint.
    brush_->SetColor(mat.shadowFar);
    dc->FillRoundedRectangle(D2D1::RoundedRect(
        D2D1::RectF(dr.left - 3.0f, dr.top + 1.0f, dr.right + 3.0f, dr.bottom + 6.0f),
        radius + 3.0f, radius + 3.0f), brush_.Get());
    brush_->SetColor(mat.shadowNear);
    dc->FillRoundedRectangle(D2D1::RoundedRect(
        D2D1::RectF(dr.left - 1.0f, dr.top + 0.5f, dr.right + 1.0f, dr.bottom + 2.5f),
        radius + 1.0f, radius + 1.0f), brush_.Get());

    bool drewBlur = false;
    if (blurEffect_ && backdropBmp && st.image && st.image->ok()) {
        ComPtr<ID2D1Factory> factory;
        dc->GetFactory(&factory);
        ComPtr<ID2D1RoundedRectangleGeometry> clipGeom;
        if (factory && SUCCEEDED(factory->CreateRoundedRectangleGeometry(rr, &clipGeom)) && clipGeom) {
            dc->PushLayer(D2D1::LayerParameters(dr, clipGeom.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE), nullptr);
            brush_->SetColor(th.colors.bg);
            dc->FillRectangle(dr, brush_.Get());
            if (th.noise.enabled && !st.isSlideshow) (void)noiseBrush_.FillRect(dc, dr, th);
            const D2D1_SIZE_F bmpSz = backdropBmp->GetSize();
            if (bmpSz.width > 0.0f && bmpSz.height > 0.0f) {
                D2D1_MATRIX_3X2_F old{};
                dc->GetTransform(&old);
                if (st.isPanorama) {
                    const float sx = st.viewW / bmpSz.width;
                    const float sy = st.viewH / bmpSz.height;
                    (void)blurEffect_->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, 14.0f);
                    blurEffect_->SetInput(0, backdropBmp);
                    dc->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy) * old);
                    dc->DrawImage(blurEffect_.Get(), D2D1::Point2F(0.0f, 0.0f), D2D1_INTERPOLATION_MODE_LINEAR);
                    blurEffect_->SetInput(0, nullptr);
                } else {
                    const float iw = static_cast<float>(st.image->width);
                    const float ih = static_cast<float>(st.image->height);
                    const float drawW = iw * st.zoom * st.openScale;
                    const float drawH = ih * st.zoom * st.openScale;
                    const float cx = st.viewW * 0.5f + st.panX;
                    const float cy = st.viewH * 0.5f + st.panY;
                    const D2D1_RECT_F dest{cx - drawW * 0.5f, cy - drawH * 0.5f, cx + drawW * 0.5f, cy + drawH * 0.5f};
                    const auto xf = D2D1::Matrix3x2F::Scale(st.flipScaleX, st.flipScaleY, D2D1::Point2F(cx, cy)) *
                                    D2D1::Matrix3x2F::Rotation(st.rotDeg, D2D1::Point2F(cx, cy)) * old;
                    dc->SetTransform(xf);
                    if (st.image->hasAlpha && checkerBrush_) dc->FillRectangle(dest, checkerBrush_.Get());
                    const float sigma = std::clamp(16.0f / (std::max)(0.25f, st.zoom * st.openScale), 2.5f, 28.0f);
                    (void)blurEffect_->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, sigma);
                    blurEffect_->SetInput(0, backdropBmp);
                    const float sx = drawW / bmpSz.width;
                    const float sy = drawH / bmpSz.height;
                    dc->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy) *
                                     D2D1::Matrix3x2F::Translation(dest.left, dest.top) * xf);
                    dc->DrawImage(blurEffect_.Get(), D2D1::Point2F(0.0f, 0.0f), D2D1_INTERPOLATION_MODE_LINEAR);
                    blurEffect_->SetInput(0, nullptr);
                }
                dc->SetTransform(old);
                drewBlur = true;
            }
            dc->PopLayer();
        }
    }

    (void)coop::ui_d2d::DrawAcrylicPanel(
        dc, dr, mat, radius, &noiseBrush_, /*drawSoftShadow=*/false, /*useWin10Tint=*/!drewBlur);
}

void ViewerRenderer::draw_hud_button(
    ID2D1DeviceContext5* dc, IDWriteFactory* dw, const HudButton& b, bool hovered,
    const coop::ui_d2d::AcrylicMaterial& mat, const coop::ui_d2d::ThemeTokens& th) noexcept {
    if (!brush_) return;
    if (!b.label.empty() && b.customSvgPath.empty()) {
        coop::ui_d2d::GhostButtonSpec spec{b.libIcon, b.label};
        spec.focused = hud.focused == b.action;
        using State = coop::ui_d2d::GhostButtonState;
        (void)coop::ui_d2d::DrawGhostIconButton(dc, dw, &iconCache_, to_d2d(b.rect), spec, mat, th,
                                                hovered && hud.pressed == b.action ? State::Pressed :
                                                hovered ? State::Hovered : State::Normal);
        return;
    }
    const D2D1_ROUNDED_RECT rr{to_d2d(b.rect), mat.controlRadiusDip, mat.controlRadiusDip};
    if (hovered && hud.pressed == b.action) {
        brush_->SetColor(mat.pressFill);
        dc->FillRoundedRectangle(rr, brush_.Get());
    } else if (b.active) {
        brush_->SetColor(mat.selectedFill);
        dc->FillRoundedRectangle(rr, brush_.Get());
    } else if (hovered) {
        brush_->SetColor(mat.hoverFill);
        dc->FillRoundedRectangle(rr, brush_.Get());
    }
    if (hud.focused == b.action) {
        brush_->SetColor(mat.textSecondary);
        dc->DrawRoundedRectangle(rr, brush_.Get(), 1.5f);
    }
    const D2D1_COLOR_F fg = b.action == ToolbarAction::DeleteToRecycleBin && hovered
        ? coop::ui_d2d::GetToastDotColor(mat, coop::ui_d2d::ToastTone::Error) : mat.text;
    const float ix = b.label.empty() ? b.rect.cx() - 8.f : b.rect.left + 10.f;
    const D2D1_RECT_F ir{ix, b.rect.cy() - 8.f, ix + 16.f, b.rect.cy() + 8.f};
    if (!b.label.empty() && uiFormat_) {
        brush_->SetColor(fg);
        dc->DrawText(b.label.data(), static_cast<UINT32>(b.label.size()), uiFormat_.Get(),
                     D2D1::RectF(ir.right + 6.f, b.rect.cy() - 8.5f, b.rect.right - 4.f, b.rect.bottom),
                     brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    if (b.libIcon) {
        (void)iconCache_.DrawIcon(dc, *b.libIcon, ir, fg, 1.75f);
    } else if (!b.customSvgPath.empty()) {
        ComPtr<ID2D1PathGeometry> geo;
        if (SUCCEEDED(iconCache_.GetOrBuildCustomPath(b.customSvgPath, b.fillCustom, &geo)) && geo) {
            const float sx = (ir.right - ir.left) / 24.0f;
            const float sy = (ir.bottom - ir.top) / 24.0f;
            D2D1_MATRIX_3X2_F old{};
            dc->GetTransform(&old);
            dc->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy) * D2D1::Matrix3x2F::Translation(ir.left, ir.top) * old);
            brush_->SetColor(fg);
            if (b.fillCustom) dc->FillGeometry(geo.Get(), brush_.Get());
            else dc->DrawGeometry(geo.Get(), brush_.Get(), 1.8f / (std::max)(0.25f, sx));
            dc->SetTransform(old);
        }
    }
    if (b.active) {
        const float barW = mat.selectedBarWidthDip;
        const float barH = mat.selectedBarHeightDip;
        const float barX = b.rect.cx() - barW * 0.5f;
        const float barY = b.rect.bottom - barH - 1.5f;
        brush_->SetColor(mat.selectedBar);
        dc->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(barX, barY, barX + barW, barY + barH), barH * 0.5f, barH * 0.5f),
            brush_.Get());
    }
}

void ViewerRenderer::draw_info_card(
    ID2D1DeviceContext5* dc, const RenderFrameState& st, ID2D1Bitmap* backdropBmp,
    const coop::ui_d2d::AcrylicMaterial& mat, const coop::ui_d2d::ThemeTokens& th) noexcept {
    if (!brush_ || !uiFormat_ || !st.image) return;
    size_t rows = 0;
    const RectF r = compute_info_card_rect(st, &rows);
    const float rowH = 22.0f;
    draw_panel(dc, r, mat.cornerRadiusDip, st, backdropBmp, mat, th);
    brush_->SetColor(mat.text);
    const std::wstring hdr = coop::ui_d2d::ResolveHudText("viewer.info");
    if (titleFormat_) dc->DrawText(hdr.c_str(), static_cast<UINT32>(hdr.size()), titleFormat_.Get(),
                                   D2D1::RectF(r.left + 14.0f, r.top + 8.0f, r.right - 14.0f, r.top + 30.0f), brush_.Get());
    const auto& format = st.image->formatLabel;
    const auto dimensions = std::to_wstring(st.image->width) + L" × " + std::to_wstring(st.image->height) +
                            L" px    " + std::wstring(format.begin(), format.end());
    dc->DrawText(dimensions.c_str(), static_cast<UINT32>(dimensions.size()), uiFormat_.Get(),
                 D2D1::RectF(r.left + 14.f, r.top + 32.f, r.right - 14.f, r.top + 54.f),
                 brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    float y = r.top + 54.0f;
    for (size_t i = 0; i < rows; ++i) {
        const auto& e = st.image->exif[i];
        brush_->SetColor(mat.textMuted);
        dc->DrawText(e.label.c_str(), static_cast<UINT32>(e.label.size()), uiFormat_.Get(),
                     D2D1::RectF(r.left + 14.0f, y, r.left + 96.0f, y + rowH), brush_.Get());
        brush_->SetColor(mat.text);
        dc->DrawText(e.value.c_str(), static_cast<UINT32>(e.value.size()), uiFormat_.Get(),
                     D2D1::RectF(r.left + 98.0f, y, r.right - 12.0f, y + rowH), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        y += rowH;
    }
}

void ViewerRenderer::draw_error_card(
    ID2D1DeviceContext5* dc, const RenderFrameState& st,
    const coop::ui_d2d::AcrylicMaterial& mat, const coop::ui_d2d::ThemeTokens& th) noexcept {
    if (!brush_ || !uiFormat_) return;
    const float w = (std::min)(440.0f, st.viewW - 48.0f);
    const float h = 128.0f;
    const RectF r{(st.viewW - w) * 0.5f, (st.viewH - h) * 0.5f, (st.viewW + w) * 0.5f, (st.viewH + h) * 0.5f};
    draw_panel(dc, r, mat.cornerRadiusDip, st, nullptr, mat, th);
    ComPtr<ID2D1PathGeometry> warnGeo;
    if (SUCCEEDED(iconCache_.GetOrBuildCustomPath(svg::kWarning, false, &warnGeo)) && warnGeo) {
        D2D1_MATRIX_3X2_F old{}; dc->GetTransform(&old);
        dc->SetTransform(D2D1::Matrix3x2F::Scale(1.1f, 1.1f) * D2D1::Matrix3x2F::Translation(r.left + 20.0f, r.top + 24.0f) * old);
        brush_->SetColor(th.colors.accent);
        dc->DrawGeometry(warnGeo.Get(), brush_.Get(), 1.8f);
        dc->SetTransform(old);
    }
    if (titleFormat_) {
        brush_->SetColor(th.colors.text);
        dc->DrawText(st.errorTitle.c_str(), static_cast<UINT32>(st.errorTitle.size()), titleFormat_.Get(),
                     D2D1::RectF(r.left + 58.0f, r.top + 22.0f, r.right - 18.0f, r.top + 50.0f), brush_.Get());
    }
    brush_->SetColor(th.colors.text2);
    ComPtr<IDWriteTextFormat> wrapFmt;
    if (SUCCEEDED(uiFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP))) {
        dc->DrawText(st.errorDetail.c_str(), static_cast<UINT32>(st.errorDetail.size()), uiFormat_.Get(),
                     D2D1::RectF(r.left + 22.0f, r.top + 60.0f, r.right - 22.0f, r.bottom - 16.0f), brush_.Get());
        (void)uiFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
}

void ViewerRenderer::draw_badge(
    ID2D1DeviceContext5* dc, IDWriteFactory* dw, const std::wstring& text,
    float cx, float cy, float alpha, const coop::ui_d2d::ThemeTokens& th, float dpiScale) noexcept {
    if (!dw || text.empty() || alpha <= 0.01f) return;
    coop::ui_d2d::PillStyle ps;
    ps.paddingLeftDip = 12.0f; ps.paddingRightDip = 12.0f; ps.minHeightDip = 28.0f;
    ps.labelFontSizeDip = 12.5f; ps.dpiScale = dpiScale;
    coop::ui_d2d::PillContent pc{std::nullopt, text, L""};
    coop::ui_d2d::PillMetrics pm{};
    if (FAILED(coop::ui_d2d::MeasureDynamicPill(dw, pc, ps, th, &pm))) return;
    const float viewW = activeState_ ? activeState_->viewW : 1280.0f;
    const float half = pm.widthDip * 0.5f + 8.0f;
    const float clampedCx = std::clamp(cx, half, (std::max)(half, viewW - half));
    dc->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                        D2D1::IdentityMatrix(), std::clamp(alpha, 0.0f, 1.0f)), nullptr);
    (void)coop::ui_d2d::DrawDynamicPill(dc, dw, &iconCache_, pc, pm, ps, th,
                                         D2D1::Point2F(clampedCx - pm.widthDip * 0.5f, cy - pm.heightDip * 0.5f),
                                         coop::ui_d2d::PillVisualState::Normal);
    dc->PopLayer();
}

void ViewerRenderer::draw_loading_indicator(
    ID2D1DeviceContext5* dc, IDWriteFactory* dw, const RenderFrameState& st,
    ID2D1Bitmap* backdropBmp, const coop::ui_d2d::AcrylicMaterial& mat,
    const coop::ui_d2d::ThemeTokens& th) noexcept {
    if (!brush_ || !uiFormat_ || !st.isLoading || st.loadingAlpha <= 0.01f) return;
    const auto label = coop::ui_d2d::ResolveHudText("viewer.loading");
    float textW = 68.0f;
    if (dw) {
        ComPtr<IDWriteTextLayout> layout;
        if (SUCCEEDED(dw->CreateTextLayout(label.c_str(), static_cast<UINT32>(label.size()),
                                           uiFormat_.Get(), 400.0f, 36.0f, &layout)) && layout) {
            DWRITE_TEXT_METRICS tm{};
            if (SUCCEEDED(layout->GetMetrics(&tm))) textW = std::ceil(tm.widthIncludingTrailingWhitespace);
        }
    }
    const float pillW = 14.0f + 18.0f + 8.0f + textW + 14.0f;
    const float pillH = 36.0f;
    const float cx = st.viewW * 0.5f;
    const bool hasImg = st.image && st.image->ok();
    const float cy = hasImg ? (st.layout.topBar.bottom + 28.0f) : (st.viewH * 0.5f);
    const RectF r{cx - pillW * 0.5f, cy - pillH * 0.5f, cx + pillW * 0.5f, cy + pillH * 0.5f};

    dc->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                        D2D1::IdentityMatrix(), std::clamp(st.loadingAlpha, 0.0f, 1.0f)), nullptr);
    draw_panel(dc, r, pillH * 0.5f, st, backdropBmp, mat, th);

    const float spCx = r.left + 23.0f;
    const float spCy = r.cy();
    const float rad = 7.5f;
    brush_->SetColor(mat.outerBorder);
    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(spCx, spCy), rad, rad), brush_.Get(), 2.0f);

    ComPtr<ID2D1Factory> factory;
    dc->GetFactory(&factory);
    ComPtr<ID2D1PathGeometry> arcGeo;
    if (factory && SUCCEEDED(factory->CreatePathGeometry(&arcGeo)) && arcGeo) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(arcGeo->Open(&sink)) && sink) {
            constexpr float kPi = 3.14159265358979f;
            const float a0 = st.loadingPhase * 6.28318530717958f;
            const float a1 = a0 + 1.35f * kPi;
            const D2D1_POINT_2F p0{spCx + std::cos(a0) * rad, spCy + std::sin(a0) * rad};
            const D2D1_POINT_2F p1{spCx + std::cos(a1) * rad, spCy + std::sin(a1) * rad};
            sink->BeginFigure(p0, D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddArc(D2D1::ArcSegment(p1, D2D1::SizeF(rad, rad), 0.0f,
                                          D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            if (SUCCEEDED(sink->Close())) {
                ComPtr<ID2D1StrokeStyle> roundCap;
                const D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
                    D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_FLAT,
                    D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_SOLID, 0.0f);
                (void)factory->CreateStrokeStyle(sp, nullptr, 0, &roundCap);
                brush_->SetColor(mat.accentColor);
                dc->DrawGeometry(arcGeo.Get(), brush_.Get(), 2.2f, roundCap.Get());
            }
        }
    }
    brush_->SetColor(mat.text);
    dc->DrawText(label.c_str(), static_cast<UINT32>(label.size()), uiFormat_.Get(),
                 D2D1::RectF(r.left + 40.0f, r.top, r.right - 12.0f, r.bottom),
                 brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    dc->PopLayer();
}

void ViewerRenderer::draw_minimap(
    ID2D1DeviceContext5* dc, const RenderFrameState& st, ID2D1Bitmap* bmp,
    const coop::ui_d2d::AcrylicMaterial& mat, const coop::ui_d2d::ThemeTokens& th) noexcept {
    if (!bmp || !st.image || !brush_) return;
    const RectF infoR = st.showInfo ? compute_info_card_rect(st) : RectF{};
    const RectF r = compute_minimap_rect(st, infoR.bottom, infoR.left);
    if (r.width() <= 0.0f || r.height() <= 0.0f) return;
    const float iw = static_cast<float>(st.image->width);
    const float ih = static_cast<float>(st.image->height);
    const float scaledW = iw * st.zoom, scaledH = ih * st.zoom;
    const float mw = r.width(), mh = r.height();
    draw_panel(dc, RectF{r.left - 4, r.top - 4, r.right + 4, r.bottom + 4}, mat.controlRadiusDip + 2.0f, st, bmp, mat, th);
    dc->DrawBitmap(bmp, to_d2d(r), 0.92f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    const float vw = (std::min)(mw, mw * (st.viewW / scaledW));
    const float vh = (std::min)(mh, mh * (st.viewH / scaledH));
    const float cx = r.cx() - (st.panX / scaledW) * mw;
    const float cy = r.cy() - (st.panY / scaledH) * mh;
    const D2D1_RECT_F vr{std::clamp(cx - vw * 0.5f, r.left, r.right - vw),
                         std::clamp(cy - vh * 0.5f, r.top, r.bottom - vh),
                         std::clamp(cx - vw * 0.5f, r.left, r.right - vw) + vw,
                         std::clamp(cy - vh * 0.5f, r.top, r.bottom - vh) + vh};
    brush_->SetColor(th.colors.accent);
    dc->DrawRectangle(vr, brush_.Get(), 1.8f);
}

void ViewerRenderer::draw_impl(
    ID2D1DeviceContext5* dc, IDWriteFactory* dw, uint64_t gen,
    const RenderFrameState& st) noexcept {
    const auto& th = coop::ui_d2d::GetThemeTokens(st.accent, st.mode);
    const auto& mat = coop::ui_d2d::GetAcrylicMaterial(th);
    sync_device(dc, dw, gen, th);
    if (!brush_) return;

    D2D1_COLOR_F bg = st.isSlideshow
        ? (st.mode == coop::ui_d2d::ResolvedThemeMode::Dark ? coop::ui_d2d::Rgba8(18, 18, 19, 1.0f) : th.colors.bg)
        : th.colors.bg;
    dc->Clear(bg);
    if (th.noise.enabled && !st.isSlideshow) {
        (void)noiseBrush_.FillRect(dc, D2D1::RectF(0, 0, st.viewW, st.viewH), th);
    }

    ID2D1Bitmap* mainBmp = nullptr;
    if (st.image && st.image->ok()) {
        mainBmp = st.isPanorama ? ensure_panorama_bitmap(dc, *st.image, st) : ensure_bitmap(dc, *st.image, st.animFrameIdx, false);
    }
    if (mainBmp && st.image) {
        if (st.isPanorama) {
            dc->DrawBitmap(mainBmp, D2D1::RectF(0, 0, st.viewW, st.viewH), st.openAlpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        } else {
            const float iw = static_cast<float>(st.image->width);
            const float ih = static_cast<float>(st.image->height);
            const float drawW = iw * st.zoom * st.openScale;
            const float drawH = ih * st.zoom * st.openScale;
            const float cx = st.viewW * 0.5f + st.panX;
            const float cy = st.viewH * 0.5f + st.panY;
            const D2D1_RECT_F dest{cx - drawW * 0.5f, cy - drawH * 0.5f, cx + drawW * 0.5f, cy + drawH * 0.5f};

            D2D1_MATRIX_3X2_F old{};
            dc->GetTransform(&old);
            const auto xf = D2D1::Matrix3x2F::Scale(st.flipScaleX, st.flipScaleY, D2D1::Point2F(cx, cy)) *
                            D2D1::Matrix3x2F::Rotation(st.rotDeg, D2D1::Point2F(cx, cy)) * old;
            dc->SetTransform(xf);

            // Dual-layer ambient + contact photo shadow.
            if (!st.isSlideshow) {
                brush_->SetColor(D2D1::ColorF(0, 0, 0, kShadowAmbientOpacity * 0.25f * st.openAlpha));
                dc->FillRoundedRectangle(D2D1::RoundedRect(
                    D2D1::RectF(dest.left - 10, dest.top - 4 + kShadowAmbientOffsetYDip, dest.right + 10, dest.bottom + 10 + kShadowAmbientOffsetYDip), 4, 4), brush_.Get());
                brush_->SetColor(D2D1::ColorF(0, 0, 0, kShadowContactOpacity * 0.35f * st.openAlpha));
                dc->FillRoundedRectangle(D2D1::RoundedRect(
                    D2D1::RectF(dest.left - 2, dest.top + kShadowContactOffsetYDip, dest.right + 2, dest.bottom + 3 + kShadowContactOffsetYDip), 2, 2), brush_.Get());
            }
            if (st.image->hasAlpha && checkerBrush_) dc->FillRectangle(dest, checkerBrush_.Get());
            if (st.prevImage && st.crossfade < 0.999f) {
                if (ID2D1Bitmap* pb = ensure_bitmap(dc, *st.prevImage, 0, true)) {
                    dc->DrawBitmap(pb, dest, (1.0f - st.crossfade) * st.openAlpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
            } else if (prevBmp_) {
                prevBmp_.Reset();
                prevBmpKey_.clear();
            }
            const auto interp = st.zoom >= 3.0f ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR;
            dc->DrawBitmap(mainBmp, dest, st.crossfade * st.openAlpha, interp);
            dc->SetTransform(old);
        }
    } else {
        if (mainBmp_ || prevBmp_) reset_image_bitmap();
        if (!st.errorTitle.empty()) draw_error_card(dc, st, mat, th);
    }

    if (st.hudVisible && !st.isSlideshow && st.hudOpacity > 0.f) {
        if (st.hudOpacity < 1.f) {
            auto layer = D2D1::LayerParameters1();
            layer.opacity = st.hudOpacity;
            dc->PushLayer(layer, nullptr);
        }
        draw_panel(dc, st.layout.topBar, mat.cornerRadiusDip, st, mainBmp, mat, th);
        draw_panel(dc, st.layout.bottomBar, mat.cornerRadiusDip, st, mainBmp, mat, th);
        if (st.layout.animBar.width() > 0.0f) {
            draw_panel(dc, st.layout.animBar, mat.cornerRadiusDip, st, mainBmp, mat, th);
            const RectF tr{st.layout.animScrubber.left, st.layout.animScrubber.cy() - 2.0f,
                           st.layout.animScrubber.right, st.layout.animScrubber.cy() + 2.0f};
            brush_->SetColor(mat.outerBorder);
            dc->FillRoundedRectangle(D2D1::RoundedRect(to_d2d(tr), 2, 2), brush_.Get());
            const float prog = (st.image && st.image->frames.size() > 1u)
                ? static_cast<float>(st.animFrameIdx) / static_cast<float>(st.image->frames.size() - 1u) : 0.0f;
            const RectF fr{tr.left, tr.top, tr.left + tr.width() * prog, tr.bottom};
            brush_->SetColor(mat.accentColor);
            dc->FillRoundedRectangle(D2D1::RoundedRect(to_d2d(fr), 2, 2), brush_.Get());
            if (percentFormat_ && st.layout.animFrameRect.width() > 0.0f && st.image && !st.image->frames.empty()) {
                wchar_t fbuf[24]{};
                std::swprintf(fbuf, 24, L"%zu/%zu", (std::min)(st.animFrameIdx + 1u, st.image->frames.size()), st.image->frames.size());
                brush_->SetColor(mat.textSecondary);
                dc->DrawText(fbuf, static_cast<UINT32>(std::wcslen(fbuf)), percentFormat_.Get(),
                             to_d2d(st.layout.animFrameRect), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }
        for (const auto& sep : st.layout.separators) {
            (void)coop::ui_d2d::DrawAcrylicSeparator(dc, to_d2d(sep), true, mat, 4.0f);
        }
        // Title pill (icon + filename + optional fallback/dimensions badge).
        if (st.layout.titleMetrics.widthDip > 0.0f && uiFormat_) {
            (void)iconCache_.DrawIcon(dc, coop::ui_d2d::IconId::ToolPhotoViewer,
                D2D1::RectF(st.layout.titleRect.left + 4.0f, st.layout.titleRect.cy() - 8.0f,
                            st.layout.titleRect.left + 20.0f, st.layout.titleRect.cy() + 8.0f), mat.accentColor, 1.8f);
            brush_->SetColor(mat.text);
            const auto language = coop::ui_d2d::CurrentAppearance().language;
            const bool rtl = coop::ui_d2d::IsRtlHudLanguage(language);
            auto label = coop::ui_d2d::ResolveHudText("viewer.title", language);
            if (st.image) {
                const size_t sep = st.image->path.find_last_of(L"\\/");
                label = (sep == std::wstring::npos) ? st.image->path : st.image->path.substr(sep + 1);
                if (rtl) label = L"\u2068" + label + L"\u2069";
                if (st.image->isSnapshotFallback)
                    label += L"  [" + coop::ui_d2d::ResolveHudText("viewer.preview", language) + L"]";
            }
            dc->DrawText(label.c_str(), static_cast<UINT32>(label.size()), uiFormat_.Get(),
                         D2D1::RectF(st.layout.titleRect.left + 26.0f, st.layout.titleRect.cy() - 8.5f,
                                     st.layout.titleRect.right - 4.0f, st.layout.titleRect.bottom),
                         brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        if (percentFormat_ && st.layout.zoomReadout.width() > 0.f) {
            wchar_t percent[16]{};
            std::swprintf(percent, 16, L"%d%%", static_cast<int>(std::lround(st.zoom * 100.f)));
            const auto box = to_d2d(st.layout.zoomReadout);
            const bool reset = st.hoveredAction == ToolbarAction::ToggleActualSize;
            brush_->SetColor(reset ? mat.hoverFill : th.colors.tile);
            dc->FillRoundedRectangle(D2D1::RoundedRect(box, mat.controlRadiusDip, mat.controlRadiusDip), brush_.Get());
            brush_->SetColor(mat.text);
            dc->DrawText(percent, static_cast<UINT32>(std::wcslen(percent)), percentFormat_.Get(), box,
                         brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        const HudButton* pendingTip = nullptr;
        for (const auto& b : st.layout.buttons) {
            draw_hud_button(dc, dw, b, b.action == st.hoveredAction, mat, th);
            if (!b.compactHint.empty() && (b.action == st.hoveredAction || b.action == hud.focused)) {
                pendingTip = &b;
            }
        }
        for (const auto& slot : st.layout.filmstripItems) {
            const bool active = slot.index == st.currentIndex;
            const D2D1_ROUNDED_RECT rr{to_d2d(slot.rect), mat.controlRadiusDip, mat.controlRadiusDip};
            brush_->SetColor(th.colors.tile);
            dc->FillRoundedRectangle(rr, brush_.Get());
            if (slot.index < st.siblings.size()) {
                if (auto it = st.thumbs.find(st.siblings[slot.index]); it != st.thumbs.end() && it->second) {
                    if (ID2D1Bitmap* tb = ensure_thumb_bitmap(dc, st.siblings[slot.index], *it->second)) {
                        dc->DrawBitmap(tb, to_d2d(slot.rect), active ? 1.0f : 0.62f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    }
                }
            }
            brush_->SetColor(active ? mat.accentColor : mat.outerBorder);
            dc->DrawRoundedRectangle(rr, brush_.Get(), active ? 2.0f : 1.0f);
        }
        if (mainBmp && !st.isPanorama) draw_minimap(dc, st, mainBmp, mat, th);
        if (st.hudOpacity < 1.f) dc->PopLayer();
        if (st.showInfo) draw_info_card(dc, st, mainBmp, mat, th);
        if (pendingTip) {
            const float lowerEdge = st.layout.animBar.width() > 0.f ? st.layout.animBar.top : st.layout.bottomBar.top;
            const bool isTop = pendingTip->rect.top < st.layout.topBar.bottom;
            float tipX = pendingTip->rect.cx();
            float tipY = isTop ? (st.layout.topBar.bottom + 22.f) : (lowerEdge - 22.f);
            if (isTop && st.showInfo && st.image) {
                const RectF infoR = compute_info_card_rect(st);
                if (tipX > infoR.left - 80.f) tipX = (std::max)(80.f, infoR.left - 96.f);
            }
            draw_badge(dc, dw, pendingTip->compactHint, tipX, tipY, st.hudOpacity, th, st.dpiScale);
        }
    } else if (st.hudVisible && !st.isSlideshow && st.showInfo) {
        draw_info_card(dc, st, mainBmp, mat, th);
    }
    if (st.isLoading && st.loadingAlpha > 0.01f) {
        draw_loading_indicator(dc, dw, st, mainBmp, mat, th);
    }

    if (st.isFullscreen || st.hoveredClose) {
        const RectF cr{st.layout.closeCorner.right - 34.0f, st.layout.closeCorner.top + 6.0f,
                       st.layout.closeCorner.right - 6.0f, st.layout.closeCorner.top + 34.0f};
        if (st.hoveredClose) {
            brush_->SetColor(coop::ui_d2d::Rgba8(209, 52, 56, 0.90f));
            dc->FillRoundedRectangle(D2D1::RoundedRect(to_d2d(cr), th.radii.control, th.radii.control), brush_.Get());
        }
        (void)iconCache_.DrawIcon(dc, coop::ui_d2d::IconId::ActClose,
            D2D1::RectF(cr.left + 6, cr.top + 6, cr.right - 6, cr.bottom - 6),
            st.hoveredClose ? coop::ui_d2d::Rgba8(255, 255, 255) : th.colors.text2, 1.8f);
    }

    if (st.zoomBadgeAlpha > 0.01f) {
        wchar_t buf[32]{};
        std::swprintf(buf, 32, L"%d%%", static_cast<int>(std::lround(st.zoom * 100.0f)));
        draw_badge(dc, dw, buf, st.viewW * 0.5f, st.viewH * 0.5f, st.zoomBadgeAlpha, th, st.dpiScale);
    }
    if (st.toastAlpha > 0.01f && !st.toastText.empty()) {
        draw_badge(dc, dw, st.toastText, st.viewW * 0.5f, st.layout.topBar.bottom + 26.0f, st.toastAlpha, th, st.dpiScale);
    }
}

} // namespace coop::viewer

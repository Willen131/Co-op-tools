// Layer: L2 libs/ui_d2d (Visual Primitives & Floating HUD Engine)
// Role: Procedural 64x64 paper-grain noise tile generator and wrapping ID2D1BitmapBrush cache.
// Dependencies: NoiseBrush.h, d2d1.h.
// Thread Affinity: Generator is stateless/thread-safe; PaperNoiseBrush is UI-Thread affine.
// Ownership: ComPtr<ID2D1Bitmap> and ComPtr<ID2D1BitmapBrush>; Reset() releases safely.
// Invariants: Exact 64x64 BGRA8 premultiplied texture; zero chromatic color cast; zero disk I/O.

#include "coop/ui_d2d/NoiseBrush.h"

#include <algorithm>
#include <cmath>

namespace coop::ui_d2d {
namespace {

constexpr uint32_t XorShift32(uint32_t& state) noexcept {
    uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

} // namespace

std::array<uint8_t, kPaperNoiseByteCount> GeneratePaperNoise64x64(
    bool isDarkMode, uint32_t seed) noexcept {
    std::array<uint8_t, kPaperNoiseByteCount> pixels{};
    uint32_t rng = seed == 0u ? 0xC00B2026u : seed;

    // 3-sample triangular/pseudo-Gaussian distribution for organic fine paper grain.
    for (size_t i = 0; i < kPaperNoiseTileSize * kPaperNoiseTileSize; ++i) {
        const float u1 = static_cast<float>(XorShift32(rng) & 0xFFFFu) / 65535.0f;
        const float u2 = static_cast<float>(XorShift32(rng) & 0xFFFFu) / 65535.0f;
        const float u3 = static_cast<float>(XorShift32(rng) & 0xFFFFu) / 65535.0f;
        const float grain = (u1 + u2 + u3) / 3.0f; // [0, 1] centered at 0.5

        // Light mode (multiply-style dark specks): warm dark charcoal grain with varied alpha.
        // Dark mode (screen-style light specks): warm ivory grain with varied alpha.
        const float intensity = std::clamp(std::abs(grain - 0.5f) * 2.4f, 0.0f, 1.0f);
        const uint8_t alpha = static_cast<uint8_t>(std::lround(intensity * 255.0f));
        const uint8_t baseR = isDarkMode ? 246u : 28u;
        const uint8_t baseG = isDarkMode ? 243u : 26u;
        const uint8_t baseB = isDarkMode ? 236u : 23u;

        // Premultiply for DXGI_FORMAT_B8G8R8A8_UNORM + D2D1_ALPHA_MODE_PREMULTIPLIED.
        const auto premul = [alpha](uint8_t c) noexcept -> uint8_t {
            return static_cast<uint8_t>((static_cast<uint32_t>(c) * alpha + 127u) / 255u);
        };

        const size_t off = i * 4u;
        pixels[off + 0u] = premul(baseB);
        pixels[off + 1u] = premul(baseG);
        pixels[off + 2u] = premul(baseR);
        pixels[off + 3u] = alpha;
    }
    return pixels;
}

HRESULT PaperNoiseBrush::EnsureReady(ID2D1RenderTarget* rt, const ThemeTokens& theme) noexcept {
    if (rt == nullptr) {
        return E_INVALIDARG;
    }
    if (!theme.noise.enabled || theme.noise.opacity <= 0.0f) {
        Reset();
        return S_OK;
    }

    Microsoft::WRL::ComPtr<IUnknown> targetIdentity;
    HRESULT hr = rt->QueryInterface(IID_PPV_ARGS(&targetIdentity));
    if (FAILED(hr)) {
        return hr;
    }

    const bool targetChanged = (boundTargetIdentity_.Get() != targetIdentity.Get());
    const bool modeChanged = (cachedMode_ != theme.mode);
    if (!targetChanged && !modeChanged && brush_ != nullptr) {
        if (cachedOpacity_ != theme.noise.opacity) {
            brush_->SetOpacity(theme.noise.opacity);
            cachedOpacity_ = theme.noise.opacity;
        }
        return S_OK;
    }

    Reset();

    const bool isDark = (theme.mode == ResolvedThemeMode::Dark);
    const auto pixels = GeneratePaperNoise64x64(isDark);
    const D2D1_SIZE_U size = D2D1::SizeU(kPaperNoiseTileSize, kPaperNoiseTileSize);
    const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f);

    Microsoft::WRL::ComPtr<ID2D1Bitmap> bmp;
    hr = rt->CreateBitmap(size, pixels.data(), kPaperNoiseTileSize * 4u, props, &bmp);
    if (FAILED(hr)) {
        return hr;
    }

    const D2D1_BITMAP_BRUSH_PROPERTIES brushProps = D2D1::BitmapBrushProperties(
        D2D1_EXTEND_MODE_WRAP,
        D2D1_EXTEND_MODE_WRAP,
        D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    const D2D1_BRUSH_PROPERTIES baseProps = D2D1::BrushProperties(theme.noise.opacity);

    Microsoft::WRL::ComPtr<ID2D1BitmapBrush> brush;
    hr = rt->CreateBitmapBrush(bmp.Get(), brushProps, baseProps, &brush);
    if (FAILED(hr)) {
        return hr;
    }

    boundTargetIdentity_ = std::move(targetIdentity);
    bitmap_ = std::move(bmp);
    brush_ = std::move(brush);
    cachedMode_ = theme.mode;
    cachedOpacity_ = theme.noise.opacity;
    return S_OK;
}

HRESULT PaperNoiseBrush::FillRect(
    ID2D1RenderTarget* rt, D2D1_RECT_F rect, const ThemeTokens& theme) noexcept {
    if (rt == nullptr) {
        return E_INVALIDARG;
    }
    if (!theme.noise.enabled || theme.noise.opacity <= 0.0f) {
        Reset();
        return S_OK;
    }
    const HRESULT hr = EnsureReady(rt, theme);
    if (FAILED(hr)) {
        return hr;
    }
    if (brush_ != nullptr) {
        rt->FillRectangle(rect, brush_.Get());
    }
    return S_OK;
}

void PaperNoiseBrush::Reset() noexcept {
    brush_.Reset();
    bitmap_.Reset();
    boundTargetIdentity_.Reset();
    cachedOpacity_ = 0.0f;
}

} // namespace coop::ui_d2d

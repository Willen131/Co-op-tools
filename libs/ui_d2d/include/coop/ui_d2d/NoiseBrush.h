#pragma once
// Layer: L2 libs/ui_d2d (Visual Primitives & Floating HUD Engine)
// Role: Procedural 64x64 paper-grain noise texture generator and D2D wrapping ID2D1BitmapBrush cache.
// Dependencies: d2d1.h, wrl/client.h, ThemeTokens.h.
// Thread Affinity: GeneratePaperNoise64x64 is thread-safe; PaperNoiseBrush is UI-Thread affine.
// Ownership: Owns device-dependent ComPtr<ID2D1Bitmap> and ComPtr<ID2D1BitmapBrush>; Reset() on loss.
// Invariants: Deterministic 64x64 premultiplied BGRA8 tile; zero disk I/O; zero bare Release().

#include <d2d1.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>

#include "coop/ui_d2d/ThemeTokens.h"

namespace coop::ui_d2d {

inline constexpr uint32_t kPaperNoiseTileSize = 64;
inline constexpr size_t kPaperNoiseByteCount = kPaperNoiseTileSize * kPaperNoiseTileSize * 4;

[[nodiscard]] std::array<uint8_t, kPaperNoiseByteCount> GeneratePaperNoise64x64(
    bool isDarkMode, uint32_t seed = 0xC00B2026u) noexcept;

class PaperNoiseBrush {
public:
    PaperNoiseBrush() = default;

    HRESULT EnsureReady(ID2D1RenderTarget* rt, const ThemeTokens& theme) noexcept;
    HRESULT FillRect(ID2D1RenderTarget* rt, D2D1_RECT_F rect, const ThemeTokens& theme) noexcept;
    void Reset() noexcept;

    [[nodiscard]] bool IsReady() const noexcept { return brush_ != nullptr; }
    [[nodiscard]] ID2D1BitmapBrush* GetBrush() const noexcept { return brush_.Get(); }
    [[nodiscard]] ResolvedThemeMode CachedMode() const noexcept { return cachedMode_; }

private:
    Microsoft::WRL::ComPtr<IUnknown> boundTargetIdentity_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap_;
    Microsoft::WRL::ComPtr<ID2D1BitmapBrush> brush_;
    ResolvedThemeMode cachedMode_ = ResolvedThemeMode::Light;
    float cachedOpacity_ = 0.0f;
};

} // namespace coop::ui_d2d

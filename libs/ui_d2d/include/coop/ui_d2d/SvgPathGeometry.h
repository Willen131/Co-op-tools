#pragma once
// Layer: L2 libs/ui_d2d (Visual Primitives & Floating HUD Engine)
// Role: SVG 1.1 path parser to ID2D1PathGeometry and device-independent geometry cache renderer.
// Dependencies: d2d1.h, wrl/client.h, IconRegistry.h, ThemeTokens.h.
// Thread Affinity: UI-Thread (Direct2D factory / render target affinity).
// Ownership: Owns ComPtr<ID2D1PathGeometry> and ComPtr<ID2D1StrokeStyle> bound to ID2D1Factory.
// Invariants: Zero bare Release(); supports full SVG path grammar M/L/H/V/C/S/Q/T/A/Z (abs+rel).

#include <d2d1.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "coop/ui_d2d/IconRegistry.h"
#include "coop/ui_d2d/ThemeTokens.h"

namespace coop::ui_d2d {

struct SvgPathBuildResult {
    HRESULT hr = E_FAIL;
    uint32_t commandCount = 0;
    uint32_t figureCount = 0;
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> geometry;

    [[nodiscard]] bool Succeeded() const noexcept { return SUCCEEDED(hr) && geometry != nullptr; }
};

[[nodiscard]] SvgPathBuildResult ParseSvgPathToD2D(
    ID2D1Factory* factory,
    std::string_view svgPathData,
    D2D1_FIGURE_BEGIN figureBegin = D2D1_FIGURE_BEGIN_HOLLOW) noexcept;

class SvgIconCache {
public:
    SvgIconCache() = default;
    explicit SvgIconCache(ID2D1Factory* factory) noexcept;

    HRESULT Initialize(ID2D1Factory* factory) noexcept;
    void Reset() noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return factory_ != nullptr; }

    HRESULT GetOrBuildIcon(IconId id, std::vector<Microsoft::WRL::ComPtr<ID2D1PathGeometry>>* outPaths) noexcept;
    HRESULT GetOrBuildCustomPath(
        std::string_view svgPathData,
        bool filled,
        ID2D1PathGeometry** outGeometry) noexcept;

    HRESULT DrawIcon(
        ID2D1RenderTarget* rt,
        IconId id,
        D2D1_RECT_F destRect,
        D2D1_COLOR_F color,
        float strokeWidth = 1.85f) noexcept;

    HRESULT DrawBrandBadge(
        ID2D1RenderTarget* rt,
        D2D1_RECT_F destRect,
        const ThemeTokens& tokens) noexcept;

    [[nodiscard]] size_t CachedIconCount() const noexcept;
    [[nodiscard]] size_t CachedCustomPathCount() const noexcept { return customCache_.size(); }

private:
    struct CachedIconEntry {
        bool built = false;
        std::vector<Microsoft::WRL::ComPtr<ID2D1PathGeometry>> paths;
    };

    HRESULT EnsureIconBuilt(IconId id, const CachedIconEntry** outEntry) noexcept;

    struct BrandPaths {
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> keycap;
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> letterC;
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> letterO;
    };
    BrandPaths brand_;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory_;
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle> roundStroke_;
    std::array<CachedIconEntry, static_cast<size_t>(IconId::Count)> iconCache_{};
    std::unordered_map<std::string, Microsoft::WRL::ComPtr<ID2D1PathGeometry>> customCache_;
};

} // namespace coop::ui_d2d

#pragma once
// Purpose: Direct2D 1.3 renderer with Clay/Blue x Light/Dark themes and SVG icons.
// Entry: ViewerRenderer, RenderFrameState.
// Layer: L5 ui_host
// Thread: UI-Thread only (owns CompositionHost, D2D bitmaps and SvgIconCache).
// Ownership: 100% ComPtr; auto-rebuilds device resources on generation change.
// License: GPL-3.0

#include <coop/platform_win.h>
#include <coop/ui_d2d/Acrylic.h>
#include <coop/ui_d2d/NoiseBrush.h>
#include <coop/ui_d2d/SvgPathGeometry.h>
#include <coop/ui_d2d/ThemeTokens.h>
#include <d2d1_3.h>
#include <d2d1effects.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "viewer_layout.h"
#include "viewer_types.h"

namespace coop::viewer {

struct RenderFrameState {
    float viewW = 1280.0f;
    float viewH = 720.0f;
    float dpiScale = 1.0f;
    coop::ui_d2d::ThemeAccent accent = coop::ui_d2d::ThemeAccent::Clay;
    coop::ui_d2d::ResolvedThemeMode mode = coop::ui_d2d::ResolvedThemeMode::Light;
    bool hudVisible = true;
    float hudOpacity = 1.f;
    bool isFullscreen = false;
    bool isSlideshow = false;
    bool isPanorama = false;
    float panoYawRad = 0.0f;
    float panoPitchRad = 0.0f;
    float panoFovDeg = 75.0f;
    float zoom = 1.0f;
    float panX = 0.0f;
    float panY = 0.0f;
    float rotDeg = 0.0f;
    float flipScaleX = 1.0f;
    float flipScaleY = 1.0f;
    float openAlpha = 1.0f;
    float openScale = 1.0f;
    float zoomBadgeAlpha = 0.0f;
    bool showInfo = false;
    bool isLoading = false;
    float loadingAlpha = 0.0f;
    float loadingPhase = 0.0f;
    std::shared_ptr<DecodedImage> image;
    std::shared_ptr<DecodedImage> prevImage;
    float crossfade = 1.0f;
    size_t animFrameIdx = 0;
    size_t currentIndex = 0;
    const std::vector<std::wstring>& siblings;
    const std::unordered_map<std::wstring, std::shared_ptr<ThumbnailBitmap>>& thumbs;
    RenderFrameState(decltype(siblings) paths, decltype(thumbs) cache) : siblings(paths), thumbs(cache) {}
    ViewerLayout layout;
    ToolbarAction hoveredAction = ToolbarAction::None;
    bool hoveredClose = false;
    std::wstring errorTitle;
    std::wstring errorDetail;
    std::wstring toastText;
    float toastAlpha = 0.0f;
};

// One deadline per viewer. No periodic wakeups after the fade has finished.
struct HudVisibility {
    using Clock = std::chrono::steady_clock;
    Clock::time_point fadeStart = Clock::now() + std::chrono::milliseconds(1800);
    float opacity = 1.f;
    ToolbarAction focused = ToolbarAction::None;
    ToolbarAction pressed = ToolbarAction::None;

    bool can_fade() const noexcept {
        return focused == ToolbarAction::None && pressed == ToolbarAction::None;
    }

    bool reveal() noexcept {
        const bool changed = opacity < 1.f;
        fadeStart = Clock::now() + std::chrono::milliseconds(1800);
        opacity = 1.f;
        return changed;
    }
    bool advance(Clock::time_point now) noexcept {
        if (now < fadeStart || opacity <= 0.f) return false;
        const float t = (std::min)(1.f, std::chrono::duration<float>(now - fadeStart).count() / .2f);
        opacity = 1.f - t * t * (3.f - 2.f * t);
        return true;
    }
};

class ViewerRenderer {
public:
    HudVisibility hud;
    explicit ViewerRenderer(HWND hwnd) noexcept : host_(hwnd) {}
    HRESULT render(UINT widthPx, UINT heightPx, UINT dpi, const RenderFrameState& state) noexcept;
    void trim() noexcept;
    void reset_image_bitmap() noexcept {
        if (blurEffect_) blurEffect_->SetInput(0, nullptr);
        mainBmp_.Reset(); mainBmpKey_.clear(); mainBmpFrame_ = 0;
        prevBmp_.Reset(); prevBmpKey_.clear();
        panoBmp_.Reset();
    }

private:
    static void draw_cb(ID2D1DeviceContext5* dc, IDWriteFactory* dw, uint64_t gen, void* self) noexcept;
    void draw_impl(ID2D1DeviceContext5* dc, IDWriteFactory* dw, uint64_t gen, const RenderFrameState& st) noexcept;
    void sync_device(ID2D1DeviceContext5* dc, IDWriteFactory* dw, uint64_t gen, const coop::ui_d2d::ThemeTokens& th) noexcept;
    ID2D1Bitmap* ensure_bitmap(ID2D1DeviceContext5* dc, const DecodedImage& img, size_t frameIdx, bool isPrev) noexcept;
    ID2D1Bitmap* ensure_thumb_bitmap(ID2D1DeviceContext5* dc, const std::wstring& path, const ThumbnailBitmap& tb) noexcept;
    ID2D1Bitmap* ensure_panorama_bitmap(ID2D1DeviceContext5* dc, const DecodedImage& img, const RenderFrameState& st) noexcept;
    void draw_panel(ID2D1DeviceContext5* dc, const RectF& r, float radius, const RenderFrameState& st, ID2D1Bitmap* backdropBmp, const coop::ui_d2d::AcrylicMaterial& mat, const coop::ui_d2d::ThemeTokens& th) noexcept;
    void draw_hud_button(ID2D1DeviceContext5* dc, IDWriteFactory* dw, const HudButton& b, bool hovered, const coop::ui_d2d::AcrylicMaterial& mat, const coop::ui_d2d::ThemeTokens& th) noexcept;
    void draw_info_card(ID2D1DeviceContext5* dc, const RenderFrameState& st, ID2D1Bitmap* backdropBmp, const coop::ui_d2d::AcrylicMaterial& mat, const coop::ui_d2d::ThemeTokens& th) noexcept;
    void draw_error_card(ID2D1DeviceContext5* dc, const RenderFrameState& st, const coop::ui_d2d::AcrylicMaterial& mat, const coop::ui_d2d::ThemeTokens& th) noexcept;
    void draw_loading_indicator(ID2D1DeviceContext5* dc, IDWriteFactory* dw, const RenderFrameState& st, ID2D1Bitmap* backdropBmp, const coop::ui_d2d::AcrylicMaterial& mat, const coop::ui_d2d::ThemeTokens& th) noexcept;
    void draw_badge(ID2D1DeviceContext5* dc, IDWriteFactory* dw, const std::wstring& text, float cx, float cy, float alpha, const coop::ui_d2d::ThemeTokens& th, float dpiScale) noexcept;
    void draw_minimap(ID2D1DeviceContext5* dc, const RenderFrameState& st, ID2D1Bitmap* bmp, const coop::ui_d2d::AcrylicMaterial& mat, const coop::ui_d2d::ThemeTokens& th) noexcept;

    coop::platform_win::CompositionHost host_;
    uint64_t cachedGen_ = 0;
    coop::ui_d2d::ResolvedThemeMode cachedMode_ = coop::ui_d2d::ResolvedThemeMode::Light;
    const RenderFrameState* activeState_ = nullptr;
    coop::ui_d2d::SvgIconCache iconCache_;
    coop::ui_d2d::PaperNoiseBrush noiseBrush_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<ID2D1BitmapBrush> checkerBrush_;
    Microsoft::WRL::ComPtr<ID2D1Effect> blurEffect_;
    bool blurAttempted_ = false;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> uiFormat_, percentFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> titleFormat_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> mainBmp_;
    std::wstring mainBmpKey_;
    size_t mainBmpFrame_ = 0;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> prevBmp_;
    std::wstring prevBmpKey_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> panoBmp_;
    std::vector<uint8_t> panoBuf_;
    struct ThumbGpuEntry {
        std::wstring path;
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bmp;
    };
    std::list<ThumbGpuEntry> thumbBmpLru_;
    std::unordered_map<std::wstring, std::list<ThumbGpuEntry>::iterator> thumbBmpMap_;
};

} // namespace coop::viewer

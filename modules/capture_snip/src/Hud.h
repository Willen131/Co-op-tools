// Purpose: DPI-aware toolbar and device-dependent surfaces
// Entry: Hud::paint
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#pragma once
#include "Markup.h"
#include "BeautyStore.h"
#include "CaptureTrace.h"
#include <coop/ui_d2d/DynamicPillLayout.h>
#include <coop/ui_d2d/HudAvoidanceEngine.h>
#include <array>
#include <coop/ui_d2d/Acrylic.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <optional>
#include <span>
namespace coop::capture_snip {
namespace ui = coop::ui_d2d;
using Microsoft::WRL::ComPtr;
inline constexpr Pixel colors[] = {0xffe54639, 0xff0067c0, 0xff148651, 0xffffc338, 0xff000000, 0xffffffff};
inline constexpr std::array primaryTools{
    Tool::Rectangle, Tool::Ellipse, Tool::Arrow, Tool::Pen, Tool::Mosaic, Tool::Number, Tool::Text,
    Tool::Undo, Tool::Redo, Tool::Beauty,
    Tool::Scroll, Tool::Ocr, Tool::Translate, Tool::Pin, Tool::Save, Tool::Close, Tool::Copy};
std::span<const Tool> children(Tool);
Image blurPatch(const Image &, RECT, const Image *, RECT, float);
struct FrozenFrame;
Image frozenBlurPatch(FrozenFrame &, const Image &, RECT, RECT, float);
struct Hud {
    ComPtr<ID2D1Factory> factory;
    ComPtr<IDWriteFactory> write;
    // Declare the lease first, so dependent bitmaps die before worker resumption.
    std::shared_ptr<FrozenFrame> frozen;
    HWND flipHwnd{};
    ComPtr<ID3D11Device> editDevice;
    ComPtr<ID2D1Device> editD2d;
    ComPtr<ID2D1DeviceContext> editContext;
    ComPtr<IDXGISwapChain1> editChain;
    ComPtr<ID2D1Bitmap1> editBackBuffer;
    ComPtr<ID2D1RenderTarget> target;
    ComPtr<ID2D1SolidColorBrush> frameBrush;
    void warmup();
    bool lensPresented{}, toolbarPresented{};
    ComPtr<ID2D1Bitmap> background, edited;
    bool editedDirty{};
    RECT caret{}; // In preview coordinates, drawn only on the window target.
    ui::SvgIconCache icons;
    ui::ThemeAccent accent{};
    ui::ThemeMode mode{};
    bool systemDark{};
    ui::AppearanceSubscription subscription;
    void updateAppearance(bool follow = true);
    bool canUndo{}, canRedo{};
    BeautyShellOptions shell;
    std::vector<BeautyCard> cards;
    std::vector<ComPtr<ID2D1Bitmap>> thumbnails;
    std::vector<RECT> cardRects;
    std::array<RECT, 9> options{};
    RECT prevPage{}, nextPage{};
    int page{}, pressedCard = -1, hotCard = -1;
    static constexpr std::array beautyPads{12,32,48,kBeautyPaddingAuto};
    static constexpr int perPage = 11;
    int beautyAt(POINT) const;
    HRESULT drawBeauty(float sx, float sy);
    int color{}, weight = 3;
    Tool group = Tool::Count;
    void collapse();
    void expand(Tool tool, bool keyboard);
    std::vector<ui::MonitorWorkArea> monitors;
    std::array<RECT, size_t(Tool::Count)> buttons{};
    RECT panel{}, flyout{}, tooltip{};
    struct BarPlacement {
        RECT selection{}, desktop{};
        float width{}, height{}, left{}, top{};
    };
    std::optional<BarPlacement> lockedBar;
    static constexpr std::array weights{2, 4, 8};
    std::array<RECT, weights.size()> presets{};
    int pressedWeight{}, hoverWeight{};
    int weightAt(POINT p) const {
        for (size_t i = 0; i < presets.size(); ++i)
            if (PtInRect(&presets[i], p)) return weights[i];
        return 0;
    }
    struct Backdrop {
        RECT bounds{}, selection{};
        ComPtr<ID2D1Bitmap> bitmap;
    };
    std::array<Backdrop, 3> backdrops{};
    Tool hover = Tool::Count;
    bool hintPending{};
    Tool pressed = Tool::Count;
    Tool focus = Tool::Count;
    void tab(bool reverse);
    ui::GhostButtonState state(Tool tool, bool beauty) const;
    Tool selected = Tool::Count;
    POINT pointer{-1, -1};
    ComPtr<IDWriteTextFormat> lensText, lensHex;
    HRESULT prepareLens();
    HRESULT drawLens(RECT, const Image &, RECT, ID2D1SolidColorBrush *);
    bool rgbFormat{};
    bool zh = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
    static void copyColor(HWND wnd, Pixel pixel, bool rgb, bool sandboxed);
    Tool hit(POINT p) const;
    void reset();
    HRESULT finish(HRESULT result);
    HRESULT prepare(HWND, int, int, CaptureTrace);
    HRESULT paint(HWND, RECT desktop, const Image &, RECT selection, const Image *preview, bool beauty,
                  CaptureTrace trace = {}, bool frameOnly = false);
    HRESULT drawBar(RECT desktop, RECT selection, const Image &, const Image *, bool beauty);
};
} // namespace coop::capture_snip

// Purpose: Shared DPI-aware transient D2D surfaces
// Entry: Hud
// Layer: L4 dev_inspector
// Thread: UI thread
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#pragma once
#include "window.h"
#include "feedback.h"
namespace coop::dev_inspector {
inline bool finishPaint(HRESULT panel, HRESULT end, LARGE_INTEGER *submitted) noexcept {
    if (submitted) {
        submitted->QuadPart = 0;
        if (panel == S_OK && end == S_OK)
            QueryPerformanceCounter(submitted);
    }
    return SUCCEEDED(panel) && SUCCEEDED(end);
}
class Hud : public Window {
    ui_d2d::AcrylicSurface surface;
    ui_d2d::AppearanceSubscription subscription;
    static constexpr UINT appearanceChanged = WM_APP + 486;
    bool retry{};
    uint64_t generation = ui_d2d::CurrentAppearance().generation;
    bool prepare(UINT width, UINT height);

  protected:
    bool paint(UINT width, UINT height, LARGE_INTEGER *submitted = nullptr, bool confirmVisible = false);
    bool paintWarmup(UINT width, UINT height);
    const ui_d2d::AcrylicSurface &renderedSurface() const noexcept { return surface; }
    void resetSurface() noexcept {
        subscription = {};
        surface.Reset();
    }
    ComPtr<IDWriteFactory> write;
    const ui_d2d::ThemeTokens *theme = &ui_d2d::CurrentThemeTokens();
    bool warmSurface(int width, int height);
    Status update(View s);
    bool init();
    bool place(POINT p, int width, int height, LARGE_INTEGER *submitted = nullptr);
    virtual void draw(ID2D1RenderTarget *) = 0;
    LRESULT message(UINT, WPARAM, LPARAM) override;

  public:
    ~Hud() override { clear(); }
    void clear() noexcept {
        close();
        surface.Reset();
        write.Reset();
        subscription = {};
    }
};
} // namespace coop::dev_inspector

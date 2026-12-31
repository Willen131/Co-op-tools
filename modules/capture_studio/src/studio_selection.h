// Purpose: Multi-monitor layered region selector with DWM window pick and 8-handle adjustment
// Entry: RegionSelector::open, RegionSelector::destroy
// Layer: L4 capture_studio
// Thread: UI thread only (Win32 HWND, D2D, DirectWrite)
// Ownership: Owns RegionSelector HWND and offscreen layered DIB resources
// License: GPL-3.0
#pragma once

#include <coop/ui_d2d/ThemeTokens.h>
#include <windows.h>
#include <memory>

namespace coop::capture_studio {

struct SelectionCallbacks {
    void* user = nullptr;
    void (*onCommitted)(void* user, RECT screenEvenRect) = nullptr; // Even width/height >= 16x16
    void (*onCancelled)(void* user) = nullptr;
};

class RegionSelector {
public:
    RegionSelector();
    ~RegionSelector();
    RegionSelector(const RegionSelector&) = delete;
    RegionSelector& operator=(const RegionSelector&) = delete;

    bool open(HINSTANCE instance, HWND ownerStudio, RECT initialSelection,
              const coop::ui_d2d::ThemeTokens& tokens, SelectionCallbacks cb);
    void destroy() noexcept;
    HWND hwnd() const noexcept { return hwnd_; }
    bool active() const noexcept { return hwnd_ != nullptr && IsWindow(hwnd_); }
    RECT currentRect() const noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
    HWND hwnd_ = nullptr;
};

} // namespace coop::capture_studio

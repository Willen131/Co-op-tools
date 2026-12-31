// Purpose: Bind the application resource to native top-level windows at their current DPI.
// Entry: ApplyWindowIcons on WM_CREATE and WM_DPICHANGED
// Layer: L2 shared Win32 window contract
// Thread: Owning window thread
// Ownership: USER32 owns shared HICON handles for the lifetime of the executable
// License: GPL-3.0
#pragma once
#include <windows.h>

namespace coop {
inline void ApplyWindowIcons(HWND hwnd) noexcept {
    const auto module = GetModuleHandleW(nullptr);
    const auto dpi = GetDpiForWindow(hwnd);
    if (!module || !dpi) return;
    const auto applyIcon = [&](WPARAM kind, int slot, int cx, int cy) {
        const auto icon = LoadImageW(module, MAKEINTRESOURCEW(101), IMAGE_ICON,
            GetSystemMetricsForDpi(cx, dpi), GetSystemMetricsForDpi(cy, dpi), LR_SHARED);
        if (!icon) return;
        const auto value = reinterpret_cast<LONG_PTR>(icon);
        SetClassLongPtrW(hwnd, slot, value);
        SendMessageW(hwnd, WM_SETICON, kind, value);
    };
    applyIcon(ICON_BIG, GCLP_HICON, SM_CXICON, SM_CYICON);
    applyIcon(ICON_SMALL, GCLP_HICONSM, SM_CXSMICON, SM_CYSMICON);
}
} // namespace coop

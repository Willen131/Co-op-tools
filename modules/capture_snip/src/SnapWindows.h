// Purpose: Freeze native top-level snap eligibility and physical bounds.
// Entry: freezeSnapWindow
// Layer: L4 capture_snip
// Thread: overlay UI thread, point probe before show or complete snapshot after foreground
// Ownership: borrowed HWNDs; snapshot rectangle returned by value
// License: GPL-3.0
#pragma once
#include "Image.h"
#include <dwmapi.h>
#include <optional>

namespace coop::capture_snip {
struct NativeSnapQuery {
    bool visible(HWND w) const noexcept { return IsWindowVisible(w) && !IsIconic(w); }
    LONG_PTR style(HWND w) const noexcept { return GetWindowLongPtrW(w, GWL_EXSTYLE); }
    bool alphaZero(HWND w) const noexcept {
        BYTE alpha{};
        DWORD flags{};
        return GetLayeredWindowAttributes(w, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && !alpha;
    }
    bool cloaked(HWND w) const noexcept {
        DWORD value{};
        return SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &value, sizeof(value))) && value;
    }
    bool frame(HWND w, RECT &r) const noexcept {
        return SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) ||
               GetWindowRect(w, &r);
    }
};

template<class Query>
std::optional<RECT> freezeSnapWindow(HWND w, HWND overlay, HWND shell, RECT desktop, const Query &query,
                                    const POINT *point = nullptr) {
    // Cheap rejects precede DWM calls. The optional physical point is checked
    // against the real clipped DWM frame, not approximate USER window bounds.
    if (w == overlay || w == shell || !query.visible(w)) return {};
    const auto style = query.style(w);
    if ((style & WS_EX_LAYERED) && ((style & WS_EX_TRANSPARENT) || query.alphaZero(w))) return {};
    if (query.cloaked(w)) return {};
    RECT r{};
    if (!query.frame(w, r)) return {};
    r = local(clip(r, desktop), desktop);
    return width(r) > 4 && height(r) > 4 && (!point || PtInRect(&r, *point))
               ? std::optional<RECT>(r) : std::nullopt;
}
} // namespace coop::capture_snip

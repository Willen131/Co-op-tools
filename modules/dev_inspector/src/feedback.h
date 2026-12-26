// Purpose: Localized inspector feedback and shared confirmation labels
// Entry: toast, local
// Layer: L4 dev_inspector
// Thread: UI thread
// Ownership: Global HUD is owned by the host
// License: GPL-3.0
#pragma once
#include "internal.h"
#include <coop/ui_d2d/Acrylic.h>
namespace coop::dev_inspector {
using ui_d2d::ToastTone;
inline std::wstring local(View key, PCWSTR zh, PCWSTR en) {
    auto text = ui_d2d::ResolveHudText(key);
    if (text != wide(key.substr(key.rfind('.') + 1)))
        return text;
    return ui_d2d::CurrentAppearance().language.starts_with("zh") ? zh : en;
}
inline void toast(View key, ToastTone tone = ToastTone::Success, std::wstring_view value = {}) noexcept {
    ui_d2d::ToastOptions opt;
    opt.tone = tone;
    const std::wstring_view args[]{value};
    ui_d2d::ShowGlobalToastKey(key, opt, args);
}
inline void cancelled() noexcept {
    try {
        ui_d2d::ToastOptions opt;
        opt.tone = ToastTone::Info;
        ui_d2d::ShowGlobalToast(local("common.cancelled", L"已取消", L"Cancelled"), opt);
    } catch (...) {}
}
inline Status failure(Status status = fail) noexcept {
    toast("common.failed", ToastTone::Error);
    return status;
}
} // namespace coop::dev_inspector

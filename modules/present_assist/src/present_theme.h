// Purpose: Shared 4-combo Clay/Blue x Light/Dark/System theme helpers for present_assist
// Entry: parseColorHex, querySystemDark, relativeLuminance, pickContrastText
// Layer: L4 present_assist (private)
// Thread: Any (pure helpers; registry read-only query)
// Ownership: Value types only; zero bare RegCloseKey
// License: GPL-3.0
#pragma once
#include <coop/ui_d2d/Acrylic.h>
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

namespace coop::present_assist::detail {

inline bool querySystemDark() noexcept {
    return coop::ui_d2d::QuerySystemDarkMode();
}

inline D2D1_COLOR_F parseColorHex(std::string_view hex, float alpha, D2D1_COLOR_F fallback) noexcept {
    if (hex.empty() || hex == "auto") {
        fallback.a = alpha;
        return fallback;
    }
    if (hex.front() == '#') hex.remove_prefix(1);
    auto hexDigit = [](char c) noexcept -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    if (hex.size() == 3) {
        const int r = hexDigit(hex[0]), g = hexDigit(hex[1]), b = hexDigit(hex[2]);
        if (r >= 0 && g >= 0 && b >= 0) {
            return D2D1::ColorF((r * 17) / 255.0f, (g * 17) / 255.0f, (b * 17) / 255.0f, alpha);
        }
    } else if (hex.size() == 6 || hex.size() == 8) {
        auto pairVal = [&](size_t i) noexcept -> int {
            const int hi = hexDigit(hex[i]), lo = hexDigit(hex[i + 1]);
            return (hi >= 0 && lo >= 0) ? ((hi << 4) | lo) : -1;
        };
        const int r = pairVal(0), g = pairVal(2), b = pairVal(4);
        if (r >= 0 && g >= 0 && b >= 0) {
            float a = alpha;
            if (hex.size() == 8) {
                const int ah = pairVal(6);
                if (ah >= 0) a *= (static_cast<float>(ah) / 255.0f);
            }
            return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, a);
        }
    }
    fallback.a = alpha;
    return fallback;
}

inline float relativeLuminance(const D2D1_COLOR_F& c) noexcept {
    auto lin = [](float v) noexcept -> float {
        const float cl = std::clamp(v, 0.0f, 1.0f);
        return cl <= 0.04045f ? cl / 12.92f : std::pow((cl + 0.055f) / 1.055f, 2.4f);
    };
    return 0.2126f * lin(c.r) + 0.7152f * lin(c.g) + 0.0722f * lin(c.b);
}

inline D2D1_COLOR_F pickContrastText(const D2D1_COLOR_F& bg, float alpha = 0.96f) noexcept {
    return relativeLuminance(bg) >= 0.24f
               ? D2D1::ColorF(0.06f, 0.07f, 0.10f, alpha)
               : D2D1::ColorF(1.0f, 1.0f, 1.0f, alpha);
}

inline D2D1_COLOR_F hslToRgb(float h, float s, float l, float alpha) noexcept {
    h = std::fmod(h, 360.0f);
    if (h < 0.0f) h += 360.0f;
    s = std::clamp(s, 0.0f, 1.0f);
    l = std::clamp(l, 0.0f, 1.0f);
    const float c = (1.0f - std::fabs(2.0f * l - 1.0f)) * s;
    const float x = c * (1.0f - std::fabs(std::fmod(h / 60.0f, 2.0f) - 1.0f));
    const float m = l - c * 0.5f;
    float r = 0, g = 0, b = 0;
    if (h < 60)       { r = c; g = x; }
    else if (h < 120) { r = x; g = c; }
    else if (h < 180) { g = c; b = x; }
    else if (h < 240) { g = x; b = c; }
    else if (h < 300) { r = x; b = c; }
    else              { r = c; b = x; }
    return D2D1::ColorF(r + m, g + m, b + m, alpha);
}

inline std::wstring utf8ToWide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

} // namespace coop::present_assist::detail

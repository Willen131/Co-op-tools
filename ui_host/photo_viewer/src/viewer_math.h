#pragma once
// Purpose: Frame-rate independent damping physics and viewport geometry.
// Entry: coop::viewer math helpers.
// Layer: L5 ui_host
// Thread: pure stateless math, safe on any thread.
// Ownership: value types only.
// License: GPL-3.0

#include <algorithm>
#include <cmath>
#include "viewer_constants.h"

namespace coop::viewer {

[[nodiscard]] inline float exp_decay_factor(float speed, float dtSec) noexcept {
    const float dt = std::clamp(dtSec, 0.0005f, 0.05f);
    return std::clamp(1.0f - std::exp(-speed * dt), 0.0f, 1.0f);
}

[[nodiscard]] inline float exp_smooth(float cur, float target, float speed, float dtSec) noexcept {
    return cur + (target - cur) * exp_decay_factor(speed, dtSec);
}

[[nodiscard]] inline float ease_out_quart(float t) noexcept {
    const float u = 1.0f - std::clamp(t, 0.0f, 1.0f);
    return 1.0f - u * u * u * u;
}

[[nodiscard]] inline float ease_out_cubic(float t) noexcept {
    const float u = 1.0f - std::clamp(t, 0.0f, 1.0f);
    return 1.0f - u * u * u;
}

[[nodiscard]] inline float ease_out_open(float t) noexcept {
    const float u = 1.0f - std::clamp(t, 0.0f, 1.0f);
    return 1.0f - std::pow(u, 2.15f);
}

[[nodiscard]] inline float close_implode_curve(float t) noexcept {
    const float x = std::clamp(t, 0.0f, 1.0f);
    return 0.34f * x + 0.66f * x * x;
}

[[nodiscard]] inline float smoothstep_s(float t) noexcept {
    const float x = std::clamp(t, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

[[nodiscard]] inline float rubber_band(float over, float limit = kRubberBandMaxDip) noexcept {
    if (std::fabs(over) < 1e-4f || limit <= 0.0f) return 0.0f;
    const float sign = over < 0.0f ? -1.0f : 1.0f;
    const float x = std::fabs(over) * 0.36f;
    return sign * (limit * x) / (limit + x);
}

[[nodiscard]] inline bool rotation_swaps_axes(float degrees) noexcept {
    return std::lround(degrees / 90.0f) % 2 != 0;
}

[[nodiscard]] inline float compute_fit_zoom(
    float viewW, float viewH, float imgW, float imgH,
    float topPadDip, float bottomPadDip, float marginRatio = kFitMarginRatio) noexcept {
    if (viewW <= 1.0f || viewH <= 1.0f || imgW <= 0.0f || imgH <= 0.0f) return 1.0f;
    const float availW = std::max(32.0f, viewW * marginRatio);
    const float availH = std::max(32.0f, (viewH - topPadDip - bottomPadDip) * marginRatio);
    const float scale = std::min(availW / imgW, availH / imgH);
    return std::clamp(scale, kMinZoom, 1.0f);
}

[[nodiscard]] inline float compute_fit_width_zoom(float viewW, float imgW) noexcept {
    if (viewW <= 1.0f || imgW <= 0.0f) return 1.0f;
    return std::clamp((viewW * kFitMarginRatio) / imgW, kMinZoom, kMaxZoom);
}

[[nodiscard]] inline void clamp_pan(
    float& panX, float& panY, float viewW, float viewH, float scaledW, float scaledH) noexcept {
    const float maxX = std::max(0.0f, (scaledW - viewW) * 0.5f);
    const float maxY = std::max(0.0f, (scaledH - viewH) * 0.5f);
    panX = std::clamp(panX, -maxX, maxX);
    panY = std::clamp(panY, -maxY, maxY);
}

[[nodiscard]] inline int wrap_index(int index, int count) noexcept {
    if (count <= 0) return 0;
    int r = index % count;
    return r < 0 ? r + count : r;
}

} // namespace coop::viewer

// Purpose: Spotlight state machine, double-Ctrl detector, shake detector & geometry solvers
// Entry: DoubleCtrlMachine, ShakeDetector, SpotlightEngine
// Layer: L4 present_assist (private)
// Thread: Pure math thread-safe; engine caller-synchronized
// Ownership: Value types only
// License: GPL-3.0
#include "spotlight_core.h"

namespace coop::present_assist::detail {

bool DoubleCtrlMachine::feed(DWORD vkCode, bool isDown, uint64_t nowMs) noexcept {
    const bool isCtrl = vkCode == VK_CONTROL || vkCode == VK_LCONTROL || vkCode == VK_RCONTROL;
    if (!isCtrl) {
        if (isDown) cancel();
        return false;
    }
    if (isDown) {
        if (physicalDown) return false; // ignore key auto-repeat
        physicalDown = true;
        if (state == CtrlDoubleTapState::Idle) {
            state = CtrlDoubleTapState::FirstPressed;
            firstDownMs = nowMs;
            return false;
        }
        if (state == CtrlDoubleTapState::WaitingSecond) {
            const uint64_t gap = nowMs >= firstUpMs ? (nowMs - firstUpMs) : 9999;
            state = CtrlDoubleTapState::Idle;
            firstDownMs = 0;
            firstUpMs = 0;
            return gap >= 20 && gap <= 380;
        }
        return false;
    }
    // key up
    physicalDown = false;
    if (state == CtrlDoubleTapState::FirstPressed) {
        const uint64_t held = nowMs >= firstDownMs ? (nowMs - firstDownMs) : 9999;
        if (held <= 250) {
            state = CtrlDoubleTapState::WaitingSecond;
            firstUpMs = nowMs;
        } else {
            cancel();
        }
    }
    return false;
}

void DoubleCtrlMachine::cancel() noexcept {
    state = CtrlDoubleTapState::Idle;
    firstDownMs = 0;
    firstUpMs = 0;
}

bool ShakeDetector::feed(int x, int y, float dpiScale, uint64_t nowMs) noexcept {
    const float safeScale = dpiScale > 0.25f ? dpiScale : 1.0f;
    if (!initialized) {
        initialized = true;
        lastX = x;
        lastY = y;
        windowStartMs = nowMs;
        return false;
    }
    if (nowMs >= windowStartMs && (nowMs - windowStartMs) > 650) {
        lastDirX = 0;
        reversals = 0;
        accumDist = 0.0f;
        windowStartMs = nowMs;
    }
    const float dx = static_cast<float>(x - lastX) / safeScale;
    const float dy = static_cast<float>(y - lastY) / safeScale;
    lastX = x;
    lastY = y;
    const float dist = std::sqrt(dx * dx + dy * dy);
    if (dist < 6.0f) return false;
    accumDist += dist;
    const int dirX = (dx > 6.0f) ? 1 : ((dx < -6.0f) ? -1 : lastDirX);
    if (lastDirX != 0 && dirX != 0 && dirX != lastDirX) ++reversals;
    lastDirX = dirX;
    if (reversals >= std::clamp(reversalThreshold, 3, 20) &&
        accumDist >= static_cast<float>(std::clamp(minDistanceDip, 100, 2000))) {
        reset();
        return true;
    }
    return false;
}

void ShakeDetector::reset() noexcept {
    lastDirX = 0;
    reversals = 0;
    accumDist = 0.0f;
    windowStartMs = 0;
    initialized = false;
}

ViewportBounds SpotlightEngine::applySpatialHysteresisViewport(
    const ViewportBounds& currentSticky,
    int contentMinX, int contentMinY, int contentMaxX, int contentMaxY,
    const RECT& safeBounds, int lookaheadMarginPx, int minDimPx, int quantizePx) noexcept {
    const int safeW = (std::max)(1, static_cast<int>(safeBounds.right - safeBounds.left));
    const int safeH = (std::max)(1, static_cast<int>(safeBounds.bottom - safeBounds.top));
    if (currentSticky.w > 0 && currentSticky.h > 0 &&
        contentMinX >= currentSticky.x && contentMinY >= currentSticky.y &&
        contentMaxX <= currentSticky.x + currentSticky.w &&
        contentMaxY <= currentSticky.y + currentSticky.h) {
        return currentSticky;
    }
    const int q = (std::max)(1, quantizePx);
    auto quantUp = [q](int v) noexcept { return ((v + q - 1) / q) * q; };
    int reqW = (std::max)(minDimPx, quantUp((contentMaxX - contentMinX) + lookaheadMarginPx * 2));
    int reqH = (std::max)(minDimPx, quantUp((contentMaxY - contentMinY) + lookaheadMarginPx * 2));
    reqW = (std::min)(reqW, safeW);
    reqH = (std::min)(reqH, safeH);
    const int cx = (contentMinX + contentMaxX) / 2;
    const int cy = (contentMinY + contentMaxY) / 2;
    const int x = std::clamp(cx - reqW / 2, static_cast<int>(safeBounds.left),
                             static_cast<int>(safeBounds.right) - reqW);
    const int y = std::clamp(cy - reqH / 2, static_cast<int>(safeBounds.top),
                             static_cast<int>(safeBounds.bottom) - reqH);
    return {x, y, reqW, reqH, reqW == safeW && reqH == safeH};
}

FourRectClipLayout SpotlightEngine::computeFourRectClipGeometry(
    float surfaceW, float surfaceH, float centerX, float centerY, float outerRadius) noexcept {
    FourRectClipLayout out{};
    const float l = std::clamp(centerX - outerRadius, 0.0f, surfaceW);
    const float t = std::clamp(centerY - outerRadius, 0.0f, surfaceH);
    const float r = std::clamp(centerX + outerRadius, 0.0f, surfaceW);
    const float b = std::clamp(centerY + outerRadius, 0.0f, surfaceH);
    out.centerBox = D2D1::RectF(l, t, r, b);
    auto pushStrip = [&](float x0, float y0, float x1, float y1) noexcept {
        if (x1 > x0 && y1 > y0 && out.outerStripCount < 4) {
            out.outerStrips[out.outerStripCount++] = D2D1::RectF(x0, y0, x1, y1);
        }
    };
    pushStrip(0.0f, 0.0f, surfaceW, t);
    pushStrip(0.0f, b, surfaceW, surfaceH);
    pushStrip(0.0f, t, l, b);
    pushStrip(r, t, surfaceW, b);
    return out;
}

ZoomViewport SpotlightEngine::computeZoomViewport(
    const RECT& monitorBounds, POINT cursorPx, float zoomLevel) noexcept {
    ZoomViewport zv{};
    const float z = sanitizeZoomLevel(zoomLevel);
    zv.effectiveZoom = z;
    const float monW = static_cast<float>((std::max)(1L, monitorBounds.right - monitorBounds.left));
    const float monH = static_cast<float>((std::max)(1L, monitorBounds.bottom - monitorBounds.top));
    const float srcW = monW / z;
    const float srcH = monH / z;
    const float cx = std::clamp(static_cast<float>(cursorPx.x),
                                static_cast<float>(monitorBounds.left) + srcW * 0.5f,
                                static_cast<float>(monitorBounds.right) - srcW * 0.5f);
    const float cy = std::clamp(static_cast<float>(cursorPx.y),
                                static_cast<float>(monitorBounds.top) + srcH * 0.5f,
                                static_cast<float>(monitorBounds.bottom) - srcH * 0.5f);
    zv.centerX = cx;
    zv.centerY = cy;
    zv.sourceRect.left = static_cast<LONG>(std::lround(cx - srcW * 0.5f));
    zv.sourceRect.top = static_cast<LONG>(std::lround(cy - srcH * 0.5f));
    zv.sourceRect.right = zv.sourceRect.left + static_cast<LONG>(std::lround(srcW));
    zv.sourceRect.bottom = zv.sourceRect.top + static_cast<LONG>(std::lround(srcH));
    return zv;
}

void SpotlightEngine::setSettings(const SpotlightSettings& raw) {
    settings_ = raw;
    settings_.zoomLevel = sanitizeZoomLevel(raw.zoomLevel);
    settings_.spotlightSize = std::clamp(raw.spotlightSize, 80, 1200);
    settings_.animationDurationMs = std::clamp(raw.animationDurationMs, 80, 2000);
    settings_.holdDurationMs = (std::max)(0, raw.holdDurationMs);
    settings_.shakeThreshold = std::clamp(raw.shakeThreshold, 3, 20);
    settings_.shakeMinDistanceDip = std::clamp(raw.shakeMinDistanceDip, 100, 2000);
    if (isShowing() && isZoomMode()) currentZoom_ = settings_.zoomLevel;
}

void SpotlightEngine::activate(POINT cursorPx, uint64_t nowMs) {
    targetPos_ = cursorPx;
    animState_ = SpotlightAnimState::FadeIn;
    animStartMs_ = nowMs;
    holdStartMs_ = 0;
    focusProgress_ = 0.0f;
    scalePulse_ = 1.18f;
    if (isZoomMode()) currentZoom_ = settings_.zoomLevel;
}

void SpotlightEngine::toggle(POINT cursorPx, uint64_t nowMs) {
    if (isShowing()) dismiss(nowMs);
    else activate(cursorPx, nowMs);
}

void SpotlightEngine::dismiss(uint64_t nowMs) noexcept {
    if (animState_ == SpotlightAnimState::Idle || animState_ == SpotlightAnimState::FadeOut) return;
    animState_ = SpotlightAnimState::FadeOut;
    animStartMs_ = nowMs;
}

void SpotlightEngine::adjustZoomByWheel(int wheelDelta) noexcept {
    if (wheelDelta == 0) return;
    const float step = wheelDelta > 0 ? 0.2f : -0.2f;
    settings_.zoomLevel = sanitizeZoomLevel(settings_.zoomLevel + step);
    if (isShowing() && isZoomMode()) currentZoom_ = settings_.zoomLevel;
}

void SpotlightEngine::updateCursor(POINT cursorPx, float, uint64_t nowMs) {
    if (settings_.zoomFollowCursor || animState_ != SpotlightAnimState::Idle) targetPos_ = cursorPx;
    if (settings_.mouseTrailEnabled) {
        trailHue_ = std::fmod(trailHue_ + 6.0f, 360.0f);
        trail_.push_back(TrailNode{cursorPx, nowMs, 280.0f, trailHue_, 7.0f});
        if (trail_.size() > 48) trail_.erase(trail_.begin());
    }
}

void SpotlightEngine::pushClickRipple(int button, POINT cursorPx, uint64_t nowMs) {
    if (!settings_.clickRippleEnabled) return;
    std::string color = button == 1 ? settings_.rightClickColor
                                    : (button == 2 ? settings_.middleClickColor : settings_.leftClickColor);
    ripples_.push_back(ClickRipple{cursorPx, nowMs, 450.0f, 44.0f, std::move(color), settings_.clickRippleStyle});
    if (ripples_.size() > 12) ripples_.erase(ripples_.begin());
}

bool SpotlightEngine::step(float dtSec, uint64_t nowMs) {
    const float dt = std::clamp(dtSec, 0.0f, 0.05f);
    const float dur = static_cast<float>((std::max)(80, settings_.animationDurationMs));
    if (animState_ == SpotlightAnimState::FadeIn) {
        const uint64_t elapsed = nowMs >= animStartMs_ ? (nowMs - animStartMs_) : 0;
        const float t = std::clamp(static_cast<float>(elapsed) / dur, 0.0f, 1.0f);
        const float ease = 1.0f - std::pow(1.0f - t, 3.0f);
        currentAlpha_ = ease;
        focusProgress_ = ease;
        scalePulse_ = 1.18f - 0.18f * ease;
        if (t >= 1.0f) { animState_ = SpotlightAnimState::Holding; holdStartMs_ = nowMs; }
    } else if (animState_ == SpotlightAnimState::Holding) {
        currentAlpha_ = 1.0f;
        focusProgress_ = 1.0f;
        scalePulse_ = 1.0f;
        reticleAngle_ = std::fmod(reticleAngle_ + dt * 36.0f, 360.0f);
        if (settings_.holdDurationMs > 0 && nowMs >= holdStartMs_ &&
            (nowMs - holdStartMs_) >= static_cast<uint64_t>(settings_.holdDurationMs)) {
            dismiss(nowMs);
        }
    } else if (animState_ == SpotlightAnimState::FadeOut) {
        const uint64_t elapsed = nowMs >= animStartMs_ ? (nowMs - animStartMs_) : 0;
        const float t = std::clamp(static_cast<float>(elapsed) / (dur * 0.8f), 0.0f, 1.0f);
        const float ease = 1.0f - t;
        currentAlpha_ = ease * ease;
        scalePulse_ = 1.0f + 0.15f * t;
        currentZoom_ = 1.0f + (settings_.zoomLevel - 1.0f) * ease;
        if (t >= 1.0f) { animState_ = SpotlightAnimState::Idle; currentAlpha_ = 0.0f; currentZoom_ = 1.0f; }
    }
    ripples_.erase(std::remove_if(ripples_.begin(), ripples_.end(), [nowMs](const ClickRipple& r) {
        return nowMs >= r.startMs && static_cast<float>(nowMs - r.startMs) >= r.durationMs;
    }), ripples_.end());
    trail_.erase(std::remove_if(trail_.begin(), trail_.end(), [nowMs](const TrailNode& n) {
        return nowMs >= n.timeMs && static_cast<float>(nowMs - n.timeMs) >= n.durationMs;
    }), trail_.end());
    return isActive();
}

} // namespace coop::present_assist::detail

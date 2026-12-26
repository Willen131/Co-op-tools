// Layer: L2 libs/ui_d2d (Visual Primitives & Floating HUD Engine)
// Entry: HudAvoidanceEngine::ComputePlacement, HudAvoidanceEngine::EnumerateSystemMonitors
// Role: Implements multi-monitor mixed-DPI HUD placement and collision avoidance solver.
// Dependencies: HudAvoidanceEngine.h, Windows.h (for read-only EnumDisplayMonitors).
// Thread Affinity: ComputePlacement is pure/thread-safe; EnumerateSystemMonitors UI-Thread safe.
// Ownership: Value types; zero persistent allocations.
// Invariants: Always converts DIP HUD size using target monitor DPI and clamps inside workArea.

#include "coop/ui_d2d/HudAvoidanceEngine.h"

#include <Windows.h>

#include <array>
#include <limits>

namespace coop::ui_d2d {
namespace {

constexpr RectF ClampToWorkArea(const RectF& rect, const RectF& work, bool& clamped) noexcept {
    const float w = rect.Width();
    const float h = rect.Height();
    float left = rect.left;
    float top = rect.top;

    if (w >= work.Width()) {
        left = work.left;
        clamped = true;
    } else {
        if (left < work.left) {
            left = work.left;
            clamped = true;
        }
        if (left + w > work.right) {
            left = work.right - w;
            clamped = true;
        }
    }

    if (h >= work.Height()) {
        top = work.top;
        clamped = true;
    } else {
        if (top < work.top) {
            top = work.top;
            clamped = true;
        }
        if (top + h > work.bottom) {
            top = work.bottom - h;
            clamped = true;
        }
    }
    return RectF{left, top, left + w, top + h};
}

struct Candidate {
    RectF rawRect{};
    HudEdgePreference edge = HudEdgePreference::Bottom;
    bool isInner = false;
    float orderBias = 0.0f;
};

constexpr std::array<HudEdgePreference, 4> EdgeOrder(HudEdgePreference pref) noexcept {
    switch (pref) {
    case HudEdgePreference::Top:
        return {HudEdgePreference::Top, HudEdgePreference::Bottom,
                HudEdgePreference::Right, HudEdgePreference::Left};
    case HudEdgePreference::Right:
        return {HudEdgePreference::Right, HudEdgePreference::Left,
                HudEdgePreference::Bottom, HudEdgePreference::Top};
    case HudEdgePreference::Left:
        return {HudEdgePreference::Left, HudEdgePreference::Right,
                HudEdgePreference::Bottom, HudEdgePreference::Top};
    case HudEdgePreference::Bottom:
    default:
        return {HudEdgePreference::Bottom, HudEdgePreference::Top,
                HudEdgePreference::Right, HudEdgePreference::Left};
    }
}

RectF MakeEdgeRect(
    const RectF& anchor,
    float hudW,
    float hudH,
    float marginX,
    float marginY,
    HudEdgePreference edge) noexcept {
    const float cx = anchor.CenterX();
    const float cy = anchor.CenterY();
    switch (edge) {
    case HudEdgePreference::Bottom:
        return {cx - hudW * 0.5f, anchor.bottom + marginY, cx + hudW * 0.5f, anchor.bottom + marginY + hudH};
    case HudEdgePreference::Top:
        return {cx - hudW * 0.5f, anchor.top - marginY - hudH, cx + hudW * 0.5f, anchor.top - marginY};
    case HudEdgePreference::Right:
        return {anchor.right + marginX, cy - hudH * 0.5f, anchor.right + marginX + hudW, cy + hudH * 0.5f};
    case HudEdgePreference::Left:
        return {anchor.left - marginX - hudW, cy - hudH * 0.5f, anchor.left - marginX, cy + hudH * 0.5f};
    }
    return {};
}

} // namespace

const MonitorWorkArea* HudAvoidanceEngine::SelectMonitorForAnchor(
    std::span<const MonitorWorkArea> monitors,
    const RectF& anchorRectPx) noexcept {
    if (monitors.empty()) {
        return nullptr;
    }
    const MonitorWorkArea* best = nullptr;
    float bestOverlap = -1.0f;
    for (const auto& mon : monitors) {
        const float overlap = mon.boundsPx.OverlapArea(anchorRectPx);
        if (overlap > bestOverlap) {
            bestOverlap = overlap;
            best = &mon;
        }
    }
    if (bestOverlap > 0.0f && best != nullptr) {
        return best;
    }

    // Fallback: closest monitor center to anchor center (handles zero-area or edge anchors).
    const float ax = anchorRectPx.CenterX();
    const float ay = anchorRectPx.CenterY();
    float bestDistSq = std::numeric_limits<float>::max();
    for (const auto& mon : monitors) {
        const float cx = std::clamp(ax, mon.boundsPx.left, mon.boundsPx.right);
        const float cy = std::clamp(ay, mon.boundsPx.top, mon.boundsPx.bottom);
        const float dx = ax - cx;
        const float dy = ay - cy;
        const float distSq = dx * dx + dy * dy;
        if (distSq < bestDistSq) {
            bestDistSq = distSq;
            best = &mon;
        }
    }
    return best != nullptr ? best : &monitors.front();
}

const MonitorWorkArea* HudAvoidanceEngine::SelectActiveMonitor(
    std::span<const MonitorWorkArea> monitors, std::optional<RectF> anchorPx) noexcept {
    if (anchorPx) return SelectMonitorForAnchor(monitors, *anchorPx);
    POINT cursor{};
    if (GetCursorPos(&cursor)) {
        const float x = static_cast<float>(cursor.x);
        const float y = static_cast<float>(cursor.y);
        return SelectMonitorForAnchor(monitors, {x, y, x + 1, y + 1});
    }
    for (const auto& mon : monitors) {
        if (mon.isPrimary) return &mon;
    }
    return monitors.empty() ? nullptr : &monitors.front();
}

void HudAvoidanceEngine::QueryForegroundInputObstacles(
    std::vector<RectF>& outObstaclesPx, std::optional<RectF>* outFocusMonitorAnchorPx) noexcept {
    if (outFocusMonitorAnchorPx) outFocusMonitorAnchorPx->reset();
    const HWND fg = GetForegroundWindow();
    if (!fg || IsIconic(fg)) return;
    const DWORD tid = GetWindowThreadProcessId(fg, nullptr);
    if (!tid) return;
    auto rectPx = [](const RECT& rc) noexcept {
        return RectF{static_cast<float>(rc.left), static_cast<float>(rc.top),
                     static_cast<float>(rc.right), static_cast<float>(rc.bottom)};
    };
    auto scale = [](HWND h) noexcept {
        return std::max(1.0f, static_cast<float>(GetDpiForWindow(h)) / 96.0f);
    };
    std::optional<RectF> anchor;
    RECT rc{};
    if (GetWindowRect(fg, &rc) && !IsRectEmpty(&rc)) anchor = rectPx(rc);
    GUITHREADINFO gui{};
    gui.cbSize = sizeof(gui);
    if (GetGUIThreadInfo(tid, &gui) && fg == GetForegroundWindow()) {
        RectF focus{}, ime{};
        if (gui.hwndFocus && IsWindowVisible(gui.hwndFocus) &&
            GetWindowRect(gui.hwndFocus, &rc) && !IsRectEmpty(&rc) &&
            rectPx(rc).Height() <= 120.0f * scale(gui.hwndFocus)) {
            focus = rectPx(rc);
            anchor = focus;
        }
        if (gui.hwndCaret && IsWindowVisible(gui.hwndCaret) &&
            gui.rcCaret.bottom > gui.rcCaret.top) {
            rc = gui.rcCaret;
            // A zero return also means a valid mapping with no translation.
            SetLastError(ERROR_SUCCESS);
            if (MapWindowPoints(gui.hwndCaret, nullptr, reinterpret_cast<POINT*>(&rc), 2) ||
                GetLastError() == ERROR_SUCCESS) {
                auto caret = rectPx(rc);
                caret.right = std::max(caret.right, caret.left + 1.0f);
                anchor = caret;
                const float s = scale(gui.hwndCaret);
                ime = {caret.left - 120 * s, caret.top - 48 * s,
                       caret.right + 120 * s, caret.bottom + 160 * s};
            }
        }
        try {
            if (!ime.IsEmpty()) outObstaclesPx.push_back(ime);
            if (!focus.IsEmpty()) outObstaclesPx.push_back(focus);
        } catch (...) {
            // Keep the selection anchor even under allocation pressure.
        }
    }
    if (outFocusMonitorAnchorPx) *outFocusMonitorAnchorPx = anchor;
}

HudPlacementResult HudAvoidanceEngine::ComputePlacement(
    std::span<const MonitorWorkArea> monitors,
    const HudPlacementRequest& request) noexcept {
    HudPlacementResult result{};
    const MonitorWorkArea* mon = SelectMonitorForAnchor(monitors, request.anchorRectPx);
    if (mon == nullptr) {
        return result;
    }

    const float scaleX = mon->ScaleX();
    const float scaleY = mon->ScaleY();
    const float hudW = std::max(1.0f, std::ceil(request.hudWidthDip * scaleX));
    const float hudH = std::max(1.0f, std::ceil(request.hudHeightDip * scaleY));
    const float marginX = std::max(0.0f, std::ceil(request.marginDip * scaleX));
    const float marginY = std::max(0.0f, std::ceil(request.marginDip * scaleY));

    const RectF& work = mon->workAreaPx.IsEmpty() ? mon->boundsPx : mon->workAreaPx;
    // Three alignments per edge, four side escapes, four corners and two inner slots.
    std::array<Candidate, 22> candidates{};
    size_t count = 0;
    const RectF& anchor = request.anchorRectPx;

    const auto edges = EdgeOrder(request.preferredEdge);
    for (size_t i = 0; i < edges.size(); ++i) {
        const auto edge = edges[i];
        const float bias = static_cast<float>(i) * 12.0f;
        const auto centered = MakeEdgeRect(anchor, hudW, hudH, marginX, marginY, edge);
        candidates[count++] = {centered, edge, false, bias};
        if (edge == HudEdgePreference::Top || edge == HudEdgePreference::Bottom) {
            for (float x : {anchor.left, anchor.right - hudW}) {
                candidates[count++] = {{x, centered.top, x + hudW, centered.bottom}, edge, false, bias + 40};
            }
        } else {
            for (float y : {anchor.top, anchor.bottom - hudH}) {
                candidates[count++] = {{centered.left, y, centered.right, y + hudH}, edge, false, bias + 40};
            }
        }
    }
    const bool inside = request.allowInnerPlacement && anchor.Contains(work);
    for (auto edge : edges) {
        auto slot = MakeEdgeRect(anchor, hudW, hudH, marginX, marginY, edge);
        if (edge == HudEdgePreference::Left || edge == HudEdgePreference::Right) {
            slot.left = edge == HudEdgePreference::Left ? work.left + marginX : work.right - marginX - hudW;
            slot.right = slot.left + hudW;
        } else {
            slot.top = edge == HudEdgePreference::Top ? work.top + marginY : work.bottom - marginY - hudH;
            slot.bottom = slot.top + hudH;
        }
        candidates[count++] = {slot, edge, inside, inside ? 5150.0f : 180.0f};
    }
    for (auto edge : {HudEdgePreference::Bottom, HudEdgePreference::Top}) {
        const float y = edge == HudEdgePreference::Bottom
            ? work.bottom - marginY - hudH : work.top + marginY;
        for (float x : {work.right - marginX - hudW, work.left + marginX}) {
            candidates[count++] = {{x, y, x + hudW, y + hudH}, edge, inside, inside ? 5100.0f : 250.0f};
        }
    }

    if (request.allowInnerPlacement) {
        const float cx = request.anchorRectPx.CenterX();
        candidates[count++] = Candidate{
            RectF{cx - hudW * 0.5f, request.anchorRectPx.bottom - marginY - hudH,
                  cx + hudW * 0.5f, request.anchorRectPx.bottom - marginY},
            HudEdgePreference::Bottom, true, 5000.0f,
        };
        candidates[count++] = Candidate{
            RectF{cx - hudW * 0.5f, request.anchorRectPx.top + marginY,
                  cx + hudW * 0.5f, request.anchorRectPx.top + marginY + hudH},
            HudEdgePreference::Top, true, 5020.0f,
        };
    }

    RectF cursorBox{};
    const bool hasCursor = request.cursorPointPx.has_value();
    if (hasCursor) {
        const float rx = std::max(4.0f, request.cursorAvoidRadiusDip * scaleX);
        const float ry = std::max(4.0f, request.cursorAvoidRadiusDip * scaleY);
        cursorBox = RectF{
            request.cursorPointPx->x - rx, request.cursorPointPx->y - ry,
            request.cursorPointPx->x + rx, request.cursorPointPx->y + ry,
        };
    }

    if (hasCursor && request.freezeOnCursorApproach && request.previousRectPx) {
        const auto& prev = *request.previousRectPx;
        const float overlap = prev.OverlapArea(cursorBox);
        const float overAnchor = prev.OverlapArea(anchor);
        if (overlap > 0 && work.Contains(prev) &&
            std::fabs(prev.Width() - hudW) < 0.5f && std::fabs(prev.Height() - hudH) < 0.5f &&
            (overAnchor == 0 || (request.allowInnerPlacement && anchor.Contains(prev))) &&
            std::none_of(request.obstaclesPx.begin(), request.obstaclesPx.end(),
                         [&](const RectF& obs) { return prev.OverlapArea(obs) > 0; })) {
            return {prev, mon->monitorId, mon->dpiX, mon->dpiY,
                    request.previousEdge.value_or(request.preferredEdge),
                    overAnchor > 0, false, overAnchor + overlap};
        }
    }
    float bestScore = std::numeric_limits<float>::max();
    for (const auto& cand : std::span<const Candidate>(candidates.data(), count)) {
        bool clamped = false;
        const RectF placed = ClampToWorkArea(cand.rawRect, work, clamped);

        const float shiftX = std::fabs(placed.left - cand.rawRect.left);
        const float shiftY = std::fabs(placed.top - cand.rawRect.top);
        const float clampPenalty = (shiftX + shiftY) * 2.5f;

        const float anchorOverlap = placed.OverlapArea(request.anchorRectPx);
        const float anchorPenalty = cand.isInner ? (anchorOverlap * 0.2f) : (anchorOverlap * 16.0f);

        float obstacleOverlap = 0.0f;
        for (const auto& obs : request.obstaclesPx) {
            obstacleOverlap += placed.OverlapArea(obs);
        }
        const float obstaclePenalty = obstacleOverlap * 18.0f;

        const float cursorOverlap = hasCursor ? placed.OverlapArea(cursorBox) : 0.0f;
        const bool stable = request.previousEdge == cand.edge;
        const bool freeze = request.freezeOnCursorApproach && !request.previousRectPx &&
                            request.previousEdge.value_or(request.preferredEdge) == cand.edge;
        const float cursorPenalty = freeze ? 0.0f : cursorOverlap * 24.0f;
        const float bonus = stable ? std::max(0.0f, request.stabilityBonus) : 0.0f;

        const float totalScore = cand.orderBias + clampPenalty + anchorPenalty +
                                 obstaclePenalty + cursorPenalty - bonus;
        if (totalScore < bestScore || (totalScore == bestScore && stable && result.chosenEdge != cand.edge)) {
            bestScore = totalScore;
            result.hudRectPx = placed;
            result.monitorId = mon->monitorId;
            result.appliedDpiX = mon->dpiX;
            result.appliedDpiY = mon->dpiY;
            result.chosenEdge = cand.edge;
            result.usedInnerFallback = cand.isInner;
            result.clampedToWorkArea = clamped;
            result.overlapPenalty = anchorOverlap + obstacleOverlap + cursorOverlap;
        }
    }
    return result;
}

std::vector<MonitorWorkArea> HudAvoidanceEngine::EnumerateSystemMonitors() noexcept {
    std::vector<MonitorWorkArea> monitors;
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    HMODULE shcore = LoadLibraryExW(L"Shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto getDpi = shcore != nullptr
        ? reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor"))
        : nullptr;

    struct EnumCtx {
        std::vector<MonitorWorkArea>* out;
        GetDpiForMonitorFn getDpi;
        uint32_t nextId;
    } ctx{&monitors, getDpi, 1u};

    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR hMon, HDC, LPRECT, LPARAM lParam) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lParam);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (!GetMonitorInfoW(hMon, &mi)) {
                return TRUE;
            }
            UINT dpiX = 96, dpiY = 96;
            if (c->getDpi != nullptr) {
                if (FAILED(c->getDpi(hMon, 0 /* MDT_EFFECTIVE_DPI */, &dpiX, &dpiY))) {
                    dpiX = 96;
                    dpiY = 96;
                }
            }
            try {
                c->out->push_back(MonitorWorkArea{
                    .monitorId = c->nextId++,
                    .boundsPx = {static_cast<float>(mi.rcMonitor.left), static_cast<float>(mi.rcMonitor.top),
                                 static_cast<float>(mi.rcMonitor.right), static_cast<float>(mi.rcMonitor.bottom)},
                    .workAreaPx = {static_cast<float>(mi.rcWork.left), static_cast<float>(mi.rcWork.top),
                                   static_cast<float>(mi.rcWork.right), static_cast<float>(mi.rcWork.bottom)},
                    .dpiX = static_cast<float>(dpiX),
                    .dpiY = static_cast<float>(dpiY),
                    .isPrimary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0,
                });
            } catch (...) {
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    if (shcore != nullptr) {
        FreeLibrary(shcore);
    }
    return monitors;
}

} // namespace coop::ui_d2d

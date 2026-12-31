// Purpose: Implements dynamic nowrap pill layout and hit testing.
// Entry: compute_viewer_layout, hit_test_viewer_ui.
// Layer: L5 ui_host
// Thread: UI-Thread (uses DirectWrite via coop::ui_d2d::MeasureDynamicPill).
// Ownership: returns owning ViewerLayout value struct.
// License: GPL-3.0

#include "viewer_layout.h"
#include "viewer_constants.h"
#include <coop/ui_d2d/Acrylic.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace coop::viewer {
namespace {

using coop::ui_d2d::IconId;
using coop::ui_d2d::MeasureDynamicPill;
using coop::ui_d2d::PillContent;
using coop::ui_d2d::PillStyle;

HudButton make_icon_btn(
    ToolbarAction act, float x, float y, float h, std::optional<IconId> libIcon,
    std::string_view customPath, bool active, bool fillCustom,
    std::wstring tipShortcut = {}) {
    HudButton b;
    b.action = act;
    b.libIcon = libIcon;
    b.customSvgPath = customPath;
    b.active = active;
    b.fillCustom = fillCustom;
    b.shortcut = std::move(tipShortcut);
    const float side = (std::max)(30.0f, h);
    b.rect = RectF{x, y, x + side, y + h};
    return b;
}

HudButton make_pill_btn(
    ToolbarAction act, std::wstring label, std::wstring shortcut,
    std::optional<IconId> libIcon, std::string_view customPath,
    bool active, bool isPrimary, IDWriteFactory* dwrite,
    const coop::ui_d2d::ThemeTokens& theme, float dpiScale) {
    HudButton b;
    b.action = act;
    b.libIcon = libIcon;
    b.customSvgPath = customPath;
    b.label = std::move(label);
    b.shortcut = std::move(shortcut);
    b.active = active;
    b.isPrimary = isPrimary;
    b.pillStyle.paddingLeftDip = 10.0f;
    b.pillStyle.paddingRightDip = 10.0f;
    b.pillStyle.paddingVerticalDip = 4.0f;
    b.pillStyle.minHeightDip = 32.0f;
    b.pillStyle.iconSizeDip = 15.0f;
    b.pillStyle.labelFontSizeDip = 12.5f;
    b.pillStyle.keycapFontSizeDip = 10.5f;
    b.pillStyle.dpiScale = dpiScale;
    PillContent pc{b.libIcon, b.label, b.shortcut};
    (void)MeasureDynamicPill(dwrite, pc, b.pillStyle, theme, &b.pillMetrics);
    if (!customPath.empty() && !b.label.empty()) b.pillMetrics.widthDip += 22;
    if (b.pillMetrics.widthDip < 32.0f) b.pillMetrics.widthDip = 32.0f;
    if (b.pillMetrics.heightDip < 28.0f) b.pillMetrics.heightDip = 28.0f;
    return b;
}

} // namespace

ViewerLayout compute_viewer_layout(
    const LayoutState& st, IDWriteFactory* dwrite,
    const coop::ui_d2d::ThemeTokens& theme) noexcept {
    ViewerLayout L;
    const float w = (std::max)(360.0f, st.viewW);
    const float h = (std::max)(260.0f, st.viewH);
    const float pad = 12.0f;

    L.closeCorner = st.isFullscreen ? RectF{w - kCloseCornerSizeDip, 0.0f, w, kCloseCornerSizeDip} : RectF{};
    L.topBar = RectF{pad, 10.0f, w - pad - (st.isFullscreen ? kCloseCornerSizeDip : 0.0f), 10.0f + kTopBarHeightDip};

    // Keep the six image actions together even if the window is only 360 DIP wide.
    using coop::ui_d2d::ResolveHudText;
    const auto language = coop::ui_d2d::CurrentAppearance().language;
    std::vector<HudButton> commands, utilities;
    try {
        auto command = [&](ToolbarAction action, std::wstring label, std::optional<IconId> icon,
                           std::string_view path, bool active = false) {
            commands.push_back(make_pill_btn(action, std::move(label), {}, icon, path, active, false,
                                             dwrite, theme, st.dpiScale));
        };
        command(ToolbarAction::ToggleActualSize, L"1:1", {}, svg::kActual, st.isActualZoom);
        command(ToolbarAction::FitToWindow, ResolveHudText("viewer.fit", language), {}, svg::kFit);
        command(ToolbarAction::RotateCw, ResolveHudText("viewer.rotate", language), {}, svg::kRotateCw);
        command(ToolbarAction::OcrImage, ResolveHudText("viewer.ocr", language), IconId::ToolOcr, {});
        command(ToolbarAction::PinToScreen, ResolveHudText("viewer.pin", language), IconId::ToolPin, {});
        command(ToolbarAction::ToggleInfo, ResolveHudText("viewer.info", language), {}, svg::kInfo, st.showInfo);
        const auto themeIcon = theme.mode == coop::ui_d2d::ResolvedThemeMode::Dark
            ? IconId::ActThemeSun : IconId::ActThemeMoon;
        utilities.push_back(make_icon_btn(ToolbarAction::ToggleThemeMode, 0, 0, 32, themeIcon, {}, false, false));
        utilities.push_back(make_icon_btn(ToolbarAction::ToggleThemeAccent, 0, 0, 32, {}, svg::kPalette,
                                           theme.accent == coop::ui_d2d::ThemeAccent::Blue, false));
        utilities.push_back(make_icon_btn(ToolbarAction::ToggleFullscreen, 0, 0, 32, {},
                                           st.isFullscreen ? svg::kMinimize : svg::kMaximize, false, false));
        utilities.push_back(make_icon_btn(ToolbarAction::OpenImageFile, 0, 0, 32, {}, svg::kFolder, false, false));
    } catch (...) {}

    constexpr float stride = 36.f;
    const float available = L.topBar.width() - 16.f;
    const float utilityWidth = stride * float(utilities.size()) - 4.f;
    float commandWidth = -4.f;
    for (const auto& b : commands) commandWidth += b.pillMetrics.widthDip + 4.f;
    const bool wrap = commandWidth + utilityWidth + 16.f > available;
    if (wrap) L.topBar.bottom += stride;
    const bool compact = commandWidth > available;
    const float ry = L.topBar.top + 6.f;
    float rx = L.topBar.right - 8.f;
    auto place = [&](std::vector<HudButton>& items, float y, bool iconsOnly) {
        for (auto it = items.rbegin(); it != items.rend(); ++it) {
            if (iconsOnly) it->compactHint.swap(it->label);
            const float bw = it->label.empty() ? 32.f : it->pillMetrics.widthDip;
            it->rect = RectF{rx - bw, y, rx, y + 32.f};
            rx -= bw + 4.f;
            L.buttons.push_back(std::move(*it));
        }
    };
    place(utilities, ry, true);
    const float titleEnd = rx;
    if (wrap) {
        rx = L.topBar.right - 8.f;
    } else {
        L.separators.push_back(RectF{rx - 8.f, ry, rx, ry + 32.f});
        rx -= 12.f;
    }
    place(commands, wrap ? ry + stride : ry, compact);
    if (wrap) rx = titleEnd;

    // Left title + optional snapshot badge measured dynamically with nowrap.
    PillStyle titleStyle;
    titleStyle.paddingLeftDip = 10.0f; titleStyle.paddingRightDip = 10.0f;
    titleStyle.minHeightDip = 28.0f; titleStyle.iconSizeDip = 16.0f;
    titleStyle.labelFontSizeDip = 13.0f; titleStyle.dpiScale = st.dpiScale;
    PillContent titleContent{IconId::ToolPhotoViewer, st.titleText, st.statusText};
    (void)MeasureDynamicPill(dwrite, titleContent, titleStyle, theme, &L.titleMetrics);
    const float maxTitleW = (std::max)(0.0f, rx - L.topBar.left - 12.0f);
    if (maxTitleW < 48.f) L.titleMetrics.widthDip = 0.f;
    L.titleRect = RectF{L.topBar.left + 6.0f, ry, L.topBar.left + 6.0f + (std::min)(L.titleMetrics.widthDip, maxTitleW), ry + 28.0f};

    // Bottom toolbar: navigation, zoom, inverse rotation, flip and file actions.
    L.bottomBar = RectF{pad, h - kBottomBarHeightDip - 10.0f, w - pad, h - 10.0f};
    const bool showFilm = st.siblingCount > 1u && w >= 680.0f;
    std::vector<HudButton> botBtns;
    try {
        const float bh = 32.0f;
        const auto addIcon = [&](ToolbarAction a, std::optional<IconId> lib, std::string_view p, bool act, bool fill = false) {
            botBtns.push_back(make_icon_btn(a, 0, 0, bh, lib, p, act, fill));
        };
        if (st.siblingCount > 1u) addIcon(ToolbarAction::PrevImage, std::nullopt, svg::kChevronLeft, false);
        addIcon(ToolbarAction::ToggleSlideshow, std::nullopt, st.isSlideshow ? svg::kPause : svg::kPlay, st.isSlideshow, true);
        if (st.siblingCount > 1u) addIcon(ToolbarAction::NextImage, IconId::ActChevronRight, {}, false);
        addIcon(ToolbarAction::ZoomOut, std::nullopt, svg::kZoomOut, false);
        addIcon(ToolbarAction::ZoomIn, std::nullopt, svg::kZoomIn, false);
        addIcon(ToolbarAction::RotateCcw, std::nullopt, svg::kRotateCcw, false);
        addIcon(ToolbarAction::FlipHorizontal, std::nullopt, svg::kFlipH, st.isFlippedH);
        addIcon(ToolbarAction::FlipVertical, std::nullopt, svg::kFlipV, st.isFlippedV);
        if (st.panoramaDetected || st.isPanorama) addIcon(ToolbarAction::TogglePanorama, std::nullopt, svg::kPanorama, st.isPanorama);
        addIcon(ToolbarAction::CopyImage, IconId::ActCopy, {}, false);
        addIcon(ToolbarAction::SaveFramePng, IconId::ActSave, {}, false);
        addIcon(ToolbarAction::RevealInExplorer, std::nullopt, svg::kLocate, false);
        addIcon(ToolbarAction::DeleteToRecycleBin, std::nullopt, svg::kTrash, false);
    } catch (...) {}

    const auto group_of = [](ToolbarAction a) -> int {
        switch (a) {
            case ToolbarAction::PrevImage:
            case ToolbarAction::ToggleSlideshow:
            case ToolbarAction::NextImage: return 0;
            case ToolbarAction::ZoomOut:
            case ToolbarAction::ToggleActualSize:
            case ToolbarAction::ZoomIn: return 1;
            case ToolbarAction::RotateCcw:
            case ToolbarAction::RotateCw:
            case ToolbarAction::FlipHorizontal:
            case ToolbarAction::FlipVertical: return 2;
            case ToolbarAction::TogglePanorama: return 3;
            case ToolbarAction::DeleteToRecycleBin: return 5;
            default: return 4;
        }
    };
    // Keep zoom and its two controls on one row. At 360 DIP even the
    // largest second row (reverse rotation through delete) fits intact.
    constexpr float side = 32.f, gap = 4.f, sepSlotW = 12.f, zoomSlot = 56.f;
    auto rowWidth = [&](size_t first, size_t last) {
        float width = 0.f;
        for (size_t i = first; i < last; ++i) {
            if (i > first) {
                width += gap;
                if (group_of(botBtns[i-1].action) != group_of(botBtns[i].action)) width += sepSlotW;
            }
            width += side;
            if (botBtns[i].action == ToolbarAction::ZoomOut) width += zoomSlot;
        }
        return width;
    };
    const float totalBtnW = rowWidth(0, botBtns.size());
    const bool twoRows = totalBtnW + 16.f > L.bottomBar.width();
    if (!showFilm && !twoRows) {
        const float half = totalBtnW * .5f + 8.f;
        L.bottomBar = {w * .5f - half, h - 58.f, w * .5f + half, h - 10.f};
    }
    auto placeRow = [&](size_t first, size_t last, float y) {
        float x = showFilm ? L.bottomBar.left + 10.f : L.bottomBar.cx() - rowWidth(first, last) * .5f;
        for (size_t i = first; i < last; ++i) {
            auto& b = botBtns[i];
            if (i > first && group_of(b.action) != group_of(botBtns[i-1].action)) {
                L.separators.push_back({x - gap, y + 2.f, x + sepSlotW, y + side - 2.f});
                x += sepSlotW;
            }
            b.rect = {x, y, x + side, y + side};
            x += side + gap;
            if (b.action == ToolbarAction::ZoomOut) {
                L.zoomReadout = {x, y, x + zoomSlot - gap, y + side};
                x += zoomSlot;
            }
            L.buttons.push_back(std::move(b));
        }
        return x;
    };
    float bx{};
    if (twoRows) {
        size_t split = 0;
        while (split < botBtns.size() && group_of(botBtns[split].action) <= 1) ++split;
        placeRow(0, split, L.bottomBar.top + 2.f);
        placeRow(split, botBtns.size(), L.bottomBar.bottom - side - 2.f);
    } else {
        bx = placeRow(0, botBtns.size(), L.bottomBar.cy() - side * .5f);
    }

    if (showFilm) {
        const float fx0 = (std::max)(bx + 12.0f, L.bottomBar.left + totalBtnW + 24.0f);
        const float fx1 = L.bottomBar.right - 10.0f;
        if (fx1 - fx0 > kFilmstripItemDip) {
            L.filmstripRect = RectF{fx0, L.bottomBar.top + 10.0f, fx1, L.bottomBar.bottom - 10.0f};
            const float step = kFilmstripItemDip + kFilmstripGapDip;
            const float centerOff = (fx0 + fx1) * 0.5f - kFilmstripItemDip * 0.5f;
            const float baseX = centerOff - st.currentIndex * step - st.filmstripScrollDip;
            for (size_t i = 0; i < st.siblingCount; ++i) {
                const float sx = baseX + static_cast<float>(i) * step;
                if (sx + kFilmstripItemDip < fx0 - 4.0f || sx > fx1 + 4.0f) continue;
                const float sy = L.filmstripRect.cy() - kFilmstripItemDip * 0.5f;
                L.filmstripItems.push_back(FilmstripSlot{i, RectF{sx, sy, sx + kFilmstripItemDip, sy + kFilmstripItemDip}});
            }
        }
    }

    if (st.isAnimated) {
        const float aw = (std::min)(440.0f, w - 40.0f);
        L.animBar = RectF{(w - aw) * 0.5f, L.bottomBar.top - kAnimBarHeightDip - 8.0f, (w + aw) * 0.5f, L.bottomBar.top - 8.0f};
        const float ay = L.animBar.cy() - 16.0f;
        L.buttons.push_back(make_icon_btn(ToolbarAction::AnimTogglePlay, L.animBar.left + 6.0f, ay, 32.0f,
                                          std::nullopt, st.animPlaying ? svg::kPause : svg::kPlay, false, true));
        L.buttons.push_back(make_icon_btn(ToolbarAction::AnimPrevFrame, L.animBar.left + 42.0f, ay, 32.0f,
                                          std::nullopt, svg::kChevronLeft, false, false));
        L.buttons.push_back(make_icon_btn(ToolbarAction::AnimNextFrame, L.animBar.left + 78.0f, ay, 32.0f,
                                          IconId::ActChevronRight, {}, false, false));
        const std::wstring speedLabel = st.animSpeed < 0.75f ? L"0.5x" : (st.animSpeed > 1.5f ? L"2x" : L"1x");
        HudButton speedCtrl = make_pill_btn(ToolbarAction::AnimCycleSpeed, speedLabel, {}, std::nullopt, {},
                                            std::fabs(st.animSpeed - 1.0f) > 0.05f, false, dwrite, theme, st.dpiScale);
        const float speedSpan = (std::min)(54.0f, (std::max)(36.0f, speedCtrl.pillMetrics.widthDip));
        const float speedRight = L.animBar.right - 6.0f;
        speedCtrl.rect = RectF{speedRight - speedSpan, L.animBar.cy() - 14.0f, speedRight, L.animBar.cy() + 14.0f};
        float scrubRight = speedCtrl.rect.left - 8.0f;
        if (scrubRight - (L.animBar.left + 118.0f) >= 84.0f) {
            const float counterSpan = 52.0f;
            L.animFrameRect = RectF{speedCtrl.rect.left - 4.0f - counterSpan, L.animBar.top + 3.0f,
                                    speedCtrl.rect.left - 4.0f, L.animBar.bottom - 3.0f};
            scrubRight = L.animFrameRect.left - 8.0f;
        }
        L.animScrubber = RectF{L.animBar.left + 118.0f, L.animBar.cy() - 8.0f,
                               (std::max)(L.animBar.left + 130.0f, scrubRight), L.animBar.cy() + 8.0f};
        L.buttons.push_back(std::move(speedCtrl));
    }

    // Keep shortcut chords and technical suffixes LTR even in a right-to-left HUD.
    const bool rtl = coop::ui_d2d::IsRtlHudLanguage(language);
    const auto isolate = [rtl](std::wstring_view text) {
        return rtl ? L"\u2066" + std::wstring(text) + L"\u2069" : std::wstring(text);
    };
    const auto hint = [&](std::wstring label, std::wstring_view shortcut = {},
                          std::wstring_view technicalSuffix = {}) {
        if (!technicalSuffix.empty()) {
            label += L' ';
            label += isolate(technicalSuffix);
        }
        if (!shortcut.empty()) {
            label += L" · ";
            label += isolate(shortcut);
        }
        return label;
    };
    for (auto& b : L.buttons) {
        switch (b.action) {
            case ToolbarAction::ToggleActualSize: b.compactHint = hint(ResolveHudText("viewer.actual_size", language), L"1", L"1:1"); break;
            case ToolbarAction::FitToWindow: b.compactHint = hint(ResolveHudText("viewer.fit", language), L"0"); break;
            case ToolbarAction::OcrImage: b.compactHint = hint(ResolveHudText("viewer.ocr", language), L"O"); break;
            case ToolbarAction::PinToScreen: b.compactHint = hint(ResolveHudText("viewer.pin", language), L"Ctrl + Shift + P"); break;
            case ToolbarAction::ToggleInfo: b.compactHint = hint(ResolveHudText("viewer.info", language), L"I"); break;
            case ToolbarAction::ToggleThemeMode: b.compactHint = hint(ResolveHudText("viewer.toggle_theme", language), L"T"); break;
            case ToolbarAction::ToggleThemeAccent: b.compactHint = hint(ResolveHudText("viewer.toggle_accent", language), L"Shift + T"); break;
            case ToolbarAction::ToggleFullscreen: b.compactHint = hint(ResolveHudText(st.isFullscreen ? "viewer.exit_fullscreen" : "viewer.fullscreen", language), L"F11"); break;
            case ToolbarAction::OpenImageFile: b.compactHint = hint(ResolveHudText("viewer.open", language), L"Ctrl + O"); break;
            case ToolbarAction::PrevImage: b.compactHint = hint(ResolveHudText("viewer.previous_image", language), L"←"); break;
            case ToolbarAction::NextImage: b.compactHint = hint(ResolveHudText("viewer.next_image", language), L"→"); break;
            case ToolbarAction::ToggleSlideshow: b.compactHint = hint(ResolveHudText(st.isSlideshow ? "viewer.stop_slideshow" : "viewer.play_slideshow", language), L"F5"); break;
            case ToolbarAction::ZoomOut: b.compactHint = hint(ResolveHudText("viewer.zoom_out", language), L"-"); break;
            case ToolbarAction::ZoomIn: b.compactHint = hint(ResolveHudText("viewer.zoom_in", language), L"+"); break;
            case ToolbarAction::RotateCcw: b.compactHint = hint(ResolveHudText("viewer.rotate_ccw", language), L"Shift + R"); break;
            case ToolbarAction::RotateCw: b.compactHint = hint(ResolveHudText("viewer.rotate_cw", language), L"R"); break;
            case ToolbarAction::FlipHorizontal: b.compactHint = hint(ResolveHudText("viewer.flip_horizontal", language), L"H"); break;
            case ToolbarAction::FlipVertical: b.compactHint = hint(ResolveHudText("viewer.flip_vertical", language), L"V"); break;
            case ToolbarAction::TogglePanorama: b.compactHint = hint(ResolveHudText("viewer.panorama", language), L"P"); break;
            case ToolbarAction::CopyImage: b.compactHint = hint(ResolveHudText("common.copy", language), L"Ctrl + C"); break;
            case ToolbarAction::SaveFramePng: b.compactHint = hint(ResolveHudText("common.save", language), L"Ctrl + S", L"PNG"); break;
            case ToolbarAction::RevealInExplorer: b.compactHint = hint(ResolveHudText("viewer.reveal", language)); break;
            case ToolbarAction::DeleteToRecycleBin: b.compactHint = hint(ResolveHudText("viewer.recycle", language), L"Del"); break;
            case ToolbarAction::AnimTogglePlay: b.compactHint = hint(ResolveHudText(st.animPlaying ? "viewer.animation_pause" : "viewer.animation_play", language), L"Space"); break;
            case ToolbarAction::AnimPrevFrame: b.compactHint = hint(ResolveHudText("viewer.previous_frame", language), L","); break;
            case ToolbarAction::AnimNextFrame: b.compactHint = hint(ResolveHudText("viewer.next_frame", language), L"."); break;
            case ToolbarAction::AnimCycleSpeed: b.compactHint = hint(ResolveHudText("viewer.cycle_speed", language), L"S"); break;
            default: break;
        }
    }
    // Keyboard focus follows the same visual order as the pointer.
    std::sort(L.buttons.begin(), L.buttons.end(), [](const HudButton& a, const HudButton& b) {
        if (a.rect.top != b.rect.top) return a.rect.top < b.rect.top;
        return a.rect.left < b.rect.left;
    });
    return L;
}

HitResult hit_test_viewer_ui(const ViewerLayout& L, float x, float y, bool hudVisible) noexcept {
    if (L.closeCorner.width() > 0.0f && L.closeCorner.height() > 0.0f && L.closeCorner.contains(x, y)) {
        return HitResult{HitKind::CloseCorner};
    }
    if (hudVisible) {
        for (const auto& b : L.buttons) {
            if (b.rect.contains(x, y)) return HitResult{HitKind::Button, b.action};
        }
        if (L.zoomReadout.width() > 0.f && L.zoomReadout.contains(x, y))
            return HitResult{HitKind::Button, ToolbarAction::ToggleActualSize};
        if (L.animScrubber.width() > 0.0f && L.animScrubber.contains(x, y)) {
            const float ratio = std::clamp((x - L.animScrubber.left) / L.animScrubber.width(), 0.0f, 1.0f);
            return HitResult{HitKind::AnimScrubber, ToolbarAction::None, 0, ratio};
        }
        if (L.filmstripRect.width() > 0.0f && L.filmstripRect.contains(x, y)) {
            for (const auto& it : L.filmstripItems) {
                if (it.rect.contains(x, y)) return HitResult{HitKind::FilmstripItem, ToolbarAction::None, it.index};
            }
        }
        if (L.topBar.contains(x, y) || L.bottomBar.contains(x, y) ||
            (L.animBar.width() > 0.0f && L.animBar.contains(x, y))) {
            return HitResult{HitKind::None};
        }
    }
    return HitResult{HitKind::Canvas};
}

} // namespace coop::viewer

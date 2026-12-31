#pragma once
// Purpose: Real-catalog PhotoViewer tooltip and adaptive layout contracts.
// Entry: test_viewer_hud_l10n.
// Layer: L5 ui_host tests
// Thread: single-threaded, existing DirectWrite factory; no windows or rendering.
// Ownership: process-local appearance/directory restored after the test.
// License: GPL-3.0

#include <coop/ui_d2d/Acrylic.h>
#include <algorithm>
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "viewer_layout.h"

namespace coop::viewer::tests {

template<class Check>
void test_viewer_hud_l10n(IDWriteFactory* dw, const std::filesystem::path& hudDir, Check&& check) {
    using namespace coop::ui_d2d;
    check(dw != nullptr && std::filesystem::is_directory(hudDir),
          "Viewer localization test uses DirectWrite and the shipped HUD catalogs");
    if (!dw || !std::filesystem::is_directory(hudDir)) return;

    struct RestoreAppearance {
        AppearanceState appearance = CurrentAppearance();
        std::wstring hudDirectory = GetHudI18nDirectory();
        ~RestoreAppearance() {
            SetHudI18nDirectory(hudDirectory);
            (void)PublishAppearance(appearance);
        }
    } restore;
    SetHudI18nDirectory(hudDir.wstring());
    const auto& theme = GetThemeTokens(ThemeAccent::Clay, ResolvedThemeMode::Light);
    constexpr std::string_view newKeys[]{
        "viewer.actual_size", "viewer.fullscreen", "viewer.exit_fullscreen",
        "viewer.previous_image", "viewer.next_image", "viewer.play_slideshow",
        "viewer.stop_slideshow", "viewer.zoom_out", "viewer.zoom_in",
        "viewer.rotate_ccw", "viewer.rotate_cw", "viewer.flip_horizontal", "viewer.flip_vertical",
        "viewer.animation_play", "viewer.animation_pause", "viewer.previous_frame",
        "viewer.next_frame", "viewer.cycle_speed", "viewer.loading", "viewer.title"
    };
    struct TooltipSpec {
        ToolbarAction action;
        std::string_view key;
        std::wstring_view shortcut;
        std::wstring_view technicalSuffix{};
    };
    const auto languages = SupportedHudLanguageCodes();
    std::vector<std::string_view> sequence(languages.begin(), languages.end());
    sequence.emplace_back("en"); // Specifically switch back after the final Arabic pack.

    for (const auto language : sequence) {
        auto appearance = restore.appearance;
        appearance.language = std::string(language);
        (void)PublishAppearance(appearance);
        const bool rtl = IsRtlHudLanguage(language);
        const auto isolate = [rtl](std::wstring_view text) {
            return rtl ? L"\u2066" + std::wstring(text) + L"\u2069" : std::wstring(text);
        };

        // A key existing in every file is not sufficient if a language silently
        // falls back to English. Check every newly introduced label independently.
        bool translated = true;
        for (const auto key : newKeys) {
            const auto text = ResolveHudText(key, language);
            const auto tail = key.substr(key.rfind('.') + 1);
            translated = translated && !text.empty() && text != std::wstring(tail.begin(), tail.end());
            if (language != "en") translated = translated && text != ResolveHudText(key, "en");
        }
        const auto prefix = "Viewer HUD (" + std::string(language) + "): ";
        check(translated, (prefix + "all 20 new keys load their actual locale, not raw-key or English fallback").c_str());
        // Representative exact labels from distinct scripts and both Chinese variants.
        if (language == "en") {
            check(ResolveHudText("viewer.loading") == L"Loading…" &&
                  ResolveHudText("viewer.previous_image") == L"Previous image",
                  "English viewer loading/previous image labels");
        } else if (language == "ja") {
            check(ResolveHudText("viewer.loading") == L"読み込み中…" &&
                  ResolveHudText("viewer.previous_image") == L"前の画像" &&
                  ResolveHudText("viewer.title") == L"Co-op Tools 画像ビューアー",
                  "Japanese viewer loading/title/navigation labels");
        } else if (language == "zh-TW") {
            check(ResolveHudText("viewer.loading") == L"載入中…" &&
                  ResolveHudText("viewer.previous_image") == L"上一張",
                  "Traditional Chinese uses its own script, not simplified Chinese");
        } else if (language == "ar") {
            check(ResolveHudText("viewer.loading") == L"جارٍ التحميل…" &&
                  ResolveHudText("viewer.previous_image") == L"الصورة السابقة",
                  "Arabic viewer loading/navigation labels");
        }

        // Exercise both state branches, with actual Action objects rather than
        // testing a duplicated string-format helper in isolation.
        for (const bool active : {false, true}) {
            LayoutState ls{};
            ls.viewW = active ? 360.0f : 1280.0f;
            ls.viewH = 480.0f;
            ls.dpiScale = active ? 1.5f : 1.0f;
            ls.siblingCount = 5;
            ls.panoramaDetected = true;
            ls.isAnimated = true;
            ls.isFullscreen = active;
            ls.isSlideshow = active;
            ls.animPlaying = active;
            ls.titleText = ResolveHudText("viewer.title");
            const auto layout = compute_viewer_layout(ls, dw, theme);
            const TooltipSpec specs[]{
                {ToolbarAction::ToggleActualSize, "viewer.actual_size", L"1", L"1:1"},
                {ToolbarAction::FitToWindow, "viewer.fit", L"0"},
                {ToolbarAction::OcrImage, "viewer.ocr", L"O"},
                {ToolbarAction::PinToScreen, "viewer.pin", L"Ctrl + Shift + P"},
                {ToolbarAction::ToggleInfo, "viewer.info", L"I"},
                {ToolbarAction::ToggleThemeMode, "viewer.toggle_theme", L"T"},
                {ToolbarAction::ToggleThemeAccent, "viewer.toggle_accent", L"Shift + T"},
                {ToolbarAction::ToggleFullscreen, active ? "viewer.exit_fullscreen" : "viewer.fullscreen", L"F11"},
                {ToolbarAction::OpenImageFile, "viewer.open", L"Ctrl + O"},
                {ToolbarAction::PrevImage, "viewer.previous_image", L"←"},
                {ToolbarAction::NextImage, "viewer.next_image", L"→"},
                {ToolbarAction::ToggleSlideshow, active ? "viewer.stop_slideshow" : "viewer.play_slideshow", L"F5"},
                {ToolbarAction::ZoomOut, "viewer.zoom_out", L"-"},
                {ToolbarAction::ZoomIn, "viewer.zoom_in", L"+"},
                {ToolbarAction::RotateCcw, "viewer.rotate_ccw", L"Shift + R"},
                {ToolbarAction::RotateCw, "viewer.rotate_cw", L"R"},
                {ToolbarAction::FlipHorizontal, "viewer.flip_horizontal", L"H"},
                {ToolbarAction::FlipVertical, "viewer.flip_vertical", L"V"},
                {ToolbarAction::TogglePanorama, "viewer.panorama", L"P"},
                {ToolbarAction::CopyImage, "common.copy", L"Ctrl + C"},
                {ToolbarAction::SaveFramePng, "common.save", L"Ctrl + S", L"PNG"},
                {ToolbarAction::RevealInExplorer, "viewer.reveal", L""},
                {ToolbarAction::DeleteToRecycleBin, "viewer.recycle", L"Del"},
                {ToolbarAction::AnimTogglePlay, active ? "viewer.animation_pause" : "viewer.animation_play", L"Space"},
                {ToolbarAction::AnimPrevFrame, "viewer.previous_frame", L","},
                {ToolbarAction::AnimNextFrame, "viewer.next_frame", L"."},
                {ToolbarAction::AnimCycleSpeed, "viewer.cycle_speed", L"S"},
            };
            bool matches = layout.buttons.size() == std::size(specs);
            std::string firstMismatch;
            for (const auto& spec : specs) {
                auto expected = ResolveHudText(spec.key, language);
                if (!spec.technicalSuffix.empty()) {
                    expected += L' ';
                    expected += isolate(spec.technicalSuffix);
                }
                if (!spec.shortcut.empty()) {
                    expected += L" · ";
                    expected += isolate(spec.shortcut);
                }
                const auto button = std::find_if(layout.buttons.begin(), layout.buttons.end(),
                    [&](const HudButton& b) { return b.action == spec.action; });
                if (button == layout.buttons.end() || button->compactHint != expected) {
                    matches = false;
                    if (firstMismatch.empty()) firstMismatch = std::string(spec.key);
                }
            }
            const auto variant = active ? "narrow/active " : "wide/inactive ";
            check(matches, (prefix + variant + "all 27 tooltips localize correctly with unchanged shortcuts: " +
                  firstMismatch).c_str());

            // All controls remain in their bars, keep unique pointer hit targets,
            // and stay in visual focus order for both LTR and RTL reading.
            bool geometry = true;
            for (size_t i = 0; i < layout.buttons.size(); ++i) {
                const auto& b = layout.buttons[i];
                const auto inside = [&](const RectF& bar) {
                    return bar.contains(b.rect.left, b.rect.top) && bar.contains(b.rect.right, b.rect.bottom);
                };
                const auto hit = hit_test_viewer_ui(layout, b.rect.cx(), b.rect.cy(), true);
                geometry = geometry && b.rect.width() > 0.0f && b.rect.height() > 0.0f &&
                    (inside(layout.topBar) || inside(layout.bottomBar) || inside(layout.animBar)) &&
                    hit.kind == HitKind::Button && hit.action == b.action;
                for (size_t j = i + 1; j < layout.buttons.size(); ++j) {
                    const auto& r = layout.buttons[j].rect;
                    geometry = geometry && !(b.rect.left < r.right && r.left < b.rect.right &&
                        b.rect.top < r.bottom && r.top < b.rect.bottom);
                }
                if (i > 0) {
                    const auto& prev = layout.buttons[i - 1].rect;
                    geometry = geometry && (prev.top < b.rect.top ||
                        (prev.top == b.rect.top && prev.left <= b.rect.left));
                }
            }
            check(geometry, (prefix + variant + "toolbars stay in bounds; hit targets and visual focus order remain valid").c_str());
        }
    }
}

} // namespace coop::viewer::tests

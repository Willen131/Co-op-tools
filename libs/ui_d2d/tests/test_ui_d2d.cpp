// Layer: L2 libs/ui_d2d Tests
// Role: End-to-end C++20 verification of ThemeTokens, 73 SVG D2D icons, 32 tool-key mappings, DynamicPill, NoiseBrush, and HudAvoidance.
// Dependencies: coop::ui_d2d, d2d1, dwrite, wincodec, ole32.
// Thread Affinity: Single-threaded STA test harness using headless WIC D2D render target.
// Ownership: All COM objects managed via Microsoft::WRL::ComPtr; zero leaks.
// Invariants: Zero mocks/stubs; exercises real Direct2D, DirectWrite, and WIC rasterization.

#include <Windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "coop/ui_d2d/DynamicPillLayout.h"
#include "coop/ui_d2d/HudAvoidanceEngine.h"
#include "coop/ui_d2d/IconRegistry.h"
#include "coop/ui_d2d/NoiseBrush.h"
#include "coop/ui_d2d/SvgPathGeometry.h"
#include "coop/ui_d2d/ThemeTokens.h"

namespace {

using namespace coop::ui_d2d;
using Microsoft::WRL::ComPtr;

int gFailures = 0;

void Check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
        ++gFailures;
    }
}

#define CHECK(expr) Check(static_cast<bool>(expr), #expr, __LINE__)

bool Near(float a, float b, float eps = 0.01f) {
    return std::fabs(a - b) <= eps;
}

uint32_t CountNonZeroAlphaPixels(IWICBitmap* bmp) {
    UINT w = 0, h = 0;
    if (FAILED(bmp->GetSize(&w, &h))) return 0;
    WICRect rc{0, 0, static_cast<INT>(w), static_cast<INT>(h)};
    ComPtr<IWICBitmapLock> lock;
    if (FAILED(bmp->Lock(&rc, WICBitmapLockRead, &lock))) return 0;
    UINT stride = 0, bufSize = 0;
    BYTE* ptr = nullptr;
    if (FAILED(lock->GetStride(&stride)) || FAILED(lock->GetDataPointer(&bufSize, &ptr))) return 0;
    uint32_t lit = 0;
    for (UINT y = 0; y < h; ++y) {
        const BYTE* row = ptr + y * stride;
        for (UINT x = 0; x < w; ++x) {
            if (row[x * 4u + 3u] > 0) ++lit;
        }
    }
    return lit;
}

void TestThemeTokens() {
    const auto& cl = GetThemeTokens(ThemeAccent::Clay, ThemeMode::Light, false);
    const auto& cd = GetThemeTokens(ThemeAccent::Clay, ThemeMode::System, true);
    const auto& bl = GetThemeTokens(ThemeAccent::Blue, ThemeMode::System, false);
    const auto& bd = GetThemeTokens(ThemeAccent::Blue, ThemeMode::Dark, false);

    CHECK(cl.accent == ThemeAccent::Clay && cl.mode == ResolvedThemeMode::Light);
    CHECK(cd.accent == ThemeAccent::Clay && cd.mode == ResolvedThemeMode::Dark);
    CHECK(bl.accent == ThemeAccent::Blue && bl.mode == ResolvedThemeMode::Light);
    CHECK(bd.accent == ThemeAccent::Blue && bd.mode == ResolvedThemeMode::Dark);

    // Exact colors from design.md §3.3
    CHECK(Near(cl.colors.accent.r, 0xC9 / 255.0f) && Near(cl.colors.accent.g, 0x64 / 255.0f));
    CHECK(Near(bl.colors.accent.r, 0x00 / 255.0f) && Near(bl.colors.accent.g, 0x67 / 255.0f));
    CHECK(Near(bd.colors.switchKnobOn.r, 0x10 / 255.0f) && Near(bd.colors.switchKnobOn.b, 0x18 / 255.0f));
    CHECK(cd.colors.bg.r > 0.1f && bd.colors.bg.r > 0.1f); // Never #000000 dark bg

    auto checkText3 = [](const ThemeTokens& theme, D2D1_COLOR_F expected) {
        const auto& text = theme.colors.text3;
        CHECK(text.r == expected.r && text.g == expected.g && text.b == expected.b && text.a == 1.f);
        auto luminance = [](D2D1_COLOR_F color) {
            auto linear = [](double c) {
                return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
            };
            return 0.2126 * linear(color.r) + 0.7152 * linear(color.g) + 0.0722 * linear(color.b);
        };
        // Compare the palette RGB values before backdrop compositing.
        const double fg = luminance(text) + 0.05;
        const double bg = luminance(theme.colors.bg) + 0.05;
        CHECK((fg > bg ? fg / bg : bg / fg) >= 4.5);
    };
    checkText3(cl, Rgba8(0x76, 0x74, 0x6E));
    checkText3(cd, Rgba8(0x94, 0x8F, 0x86));
    checkText3(bl, Rgba8(0x70, 0x70, 0x70));
    checkText3(bd, Rgba8(0x9E, 0x9E, 0x9E));

    for (const ThemeTokens* t : {&cl, &cd, &bl, &bd}) {
        CHECK(Near(t->colors.priText.r, 1.0f) && Near(t->colors.priText.g, 1.0f) && Near(t->colors.priText.b, 1.0f));
        CHECK(t->typography.bodyWeight == 400 && t->typography.controlWeight == 400);
        CHECK(t->typography.pageTitleWeight == 600);
    }

    CHECK(cl.usesIconTileBackground && cd.usesIconTileBackground);
    CHECK(!bl.usesIconTileBackground && !bd.usesIconTileBackground);
    CHECK(cl.noise.enabled && Near(cl.noise.opacity, 0.025f, 0.001f) && !cl.noise.useScreenBlend);
    CHECK(cd.noise.enabled && Near(cd.noise.opacity, 0.030f, 0.001f) && cd.noise.useScreenBlend);
    CHECK(!bl.noise.enabled && !bd.noise.enabled);
    CHECK(Near(cl.typography.listDividerInsetDip, 70.0f));
    CHECK(Near(bl.typography.listDividerInsetDip, 58.0f));
}

void TestIconsAndD2DRendering(ID2D1Factory* d2d, IWICImagingFactory* wic) {
    const auto icons = AllIcons();
    CHECK(icons.size() == 73u);
    CHECK(icons.size() >= 36u);

    std::set<std::string> slugs;
    for (const auto& icon : icons) {
        CHECK(!icon.slug.empty());
        CHECK(icon.pathCount >= 1u);
        CHECK(Near(icon.viewBoxSize, 24.0f));
        CHECK(slugs.insert(std::string(icon.slug)).second);
        const auto found = FindIconBySlug(icon.slug);
        CHECK(found.has_value() && *found == icon.id);
    }

    // Grammar stress: relative coords, compact arc flags, scientific notation, smooth S/T, zero-radius arc.
    auto stress = ParseSvgPathToD2D(
        d2d,
        "M2 2h1e1v5l3-2c1 2 3 2 4 0s3-2 4 0q1 2 2 0t2 0a2 2 0 012 2a0 0 0 0 0 2 2z",
        D2D1_FIGURE_BEGIN_HOLLOW);
    CHECK(stress.Succeeded());
    CHECK(stress.commandCount >= 11u);
    CHECK(stress.figureCount == 1u);

    // Valid SVG 1.1 numeric edge cases (leading +, leading/trailing dot, compact decimals, subnormal).
    auto validNums = ParseSvgPathToD2D(
        d2d,
        "M+1.5e-2 -.5L1. 2.l1.2.3h-1e1v+2e0L1e-40 0z",
        D2D1_FIGURE_BEGIN_HOLLOW);
    CHECK(validNums.Succeeded());

    // Invalid SVG numeric inputs must be rejected cleanly without truncation or infinite loop.
    const std::string overlongLeadingZeros = "M" + std::string(70, '0') + "1 0";
    const std::string overlongTrailingExp = "M1." + std::string(70, '0') + "e999 0";
    const std::string overlongFraction = "M0." + std::string(70, '0') + "5 0";
    const std::array<std::string_view, 18> invalidPaths = {
        overlongLeadingZeros,
        overlongTrailingExp,
        overlongFraction,
        "M1e40 0",
        "M-1e40 0",
        "M1e309 0",
        "M0 0L1e-999 0",
        "M3e38 0l3e38 0",
        "M0 0C0 0 3e38 0 -3e38 0S0 0 0 0",
        "M1e 2",
        "M1e+ 2",
        "M1e- 2",
        "M1E 2",
        "M0 0L1e++2 0",
        "M0 0L1e--2 0",
        "M0 0L1e+-2 0",
        "M0 0H1e+2e3",
        "M0 0A2 2 0 2 0 5 5",
    };
    for (std::string_view bad : invalidPaths) {
        auto r = ParseSvgPathToD2D(d2d, bad, D2D1_FIGURE_BEGIN_HOLLOW);
        CHECK(!r.Succeeded());
        CHECK(r.hr == E_INVALIDARG);
        CHECK(r.geometry == nullptr);
    }

    // Render each registry icon into a real headless WIC bitmap.
    ComPtr<IWICBitmap> wicBmp;
    CHECK(SUCCEEDED(wic->CreateBitmap(128, 128, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &wicBmp)));
    ComPtr<ID2D1RenderTarget> rt;
    const D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    CHECK(SUCCEEDED(d2d->CreateWicBitmapRenderTarget(wicBmp.Get(), rtProps, &rt)));

    SvgIconCache cache;
    CHECK(SUCCEEDED(cache.Initialize(d2d)));

    for (const auto& icon : icons) {
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        CHECK(SUCCEEDED(cache.DrawIcon(
            rt.Get(), icon.id, D2D1::RectF(16.0f, 16.0f, 112.0f, 112.0f),
            Rgba8(0xC9, 0x64, 0x42, 1.0f), 1.85f)));
        CHECK(SUCCEEDED(rt->EndDraw()));
        CHECK(CountNonZeroAlphaPixels(wicBmp.Get()) > 40u);
    }
    CHECK(cache.CachedIconCount() == icons.size());

    // Both themes retain the artwork's colors. Sample interior pixels in the
    // 112-unit badge, leaving room for software rasterizer rounding.
    auto checkBadgePixel = [&](int x, int y, int r, int g, int b, int a = 255) {
        WICRect rect{8 + x, 8 + y, 1, 1};
        BYTE bgra[4]{};
        CHECK(SUCCEEDED(wicBmp->CopyPixels(&rect, 4, 4, bgra)));
        CHECK(bgra[3] == a);
        CHECK(std::abs(bgra[2] - r) <= 10);
        CHECK(std::abs(bgra[1] - g) <= 10);
        CHECK(std::abs(bgra[0] - b) <= 10);
    };
    for (ThemeAccent acc : {ThemeAccent::Clay, ThemeAccent::Blue}) {
        const auto& theme = GetThemeTokens(acc, ResolvedThemeMode::Light);
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        CHECK(SUCCEEDED(cache.DrawBrandBadge(rt.Get(), D2D1::RectF(8, 8, 120, 120), theme)));
        CHECK(rt->GetAntialiasMode() == D2D1_ANTIALIAS_MODE_ALIASED);
        CHECK(SUCCEEDED(rt->EndDraw()));
        CHECK(CountNonZeroAlphaPixels(wicBmp.Get()) > 8000u);
        checkBadgePixel(4, 4, 0, 0, 0, 0);
        checkBadgePixel(25, 50, 63, 76, 97);    // C
        checkBadgePixel(65, 44, 251, 126, 75);  // O
        checkBadgePixel(75, 44, 241, 240, 239); // O counter
        checkBadgePixel(56, 96, 190, 187, 192); // edge
        checkBadgePixel(56, 102, 252, 135, 52); // base
    }

    // Custom path caching check.
    ComPtr<ID2D1PathGeometry> g1, g2;
    CHECK(SUCCEEDED(cache.GetOrBuildCustomPath("M2 12L22 12", false, &g1)));
    CHECK(SUCCEEDED(cache.GetOrBuildCustomPath("M2 12L22 12", false, &g2)));
    CHECK(g1.Get() == g2.Get());
    CHECK(cache.CachedCustomPathCount() == 1u);

    // Public GetOrBuildIcon still returns cached geometries matching icon descriptor pathCount.
    std::vector<ComPtr<ID2D1PathGeometry>> brandPaths;
    CHECK(SUCCEEDED(cache.GetOrBuildIcon(IconId::BrandCoop, &brandPaths)));
    CHECK(brandPaths.size() == GetIconDescriptor(IconId::BrandCoop).pathCount);
}

void TestRecorderAudioIcons(ID2D1Factory* d2d, IWICImagingFactory* wic) {
    struct AudioIconExpectation {
        IconId id;
        std::string_view slug;
        uint32_t pathCount;
    };
    static constexpr std::array<AudioIconExpectation, 4> kAudioIcons = {{
        {IconId::ActSpeaker, "act-speaker", 3u},
        {IconId::ActSpeakerMute, "act-speaker-mute", 3u},
        {IconId::ActMic, "act-mic", 4u},
        {IconId::ActMicMute, "act-mic-mute", 5u},
    }};

    const auto& speaker = GetIconDescriptor(IconId::ActSpeaker);
    const auto& speakerMute = GetIconDescriptor(IconId::ActSpeakerMute);
    const auto& mic = GetIconDescriptor(IconId::ActMic);
    const auto& micMute = GetIconDescriptor(IconId::ActMicMute);
    CHECK(speaker.PathSpan()[0] == speakerMute.PathSpan()[0]);
    for (size_t i = 0; i < mic.PathSpan().size(); ++i) {
        CHECK(mic.PathSpan()[i] == micMute.PathSpan()[i]);
    }

    ComPtr<ID2D1StrokeStyle> roundStroke;
    const D2D1_STROKE_STYLE_PROPERTIES strokeProps = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
        D2D1_LINE_JOIN_ROUND, 4.0f, D2D1_DASH_STYLE_SOLID, 0.0f);
    CHECK(SUCCEEDED(d2d->CreateStrokeStyle(strokeProps, nullptr, 0, &roundStroke)));

    SvgIconCache cache;
    CHECK(SUCCEEDED(cache.Initialize(d2d)));

    for (const auto& expected : kAudioIcons) {
        const auto& desc = GetIconDescriptor(expected.id);
        CHECK(desc.id == expected.id);
        CHECK(desc.slug == expected.slug);
        CHECK(desc.category == IconCategory::Action);
        CHECK(!desc.fillMode);
        CHECK(desc.pathCount == expected.pathCount);
        CHECK(Near(desc.viewBoxSize, 24.0f));
        const auto found = FindIconBySlug(expected.slug);
        CHECK(found.has_value() && *found == expected.id);

        std::vector<ComPtr<ID2D1PathGeometry>> geoms;
        CHECK(SUCCEEDED(cache.GetOrBuildIcon(expected.id, &geoms)));
        CHECK(geoms.size() == expected.pathCount);
        for (const auto& geom : geoms) {
            D2D1_RECT_F widened{};
            CHECK(SUCCEEDED(geom->GetWidenedBounds(1.85f, roundStroke.Get(), nullptr, &widened)));
            CHECK(widened.left >= 0.0f && widened.top >= 0.0f);
            CHECK(widened.right <= 24.0f && widened.bottom <= 24.0f);
        }

#ifdef COOP_ICONS_DIR
        namespace fs = std::filesystem;
        const fs::path svgPath = fs::path(COOP_ICONS_DIR) / (std::string(expected.slug) + ".svg");
        CHECK(fs::is_regular_file(svgPath) && fs::file_size(svgPath) > 0u);
        std::ifstream ifs(svgPath, std::ios::binary);
        std::ostringstream ss;
        ss << ifs.rdbuf();
        const std::string svgText = ss.str();
        CHECK(svgText.find("viewBox=\"0 0 24 24\"") != std::string::npos);
        CHECK(svgText.find("<text") == std::string::npos);
        for (const std::string_view pathData : desc.PathSpan()) {
            const std::string needle = "d=\"" + std::string(pathData) + "\"";
            CHECK(svgText.find(needle) != std::string::npos);
        }
#endif
    }

    ComPtr<IWICBitmap> bmp;
    CHECK(SUCCEEDED(wic->CreateBitmap(64, 64, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &bmp)));
    ComPtr<ID2D1RenderTarget> rt;
    const D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    CHECK(SUCCEEDED(d2d->CreateWicBitmapRenderTarget(bmp.Get(), rtProps, &rt)));

    auto renderIconAlpha = [&](IconId id, float sizeDip, float dpiScale, UINT& outW, UINT& outH) {
        outW = static_cast<UINT>(std::ceil(sizeDip * dpiScale));
        outH = outW;
        rt->SetDpi(96.0f * dpiScale, 96.0f * dpiScale);
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        CHECK(SUCCEEDED(cache.DrawIcon(
            rt.Get(), id, D2D1::RectF(2.0f, 2.0f, 2.0f + sizeDip, 2.0f + sizeDip),
            Rgba8(0xF5, 0xF5, 0xF5, 1.0f), 1.75f)));
        CHECK(SUCCEEDED(rt->EndDraw()));
        WICRect rc{
            static_cast<INT>(std::floor(2.0f * dpiScale)),
            static_cast<INT>(std::floor(2.0f * dpiScale)),
            static_cast<INT>(outW),
            static_cast<INT>(outH),
        };
        std::vector<BYTE> bgra(static_cast<size_t>(outW) * static_cast<size_t>(outH) * 4u);
        CHECK(SUCCEEDED(bmp->CopyPixels(&rc, outW * 4u, static_cast<UINT>(bgra.size()), bgra.data())));
        std::vector<BYTE> alpha(static_cast<size_t>(outW) * static_cast<size_t>(outH));
        for (size_t i = 0; i < alpha.size(); ++i) {
            alpha[i] = bgra[i * 4u + 3u];
        }
        return alpha;
    };

    for (const float sizeDip : {14.0f, 16.0f, 18.0f, 20.0f}) {
        for (const float dpiScale : {1.0f, 1.25f, 1.5f, 2.0f}) {
            UINT w = 0, h = 0;
            const auto spkOn = renderIconAlpha(IconId::ActSpeaker, sizeDip, dpiScale, w, h);
            const auto spkOff = renderIconAlpha(IconId::ActSpeakerMute, sizeDip, dpiScale, w, h);
            const auto micOn = renderIconAlpha(IconId::ActMic, sizeDip, dpiScale, w, h);
            const auto micOff = renderIconAlpha(IconId::ActMicMute, sizeDip, dpiScale, w, h);

            uint32_t spkOnLit = 0, spkOffLit = 0, micOnLit = 0, micOffLit = 0;
            uint32_t spkLeftDiff = 0, spkRightDiff = 0, micDiff = 0;
            const UINT leftLimit = (w * 2u) / 5u;
            const UINT rightStart = w / 2u;
            for (UINT y = 0; y < h; ++y) {
                for (UINT x = 0; x < w; ++x) {
                    const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
                    if (spkOn[idx] > 24u) ++spkOnLit;
                    if (spkOff[idx] > 24u) ++spkOffLit;
                    if (micOn[idx] > 24u) ++micOnLit;
                    if (micOff[idx] > 24u) ++micOffLit;
                    if (std::abs(static_cast<int>(spkOn[idx]) - static_cast<int>(spkOff[idx])) > 24) {
                        if (x < leftLimit) ++spkLeftDiff;
                        if (x >= rightStart) ++spkRightDiff;
                    }
                    if (std::abs(static_cast<int>(micOn[idx]) - static_cast<int>(micOff[idx])) > 24) {
                        ++micDiff;
                    }
                }
            }
            const uint32_t totalPx = w * h;
            CHECK(spkOnLit > 15u && spkOnLit < totalPx);
            CHECK(spkOffLit > 15u && spkOffLit < totalPx);
            CHECK(micOnLit > 15u && micOnLit < totalPx);
            CHECK(micOffLit > micOnLit && micOffLit < totalPx);
            CHECK(spkLeftDiff == 0u);
            CHECK(spkRightDiff >= 8u);
            CHECK(micDiff >= 8u);
        }
    }
}

void TestToolKeyMappings() {
    static constexpr std::array<std::string_view, 32> kKernelToolKeys = {
        "file_search", "content_search", "launcher", "dialog_jump",
        "quick_look", "cli_mcp", "snip", "annotation",
        "scroll_capture", "pin", "pin_groups", "ocr",
        "translate", "recorder", "auto_zoom", "spotlight",
        "keycast", "mouse_gesture", "lua_automation", "clipboard",
        "text_expander", "keyboard_remap", "snap_zones", "workspaces",
        "alt_tab", "photo_viewer", "file_locksmith", "todo_sync",
        "color_picker", "port_process_killer", "awake_night_dimmer", "audio_clean_paste",
    };

    const auto mappings = AllToolIconMappings();
    CHECK(mappings.size() == kKernelToolKeys.size());

    std::set<IconId> uniqueIds;
    std::set<std::string> uniqueSlugs;
    for (size_t i = 0; i < kKernelToolKeys.size(); ++i) {
        const auto key = kKernelToolKeys[i];
        CHECK(mappings[i].toolKey == key);
        const auto id = FindIconByToolKey(key);
        CHECK(id.has_value());
        if (!id.has_value()) continue;
        CHECK(*id == mappings[i].iconId);
        const auto& desc = GetIconDescriptor(*id);
        CHECK(desc.category == IconCategory::Tool);
        CHECK(desc.slug == mappings[i].slug);
        CHECK(!desc.slug.ends_with(".svg"));
        CHECK(desc.pathCount >= 1u);
        CHECK(uniqueIds.insert(*id).second);
        CHECK(uniqueSlugs.insert(std::string(desc.slug)).second);
    }
    CHECK(uniqueIds.size() == 32u);
    CHECK(uniqueSlugs.size() == 32u);

    // Negative / invalid key lookups must return nullopt.
    CHECK(!FindIconByToolKey("").has_value());
    CHECK(!FindIconByToolKey("unknown_tool").has_value());
    CHECK(!FindIconByToolKey("file_search.svg").has_value());
    CHECK(!FindIconByToolKey("FileSearch").has_value());
    CHECK(!FindIconByToolKey("tool-omni-search").has_value());

#ifdef COOP_ICONS_DIR
    namespace fs = std::filesystem;
    const fs::path iconsDir(COOP_ICONS_DIR);
    const fs::path mapPath = iconsDir / "tool-map.json";
    CHECK(fs::is_regular_file(mapPath));
    std::ifstream ifs(mapPath, std::ios::binary);
    std::ostringstream ss;
    ss << ifs.rdbuf();
    const std::string jsonText = ss.str();

    // Parse flat JSON object {"key": "slug", ...} and cross-check with C++ registry and SVG files.
    std::map<std::string, std::string> parsed;
    size_t pos = 0;
    auto readQuoted = [&](std::string& out) -> bool {
        const size_t q1 = jsonText.find('"', pos);
        if (q1 == std::string::npos) return false;
        const size_t q2 = jsonText.find('"', q1 + 1u);
        if (q2 == std::string::npos) return false;
        out = jsonText.substr(q1 + 1u, q2 - q1 - 1u);
        pos = q2 + 1u;
        return true;
    };
    while (true) {
        std::string k, v;
        if (!readQuoted(k)) break;
        const size_t colon = jsonText.find(':', pos);
        CHECK(colon != std::string::npos);
        if (colon == std::string::npos) break;
        pos = colon + 1u;
        CHECK(readQuoted(v));
        CHECK(parsed.emplace(k, v).second);
    }
    CHECK(parsed.size() == 32u);
    for (const auto key : kKernelToolKeys) {
        const auto it = parsed.find(std::string(key));
        CHECK(it != parsed.end());
        if (it == parsed.end()) continue;
        CHECK(!it->second.ends_with(".svg"));
        const auto byKey = FindIconByToolKey(key);
        const auto bySlug = FindIconBySlug(it->second);
        CHECK(byKey.has_value() && bySlug.has_value() && *byKey == *bySlug);
        const fs::path svgPath = iconsDir / (it->second + ".svg");
        CHECK(fs::is_regular_file(svgPath) && fs::file_size(svgPath) > 0u);
    }
#endif
}

void TestDynamicPillAndNoise(ID2D1Factory* d2d, IDWriteFactory* dwrite, IWICImagingFactory* wic) {
    const auto& clayLight = GetThemeTokens(ThemeAccent::Clay, ResolvedThemeMode::Light);
    const auto& clayDark = GetThemeTokens(ThemeAccent::Clay, ResolvedThemeMode::Dark);
    const auto& blueLight = GetThemeTokens(ThemeAccent::Blue, ResolvedThemeMode::Light);

    CHECK(std::wstring_view(HudLocale(L"Copy")) == L"en-US");
    CHECK(std::wstring_view(HudLocale(L"123 px · 保存")) == L"zh-CN");
    CHECK(std::wstring_view(HudLocale(L"日本語の例")) == L"ja-JP");
    for (bool mono : {false, true}) {
        ComPtr<IDWriteTextFormat> format;
        CHECK(SUCCEEDED(CreateHudTextFormat(dwrite, L"确认", L"Unavailable-Hud-Font", 13,
                                            DWRITE_FONT_WEIGHT_NORMAL, mono, &format)));
        if (format) {
            wchar_t family[128]{}, locale[32]{};
            CHECK(SUCCEEDED(format->GetFontFamilyName(family, 128)));
            CHECK(SUCCEEDED(format->GetLocaleName(locale, 32)));
            CHECK(std::wstring_view(family) != L"Unavailable-Hud-Font");
            CHECK(CompareStringOrdinal(locale, -1, L"zh-CN", -1, TRUE) == CSTR_EQUAL);
        }
    }
    // Long CJK label + ultra-long 4-key chord must NEVER wrap or overlap at any DPI.
    for (float dpi : {1.0f, 1.25f, 1.5f, 2.0f}) {
        PillStyle style{};
        style.dpiScale = dpi;
        const PillContent content{IconId::ToolColorPicker, L"启动主工具", L"Ctrl+Alt+Shift+C"};
        PillMetrics m{};
        CHECK(SUCCEEDED(MeasureDynamicPill(dwrite, content, style, clayLight, &m)));
        CHECK(!m.didWrap);
        CHECK(m.hasIcon && m.hasLabel);
        CHECK(m.labelLineCount == 1u);
        CHECK(m.keycaps.size() == 4u);
        CHECK(m.iconRect.right < m.labelRect.left);
        CHECK(m.labelRect.right < m.keycaps.front().boxRect.left);
        for (size_t i = 0; i < m.keycaps.size(); ++i) {
            CHECK(m.keycaps[i].lineCount == 1u);
            if (i > 0u) {
                CHECK(m.keycaps[i - 1].boxRect.right < m.keycaps[i].boxRect.left);
            }
        }
        CHECK(m.widthDip > m.keycaps.back().boxRect.right);
        CHECK(m.heightDip >= style.minHeightDip);
    }

    // Compare single-pill shortcut vs split chord and render onto WIC target.
    const auto ctrlPlus = SplitShortcutTokens(L"Ctrl++", true);
    CHECK(ctrlPlus.size() == 2u && ctrlPlus[0] == L"Ctrl" && ctrlPlus[1] == L"+");
    const auto ctrlSpacePlus = SplitShortcutTokens(L"Ctrl + +", true);
    CHECK(ctrlSpacePlus.size() == 2u && ctrlSpacePlus[0] == L"Ctrl" && ctrlSpacePlus[1] == L"+");
    const auto ctrlMixedPlus = SplitShortcutTokens(L"Ctrl+ +", true);
    CHECK(ctrlMixedPlus.size() == 2u && ctrlMixedPlus[0] == L"Ctrl" && ctrlMixedPlus[1] == L"+");
    const auto singlePlus = SplitShortcutTokens(L"+", true);
    CHECK(singlePlus.size() == 1u && singlePlus[0] == L"+");
    const auto spacedSinglePlus = SplitShortcutTokens(L" + ", true);
    CHECK(spacedSinglePlus.size() == 1u && spacedSinglePlus[0] == L"+");

    PillStyle plusStyle{};
    PillMetrics plusM{};
    CHECK(SUCCEEDED(MeasureDynamicPill(dwrite, PillContent{std::nullopt, L"放大", L"Ctrl++"}, plusStyle, clayLight, &plusM)));
    CHECK(!plusM.didWrap && plusM.keycaps.size() == 2u && plusM.keycaps[1].text == L"+");
    PillMetrics lonePlusM{};
    CHECK(SUCCEEDED(MeasureDynamicPill(dwrite, PillContent{std::nullopt, L"", L"+"}, plusStyle, clayLight, &lonePlusM)));
    CHECK(!lonePlusM.didWrap && lonePlusM.keycaps.size() == 1u && lonePlusM.keycaps[0].text == L"+");

    PillStyle singleStyle{};
    singleStyle.splitShortcutChord = false;
    PillMetrics singleM{};
    const PillContent singleContent{IconId::NavSearch, L"秒搜入口", L"Alt+Space"};
    CHECK(SUCCEEDED(MeasureDynamicPill(dwrite, singleContent, singleStyle, blueLight, &singleM)));
    CHECK(!singleM.didWrap && singleM.keycaps.size() == 1u);

    ComPtr<IWICBitmap> wicBmp;
    CHECK(SUCCEEDED(wic->CreateBitmap(512, 96, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &wicBmp)));
    ComPtr<ID2D1RenderTarget> rt;
    const D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    CHECK(SUCCEEDED(d2d->CreateWicBitmapRenderTarget(wicBmp.Get(), rtProps, &rt)));

    SvgIconCache icons(d2d);
    const std::wstring device = L"扬声器 " + std::wstring(160, L'宽') + L" 🎧";
    const PillContent audio{IconId::ActMicMute, device, L"Esc"};
    for (float scale : {1.f, 1.25f, 1.5f, 2.f}) {
        PillStyle style;
        style.trimLabel = true;
        style.maxWidthDip = 200;
        style.dpiScale = scale;
        PillMetrics m;
        CHECK(SUCCEEDED(MeasureDynamicPill(dwrite, audio, style, clayLight, &m)));
        CHECK(m.trimmedLabel && !m.didWrap && m.widthDip <= style.maxWidthDip);
        CHECK(m.keycaps.size() == 1 && m.keycaps.front().text == L"Esc");
        CHECK(m.labelRect.right < m.keycaps.front().boxRect.left);
        CHECK(m.keycaps.front().boxRect.right < m.widthDip);
        rt->SetDpi(96 * scale, 96 * scale);
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        CHECK(SUCCEEDED(DrawDynamicPill(rt.Get(), dwrite, &icons, audio, m, style,
                                        clayLight, {0, 0})));
        CHECK(SUCCEEDED(rt->EndDraw()));
        // Check actual ink in both rows, excluding the background, icon, and borders.
        for (auto box : {m.labelRect, m.keycaps.front().textRect}) {
            WICRect rc{static_cast<INT>(box.left * scale), static_cast<INT>(box.top * scale),
                       static_cast<INT>((box.right - box.left) * scale),
                       static_cast<INT>((box.bottom - box.top) * scale)};
            std::vector<BYTE> pixels(4u * rc.Width * rc.Height);
            CHECK(SUCCEEDED(wicBmp->CopyPixels(&rc, 4u * rc.Width, static_cast<UINT>(pixels.size()), pixels.data())));
            unsigned ink = 0;
            for (size_t i = 0; i < pixels.size(); i += 4)
                if (pixels[i] < 180 && pixels[i + 3] > 200) ++ink;
            CHECK(ink > 5);
        }
    }
    rt->SetDpi(96, 96);
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    CHECK(SUCCEEDED(DrawDynamicPill(
        rt.Get(), dwrite, &icons, singleContent, singleM, singleStyle,
        clayLight, D2D1::Point2F(12.0f, 12.0f), PillVisualState::Primary)));
    CHECK(SUCCEEDED(rt->EndDraw()));
    CHECK(CountNonZeroAlphaPixels(wicBmp.Get()) > 1000u);

    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    CHECK(SUCCEEDED(DrawDynamicPill(
        rt.Get(), dwrite, &icons, PillContent{std::nullopt, L"", L"+"}, lonePlusM, plusStyle,
        clayLight, D2D1::Point2F(12.0f, 12.0f), PillVisualState::Normal)));
    CHECK(SUCCEEDED(rt->EndDraw()));
    CHECK(CountNonZeroAlphaPixels(wicBmp.Get()) > 100u);

    // 64x64 PaperNoiseBrush determinism, premultiplied invariant, and device-lost Reset().
    const auto lightA = GeneratePaperNoise64x64(false);
    const auto lightB = GeneratePaperNoise64x64(false);
    const auto darkA = GeneratePaperNoise64x64(true);
    CHECK(lightA == lightB);
    CHECK(lightA != darkA);
    for (size_t i = 0; i < kPaperNoiseByteCount; i += 4u) {
        const uint8_t a = darkA[i + 3u];
        CHECK(darkA[i + 0u] <= a && darkA[i + 1u] <= a && darkA[i + 2u] <= a);
    }

    PaperNoiseBrush noise;
    CHECK(SUCCEEDED(noise.EnsureReady(rt.Get(), clayLight)));
    CHECK(noise.IsReady());
    CHECK(noise.GetBrush()->GetExtendModeX() == D2D1_EXTEND_MODE_WRAP);
    CHECK(noise.GetBrush()->GetExtendModeY() == D2D1_EXTEND_MODE_WRAP);
    CHECK(Near(noise.GetBrush()->GetOpacity(), 0.025f, 0.001f));
    rt->BeginDraw();
    CHECK(SUCCEEDED(noise.FillRect(rt.Get(), D2D1::RectF(0, 0, 512, 96), clayDark)));
    CHECK(SUCCEEDED(rt->EndDraw()));
    CHECK(Near(noise.GetBrush()->GetOpacity(), 0.030f, 0.001f));
    noise.Reset();
    CHECK(!noise.IsReady());
    CHECK(SUCCEEDED(noise.EnsureReady(rt.Get(), blueLight)));
    CHECK(!noise.IsReady()); // Blue theme disables paper noise.

    // Target recreation without calling noise.Reset() must never reuse old address or stale brush.
    {
        ComPtr<ID2D1Factory> d2d2;
        CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2d2))));
        PaperNoiseBrush abaNoise;
        for (int attempt = 0; attempt < 32; ++attempt) {
            ComPtr<IWICBitmap> b1;
            ComPtr<ID2D1RenderTarget> t1;
            CHECK(SUCCEEDED(wic->CreateBitmap(64, 64, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &b1)));
            CHECK(SUCCEEDED(d2d->CreateWicBitmapRenderTarget(b1.Get(), rtProps, &t1)));
            CHECK(SUCCEEDED(abaNoise.EnsureReady(t1.Get(), clayLight)));
            const void* oldAddr = t1.Get();
            ComPtr<ID2D1BitmapBrush> oldBrush = abaNoise.GetBrush();
            t1.Reset();
            b1.Reset();

            ComPtr<IWICBitmap> b2;
            ComPtr<ID2D1RenderTarget> t2;
            CHECK(SUCCEEDED(wic->CreateBitmap(64, 64, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &b2)));
            CHECK(SUCCEEDED(d2d2->CreateWicBitmapRenderTarget(b2.Get(), rtProps, &t2)));
            CHECK(t2.Get() != oldAddr);
            t2->BeginDraw();
            t2->Clear(D2D1::ColorF(0, 0, 0, 0));
            CHECK(SUCCEEDED(abaNoise.FillRect(t2.Get(), D2D1::RectF(0, 0, 64, 64), clayLight)));
            CHECK(abaNoise.GetBrush() != oldBrush.Get());
            ComPtr<ID2D1Factory> brushFactory;
            abaNoise.GetBrush()->GetFactory(&brushFactory);
            CHECK(brushFactory.Get() == d2d2.Get());
            CHECK(SUCCEEDED(t2->EndDraw()));
            oldBrush.Reset();
            abaNoise.Reset();
        }
    }
}

void TestHudAvoidance() {
    const std::vector<MonitorWorkArea> monitors = {
        // Monitor 1: Left 1080p @ 100% DPI (negative X)
        MonitorWorkArea{1u, {-1920, 0, 0, 1080}, {-1920, 0, 0, 1040}, 96.0f, 96.0f, false},
        // Monitor 2: Primary 4K @ 200% DPI, bottom taskbar 80px
        MonitorWorkArea{2u, {0, 0, 3840, 2160}, {0, 0, 3840, 2080}, 192.0f, 192.0f, true},
        // Monitor 3: Right portrait @ 125% DPI
        MonitorWorkArea{3u, {3840, -200, 5280, 2360}, {3840, -200, 5280, 2310}, 120.0f, 120.0f, false},
    };

    // 1. Mixed-DPI sizing: 320x44 DIP HUD becomes 640x88 px on 4K@200%, 320x44 px on 1080p@100%.
    HudPlacementRequest req4k{};
    req4k.anchorRectPx = {1200, 600, 2000, 1100};
    req4k.hudWidthDip = 320.0f;
    req4k.hudHeightDip = 44.0f;
    req4k.marginDip = 10.0f;
    const auto res4k = HudAvoidanceEngine::ComputePlacement(monitors, req4k);
    CHECK(res4k.monitorId == 2u);
    CHECK(Near(res4k.appliedDpiX, 192.0f));
    CHECK(Near(res4k.hudRectPx.Width(), 640.0f));
    CHECK(Near(res4k.hudRectPx.Height(), 88.0f));
    CHECK(res4k.chosenEdge == HudEdgePreference::Bottom);
    CHECK(monitors[1].workAreaPx.Contains(res4k.hudRectPx));
    CHECK(Near(res4k.overlapPenalty, 0.0f));

    auto stable = req4k;
    stable.previousEdge = HudEdgePreference::Top;
    const auto top = HudAvoidanceEngine::ComputePlacement(monitors, stable);
    CHECK(top.chosenEdge == HudEdgePreference::Top);
    CHECK(top.hudRectPx.bottom < stable.anchorRectPx.top);
    stable.stabilityBonus = 0;
    CHECK(HudAvoidanceEngine::ComputePlacement(monitors, stable).chosenEdge == HudEdgePreference::Bottom);
    stable.stabilityBonus = req4k.stabilityBonus;
    stable.previousRectPx = top.hudRectPx;
    stable.cursorPointPx = PointF{top.hudRectPx.CenterX(), top.hudRectPx.CenterY()};
    const auto moving = HudAvoidanceEngine::ComputePlacement(monitors, stable);
    CHECK(moving.chosenEdge != HudEdgePreference::Top);
    stable.freezeOnCursorApproach = true;
    stable.anchorRectPx.left += 6; // New centered position differs from the frozen rectangle.
    const auto frozen = HudAvoidanceEngine::ComputePlacement(monitors, stable);
    CHECK(frozen.chosenEdge == HudEdgePreference::Top);
    CHECK(frozen.hudRectPx.Contains(top.hudRectPx) && top.hudRectPx.Contains(frozen.hudRectPx));

    // Simulate a foreground edit over the frozen slot and its IME over the preferred slot.
    const RectF inputZones[] = {{1160, 480, 2080, 590}, {1360, 1110, 1840, 1430}};
    CHECK(inputZones[0].Contains(top.hudRectPx));
    CHECK(inputZones[1].OverlapArea(res4k.hudRectPx) > 0);
    stable.obstaclesPx = inputZones;
    const auto escaped = HudAvoidanceEngine::ComputePlacement(monitors, stable);
    CHECK(!escaped.hudRectPx.IsEmpty() && monitors[1].workAreaPx.Contains(escaped.hudRectPx));
    for (const auto& zone : inputZones) CHECK(escaped.hudRectPx.Intersect(zone).IsEmpty());
    CHECK(escaped.hudRectPx.Intersect(stable.anchorRectPx).IsEmpty());

    HudPlacementRequest req1080 = req4k;
    req1080.anchorRectPx = {-1200, 300, -700, 600};
    const auto res1080 = HudAvoidanceEngine::ComputePlacement(monitors, req1080);
    CHECK(res1080.monitorId == 1u);
    CHECK(Near(res1080.appliedDpiX, 96.0f));
    CHECK(Near(res1080.hudRectPx.Width(), 320.0f));
    CHECK(Near(res1080.hudRectPx.Height(), 44.0f));
    CHECK(monitors[0].workAreaPx.Contains(res1080.hudRectPx));

    // 2. Taskbar edge flip: anchor near bottom of 4K workArea must flip to Top.
    HudPlacementRequest reqBottom = req4k;
    reqBottom.anchorRectPx = {1400, 1700, 2200, 2070};
    const auto resFlip = HudAvoidanceEngine::ComputePlacement(monitors, reqBottom);
    CHECK(resFlip.chosenEdge == HudEdgePreference::Top);
    CHECK(monitors[1].workAreaPx.Contains(resFlip.hudRectPx));
    CHECK(Near(resFlip.hudRectPx.OverlapArea(reqBottom.anchorRectPx), 0.0f));

    // 3. Cursor avoidance: cursor sits directly inside preferred Bottom slot -> switches edge.
    HudPlacementRequest reqCursor = req4k;
    reqCursor.cursorPointPx = PointF{1600.0f, 1140.0f};
    const auto resCursor = HudAvoidanceEngine::ComputePlacement(monitors, reqCursor);
    CHECK(resCursor.chosenEdge != HudEdgePreference::Bottom);
    CHECK(Near(resCursor.overlapPenalty, 0.0f));

    // 4. Secondary HUD avoids both selection anchor and primary HUD obstacle.
    const RectF obstacles[1] = {res4k.hudRectPx};
    HudPlacementRequest reqSub = req4k;
    reqSub.hudWidthDip = 180.0f;
    reqSub.hudHeightDip = 40.0f;
    reqSub.obstaclesPx = obstacles;
    const auto resSub = HudAvoidanceEngine::ComputePlacement(monitors, reqSub);
    CHECK(Near(resSub.hudRectPx.OverlapArea(res4k.hudRectPx), 0.0f));
    CHECK(Near(resSub.hudRectPx.OverlapArea(reqSub.anchorRectPx), 0.0f));

    // 5. Full-screen anchor fallback stays strictly inside workArea via inner placement.
    HudPlacementRequest reqFull = req4k;
    reqFull.anchorRectPx = monitors[1].workAreaPx;
    const auto resFull = HudAvoidanceEngine::ComputePlacement(monitors, reqFull);
    CHECK(resFull.usedInnerFallback);
    CHECK(monitors[1].workAreaPx.Contains(resFull.hudRectPx));

    // 6. Read-only live Win32 monitor enumeration smoke check.
    const auto liveMonitors = HudAvoidanceEngine::EnumerateSystemMonitors();
    CHECK(!liveMonitors.empty());
    std::vector<RectF> foreground;
    std::optional<RectF> focus;
    HudAvoidanceEngine::QueryForegroundInputObstacles(foreground, &focus);
    if (!foreground.empty()) {
        CHECK(focus && !focus->IsEmpty());
        CHECK(focus && foreground.front().Contains(*focus));
        for (const auto& zone : foreground) CHECK(!zone.IsEmpty());
    }
}

} // namespace

int main() {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CHECK(SUCCEEDED(comHr));

    ComPtr<ID2D1Factory> d2d;
    CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2d))));

    ComPtr<IDWriteFactory> dwrite;
    CHECK(SUCCEEDED(DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));

    ComPtr<IWICImagingFactory> wic;
    CHECK(SUCCEEDED(CoCreateInstance(
        CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));

    TestThemeTokens();
    TestToolKeyMappings();
    if (d2d && wic) {
        TestIconsAndD2DRendering(d2d.Get(), wic.Get());
        TestRecorderAudioIcons(d2d.Get(), wic.Get());
    }
    if (d2d && dwrite && wic) {
        TestDynamicPillAndNoise(d2d.Get(), dwrite.Get(), wic.Get());
    }
    TestHudAvoidance();

    d2d.Reset();
    dwrite.Reset();
    wic.Reset();
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }

    if (gFailures == 0) {
        std::printf("[PASS] coop_ui_d2d_tests: all checks passed (0 failures)\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] coop_ui_d2d_tests: %d failure(s)\n", gFailures);
    return 1;
}

// Purpose: Adapted from upstream capture/BeautyShell.h and BeautyShell.cpp
// Entry: resolveBeautyPaletteRgb
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: caller-owned buffers
// License: GPL-3.0
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace coop::capture_snip {

/// 美化外壳与演播室背景预设类型（涵盖 沉稳 / 轻盈 / 风景 系列）
enum class BeautyBackgroundType {
    StudioSlate = 0,      // [沉稳] 暮夜靛蓝 (Dusk Indigo: 低饱和靛紫丝绒柔光)
    PaperChalk = 1,       // [轻盈] 暖杏羊绒 (Warm Cashmere: 北欧米杏与蜜桃柔光)
    SilkMist = 2,         // [轻盈] 晴空薄雾 (Mist Teal: 清透低饱和冰青薄荷)
    MidnightGraphite = 3, // [沉稳] 深海曜石 (Nordic Obsidian: 深海蓝炭黑钛微光)
    PureMinimal = 4,      // [轻盈] 极简浅灰 (Minimal Gallery: 干净苹果画廊铝银灰白)
    AiryGlacier = 5,      // [轻盈] 晴空薄荷 (Glacier Mint: 通透冰川青白弥散柔光)
    DuskMountains = 6,    // [风景] 暮色苍山 (Dusk Peaks: 落日晚霞与柔和远山色调)
    MistyLakeDawn = 7,    // [风景] 拂晓湖山 (Misty Lake: 破晓天青与静谧湖面微光)
    ClayPaper = 8,
    PureWhite = 9,
    COUNT,
    // 兼容历史命名别名
    AuroraPurple = StudioSlate,
    SunriseCoral = PaperChalk,
    EmeraldSea = SilkMist,
    ObsidianDark = MidnightGraphite,
    MinimalLight = PureMinimal
};

/// 美化外壳一级形态（严格二选一互斥：画布衬底 vs macOS 独立窗口）
enum class BeautyShellStyle {
    Canvas = 0,      // 画布衬底（大图/整窗：渐变衬底 + 留白 + 同心圆角，无假标题栏）
    MacOsWindow = 1, // macOS 窗口（小图/卡片：零彩色画框 + 28px 原生感顶栏 + 透明悬浮阴影）
    COUNT
};

/// macOS 窗口标题栏外观（仅 style == BeautyShellStyle::MacOsWindow 时生效）
enum class BeautyMacTheme {
    Auto = 0,  // 自动采样截图顶边亮度自适应亮暗 + 15% 温和色温融合
    Light = 1, // macOS 浅色顶栏
    Dark = 2,  // macOS 深色顶栏
    COUNT
};

/// 画布衬底「智能（按画幅自动呼吸）」留白哨兵值（-1，与 0px 零边距测试完全解耦）
inline constexpr int kBeautyPaddingAuto = -1;
/// 画布衬底黄金 6 档留白预设（智能 + 5 档近似等比固定像素）
inline constexpr std::array<int, 6> kBeautyPaddingPresets = {kBeautyPaddingAuto, 12, 20, 32, 48, 64};
/// macOS 窗口标题栏标准高度 (px)
inline constexpr int kBeautyMacTitleBarHeight = 28;
/// macOS 窗口纯透明柔和投影的外延安全区 (px)
inline constexpr int kBeautyMacShadowMarginX = 24;
inline constexpr int kBeautyMacShadowMarginTop = 14;
inline constexpr int kBeautyMacShadowMarginBottom = 30;

struct BeautyRgbColor {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    bool operator==(const BeautyRgbColor &) const = default;
};

struct BeautyPaletteSpec {
    BeautyRgbColor c1{};
    BeautyRgbColor c2{};
    BeautyRgbColor c3{};
    float bloomStrength = 18.0f;
    bool operator==(const BeautyPaletteSpec &) const = default;
};

/// 解析三色渐变调色盘（导出、D2D 实时预览与下拉菜单色块唯一事实源）
inline BeautyPaletteSpec resolveBeautyPaletteRgb(BeautyBackgroundType type) noexcept {
    switch (type) {
    case BeautyBackgroundType::ClayPaper:
        return {{252, 250, 246}, {246, 232, 221}, {227, 192, 173}, 5.f};
    case BeautyBackgroundType::PureWhite:
        return {{255, 255, 255}, {255, 255, 255}, {255, 255, 255}, 0.f};
    case BeautyBackgroundType::StudioSlate:
        return {{54, 54, 98}, {83, 74, 123}, {140, 98, 128}, 13.0f};
    case BeautyBackgroundType::PaperChalk:
        return {{251, 228, 206}, {244, 199, 165}, {222, 161, 120}, 12.0f};
    case BeautyBackgroundType::SilkMist:
        return {{215, 235, 249}, {178, 213, 236}, {142, 181, 213}, 12.0f};
    case BeautyBackgroundType::MidnightGraphite:
        // 曜石黑晶: Slate (#334155) -> Obsidian (#1E293B) -> Carbon (#090D16)
        return {{51, 65, 85}, {30, 41, 59}, {9, 13, 22}, 16.0f};
    case BeautyBackgroundType::AiryGlacier:
        // 晴空薄荷: 冰川青白柔光
        return {{218, 240, 251}, {202, 239, 232}, {156, 216, 195}, 11.0f};
    case BeautyBackgroundType::DuskMountains:
        // 暮色苍山: 沉静暮蓝与晚霞落日
        return {{49, 52, 115}, {128, 68, 98}, {212, 118, 72}, 18.0f};
    case BeautyBackgroundType::MistyLakeDawn:
        // 拂晓湖山: 破晓青岚与湖面微光
        return {{125, 188, 228}, {186, 210, 212}, {76, 98, 118}, 16.0f};
    case BeautyBackgroundType::PureMinimal:
    default:
        // 极简浅灰: Alabaster (#F8FAFC) -> Silver (#E2E8F0) -> Titanium (#CBD5E1)
        return {{248, 250, 252}, {226, 232, 240}, {203, 213, 225}, 12.0f};
    }
}

/// 计算画布衬底的有效留白像素：
/// - configuredPadding == kBeautyPaddingAuto (-1): 按画幅短边 6.5% 自动呼吸，夹紧至 [14, 52] 并偶数取齐
/// - 其余非负值: 严格遵循用户显式指定的固定像素 (0~128)
inline int resolveEffectiveBeautyPadding(int configuredPadding, int srcWidth, int srcHeight) noexcept {
    if (configuredPadding == kBeautyPaddingAuto) {
        const int shortSide = std::max(1, std::min(srcWidth, srcHeight));
        const int raw = static_cast<int>(std::lround(static_cast<float>(shortSide) * 0.065f));
        const int clamped = std::clamp(raw, 14, 52);
        return (clamped + 1) & ~1;
    }
    return std::clamp(configuredPadding, 0, 128);
}

/// 计算画布衬底外框同心圆角（Concentric Radii）：使外弧与内截图弧线自然平行
inline float resolveOuterShellCornerRadius(float innerRadius, int effectivePad) noexcept {
    if (innerRadius <= 0.5f || effectivePad <= 0) {
        return 0.0f;
    }
    const float padBonus = std::min(16.0f, static_cast<float>(effectivePad) * 0.35f);
    return std::max(10.0f, innerRadius + padBonus);
}

/// 计算 macOS 窗口透明投影安全区（对极小尺寸图做温和收束，避免空白阴影区过大）
inline void resolveMacOsShadowMargins(int srcWidth, int srcHeight, int &outMarginX, int &outMarginTop,
                                      int &outMarginBottom) noexcept {
    const int shortSide = std::max(1, std::min(srcWidth, srcHeight));
    const float ratio = std::clamp(static_cast<float>(shortSide) / 220.0f, 0.55f, 1.0f);
    outMarginX = std::max(12, static_cast<int>(std::lround(kBeautyMacShadowMarginX * ratio)));
    outMarginTop = std::max(8, static_cast<int>(std::lround(kBeautyMacShadowMarginTop * ratio)));
    outMarginBottom = std::max(16, static_cast<int>(std::lround(kBeautyMacShadowMarginBottom * ratio)));
}

inline BeautyShellStyle parseBeautyShellStyle(std::string_view raw) noexcept {
    if (raw == "macos_window" || raw == "macos" || raw == "window") {
        return BeautyShellStyle::MacOsWindow;
    }
    return BeautyShellStyle::Canvas;
}

inline const char *beautyShellStyleToString(BeautyShellStyle style) noexcept {
    switch (style) {
    case BeautyShellStyle::MacOsWindow:
        return "macos_window";
    case BeautyShellStyle::Canvas:
    default:
        return "canvas";
    }
}

inline BeautyMacTheme parseBeautyMacTheme(std::string_view raw) noexcept {
    if (raw == "light" || raw == "macos_light")
        return BeautyMacTheme::Light;
    if (raw == "dark" || raw == "macos_dark")
        return BeautyMacTheme::Dark;
    return BeautyMacTheme::Auto;
}

inline const char *beautyMacThemeToString(BeautyMacTheme theme) noexcept {
    switch (theme) {
    case BeautyMacTheme::Light:
        return "light";
    case BeautyMacTheme::Dark:
        return "dark";
    case BeautyMacTheme::Auto:
    default:
        return "auto";
    }
}

/// 美化外壳配置参数（默认保持 Canvas + 48px 以 100% 向后兼容既有单测契约）
struct Image;
struct BeautyPicture {
    std::wstring path;
    mutable std::weak_ptr<const Image> cached;
};
struct BeautyShellOptions {
    bool enabled = false;
    BeautyShellStyle style = BeautyShellStyle::Canvas;
    BeautyMacTheme macTheme = BeautyMacTheme::Auto;
    int padding = 48;            // 画布衬底留白: -1=智能(按画幅), 0~128=固定像素
    float cornerRadius = 16.0f;  // 截图/窗口圆角半径 (px)
    float shadowRadius = 26.0f;  // 柔和外阴影扩散半径 (px)
    float shadowOpacity = 0.42f; // 阴影不透明度 (0.0~1.0)
    int shadowOffsetY = 10;      // 阴影垂直自然下坠偏移 (px)
    BeautyBackgroundType bgType = BeautyBackgroundType::SunriseCoral;
    std::wstring id;
    std::optional<BeautyPaletteSpec> palette;
    std::shared_ptr<const BeautyPicture> picture;
    std::shared_ptr<const Image> pixels;
    bool operator==(const BeautyShellOptions &) const = default;
};

inline void resolveBeautyMargins(const BeautyShellOptions &o, int width, int height,
                                 int &left, int &top, int &bottom) noexcept {
    left = top = bottom = resolveEffectiveBeautyPadding(o.padding, width, height);
    if (o.style == BeautyShellStyle::MacOsWindow && o.padding == kBeautyPaddingAuto)
        resolveMacOsShadowMargins(width, height, left, top, bottom);
}
inline float roundedRectSdf(float px, float py, float width, float height, float radius) noexcept {
    const float r = std::clamp(radius, 0.0f, std::min(width, height) * 0.5f);
    const float hx = width * 0.5f - r;
    const float hy = height * 0.5f - r;
    const float qx = std::abs(px - width * 0.5f) - hx;
    const float qy = std::abs(py - height * 0.5f) - hy;
    const float dx = std::max(qx, 0.0f);
    const float dy = std::max(qy, 0.0f);
    return std::hypot(dx, dy) + std::min(std::max(qx, qy), 0.0f) - r;
}

} // namespace coop::capture_snip

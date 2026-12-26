// Purpose: Glyph metrics and replacement parameters
// Entry: TextReplaceEngine
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#pragma once
#include <opencv2/core.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace coop::capture_snip {

enum class TextReplaceFontClass : int {
    UiSans    = 0, // 现代桌面无衬线 (Microsoft YaHei UI / Segoe UI / Noto Sans SC)
    Monospace = 1, // 等宽代码/终端字体 (Cascadia Mono / Consolas)
    Serif     = 2  // 经典衬线/公文宋体 (SimSun / Georgia)
};

enum class TextReplaceBgMode : int {
    Auto       = 0, // 自动判断：纯色/渐变走平面拟合；复杂纹理/照片优先 Telea
    CleanPlane = 1, // 强制纯色/二维线性渐变平面还原（桌面 UI / 网页 / 表格最稳健）
    Texture  = 2  // 强制局部纹理修复（优先 Telea）
};

struct LinearBgPlane {
    std::array<float, 3> c0{255.0f, 255.0f, 255.0f}; // B, G, R 基准值
    std::array<float, 3> cx{0.0f, 0.0f, 0.0f};       // 水平梯度
    std::array<float, 3> cy{0.0f, 0.0f, 0.0f};       // 垂直梯度
    float originX = 0.0f;
    float originY = 0.0f;
    float complexity = 0.0f; // 外围环带残差标准差（<= 11.0 判定为纯色/平滑渐变，> 11.0 为复杂纹理/照片）

    cv::Vec3b evalAt(float x, float y) const noexcept;
};

struct ExtractedTextStyle {
    LinearBgPlane bgPlane{};
    cv::Vec3b textBgr{30, 41, 59};
    float fontSizePx = 15.0f;
    int fontWeight = 400; // 400 / 500 / 600 / 700
    TextReplaceFontClass fontClass = TextReplaceFontClass::UiSans;
    float inkLeftX = 0.0f;
    float inkRightX = 0.0f;
    float inkTopY = 0.0f;
    float inkBottomY = 0.0f;
    float baselineY = 0.0f;
    float avgCharAdvancePx = 0.0f;
    float inkCoverageSum = 0.0f;
    bool darkBackground = false;
    bool complexBackground = false;
};
struct TextReplaceRenderSpec {
    cv::Rect sourceRect;
    std::vector<cv::Rect> charBoxes;
    std::wstring originalText;
    std::wstring newText;
    cv::Vec3b textBgr{30, 41, 59};
    float fontSizePx = 15.0f;
    int fontWeight = 400;
    TextReplaceFontClass fontClass = TextReplaceFontClass::UiSans;
    float offsetX = 0.0f;
    float offsetY = 0.0f;
    TextReplaceBgMode bgMode = TextReplaceBgMode::Auto;
    bool styleInitialized = false;
    bool reflowRightTail = false; // 改长时在可用空间内顺延同行文字
    cv::Rect rightTailRect;       // 同行右侧待顺延原图文字包络盒
};
class TextReplaceEngine {
public:
    static ExtractedTextStyle extractStyle(const cv::Mat& canvas,
                                           const cv::Rect& sourceRect,
                                           const std::vector<cv::Rect>& charBoxes,
                                           const std::wstring& originalText);

    static cv::Rect renderReplacement(cv::Mat& canvas, const TextReplaceRenderSpec& spec,
                                      cv::Rect* caret = nullptr);


    static void clearPatchCache();
};
} // namespace coop::capture_snip

// Purpose: Scene classification and multiscale inpainting
// Entry: renderFastPyramidTelea
// Layer: L4 capture_snip
// Thread: UI and refinement worker
// Ownership: session-local resources
// License: GPL-3.0
#pragma once
#include <opencv2/core.hpp>
#include <cstdint>
namespace coop::capture_snip {
enum class InpaintSceneKind : uint8_t {
    CleanSolidOrGradient = 0, // 纯色或平滑线性渐变 UI 背景（含文字行中局部消除）-> 离群鲁棒二维平面精准无痕消除
    SmoothOrStructuredUi = 1, // 跨双色 UI 区块边界或矢量纯块界面 -> 结构保持金字塔 Telea（禁止自然照片 GAN 幻觉）
    ComplexTexture       = 2  // 真实自然照片/高频连续纹理 -> 金字塔 Telea + 后台 MI-GAN 精修与质量门禁
};

struct InpaintBackgroundAnalysis {
    InpaintSceneKind sceneKind = InpaintSceneKind::ComplexTexture;
    float originX = 0.0f;
    float originY = 0.0f;
    float c0[3] = {0.0f, 0.0f, 0.0f};
    float cx[3] = {0.0f, 0.0f, 0.0f};
    float cy[3] = {0.0f, 0.0f, 0.0f};
    float inlierRatio = 0.0f;
    float inlierStd = 255.0f;
    float secondPeakRatio = 0.0f;
    float texturedPixelRatio = 0.0f;
    float medianRingGrad = 0.0f;
    bool crossesDistinctRegionBoundary = false;

    cv::Vec3b evalPlaneAt(float x, float y) const noexcept {
        const float dx = x - originX;
        const float dy = y - originY;
        const auto clampU8 = [](float v) noexcept -> uint8_t {
            if (v <= 0.0f) return 0u;
            if (v >= 255.0f) return 255u;
            return static_cast<uint8_t>(v + 0.5f);
        };
        return cv::Vec3b(
            clampU8(c0[0] + cx[0] * dx + cy[0] * dy),
            clampU8(c0[1] + cx[1] * dx + cy[1] * dy),
            clampU8(c0[2] + cx[2] * dx + cy[2] * dy));
    }
};

InpaintBackgroundAnalysis analyzeInpaintBackground(const cv::Mat& subBgr,
                                                   const cv::Mat& mask255) noexcept;

bool renderCleanPlaneInpaint(const cv::Mat& subBgr,
                             const cv::Mat& mask255,
                             const InpaintBackgroundAnalysis& analysis,
                             cv::Mat& outBgr);

void calibrateAiColorShift(const cv::Mat& originalBgr,
                           const cv::Mat& mask255,
                           cv::Mat& inOutRepairedBgr) noexcept;

bool validateAiInpaintQuality(const cv::Mat& originalBgr,
                              const cv::Mat& aiRepairedBgr,
                              const cv::Mat& mask255) noexcept;
int computeInpaintContextPadding(int, int, int, bool) noexcept;
bool renderFastPyramidTelea(const cv::Mat& subBgr,
                            const cv::Mat& mask255,
                            int userStrength,
                            bool interactivePreview,
                            cv::Mat& outBgr);

void blendInpaintResultFeathered(const cv::Mat& originalBgr,
                                 const cv::Mat& repairedBgr,
                                 const cv::Mat& mask255,
                                 int featherRadiusPx,
                                 cv::Mat& outBgr);
} // namespace coop::capture_snip

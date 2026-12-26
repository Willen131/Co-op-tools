// Purpose: Neighbor glyph protection and fitted background
// Entry: buildNeighborGlyphGuard
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#pragma once
#include "TextReplaceEngine.h"
namespace coop::capture_snip {
struct NeighborGlyphGuardResult {
    cv::Rect obsRoi;
    cv::Mat protectMaskInObs; // CV_8UC1 (obsRoi 尺寸): 255 = 必须保全的相邻未选中字形及其 1px 护城河
    int rightProtectedMinX = INT_MAX; // 若右侧邻字渗入选区并受保护，记录其全图最左 X（供同行右尾顺延无撕裂完整吸纳）
    bool hasProtected = false;

    /// 将保护掩码裁切映射到任意目标区域 dstRoi（全图坐标）
    cv::Mat cropTo(const cv::Rect& dstRoi) const {
        cv::Mat out(dstRoi.height, dstRoi.width, CV_8UC1, cv::Scalar(0));
        if (!hasProtected || protectMaskInObs.empty()) return out;
        const cv::Rect inter = obsRoi & dstRoi;
        if (inter.width <= 0 || inter.height <= 0) return out;
        const cv::Rect srcSub(inter.x - obsRoi.x, inter.y - obsRoi.y, inter.width, inter.height);
        const cv::Rect dstSub(inter.x - dstRoi.x, inter.y - dstRoi.y, inter.width, inter.height);
        protectMaskInObs(srcSub).copyTo(out(dstSub));
        return out;
    }
};

LinearBgPlane fitRobustLinearBgPlane(const cv::Mat&, const cv::Rect&);
NeighborGlyphGuardResult buildNeighborGlyphGuard(const cv::Mat&, const cv::Rect&, const LinearBgPlane&);
cv::Rect findFollowingText(const cv::Mat&, const cv::Rect&, const ExtractedTextStyle&);
} // namespace coop::capture_snip

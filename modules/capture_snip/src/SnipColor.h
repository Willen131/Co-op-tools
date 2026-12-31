// Purpose: Fixed colour conversions for inpainting and glyph analysis
// Entry: convertSnipColor
// Layer: L4 capture_snip private
// Thread: UI and refinement worker
// Ownership: Caller provides non-overlapping source and destination matrices
// License: GPL-3.0
#pragma once
#include <opencv2/imgproc.hpp>
#include <opencv2/imgproc/hal/hal.hpp>

namespace coop::capture_snip {
// Use OpenCV's SIMD kernels directly to avoid linking unrelated colour spaces.
// Keep the ROI stride of both matrices, including temporary output views.
inline void convertSnipColor(const cv::Mat &src, cv::OutputArray output, int code) {
    const int depth = src.depth(), sc = src.channels();
    CV_Assert(!src.empty() && src.dims == 2 && (depth == CV_8U || depth == CV_16U || depth == CV_32F));
    CV_Assert((code == cv::COLOR_BGRA2BGR && sc == 4) || (code == cv::COLOR_GRAY2BGR && sc == 1) ||
              ((code == cv::COLOR_BGR2BGRA || code == cv::COLOR_BGR2GRAY) && sc == 3));
    const int dc = code == cv::COLOR_BGR2GRAY ? 1 : code == cv::COLOR_BGR2BGRA ? 4 : 3;
    output.create(src.size(), CV_MAKETYPE(depth, dc));
    cv::Mat dst = output.getMat();
    if (dc == 1)
        cv::hal::cvtBGRtoGray(src.data, src.step, dst.data, dst.step, src.cols, src.rows, depth, sc, false);
    else if (sc == 1)
        cv::hal::cvtGraytoBGR(src.data, src.step, dst.data, dst.step, src.cols, src.rows, depth, dc);
    else
        cv::hal::cvtBGRtoBGR(src.data, src.step, dst.data, dst.step, src.cols, src.rows, depth, sc, dc, false);
}
} // namespace coop::capture_snip

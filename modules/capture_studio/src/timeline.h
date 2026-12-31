// Purpose: Frame-accurate edits, subtitles and camera tracks
// Entry: Edit, Camera, parseSrt
// Layer: L4 capture_studio
// Thread: Single editor or export worker
// Ownership: Value types, no borrowed text
// License: GPL-3.0
#pragma once
#include "studio_canvas_bg.h"
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace coop::capture_studio {
constexpr int fps = 30, rate = 48000, samplesPerFrame = rate / fps;
struct Click { int frame; double x, y; };
struct Pose { double zoom = 1, x = .5, y = .5, yaw = 0, pitch = 0; };
struct Spring {
    double position, velocity = 0;
    double step(double target, double omega, double dt);
};
class Camera {
    Spring zoom{1}, x{.5}, y{.5}, yaw{0}, pitch{0};
    size_t next = 0;
public:
    Pose advance(int frame, std::span<const Click> clicks, bool tilt, double factor = 1.85,
                 int frequency = fps, const Click* pointer = nullptr);
};
struct Cue { int64_t start, end; std::wstring text; };
std::vector<Cue> parseSrt(std::string bytes);
struct Segment {
    int begin = 0, end = 0, speed = 1; // Positions 0..2 preserved for legacy aggregate init
    int speedNum = 0, speedDen = 0;    // Rational presets: {1,2}=0.5x, {1,1}=1x, {3,2}=1.5x, {2,1}=2x
    bool deleted = false;              // Non-destructive soft-delete skip flag
    int num() const noexcept { return (speedNum > 0 && speedDen > 0) ? speedNum : (speed > 0 ? speed : 1); }
    int den() const noexcept { return (speedNum > 0 && speedDen > 0) ? speedDen : 1; }
    void setSpeed(int n, int d) noexcept {
        if (d == 1 && (n == 1 || n == 2)) { speed = n; speedNum = 0; speedDen = 0; }
        else { speed = 1; speedNum = n; speedDen = d; }
    }
    double speedFactor() const noexcept { return double(num()) / double(den()); }
    int size() const noexcept {
        if (deleted || end <= begin) return 0;
        const int64_t n = num(), d = den();
        return int(((int64_t(end - begin) * d) + n - 1) / n);
    }
};
struct Edit {
    std::vector<Segment> clips;
    int frameRate = fps;
    int theme = 0;
    double factor = 1.85;
    int length() const;
    int source(int output) const;
    int output(int source) const;
    int selected(int source) const;          // Active (non-deleted) clip index containing source, or -1
    int segmentAtSource(int source) const;   // Includes deleted clips, or -1
    int clipIndexAtOutput(int output) const; // Active clip index at output frame, or -1
    Segment* segmentAt(int output) noexcept;
    const Segment* segmentAt(int output) const noexcept;
    int activeCount() const noexcept;
    bool split(int frame);
    bool remove(int frame);                  // Legacy hard-erase preserved for tests/export.cpp:295
    bool softDelete(int frame);              // Non-destructive delete (refuses if activeCount() <= 1)
    bool rippleDelete(int clipIndex, int* outSpliceFrame = nullptr);
    bool rippleDeleteAt(int outputFrame, int* outSpliceFrame = nullptr);
    bool trimHeadTo(int outputFrame, int* outNewPlayhead = nullptr);
    bool trimTailTo(int outputFrame, int* outNewPlayhead = nullptr);
    bool restoreSegment(int clipIndex);      // Restores clips[clipIndex].deleted = false & expands trim
    bool restoreNear(int frame);             // Restores adjacent/nearest deleted segment
    bool hasDeleted() const noexcept;
    std::string subtitles() const;
    int first = 0, end = 0; // [first,end) in edited timeline
    bool zoom = true, tilt = true, canvas = true;
    bool ripples = true, subtitlesEnabled = true;
    double canvasInset = 1.0;                // [0.25 .. 1.75], 1.0 = exact legacy inset & radius
    double canvasScale = 1.0;                // [0.70 .. 1.10], 1.0 = exact legacy scale (0.88 when canvasInset == 1.0)
    int aspectMode = 0;                      // Auto, 16:9, 9:16, 1:1, 4:3, 3:4, 21:9, custom
    std::vector<Cue> cues;
    std::vector<uint8_t> disabledClicks;     // Indexed by Recording::clicks index (1 = disabled)
    CanvasImage customBg;
    bool useCustomBg = false;
    float bgBlur = 0;
    int customAspectW = 1920, customAspectH = 1080;
    bool isClickEnabled(size_t clickIndex) const noexcept;
    void toggleClick(size_t clickIndex);
    std::pair<int, int> outputDimensions(int srcW, int srcH) const noexcept; // Even dimensions
    void trim(int left, int right, int total);
    std::wstring caption(int frame) const;
};
std::vector<float> waveform(std::span<const float> peaks, size_t columns);
using Pixels = std::vector<uint32_t>;
void project(const Pixels& src, Pixels& dst, int width, int height, Pose pose, bool canvas, int theme = 0,
             std::span<const Click> rings = {}, int frame = 0, int frequency = fps,
             int dstW = 0, int dstH = 0, double insetScale = 1.0, double canvasScale = 1.0,
             const CanvasImage& customBg = {}, float bgBlur = 0);
}

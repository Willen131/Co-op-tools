// Purpose: Private capture and edit pipeline
// Entry: Recording, recordMonitor, render, exportClip
// Layer: L4 capture_studio
// Thread: Exclusive access transferred at worker completion
// Ownership: Recording owns temporary streams and frame index
// License: GPL-3.0
#pragma once
#include "timeline.h"
#include <windows.h>
#include <atomic>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <stop_token>

namespace coop::capture_studio {
namespace fs = std::filesystem;
enum class Format { Mp4, Gif, WebP, WebM, Hevc, ChatGif, Srt };
enum class Audio { Off, Loopback, Microphone, Both };
enum class StudioError {
    Unknown, Cancelled, HevcUnsupported, NoSubtitlesInRange, ChatGifTooLarge,
    DestinationExists, DestinationLocked, AccessDenied, DiskFull,
    NoFrames, InvalidDimensions, MediaLimit, AudioDevice, CaptureFailed
};
struct StudioException : std::runtime_error {
    StudioError code;
    DWORD win32 = 0;
    int ffmpeg = 0;
    StudioException(StudioError c, const char* msg, DWORD w = 0, int ff = 0)
        : std::runtime_error(msg), code(c), win32(w), ffmpeg(ff) {}
};
StudioError classifyException(std::exception_ptr ep) noexcept;

struct AudioClock {
    std::atomic<int64_t> playedSamples{0}; // Hardware waveOutGetPosition pairs played since `first`
    std::atomic_bool active{false};
};

class Recording {
    struct Data;
    std::unique_ptr<Data> data;
public:
    const int width, height, frameRate, frameSamples;
    bool audio;
    std::vector<Click> clicks, motion;
    std::vector<float> peaks, rms;
    Recording(const fs::path& dir, int w, int h, bool sound, int frequency = fps);
    ~Recording();
    int count() const { return int(peaks.size()); }
    void append(const uint32_t* pixels, int frame);
    void repeat(int frame);
    // All offsets count sample pairs. Buffers contain interleaved L/R floats.
    void sound(int64_t at, std::span<const float> samples);
    void finish();
    void trimDecoder();
    void mix(int64_t at, std::span<float> input);
    void editedAudio(const Edit& edit, int64_t at, std::span<float> out);
    void decode(int frame, Pixels& out);
    void decodeScaled(int frame, int outW, int outH, Pixels& out);
    void readAudio(int64_t start, std::span<float> destination);
    void streamCopyMp4(std::stop_token stop, const fs::path& output, bool allowOverwrite = false);
    void appendRecording(Recording& extra);
};
struct CaptureControl {
    struct Timing {
        int64_t pause=0, resume=0, excluded=0;
    };
private:
    mutable std::mutex lock;
    Timing clock;
    int64_t origin = 0;
    uint64_t generation = 0;
public:
    struct Snapshot {
        Timing timing;
        int64_t elapsed;
        uint64_t generation;
        bool paused;
    };
    HANDLE changed=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    std::atomic_bool paused=false, audioDegraded=false;
    std::atomic<float> peak{};
    std::atomic_bool trimRequested=false;
    int frameRate=fps, frameLimit=0;
    int duplicated=0, fallback=0, rejected=0, blits=0, late=0;
    int64_t blitTime=0, worstBlit=0, worstPickup=0;
    bool cursor=true, gdiOnly=false;
    void (*stage)(const char*)=nullptr;
    ~CaptureControl() { if (changed) CloseHandle(changed); }
    void set(bool state);
    int64_t beginClock();
    [[nodiscard]] int64_t elapsed100ns() const noexcept;
    [[nodiscard]] Snapshot snapshot() const noexcept;
    [[nodiscard]] bool active(uint64_t expected) const;
    void publishPeak(uint64_t expected, float value);
    Timing timing() {
        std::lock_guard guard(lock);
        return clock;
    }
};
using FrameSource=void(*)(Recording&,int);
std::unique_ptr<Recording> recordFrames(std::stop_token stop,const fs::path& dir,RECT region,
                                        Audio mode,std::atomic_int& elapsed,CaptureControl& control,FrameSource grab);
std::unique_ptr<Recording> recordMonitor(std::stop_token stop, const fs::path& dir, RECT monitor,
                                         Audio mode, std::atomic_int& elapsed,CaptureControl& control);
void previewAudio(std::stop_token stop, Recording& r, const Edit& edit, int first,
                  AudioClock* clock = nullptr);
class Renderer {
    Camera camera;
    std::vector<Click> track;
    int next = 0;
    Pixels source;
    int sourceIndex = -1;
    Pose lastPose{};
    const Recording* owner = nullptr;
    std::vector<Segment> cachedClips;
    std::vector<uint8_t> cachedDisabledClicks;
    int cachedFrameRate = 0;
    bool cachedZoom = false, cachedTilt = false;
    double cachedFactor = 0;
    size_t cachedClicksSize = 0;
public:
    void reset() noexcept;
    void render(Recording& recording, const Edit& edit, int index, Pixels& result,
                int outWidth = 0, int outHeight = 0);
};
void exportClip(std::stop_token stop, Recording& recording, const Edit& edit, Format format,
                const fs::path& output, std::atomic_int& progress, bool allowOverwrite = false);
}

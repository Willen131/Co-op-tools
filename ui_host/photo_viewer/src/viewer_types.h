#pragma once
// Purpose: Core data types, decode results, actions and CLI options.
// Entry: coop::viewer domain types.
// Layer: L5 ui_host
// Thread: value types are safe to move between worker and UI threads.
// Ownership: owning vectors/strings only; zero dangling string_views.
// License: GPL-3.0

#include <coop/ui_d2d/ThemeTokens.h>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace coop::viewer {

struct RectF {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;

    [[nodiscard]] constexpr float width() const noexcept { return right > left ? right - left : 0.0f; }
    [[nodiscard]] constexpr float height() const noexcept { return bottom > top ? bottom - top : 0.0f; }
    [[nodiscard]] constexpr float cx() const noexcept { return (left + right) * 0.5f; }
    [[nodiscard]] constexpr float cy() const noexcept { return (top + bottom) * 0.5f; }
    [[nodiscard]] constexpr bool contains(float x, float y) const noexcept {
        return x >= left && x <= right && y >= top && y <= bottom;
    }
};

struct ImageFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t delayMs = 0;
    std::vector<uint8_t> bgraPremul;
};

struct ThumbnailBitmap {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t origWidth = 0;
    uint32_t origHeight = 0;
    std::vector<uint8_t> bgraPremul;
};

enum class PanoramaKind : uint8_t {
    None = 0,
    EquirectangularXmp = 1,
    EquirectangularAspect = 2,
};

[[nodiscard]] constexpr bool is_panorama(PanoramaKind k) noexcept { return k != PanoramaKind::None; }

enum class DecodeErrorCode : uint8_t {
    None = 0,
    FileNotFound,
    OpenFailed,
    ReadFailed,
    EmptyFile,
    InvalidHeader,
    ZeroDimensions,
    DimensionsTooLarge,
    TruncatedData,
    UnsupportedFormat,
    MissingCodec,
    SvgParseFailed,
    SvgTooLarge,
    OutOfMemory,
    WicFailed,
    NoValidFrames,
};

struct ExifEntry {
    std::wstring label;
    std::wstring value;
};

struct FileStamp {
    uint64_t volumeSerial = 0;
    std::array<uint8_t, 16> fileId{};
    uint64_t size = 0;
    int64_t lastWrite = 0;
    bool operator==(const FileStamp&) const = default;
};

struct DecodedImage {
    std::wstring path;
    std::string formatLabel;
    std::string decoderUsed;
    uint64_t fileSizeBytes = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t layerCount = 0;
    bool hasAlpha = false;
    bool isAnimated = false;
    bool isVector = false;
    bool isSnapshotFallback = false;
    float sourceDpi = 0.0f;
    PanoramaKind panoramaKind = PanoramaKind::None;
    std::vector<ImageFrame> frames;
    uint64_t totalDurationMs = 0;
    std::vector<ExifEntry> exif;
    std::string metaSummary;
    DecodeErrorCode error = DecodeErrorCode::None;
    std::wstring errorDetail;
    std::optional<FileStamp> fileStamp;

    [[nodiscard]] bool ok() const noexcept {
        return error == DecodeErrorCode::None && !frames.empty() && width > 0 && height > 0;
    }
    [[nodiscard]] size_t memoryBytes() const noexcept {
        size_t total = 0;
        for (const auto& f : frames) total += f.bgraPremul.size();
        return total;
    }
};

enum class WindowMode : uint8_t { Windowed = 0, Fullscreen = 1 };

enum class ToolbarAction : uint8_t {
    None = 0, PrevImage, NextImage, ToggleSlideshow, SlideshowTogglePause,
    ZoomIn, ZoomOut, ToggleActualSize, FitToWindow, FitToWidth,
    RotateCcw, RotateCw, FlipHorizontal, FlipVertical,
    TogglePanorama, ResetPanoramaView, OpenImageFile,
    AnimTogglePlay, AnimPrevFrame, AnimNextFrame, AnimCycleSpeed,
    SaveFramePng, CopyImage, CopyPath, ToggleInfo,
    ToggleThemeMode, ToggleThemeAccent, ToggleFullscreen,
    PinToScreen, OcrImage, RevealInExplorer, AssocNotice,
    DeleteToRecycleBin, CloseViewer,
};

struct ViewerOptions {
    std::wstring imagePath;
    std::wstring probeDecodePath;
    std::wstring reportPath;
    std::wstring appearanceFile;
    bool slideshow = false;
    bool windowed = true;
    bool showInfo = false;
    bool darkMode = false;
    bool explicitMode = false;
    coop::ui_d2d::ThemeAccent accent = coop::ui_d2d::ThemeAccent::Clay;
    bool noSingleInstance = false;
    bool smokeTest = false;
    bool showHelp = false;
};

} // namespace coop::viewer

#pragma once
// Purpose: Immutable constants, safety caps, extensions and SVG paths.
// Entry: coop::viewer constants namespace.
// Layer: L5 ui_host
// Thread: pure constexpr, safe on any thread.
// Ownership: static read-only storage.
// License: GPL-3.0

#include <windows.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace coop::viewer {

inline constexpr wchar_t kWindowClass[] = L"CoopTools.PhotoViewer.Wnd";
inline constexpr wchar_t kWindowTitle[] = L"Co-op Tools Photo Viewer";
inline constexpr ULONG_PTR kIpcCopyDataMagic = 0x43545056u; // "CTPV"

// Custom UI-thread messages (zero polling WM_TIMER).
inline constexpr UINT kMsgVsync = WM_APP + 101;
inline constexpr UINT kMsgWake = WM_APP + 102;
inline constexpr UINT kMsgDecodeDone = WM_APP + 103;
inline constexpr UINT kMsgThumbDone = WM_APP + 104;
inline constexpr UINT kMsgIpcStatus = WM_APP + 105;
inline constexpr UINT kMsgAppearanceChanged = WM_APP + 106;
inline constexpr UINT kMsgSiblingsDone = WM_APP + 107;

// Zoom and dt-independent exponential damping parameters.
inline constexpr float kMinZoom = 0.05f;
inline constexpr float kMaxZoom = 64.0f;
inline constexpr float kZoomStepFactor = 1.22f;
inline constexpr float kZoomAnimDamping = 7.6f;
inline constexpr float kSlideshowZoomDamping = 4.6f;
inline constexpr float kRotationAnimDamping = 14.5f;
inline constexpr float kFlipAnimDamping = 16.0f;
inline constexpr float kKineticFrictionDamping = 7.5f;
inline constexpr float kRubberBandDamping = 22.0f;
inline constexpr float kRubberBandMaxDip = 88.0f;
inline constexpr float kFilmstripScrollDamping = 16.0f;
inline constexpr float kHoverAnimDamping = 16.5f;

// Fit margins and animation timing.
inline constexpr float kFitMarginRatio = 0.94f;
inline constexpr float kFitTopSafePadDip = 58.0f;
inline constexpr float kFitBottomSafePadDip = 104.0f;
inline constexpr float kWindowedMinWidthDip = 540.0f;
inline constexpr float kWindowedMinHeightDip = 420.0f;
inline constexpr float kWindowedMaxWorkareaRatio = 0.86f;
inline constexpr float kWindowedFitMargin = 0.96f;

inline constexpr float kOpenDurationSec = 0.34f;
inline constexpr float kCloseDurationSec = 0.24f;
inline constexpr float kSlideDurationSec = 0.165f;
inline constexpr float kSlideFastDurationSec = 0.075f;
inline constexpr float kSlideMicroOffsetDip = 26.0f;
inline constexpr float kSlideshowCrossfadeSec = 1.05f;
inline constexpr uint64_t kSlideshowIntervalMs = 3200u;
inline constexpr uint64_t kZoomBadgeHoldMs = 850u;
inline constexpr uint64_t kZoomBadgeFadeMs = 220u;
inline constexpr uint64_t kToastDurationMs = 2200u;
inline constexpr uint64_t kLoadingDelayMs = 120u;

// Cache and decode safety limits (anti-OOM).
inline constexpr size_t kMaxDecodeCacheBytes = 36u * 1024u * 1024u;
inline constexpr size_t kMaxDecodeCacheEntries = 3u;
inline constexpr size_t kMaxPreloadSingleBytes = 18u * 1024u * 1024u;
inline constexpr size_t kMaxThumbCacheEntries = 48u;
inline constexpr uint32_t kThumbTargetSize = 128u;
inline constexpr size_t kWorkerThreadCount = 2u;

inline constexpr uint64_t kMaxDecodePixels = 134'217'728ull;
inline constexpr uint32_t kMaxDecodeDimension = 131'072u;
inline constexpr uint64_t kMaxPsdFileBytes = 128ull * 1024ull * 1024ull;
inline constexpr size_t kPsdFallbackPrefixBytes = 16u * 1024u * 1024u;
inline constexpr size_t kMaxSvgDecompressedBytes = 32u * 1024u * 1024u;
inline constexpr uint32_t kSvgTargetLongSide = 1800u;
inline constexpr uint32_t kDefaultFrameDelayMs = 100u;
inline constexpr uint32_t kMinFrameDelayMs = 16u;
inline constexpr size_t kMaxAnimFrames = 600u;
inline constexpr size_t kMaxAnimTotalBytes = 192u * 1024u * 1024u;

// Photo shadow tokens.
inline constexpr float kShadowAmbientSpreadDip = 28.0f;
inline constexpr float kShadowAmbientOffsetYDip = 6.0f;
inline constexpr float kShadowAmbientOpacity = 0.42f;
inline constexpr float kShadowContactSpreadDip = 8.0f;
inline constexpr float kShadowContactOffsetYDip = 1.5f;
inline constexpr float kShadowContactOpacity = 0.30f;

// Floating HUD geometry.
inline constexpr float kTopBarHeightDip = 44.0f;
inline constexpr float kBottomBarHeightDip = 72.0f;
inline constexpr float kFilmstripItemDip = 48.0f;
inline constexpr float kFilmstripGapDip = 4.0f;
inline constexpr float kAnimBarHeightDip = 34.0f;
inline constexpr float kMinimapMaxSideDip = 164.0f;
inline constexpr float kMinimapMarginDip = 18.0f;
inline constexpr float kCloseCornerSizeDip = 40.0f;

// Supported extensions (41+ including PSD/PSB/AVIF/HEIC/SVG/RAW).
inline constexpr std::array<std::string_view, 43> kSupportedExtensions = {
    "jpg", "jpeg", "jpe", "jfif", "pjpeg",
    "png", "apng",
    "webp",
    "gif",
    "bmp", "dib", "rle",
    "ico", "cur",
    "tif", "tiff",
    "svg", "svgz",
    "psd", "psb",
    "avif", "heic", "heif", "hif",
    "wdp", "hdp", "jxr",
    "tga", "qoi", "ppm", "pgm", "pbm", "dds",
    "dng", "cr2", "cr3", "nef", "arw", "orf", "rw2", "pef", "raf", "srw",
};

// Pure geometric 24x24 SVG paths (zero single-char glyphs).
namespace svg {
inline constexpr std::string_view kChevronLeft = "M15 6L9 12L15 18";
inline constexpr std::string_view kPlay = "M7 5L19 12L7 19Z";
inline constexpr std::string_view kPause = "M7 5H10V19H7ZM14 5H17V19H14Z";
inline constexpr std::string_view kZoomIn = "M11 3A8 8 0 1 0 11 19A8 8 0 1 0 11 3ZM21 21L16.65 16.65M11 8V14M8 11H14";
inline constexpr std::string_view kZoomOut = "M11 3A8 8 0 1 0 11 19A8 8 0 1 0 11 3ZM21 21L16.65 16.65M8 11H14";
inline constexpr std::string_view kFit = "M4 9V4H9M15 4H20V9M20 15V20H15M9 20H4V15";
inline constexpr std::string_view kActual = "M4 6H20V18H4ZM8.5 9V15M12 10.5H12.01M12 13.5H12.01M15.5 9V15";
inline constexpr std::string_view kRotateCcw = "M4 10A8 8 0 1 1 6.3 15.7M4 4V10H10";
inline constexpr std::string_view kRotateCw = "M20 10A8 8 0 1 0 17.7 15.7M20 4V10H14";
inline constexpr std::string_view kFlipH = "M12 3V21M8 7L3 12L8 17ZM16 7L21 12L16 17Z";
inline constexpr std::string_view kFlipV = "M3 12H21M7 8L12 3L17 8ZM7 16L12 21L17 16Z";
inline constexpr std::string_view kInfo = "M12 3A9 9 0 1 0 12 21A9 9 0 1 0 12 3ZM12 11V16M12 8V8.01";
inline constexpr std::string_view kFolder = "M3 7A2 2 0 0 1 5 5H9L11 7H19A2 2 0 0 1 21 9V18A2 2 0 0 1 19 20H5A2 2 0 0 1 3 18Z";
inline constexpr std::string_view kLocate = "M4 6A2 2 0 0 1 6 4H10L12 6H18A2 2 0 0 1 20 8V18A2 2 0 0 1 18 20H6A2 2 0 0 1 4 18ZM10 14L15 9M11 9H15V13";
inline constexpr std::string_view kTrash = "M4 7H20M9 7V4H15V7M6 7L7 20H17L18 7M10 11V17M14 11V17";
inline constexpr std::string_view kMaximize = "M4 9V4H9M15 4H20V9M20 15V20H15M9 20H4V15";
inline constexpr std::string_view kMinimize = "M9 4V9H4M20 9H15V4M15 20V15H20M4 15H9V20";
inline constexpr std::string_view kPalette = "M12 3A9 9 0 1 0 12 21A2.5 2.5 0 0 0 14.5 18.5C14.5 17.8 14.2 17.2 13.8 16.7C13.4 16.2 13.7 15.5 14.4 15.5H17A4 4 0 0 0 21 11.5C21 6.8 17 3 12 3ZM7.5 11A1.2 1.2 0 1 0 7.5 13.4A1.2 1.2 0 1 0 7.5 11ZM10.5 7A1.2 1.2 0 1 0 10.5 9.4A1.2 1.2 0 1 0 10.5 7ZM15.5 7.5A1.2 1.2 0 1 0 15.5 9.9A1.2 1.2 0 1 0 15.5 7.5Z";
inline constexpr std::string_view kPanorama = "M12 3A9 9 0 1 0 12 21A9 9 0 1 0 12 3ZM3 12H21M12 3C15.5 6.5 15.5 17.5 12 21M12 3C8.5 6.5 8.5 17.5 12 21";
inline constexpr std::string_view kWarning = "M12 3L22 20H2ZM12 9V14M12 17V17.01";
} // namespace svg

} // namespace coop::viewer

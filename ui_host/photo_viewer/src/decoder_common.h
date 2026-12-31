#pragma once
// Purpose: Shared safe buffer, I/O, downscale, panorama and zlib helpers.
// Entry: decoder helper functions in coop::viewer.
// Layer: L5 ui_host
// Thread: pure stateless helpers, safe on any worker thread.
// Ownership: owning vectors returned; zero-lock Win32 file handles via RAII.
// License: GPL-3.0

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "viewer_types.h"

namespace coop::viewer {

[[nodiscard]] inline uint16_t read_be16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((uint16_t(p[0]) << 8) | uint16_t(p[1]));
}
[[nodiscard]] inline uint32_t read_be32(const uint8_t* p) noexcept {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
[[nodiscard]] inline uint64_t read_be64(const uint8_t* p) noexcept {
    return (uint64_t(read_be32(p)) << 32) | uint64_t(read_be32(p + 4));
}
[[nodiscard]] inline uint16_t read_le16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(uint16_t(p[0]) | (uint16_t(p[1]) << 8));
}
[[nodiscard]] inline uint32_t read_le32(const uint8_t* p) noexcept {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

[[nodiscard]] bool resolve_safe_disk_path(std::wstring_view path, std::wstring& out) noexcept;
[[nodiscard]] DecodeErrorCode validate_image_dimensions(uint32_t w, uint32_t h, size_t* outPixels = nullptr) noexcept;
[[nodiscard]] bool try_alloc_buffer(std::vector<uint8_t>& out, size_t bytes, uint8_t fill = 0) noexcept;
[[nodiscard]] bool rgba_straight_to_bgra_premul(
    std::span<const uint8_t> rgba, std::vector<uint8_t>& outBgra, bool& outHasAlpha) noexcept;

[[nodiscard]] bool read_file_zero_lock(
    std::wstring_view path, uint64_t maxFullBytes, size_t fallbackPrefixBytes,
    std::vector<uint8_t>& outBytes, uint64_t* outActualSize = nullptr,
    bool* outTruncatedPrefix = nullptr, DecodeErrorCode* outErr = nullptr) noexcept;

[[nodiscard]] bool read_file_prefix(
    std::wstring_view path, size_t maxBytes, std::vector<uint8_t>& outBytes,
    uint64_t* outActualSize = nullptr, DecodeErrorCode* outErr = nullptr) noexcept;

[[nodiscard]] bool downscale_bgra_box(
    std::span<const uint8_t> srcBgra, uint32_t srcW, uint32_t srcH, uint32_t maxSide,
    uint32_t& outW, uint32_t& outH, std::vector<uint8_t>& outDst) noexcept;

[[nodiscard]] ThumbnailBitmap make_thumbnail_from_bgra(
    std::span<const uint8_t> srcBgra, uint32_t srcW, uint32_t srcH, uint32_t maxSide) noexcept;

[[nodiscard]] DecodedImage make_static_image_from_rgba(
    std::wstring_view path, uint64_t fileSize, std::string_view formatLabel,
    std::string_view decoderUsed, uint32_t w, uint32_t h, std::span<const uint8_t> rgba) noexcept;

[[nodiscard]] DecodedImage make_error_image(
    std::wstring_view path, DecodeErrorCode code, std::wstring detail = {},
    std::string formatLabel = {}) noexcept;

[[nodiscard]] bool has_xmp_gpano_marker(std::span<const uint8_t> bytes) noexcept;
[[nodiscard]] PanoramaKind detect_panorama(std::wstring_view path, uint32_t width, uint32_t height) noexcept;

// Bounded zlib/gzip inflate (returns false on error or bomb > maxOutBytes).
[[nodiscard]] bool inflate_bounded(
    std::span<const uint8_t> src, size_t maxOutBytes, bool gzipMode,
    std::vector<uint8_t>& out, size_t exactExpected = 0) noexcept;

[[nodiscard]] bool has_zlib_support() noexcept;

} // namespace coop::viewer

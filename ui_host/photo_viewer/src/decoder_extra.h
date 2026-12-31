#pragma once
// Purpose: Pure C++20 decoders for QOI, TGA, PNM, RGB DDS and BMP fallback.
// Entry: decode_qoi, decode_tga, decode_pnm, decode_bmp_fallback.
// Layer: L5 ui_host
// Thread: safe on any worker thread.
// Ownership: returns owning DecodedImage.
// License: GPL-3.0

#include <cstdint>
#include <span>
#include <string_view>
#include "viewer_types.h"

namespace coop::viewer {

[[nodiscard]] DecodedImage decode_qoi_bytes(std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> data) noexcept;
[[nodiscard]] DecodedImage decode_tga_bytes(std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> data) noexcept;
[[nodiscard]] DecodedImage decode_pnm_bytes(std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> data) noexcept;
[[nodiscard]] DecodedImage decode_bmp_bytes(std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> data) noexcept;

[[nodiscard]] DecodedImage decode_qoi_file(std::wstring_view path, uint64_t fileSize) noexcept;
[[nodiscard]] DecodedImage decode_tga_file(std::wstring_view path, uint64_t fileSize) noexcept;
[[nodiscard]] DecodedImage decode_pnm_file(std::wstring_view path, uint64_t fileSize) noexcept;
[[nodiscard]] DecodedImage decode_dds_rgb_file(std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> header) noexcept;
[[nodiscard]] DecodedImage decode_bmp_fallback_file(std::wstring_view path, uint64_t fileSize) noexcept;

} // namespace coop::viewer

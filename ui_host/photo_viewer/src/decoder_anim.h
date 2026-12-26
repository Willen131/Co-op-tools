#pragma once
// Purpose: Animated GIF/WebP/APNG and SVG/SVGZ decoders.
// Entry: is_animated_png_file, decode_gif_file, decode_webp_file, decode_apng_file, decode_svg_file.
// Layer: L5 ui_host
// Thread: safe on any worker thread (D2D SVG uses isolated WARP/D3D device).
// Ownership: owns ComPtr/WebP structs via RAII; returns owning DecodedImage.
// License: GPL-3.0

#include <cstdint>
#include <string_view>
#include "viewer_types.h"

namespace coop::viewer {

[[nodiscard]] bool is_animated_png_file(std::wstring_view path) noexcept;
[[nodiscard]] DecodedImage decode_gif_file(std::wstring_view path, uint64_t fileSize) noexcept;
[[nodiscard]] DecodedImage decode_webp_file(std::wstring_view path, uint64_t fileSize) noexcept;
[[nodiscard]] DecodedImage decode_apng_file(std::wstring_view path, uint64_t fileSize) noexcept;
[[nodiscard]] DecodedImage decode_svg_file(std::wstring_view path, uint64_t fileSize) noexcept;
[[nodiscard]] bool decode_svg_thumbnail(std::wstring_view path, uint32_t maxSide, ThumbnailBitmap& outThumb) noexcept;

} // namespace coop::viewer

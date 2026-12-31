#pragma once
// Purpose: Native PSD/PSB decoder with PackBits RLE, ZIP and thumbnail fallback.
// Entry: decode_psd_bytes, decode_psd_file.
// Layer: L5 ui_host
// Thread: safe on any worker thread.
// Ownership: returns owning DecodedImage.
// License: GPL-3.0

#include <cstdint>
#include <span>
#include <string_view>
#include "viewer_types.h"

namespace coop::viewer {

[[nodiscard]] DecodedImage decode_psd_bytes(
    std::wstring_view path, uint64_t fileSize, std::span<const uint8_t> data,
    bool allowShellFallback = false) noexcept;

[[nodiscard]] DecodedImage decode_psd_file(
    std::wstring_view path, uint64_t fileSize, bool allowShellFallback = false) noexcept;

} // namespace coop::viewer

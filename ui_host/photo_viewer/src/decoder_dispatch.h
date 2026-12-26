#pragma once
// Purpose: Polymorphic image decode dispatcher, thumbnail and clipboard export.
// Entry: decode_image_file, decode_thumbnail, copy_frame_to_clipboard.
// Layer: L5 ui_host
// Thread: decode_* safe on worker threads; copy_frame_to_clipboard UI thread.
// Ownership: returns owning DecodedImage / ThumbnailBitmap.
// License: GPL-3.0

#include <string_view>
#include "viewer_types.h"

namespace coop::viewer {

[[nodiscard]] DecodedImage decode_image_file(
    std::wstring_view path, bool allowShellFallback = false) noexcept;

[[nodiscard]] bool decode_thumbnail(
    std::wstring_view path, uint32_t maxSide, ThumbnailBitmap& outThumb) noexcept;

[[nodiscard]] bool copy_frame_to_clipboard(HWND hwnd, const ImageFrame& frame) noexcept;

} // namespace coop::viewer

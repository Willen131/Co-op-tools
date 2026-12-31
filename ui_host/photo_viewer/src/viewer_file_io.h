#pragma once
// Purpose: Internal file identity and safe image export boundaries.
// Entry: probe_file_stamp, save_png_with_writer.
// Layer: L5 ui_host
// Thread: decode workers probe; UI thread exports PNG.
// Ownership: Value metadata and scoped output stream, no retained handles.
// License: GPL-3.0

#include "viewer_types.h"
#include <functional>
#include <objidl.h>
#include <span>
#include <string_view>

namespace coop::viewer {

[[nodiscard]] std::optional<FileStamp> probe_file_stamp(std::wstring_view path) noexcept;

using PngStreamWriter = std::function<bool(IStream*, const ImageFrame&, std::span<uint8_t>)>;
[[nodiscard]] bool png_replaceable_attributes(DWORD attributes) noexcept;
[[nodiscard]] bool png_policy_descriptor_is_empty(PSECURITY_DESCRIPTOR descriptor) noexcept;
[[nodiscard]] bool save_png_with_writer(std::wstring_view path, const ImageFrame& frame,
                                        const PngStreamWriter& writer) noexcept;

} // namespace coop::viewer

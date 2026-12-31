#pragma once
// Purpose: Sibling image discovery, natural sorting and path normalization.
// Entry: is_supported_image_path, normalize_full_path, scan_sibling_images.
// Layer: L5 ui_host
// Thread: safe on any worker or UI thread; pure Win32/STL.
// Ownership: returns owning strings/vectors.
// License: GPL-3.0

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace coop::viewer {

[[nodiscard]] bool is_supported_image_path(std::wstring_view path) noexcept;
// Owning Win32 filter string for the current HUD language, including final NUL.
[[nodiscard]] std::wstring open_image_filter();
[[nodiscard]] std::wstring normalize_full_path(std::wstring_view path);
[[nodiscard]] std::wstring file_extension_lower(std::wstring_view path);
[[nodiscard]] std::wstring file_name_of(std::wstring_view path);
[[nodiscard]] std::wstring parent_dir_of(std::wstring_view path);
[[nodiscard]] int compare_natural_names(std::wstring_view a, std::wstring_view b) noexcept;
[[nodiscard]] std::pair<std::vector<std::wstring>, size_t> scan_sibling_images(std::wstring_view targetFile);
[[nodiscard]] std::wstring format_file_size(uint64_t bytes);
[[nodiscard]] std::wstring utf8_to_wide(std::string_view utf8);
[[nodiscard]] std::string wide_to_utf8(std::wstring_view wide);

} // namespace coop::viewer

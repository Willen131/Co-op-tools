// Purpose: Portable/AppData path resolution, safe filenames, and atomic file I/O
// Entry: coop::todo_sync::paths
// Layer: L4 todo_sync
// Thread: Caller confined
// Ownership: Returned strings/paths own their storage
// License: GPL-3.0
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace coop::todo_sync::paths {

namespace fs = std::filesystem;

struct StoragePaths {
    bool portable{};
    fs::path exe_dir;
    fs::path data_dir;
    fs::path config_file;
    fs::path todo_dir;
    fs::path backup_dir;
};

std::wstring utf8_to_wide(std::string_view utf8);
std::string wide_to_utf8(std::wstring_view wide);
std::wstring get_env_w(const wchar_t* name);
fs::path current_exe_dir();

StoragePaths resolve_storage_paths(
    std::string_view explicit_data_dir = {},
    std::string_view explicit_todo_dir = {},
    std::string_view explicit_config_file = {},
    const fs::path& exe_dir_override = {});

bool safe_local(const fs::path& path);
bool safe_descendant(const fs::path& root, const fs::path& file);
bool safe_config(const fs::path& root, const fs::path& file);
bool safe_store(const fs::path& dir);
bool safe_storage(const StoragePaths& sp);
bool is_safe_file_name(std::string_view name) noexcept;
bool atomic_write_utf8(const fs::path& target, std::string_view content);
bool read_file_bounded_utf8(const fs::path& target, std::size_t max_bytes, std::string& out_bytes, std::string& out_error);
std::string current_utc_iso();
std::string current_local_stamp_compact();
std::string local_machine_name_utf8();
bool parse_utc_iso_to_filetime(std::string_view iso_utc, std::uint64_t& out_ticks) noexcept;
bool get_regular_file_write_time(const fs::path& p, std::uint64_t& out_ticks, bool* out_non_empty = nullptr) noexcept;

} // namespace coop::todo_sync::paths

// Purpose: Zero-trust CLI/MCP security policy and UTF-8 snippet truncation
// Entry: SecurityPolicy, LoadedCliConfig, load_cli_config
// Layer: L5 cli
// Thread: Caller confined
// Ownership: Value types, reads config.json read-only
// License: GPL-3.0
#pragma once
#include "cli_json.h"
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace coop::cli {
struct SearchBackend;

inline constexpr std::size_t kDefaultFileLimit = 30u;
inline constexpr std::size_t kMaxFileLimit = 200u;
inline constexpr std::size_t kDefaultContentLimit = 20u;
inline constexpr std::size_t kMaxContentLimit = 100u;
inline constexpr std::size_t kDefaultMaxSnippetChars = 240u;
inline constexpr std::size_t kMinSnippetChars = 40u;
inline constexpr std::size_t kMaxSnippetChars = 1200u;
inline constexpr std::size_t kMaxSnippetsPerFile = 3u;

struct SecurityPolicy {
    bool external_api_enabled{};
    std::vector<std::string> extra_exclude_patterns;
    std::vector<std::string> allowed_roots;

    static std::string normalize_path(std::string_view raw);
    static bool is_builtin_sensitive(std::string_view raw_path);
    static bool is_valid_local_absolute_path(std::string_view raw_path);
    bool is_path_allowed(std::string_view raw_path) const;
    bool is_scope_allowed(std::string_view raw_scope) const;
    bool search(const SearchBackend&, Json request, Json& response, std::string& error) const;
    Json sanitize_results(const Json& raw_results, std::size_t limit, std::size_t max_snippet_chars, std::size_t& out_redacted) const;
};

struct LoadedCliConfig {
    bool portable{};
    std::filesystem::path data_dir;
    std::filesystem::path config_path;
    SecurityPolicy policy;
};

std::string truncate_snippet_utf8(std::string_view text, std::size_t match_char_offset, std::size_t max_chars, bool& out_truncated);
std::vector<std::string> split_config_list(std::string_view raw);
std::filesystem::path resolve_data_dir(const std::filesystem::path& exe_dir_override = {}, std::string_view explicit_data_dir = {});
std::filesystem::path resolve_config_path(const std::filesystem::path& exe_dir_override = {}, std::string_view explicit_config_path = {});
void apply_config_json(const Json& root, LoadedCliConfig& cfg);
LoadedCliConfig load_cli_config(const std::filesystem::path& exe_dir_override = {}, std::string_view explicit_config_path = {});

std::wstring utf8_to_wide(std::string_view utf8);
std::string wide_to_utf8(std::wstring_view wide);
std::size_t utf16_len(std::string_view utf8) noexcept;

} // namespace coop::cli

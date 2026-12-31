// Purpose: Zero-trust CLI/MCP security policy and UTF-8 snippet truncation
// Entry: SecurityPolicy, load_cli_config
// Layer: L5 cli
// Thread: Caller confined
// Ownership: Value types, reads config.json read-only
// License: GPL-3.0
#include "policy.h"
#include "pipe_client.h"
#include <register.h>
#include <coop/foundation.h>
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <memory>

namespace coop::cli {
namespace fs = std::filesystem;
namespace {
constexpr std::array<std::string_view, 18> kSensitiveSegments = {
    ".ssh",".gnupg",".aws",".azure",".kube",".gcloud",".terraform.d","1password","bitwarden","keepass",
    "microsoft\\credentials","microsoft\\vault","microsoft\\protect","microsoft\\crypto",
    "google\\chrome\\user data","microsoft\\edge\\user data","mozilla\\firefox\\profiles",
    "bravesoftware\\brave-browser\\user data"
};
constexpr std::array<std::string_view, 28> kSensitiveFiles = {
    ".env",".env.local",".env.production",".env.development",".env.staging",".env.secret",
    ".git-credentials",".npmrc",".pypirc",".netrc","_netrc","id_rsa","id_ed25519","id_ecdsa","id_dsa",
    "authorized_keys","known_hosts","credentials.json","service-account.json","secrets.json",
    "secrets.yaml","secrets.yml","login data","local state","cookies","web data","key4.db","ntuser.dat"
};
constexpr std::array<std::string_view, 8> kSensitiveExts = {"pem","key","p12","pfx","kdbx","jks","keystore","ppk"};

std::string lower_ascii(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}
std::string trim_ascii(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return std::string(s.substr(a, b - a));
}
std::wstring get_env_w(const wchar_t* name) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0 || n > 32768u) return {};
    std::wstring buf(n, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, buf.data(), n);
    if (got == 0 || got >= n) return {};
    buf.resize(got);
    return buf;
}
fs::path current_exe_dir() {
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0 || n >= buf.size()) return {};
    buf.resize(n);
    return fs::path(buf).parent_path();
}
bool read_config_file(const fs::path& p, std::string& out) {
    out.clear();
    coop::foundation::UniqueHandle f(CreateFileW(
        p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!f) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(f.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0 ||
        info.nNumberOfLinks > 1u)
        return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(f.get(), &sz) || sz.QuadPart <= 0 || sz.QuadPart > 8 * 1024 * 1024) return false;
    out.resize(static_cast<std::size_t>(sz.QuadPart));
    std::size_t off = 0;
    while (off < out.size()) {
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(out.size() - off, 1u << 20u));
        DWORD got = 0;
        if (!ReadFile(f.get(), out.data() + off, want, &got, nullptr) || got == 0u) {
            out.clear();
            return false;
        }
        off += got;
    }
    return true;
}
bool ci_eq(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}
} // namespace

std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}
std::string wide_to_utf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}
std::size_t utf16_len(std::string_view utf8) noexcept {
    if (utf8.empty()) return 0;
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    return n > 0 ? static_cast<std::size_t>(n) : utf8.size() + 1u;
}

std::string SecurityPolicy::normalize_path(std::string_view raw) {
    std::string s = trim_ascii(raw);
    std::replace(s.begin(), s.end(), '/', '\\');
    if (s.starts_with(R"(\\?\)")) s.erase(0, 4u);
    s=wide_to_utf8(fs::path(utf8_to_wide(s)).lexically_normal().native());
    while (s.size() > 3u && s.back() == '\\') s.pop_back();
    return lower_ascii(s);
}
namespace {
bool within(std::wstring_view path,std::wstring_view root) {
    if (root.empty() || path.size()<root.size()) return false;
    const auto n=static_cast<int>(root.size());
    return (path.size()==root.size() || root.back()==L'\\' || path[root.size()]==L'\\') &&
        CompareStringOrdinal(path.data(),n,root.data(),n,TRUE)==CSTR_EQUAL;
}
bool segmentMatches(std::string_view text,std::string_view pattern) {
    if (pattern.find('*')==pattern.npos) return text==pattern;
    size_t i=0,j=0,star=pattern.npos,retry=0;
    while (i<text.size()) {
        if (j<pattern.size() && pattern[j]=='*') { star=j++; retry=i; }
        else if (j<pattern.size() && pattern[j]==text[i]) { ++i; ++j; }
        else if (star!=pattern.npos) { j=star+1; i=++retry; }
        else return false;
    }
    return pattern.find_first_not_of('*',j)==pattern.npos;
}
}
bool SecurityPolicy::is_valid_local_absolute_path(std::string_view raw_path) {
    const std::string s = trim_ascii(raw_path);
    if (s.size() < 3u || s.find('\0') != std::string::npos) return false;
    if (s.starts_with(R"(\\.\)")) return false;
    std::string norm = s;
    std::replace(norm.begin(), norm.end(), '/', '\\');
    if (norm.starts_with(R"(\\?\)")) norm.erase(0, 4u);
    if (norm.size() < 3u) return false;
    const bool drive = std::isalpha(static_cast<unsigned char>(norm[0])) && norm[1] == ':' && norm[2] == '\\';
    if (!drive) return false;
    // Reject traversal segments
    std::size_t i = 0;
    while (i < norm.size()) {
        const std::size_t j = norm.find('\\', i);
        const std::string_view seg = std::string_view(norm).substr(i, j == std::string_view::npos ? std::string_view::npos : j - i);
        if (seg == "..") return false;
        if (j == std::string_view::npos) break;
        i = j + 1;
    }
    return true;
}
bool SecurityPolicy::is_builtin_sensitive(std::string_view raw_path) {
    const std::string norm = normalize_path(raw_path);
    if (norm.empty()) return true;
    for (auto seg : kSensitiveSegments) {
        if (seg.find('\\') != std::string_view::npos) {
            const std::string mid = "\\" + std::string(seg) + "\\";
            const std::string end = "\\" + std::string(seg);
            if (norm.find(mid) != std::string::npos || norm.ends_with(end)) return true;
        }
    }
    std::string_view last;
    std::size_t i = 0;
    while (i < norm.size()) {
        const std::size_t j = norm.find('\\', i);
        const std::string_view part = std::string_view(norm).substr(i, j == std::string_view::npos ? std::string_view::npos : j - i);
        if (!part.empty()) {
            last = part;
            for (auto seg : kSensitiveSegments)
                if (seg.find('\\') == std::string_view::npos && part == seg) return true;
        }
        if (j == std::string_view::npos) break;
        i = j + 1;
    }
    if (!last.empty()) {
        if (last == ".env" || last.starts_with(".env.")) return true;
        for (auto fn : kSensitiveFiles) if (last == fn) return true;
        if (const auto dot = last.rfind('.'); dot != std::string_view::npos) {
            const auto ext = last.substr(dot + 1u);
            for (auto se : kSensitiveExts) if (ext == se) return true;
        }
    }
    return false;
}
bool SecurityPolicy::is_path_allowed(std::string_view raw_path) const {
    if (is_builtin_sensitive(raw_path) || !is_valid_local_absolute_path(raw_path)) return false;
    // Search.v1 returns extended drive paths. Only strip that prefix for policy checks.
    if (raw_path.starts_with(R"(\\?\)")) raw_path.remove_prefix(4);
    if (!coop::todo_sync::IsSafeLocalPath(raw_path)) return false;
    const std::string norm = normalize_path(raw_path);
    if (norm.empty()) return false;
    if (!allowed_roots.empty()) {
        bool ok = false;
        const auto path=utf8_to_wide(norm);
        for (const auto& root : allowed_roots) {
            if (within(path,utf8_to_wide(normalize_path(root)))) { ok = true; break; }
        }
        if (!ok) return false;
    }
    for (const auto& pat : extra_exclude_patterns) {
        const std::string p = normalize_path(pat);
        if (p.empty()) continue;
        if (p.find('\\') != std::string::npos || p.find(':') != std::string::npos) {
            std::string_view trimmed = p;
            while (!trimmed.empty() && trimmed.back() == '\\') trimmed.remove_suffix(1u);
            if (p.find(':') == std::string::npos) {
                while (!trimmed.empty() && trimmed.front() == '\\') trimmed.remove_prefix(1u);
            }
            if (trimmed.empty()) continue;
            const std::string sub = "\\" + std::string(trimmed);
            if (within(utf8_to_wide(norm),utf8_to_wide(p)) ||
                norm.find(sub + "\\") != std::string::npos ||
                norm.ends_with(sub))
                return false;
        } else {
            std::size_t i = 0;
            while (i < norm.size()) {
                const std::size_t j = norm.find('\\', i);
                const std::string_view seg = std::string_view(norm).substr(i, j == std::string_view::npos ? std::string_view::npos : j - i);
                if (segmentMatches(seg,p)) return false;
                if (j == std::string_view::npos) break;
                i = j + 1;
            }
        }
    }
    return true;
}
bool SecurityPolicy::is_scope_allowed(std::string_view raw_scope) const {
    if (raw_scope.empty()) return true;
    if (trim_ascii(raw_scope).empty()) return false;
    return is_valid_local_absolute_path(raw_scope) && is_path_allowed(raw_scope);
}

bool SecurityPolicy::search(const SearchBackend& backend, Json request, Json& response, std::string& error) const {
    const auto root=request.get_string("root");
    if (!root.empty() || allowed_roots.empty()) {
        if (!is_scope_allowed(root)) { error="forbidden_root"; return false; }
        return backend.exchange(request,response,error);
    }
    for (const auto& scope:allowed_roots) {
        if (scope.empty() || !is_scope_allowed(scope)) { error="forbidden_root"; return false; }
    }
    Json merged=Json::array();
    std::vector<std::pair<std::wstring,std::int64_t>> seen;
    const std::size_t maxLimit = (request.get_string("op") == "content") ? kMaxContentLimit : kMaxFileLimit;
    const std::int64_t rawLimit = request.get_int("limit", 0);
    const std::size_t limit = rawLimit > 0
        ? (std::min<std::size_t>)(static_cast<std::size_t>(rawLimit), maxLimit)
        : maxLimit;
    for (const auto& scope:allowed_roots) {
        request["root"]=scope;
        Json part;
        if (!backend.exchange(request,part,error)) return false;
        if (!part.get_bool("ok")) { response=std::move(part); return true; }
        const auto& items=part.at_or_null("results");
        if (!items.is_array()) continue;
        for (const auto& item:items.as_array()) {
            if (seen.size()>=limit) break;
            if (!item.is_object()) continue;
            const std::string rawPath = item.get_string("path");
            const std::string kind = lower_ascii(item.get_string("kind"));
            if (!is_path_allowed(rawPath) || kind=="launcher" || kind=="bookmark") continue;
            auto path=utf8_to_wide(normalize_path(rawPath));
            const auto line=item.get_int("line",0);
            if (std::ranges::any_of(seen,[&](const auto& other){
                return other.second==line && CompareStringOrdinal(path.data(),static_cast<int>(path.size()),
                    other.first.data(),static_cast<int>(other.first.size()),TRUE)==CSTR_EQUAL;
            })) continue;
            seen.emplace_back(std::move(path),line);
            merged.as_array().push_back(item);
        }
    }
    response=Json::object(); response["ok"]=true; response["results"]=std::move(merged);
    return true;
}

std::string truncate_snippet_utf8(std::string_view text, std::size_t match_char_offset, std::size_t max_chars, bool& out_truncated) {
    out_truncated = false;
    const std::size_t limit = max_chars ? max_chars : kDefaultMaxSnippetChars;
    std::vector<std::pair<std::size_t, std::size_t>> spans;
    for (std::size_t i = 0; i < text.size(); ) {
        const unsigned char b = static_cast<unsigned char>(text[i]);
        std::size_t len = 1u;
        if ((b & 0xE0u) == 0xC0u) len = 2u;
        else if ((b & 0xF0u) == 0xE0u) len = 3u;
        else if ((b & 0xF8u) == 0xF0u) len = 4u;
        if (i + len > text.size()) len = text.size() - i;
        spans.emplace_back(i, len);
        i += len;
    }
    if (spans.size() <= limit) return std::string(text);
    out_truncated = true;
    const std::size_t half = limit / 2u;
    std::size_t center=0,units=0;
    while (center<spans.size()) {
        const auto next=units+(spans[center].second==4 ? 2u : 1u);
        if (next>match_char_offset) break;
        units=next;
        ++center;
    }
    std::size_t start = center > half ? center - half : 0u;
    const std::size_t end = std::min(start + limit, spans.size());
    if (end - start < limit) start = end > limit ? end - limit : 0u;
    std::string out;
    if (start > 0u) out.append("...");
    for (std::size_t i = start; i < end; ++i) out.append(text.substr(spans[i].first, spans[i].second));
    if (end < spans.size()) out.append("...");
    return out;
}

Json SecurityPolicy::sanitize_results(const Json& raw_results, std::size_t limit, std::size_t max_snippet_chars, std::size_t& out_redacted) const {
    out_redacted = 0;
    Json clean = Json::array();
    if (!raw_results.is_array()) return clean;
    const std::size_t clamped = std::clamp(max_snippet_chars, kMinSnippetChars, kMaxSnippetChars);
    for (const auto& item : raw_results.as_array()) {
        if (!item.is_object()) continue;
        const std::string kind = lower_ascii(item.get_string("kind"));
        if (kind == "launcher" || kind == "bookmark") { ++out_redacted; continue; }
        const std::string path = item.get_string("path");
        if (!is_path_allowed(path)) { ++out_redacted; continue; }
        if (clean.as_array().size() >= limit) break;
        Json obj = Json::object();
        if (item.contains("name")) obj["name"] = item.get_string("name");
        obj["path"] = path;
        if (!kind.empty()) obj["kind"] = kind;
        if (item.contains("snippet")) {
            bool trunc = false;
            const auto offset=item.get_int("match_offset",item.get_int("matchOffset",0));
            obj["snippet"] = truncate_snippet_utf8(item.get_string("snippet"), static_cast<std::size_t>(std::max<std::int64_t>(0,offset)), clamped, trunc);
            if (trunc) obj["truncated"] = true;
        }
        if (item.contains("line")) obj["line"] = item.get_int("line", 0);
        if (item.contains("size")) obj["size"] = item.get_int("size", 0);
        clean.as_array().push_back(std::move(obj));
    }
    return clean;
}

std::vector<std::string> split_config_list(std::string_view raw) {
    std::vector<std::string> list;
    std::string cur;
    auto flush = [&]() {
        const std::string t = trim_ascii(cur); cur.clear();
        if (t.empty()) return;
        if (std::none_of(list.begin(), list.end(), [&](const std::string& x) { return ci_eq(x, t); }))
            list.push_back(t);
    };
    for (char c : raw) { if (c == '\n' || c == '\r' || c == ';' || c == ',') flush(); else cur.push_back(c); }
    flush();
    return list;
}

fs::path resolve_data_dir(const fs::path& exe_dir_override, std::string_view explicit_data_dir) {
    if (!explicit_data_dir.empty()) return fs::path(utf8_to_wide(explicit_data_dir));
    const std::wstring env_root = get_env_w(L"COOP_DATA_ROOT");
    if (!env_root.empty()) return fs::path(env_root);
    const fs::path exe_dir = exe_dir_override.empty() ? current_exe_dir() : exe_dir_override;
    std::error_code ec;
    if (!exe_dir.empty() && fs::is_regular_file(exe_dir / L"portable.flag", ec) && !fs::exists(exe_dir / L"unins000.exe", ec))
        return exe_dir / L"data";
    PWSTR roaming{};
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DONT_VERIFY, nullptr, &roaming)) && roaming) {
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> g(roaming, CoTaskMemFree);
        return fs::path(roaming) / L"CoopTools";
    }
    return fs::temp_directory_path(ec) / L"CoopTools";
}

fs::path resolve_config_path(const fs::path& exe_dir_override, std::string_view explicit_config_path) {
    if (!explicit_config_path.empty()) return fs::path(utf8_to_wide(explicit_config_path));
    const std::wstring env_cfg = get_env_w(L"COOP_CONFIG_PATH");
    if (!env_cfg.empty()) return fs::path(env_cfg);
    const fs::path data_dir = resolve_data_dir(exe_dir_override);
    std::error_code ec;
    if (coop::todo_sync::IsSafeLocalPath(wide_to_utf8((data_dir / L"config" / L"config.json").native())) && fs::is_regular_file(data_dir / L"config" / L"config.json", ec)) return data_dir / L"config" / L"config.json";
    return data_dir / L"config.json";
}

void apply_config_json(const Json& root, LoadedCliConfig& cfg) {
    const auto* search = root.find("search");
    if (!search || !search->is_object()) return;
    if (const auto* en = search->find("externalApiEnabled")) {
        if (!en->is_bool()) { cfg.policy.external_api_enabled = false; return; }
        cfg.policy.external_api_enabled = en->as_bool();
    } else {
        cfg.policy.external_api_enabled = false;
    }
    auto parse_list = [](const Json* node, std::vector<std::string>& out) -> bool {
        if (!node || node->is_null()) return true;
        if (node->is_string()) {
            if (node->as_string().find('\0') != std::string::npos) return false;
            out = split_config_list(node->as_string());
            return true;
        }
        if (node->is_array()) {
            out.clear();
            for (const auto& i : node->as_array()) {
                if (!i.is_string() || i.as_string().find('\0') != std::string::npos) return false;
                out.push_back(i.as_string());
            }
            return true;
        }
        return false;
    };
    if (!parse_list(search->find("externalApiExcludePaths"), cfg.policy.extra_exclude_patterns) ||
        !parse_list(search->find("externalApiAllowedRoots"), cfg.policy.allowed_roots)) {
        cfg.policy.external_api_enabled = false;
    }
}

LoadedCliConfig load_cli_config(const fs::path& exe_dir_override, std::string_view explicit_config_path) {
    LoadedCliConfig cfg{};
    cfg.data_dir = resolve_data_dir(exe_dir_override);
    const fs::path exe_dir = exe_dir_override.empty() ? current_exe_dir() : exe_dir_override;
    std::error_code ec;
    cfg.portable = !exe_dir.empty() && fs::is_regular_file(exe_dir / L"portable.flag", ec) &&
                   !fs::exists(exe_dir / L"unins000.exe", ec);
    cfg.config_path = resolve_config_path(exe_dir_override, explicit_config_path);
    std::string raw, perr;
    if (coop::todo_sync::IsSafeLocalPath(wide_to_utf8(cfg.config_path.native())) && read_config_file(cfg.config_path, raw)) {
        Json root;
        if (parse_json(raw, root, perr) && root.is_object()) apply_config_json(root, cfg);
    }
    return cfg;
}
} // namespace coop::cli

// Purpose: Portable/AppData path resolution, safe filenames, and atomic file I/O
// Entry: coop::todo_sync::paths
// Layer: L4 todo_sync
// Thread: Caller confined
// Ownership: Returned strings/paths own their storage
// License: GPL-3.0
#include "paths.h"
#include "../register.h"
#include <coop/foundation.h>
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>

namespace coop::todo_sync::paths {
namespace {

constexpr std::array<std::string_view, 40> kSensitiveSegments = {
    ".ssh", ".gnupg", ".aws",
    ".azure", ".kube", ".gcloud",
    ".terraform.d", "1password", "bitwarden",
    "keepass", "microsoft\\credentials", "microsoft\\vault",
    "microsoft\\protect", "microsoft\\crypto", "google\\chrome\\user data",
    "microsoft\\edge\\user data", "mozilla\\firefox\\profiles", "bravesoftware\\brave-browser\\user data",
    "google\\chrome beta\\user data", "google\\chrome dev\\user data", "google\\chrome sxs\\user data",
    "microsoft\\edge beta\\user data", "microsoft\\edge dev\\user data", "microsoft\\edge sxs\\user data",
    "vivaldi\\user data", "chromium\\user data", "opera software\\opera stable",
    "opera software\\opera gx stable", "opera software\\opera next", "yandex\\yandexbrowser\\user data",
    "360chrome\\chrome\\user data", "360se6\\user data", "centbrowser\\user data",
    "arc\\user data", "tor browser", "waterfox\\profiles",
    "librewolf\\profiles", "zen\\profiles", "pale moon\\profiles",
    "thunderbird\\profiles"
};
constexpr std::array<std::string_view, 52> kSensitiveFiles = {
    ".env", ".env.local", ".env.production",
    ".env.development", ".env.staging", ".env.secret",
    ".git-credentials", ".npmrc", ".pypirc",
    ".netrc", "_netrc", "id_rsa",
    "id_ed25519", "id_ecdsa", "id_dsa",
    "authorized_keys", "known_hosts", "credentials.json",
    "service-account.json", "secrets.json", "secrets.yaml",
    "secrets.yml", "login data", "local state",
    "cookies", "web data", "key4.db",
    "ntuser.dat", "login data-journal", "login data-wal",
    "login data-shm", "login data for account", "login data for account-journal",
    "login data for account-wal", "login data for account-shm", "web data-journal",
    "cookies-journal", "ya passman data", "ya passman data-journal",
    "logins.json", "logins-backup.json", "logins-backup.json.tmp",
    "key3.db", "cert9.db", "cert8.db",
    "cookies.sqlite", "cookies.sqlite-wal", "cookies.sqlite-shm",
    "formhistory.sqlite", "signons.sqlite", "wand.dat",
    "vault.db"
};
constexpr std::array<std::string_view, 8> kSensitiveExts = {"pem","key","p12","pfx","kdbx","jks","keystore","ppk"};

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}
bool atomic_replace_retry(const fs::path& src, const fs::path& dst) noexcept {
    for (int i = 0; i < 5; ++i) {
        if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
        if (i < 4) std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    return false;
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

std::wstring get_env_w(const wchar_t* name) {
    if (!name || !*name) return {};
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0 || needed > 32768u) return {};
    std::wstring buf(needed, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, buf.data(), needed);
    if (got == 0 || got >= needed) return {};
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

StoragePaths resolve_storage_paths(
    std::string_view explicit_data_dir,
    std::string_view explicit_todo_dir,
    std::string_view explicit_config_file,
    const fs::path& exe_dir_override) {
    StoragePaths out{};
    std::error_code ec;
    out.exe_dir = exe_dir_override.empty() ? current_exe_dir() : exe_dir_override;
    const std::wstring env_data = get_env_w(L"COOP_DATA_ROOT");
    const std::wstring env_todo = get_env_w(L"COOP_TODO_DIR");
    const std::wstring env_cfg = get_env_w(L"COOP_CONFIG_PATH");

    if (!explicit_data_dir.empty()) {
        out.data_dir = fs::path(utf8_to_wide(explicit_data_dir));
        out.portable = true;
    } else if (!env_data.empty()) {
        out.data_dir = fs::path(env_data);
        out.portable = true;
    } else if (!out.exe_dir.empty() &&
               fs::is_regular_file(out.exe_dir / L"portable.flag", ec) &&
               !fs::exists(out.exe_dir / L"unins000.exe", ec)) {
        out.portable = true;
        out.data_dir = out.exe_dir / L"data";
    } else {
        PWSTR roaming{};
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DONT_VERIFY, nullptr, &roaming)) && roaming) {
            std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> guard(roaming, CoTaskMemFree);
            out.data_dir = fs::path(roaming) / L"CoopTools";
        } else {
            out.data_dir = fs::temp_directory_path(ec) / L"CoopTools";
        }
    }

    if (!explicit_todo_dir.empty()) out.todo_dir = fs::path(utf8_to_wide(explicit_todo_dir));
    else if (explicit_data_dir.empty() && !env_todo.empty()) out.todo_dir = fs::path(env_todo);
    else out.todo_dir = out.data_dir / L"todo";

    if (!explicit_config_file.empty()) {
        out.config_file = fs::path(utf8_to_wide(explicit_config_file));
        if (!out.config_file.has_root_path()) out.config_file = out.data_dir / out.config_file;
    }
    else if (explicit_data_dir.empty() && !env_cfg.empty()) out.config_file = fs::path(env_cfg);
    else if (!safe_local(out.data_dir / L"config" / L"config.json") || fs::is_regular_file(out.data_dir / L"config" / L"config.json", ec))
        out.config_file = out.data_dir / L"config" / L"config.json";
    else out.config_file = out.data_dir / L"config.json";

    out.backup_dir = out.data_dir / L"backups";
    return out;
}

bool is_safe_file_name(std::string_view name) noexcept {
    if (name.empty() || name.size() > 180u) return false;
    if (name == "." || name == "..") return false;
    if (name.back() == ' ' || name.back() == '.') return false;
    for (unsigned char c : name) {
        if (c < 0x20u || c == '/' || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            return false;
    }
    const std::string lower = to_lower_ascii(name);
    const std::string_view stem = std::string_view(lower).substr(0, lower.find('.'));
    static constexpr std::array<std::string_view, 22> kReserved = {
        "con","prn","aux","nul","com1","com2","com3","com4","com5","com6","com7","com8","com9",
        "lpt1","lpt2","lpt3","lpt4","lpt5","lpt6","lpt7","lpt8","lpt9"
    };
    if (stem == "conin$" || stem == "conout$" || stem.ends_with(' ')) return false;
    if ((stem.starts_with("com") || stem.starts_with("lpt")) &&
        (stem.substr(3) == "¹" || stem.substr(3) == "²" || stem.substr(3) == "³")) return false;
    for (auto r : kReserved) if (stem == r) return false;
    return true;
}

bool safe_local(const fs::path& path) {
    const auto& raw = path.native();
    if (raw.size() < 3 || raw.find(L'\0') != std::wstring::npos ||
        !((raw[0] >= L'A' && raw[0] <= L'Z') || (raw[0] >= L'a' && raw[0] <= L'z')) ||
        raw[1] != L':' || (raw[2] != L'\\' && raw[2] != L'/')) return false;
    auto norm = to_lower_ascii(wide_to_utf8(path.generic_wstring()));
    std::replace(norm.begin(), norm.end(), '/', '\\');
    norm += '\\';
    for (auto seg : kSensitiveSegments)
        if (norm.find("\\" + std::string(seg) + "\\") != std::string::npos) return false;
    fs::path cursor = path.root_path();
    const UINT type = GetDriveTypeW(cursor.c_str());
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_RAMDISK) return false;
    for (const auto& part : path.relative_path()) {
        if (part.empty()) continue;
        const auto key = to_lower_ascii(wide_to_utf8(part.native()));
        if (!is_safe_file_name(key) || key.starts_with(".env.") || key.find('~') != std::string::npos ||
            std::find(kSensitiveFiles.begin(), kSensitiveFiles.end(), key) != kSensitiveFiles.end()) return false;
        const auto dot = key.rfind('.');
        if (dot != std::string::npos) for (auto ext : kSensitiveExts)
            if (key.substr(dot + 1) == ext) return false;
        cursor /= part;
        const DWORD attr = GetFileAttributesW(cursor.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) {
            const DWORD err = GetLastError();
            if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) return false;
        } else if ((attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)) != 0) return false;
        else if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            std::error_code ec;
            if (fs::hard_link_count(cursor, ec) != 1 || ec) return false;
        }
    }
    return true;
}

bool safe_store(const fs::path& dir) {
    for (const auto* file : {L"todo.db.json", L"todo.db.json.bak", L"todo.wal.jsonl", L"todo.lock"})
        if (!safe_local(dir / file)) return false;
    return true;
}

bool safe_descendant(const fs::path& root, const fs::path& file) {
    // Validate before normalization so that '..', ADS and junctions cannot disappear.
    if (!safe_local(root) || !safe_local(file)) return false;
    auto prefix = root.lexically_normal().native();
    if (prefix.back() != L'\\') prefix += L'\\';
    const auto path = file.lexically_normal().native();
    const auto n = static_cast<int>(prefix.size());
    return path.size() > prefix.size() &&
           CompareStringOrdinal(prefix.data(), n, path.data(), n, TRUE) == CSTR_EQUAL;
}

bool safe_config(const fs::path& root, const fs::path& file) {
    return safe_descendant(root, file) &&
           _wcsicmp(file.filename().c_str(), L"config.json") == 0;
}

bool safe_storage(const StoragePaths& sp) {
    return safe_config(sp.data_dir, sp.config_file) && safe_store(sp.todo_dir);
}

bool atomic_write_utf8(const fs::path& target, std::string_view content) {
    if (!safe_local(target)) return false;
    std::error_code ec;
    if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
    static std::atomic_uint64_t seq{1};
    const std::wstring tmp_name = target.native() + L"." + std::to_wstring(GetCurrentProcessId()) +
                                  L"." + std::to_wstring(seq.fetch_add(1, std::memory_order_relaxed)) + L".tmp";
    const fs::path tmp(tmp_name);
    {
        coop::foundation::UniqueHandle file(CreateFileW(
            tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file) return false;
        std::size_t off = 0;
        while (off < content.size()) {
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(content.size() - off, 1u << 20u));
            DWORD written = 0;
            if (!WriteFile(file.get(), content.data() + off, chunk, &written, nullptr) || written == 0) {
                file.reset();
                fs::remove(tmp, ec);
                return false;
            }
            off += written;
        }
        if (!FlushFileBuffers(file.get())) {
            file.reset();
            fs::remove(tmp, ec);
            return false;
        }
    }
    if (!atomic_replace_retry(tmp, target)) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

bool read_file_bounded_utf8(const fs::path& target, std::size_t max_bytes, std::string& out_bytes, std::string& out_error) {
    out_bytes.clear();
    out_error.clear();
    std::error_code ec;
    if (!safe_local(target) || !fs::is_regular_file(target, ec) || ec) { out_error = "file_not_found"; return false; }
    coop::foundation::UniqueHandle file(CreateFileW(
        target.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!file) { out_error = "file_open_failed"; return false; }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0 ||
        info.nNumberOfLinks > 1u) {
        out_error = "unsafe_file_handle";
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size) || size.QuadPart < 0) { out_error = "file_stat_failed"; return false; }
    if (static_cast<std::uint64_t>(size.QuadPart) == 0u) { out_error = "snapshot_invalid_size"; return false; }
    if (static_cast<std::uint64_t>(size.QuadPart) > max_bytes) { out_error = "payload_too_large"; return false; }
    out_bytes.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t off = 0;
    while (off < out_bytes.size()) {
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(out_bytes.size() - off, 1u << 20u));
        DWORD got = 0;
        if (!ReadFile(file.get(), out_bytes.data() + off, want, &got, nullptr)) {
            out_bytes.clear();
            out_error = "file_read_failed";
            return false;
        }
        if (got == 0) break;
        off += got;
    }
    out_bytes.resize(off);
    if (off == 0) { out_error = "file_read_failed"; return false; }
    return true;
}

std::string current_utc_iso() {
    SYSTEMTIME st{};
    GetSystemTime(&st);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02uZ",
        unsigned(st.wYear), unsigned(st.wMonth), unsigned(st.wDay),
        unsigned(st.wHour), unsigned(st.wMinute), unsigned(st.wSecond));
    return buf;
}

std::string current_local_stamp_compact() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04u%02u%02u-%02u%02u%02u",
        unsigned(st.wYear), unsigned(st.wMonth), unsigned(st.wDay),
        unsigned(st.wHour), unsigned(st.wMinute), unsigned(st.wSecond));
    return buf;
}

std::string local_machine_name_utf8() {
    wchar_t buf[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD len = static_cast<DWORD>(std::size(buf));
    if (GetComputerNameW(buf, &len) && len > 0) return wide_to_utf8(std::wstring_view(buf, len));
    return "WindowsPC";
}

bool parse_utc_iso_to_filetime(std::string_view iso_utc, std::uint64_t& out_ticks) noexcept {
    out_ticks = 0;
    if (iso_utc.size() < 19u) return false;
    unsigned y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    const std::string prefix(iso_utc.substr(0, 19u));
    if (sscanf_s(prefix.c_str(), "%4u-%2u-%2uT%2u:%2u:%2u", &y, &mo, &d, &h, &mi, &s) != 6) return false;
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(y); st.wMonth = static_cast<WORD>(mo); st.wDay = static_cast<WORD>(d);
    st.wHour = static_cast<WORD>(h); st.wMinute = static_cast<WORD>(mi); st.wSecond = static_cast<WORD>(s);
    FILETIME ft{};
    if (!SystemTimeToFileTime(&st, &ft)) return false;
    ULARGE_INTEGER uli{};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    out_ticks = uli.QuadPart;
    return true;
}

bool get_regular_file_write_time(const fs::path& p, std::uint64_t& out_ticks, bool* out_non_empty) noexcept {
    out_ticks = 0;
    if (out_non_empty) *out_non_empty = false;
    if (!safe_local(p)) return false;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) return false;
    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return false;
    ULARGE_INTEGER sz{}; sz.LowPart = fad.nFileSizeLow; sz.HighPart = fad.nFileSizeHigh;
    if (out_non_empty) *out_non_empty = sz.QuadPart > 0;
    ULARGE_INTEGER wt{}; wt.LowPart = fad.ftLastWriteTime.dwLowDateTime; wt.HighPart = fad.ftLastWriteTime.dwHighDateTime;
    out_ticks = wt.QuadPart;
    return true;
}

} // namespace coop::todo_sync::paths

bool coop::todo_sync::IsSafeLocalPath(std::string_view path) noexcept try {
    return paths::safe_local(paths::utf8_to_wide(path));
} catch (...) { return false; }

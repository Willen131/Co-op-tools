// Purpose: User-initiated HTTPS WebDAV, S3 SigV4 and local folder pack transfer
// Entry: ManualPackSync
// Layer: L4 todo_sync
// Thread: Blocking CLI invocation, never on UI or MCP dispatch
// Ownership: Per-call WinHTTP handles, no cookie, credential or connection cache
// License: GPL-3.0
#include "manual_sync.h"
#include "../register.h"
#include "crypto.h"
#include "pack_service.h"
#include "paths.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <memory>

namespace coop::todo_sync::sync {
using json::Json;
namespace fs = std::filesystem;
namespace {
void erase_bytes(auto& s) {
    if (!s.empty()) SecureZeroMemory(s.data(), s.size() * sizeof(s[0]));
}
struct Secret {
    std::string text;
    ~Secret() { erase_bytes(text); }
};
bool token(std::string_view value) {
    return !value.empty() && value.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.~") == std::string_view::npos &&
        value != "." && value != "..";
}
bool path_segments(std::string_view value) {
    if (value.empty()) return true;
    while (true) {
        const auto end = value.find('/');
        if (!token(value.substr(0, end))) return false;
        if (end == value.npos) return true;
        value.remove_prefix(end + 1);
    }
}
constexpr char ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}
bool isCanonicalDecimalIpv4(std::string_view h) noexcept {
    int parts = 0;
    std::size_t pos = 0;
    while (pos <= h.size()) {
        const std::size_t dot = h.find('.', pos);
        const std::string_view label =
            (dot == std::string_view::npos) ? h.substr(pos) : h.substr(pos, dot - pos);
        if (label.empty() || label.size() > 3 || (label.size() > 1 && label.front() == '0')) return false;
        unsigned value = 0;
        for (char c : label) {
            if (c < '0' || c > '9') return false;
            value = value * 10u + static_cast<unsigned>(c - '0');
        }
        if (value > 255u) return false;
        ++parts;
        if (dot == std::string_view::npos) break;
        pos = dot + 1;
    }
    return parts == 4;
}
bool validate_dns_labels(std::string_view h, bool require_alpha_tld) noexcept {
    if (h.empty() || h.size() > 253) return false;
    if (require_alpha_tld && h.find('.') == std::string_view::npos) return false;
    std::string_view last_label;
    std::size_t pos = 0;
    while (pos <= h.size()) {
        const std::size_t dot = h.find('.', pos);
        const std::string_view label =
            (dot == std::string_view::npos) ? h.substr(pos) : h.substr(pos, dot - pos);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') return false;
        last_label = label;
        if (dot == std::string_view::npos) break;
        pos = dot + 1;
    }
    return !require_alpha_tld || (!last_label.empty() && last_label.front() >= 'a' && last_label.front() <= 'z');
}
bool endpoint(std::string_view url, Request& r, bool& is_ipv4) {
    r.port = 443;
    r.host.clear();
    r.path.clear();
    is_ipv4 = false;
    if (!url.starts_with("https://") || url.size() > 2048) return false;
    url.remove_prefix(8);
    const auto slash = url.find('/');
    auto authority = url.substr(0, slash);
    unsigned short parsed_port = 443;
    const auto colon = authority.find(':');
    if (colon != authority.npos) {
        const auto port = authority.substr(colon + 1);
        parsed_port = 0;
        auto [ptr, ec] = std::from_chars(port.data(), port.data() + port.size(), parsed_port);
        if (ec != std::errc{} || ptr != port.data() + port.size() || !parsed_port) return false;
        authority = authority.substr(0, colon);
    }
    if (authority.empty() || authority.size() > 253) return false;
    std::string host;
    host.reserve(authority.size());
    for (char ch : authority) {
        const char low = ascii_lower(ch);
        if (!((low >= 'a' && low <= 'z') || (low >= '0' && low <= '9') || low == '.' || low == '-')) return false;
        host.push_back(low);
    }
    if (host.front() == '.' || host.back() == '.' || host.find("..") != std::string::npos) return false;
    if (host == "localhost" || host.ends_with(".localhost")) return false;
    IN6_ADDR addr6{};
    if (InetPtonA(AF_INET6, host.c_str(), &addr6) == 1) return false;
    bool ipv4_literal = false;
    if (isCanonicalDecimalIpv4(host)) {
        IN_ADDR addr4{};
        if (InetPtonA(AF_INET, host.c_str(), &addr4) != 1) return false;
        const std::uint32_t ip = static_cast<std::uint32_t>(ntohl(addr4.s_addr));
        const auto b0 = static_cast<std::uint8_t>((ip >> 24) & 0xFFu);
        const auto b1 = static_cast<std::uint8_t>((ip >> 16) & 0xFFu);
        if (b0 == 0 || b0 == 127 || (b0 == 169 && b1 == 254) || b0 >= 224) return false;
        ipv4_literal = true;
    } else if (!validate_dns_labels(host, true)) {
        return false;
    }
    std::string parsed_path;
    if (slash != url.npos) {
        auto path = url.substr(slash + 1);
        if (path.ends_with('/')) path.remove_suffix(1);
        if (!path_segments(path)) return false;
        if (!path.empty()) parsed_path = "/" + std::string(path);
    }
    r.port = parsed_port;
    r.host = std::move(host);
    r.path = std::move(parsed_path);
    is_ipv4 = ipv4_literal;
    return true;
}
const std::uint8_t* bytes(std::string_view s) {
    return reinterpret_cast<const std::uint8_t*>(s.data());
}
bool sign_s3(const Json& options, const Json& auth, std::string_view body, const std::string& timestamp, Request& r) {
    const auto& access = auth.at_or_null("accessKey").as_string();
    const auto& secret = auth.at_or_null("secretKey").as_string();
    const auto& session = auth.at_or_null("sessionToken").as_string();
    const auto region = options.get_string("region", "us-east-1");
    if (!token(access) || secret.empty() || !token(region) || timestamp.size() != 16 ||
        std::any_of(session.begin(), session.end(), [](unsigned char c) { return c < 33 || c > 126; })) return false;
    const auto date = timestamp.substr(0, 8);
    const auto scope = date + "/" + region + "/s3/aws4_request";
    const auto hash = crypto::sha256_hex(body);
    if (hash.size() != 64) return false;
    auto host = r.host;
    if (r.port != 443) host += ":" + std::to_string(r.port);
    std::string names = "host;x-amz-content-sha256;x-amz-date";
    Secret canonical{"host:" + host + "\nx-amz-content-sha256:" + hash + "\nx-amz-date:" + timestamp + "\n"};
    r.headers = "x-amz-content-sha256: " + hash + "\r\nx-amz-date: " + timestamp + "\r\n";
    if (!session.empty()) {
        names += ";x-amz-security-token";
        canonical.text += "x-amz-security-token:" + session + "\n";
        r.headers += "x-amz-security-token: " + session + "\r\n";
    }
    const auto digest = crypto::sha256_hex(r.method + "\n" + r.path + "\n\n" + canonical.text + "\n" + names + "\n" + hash);
    if (digest.size() != 64) return false;
    const auto input = "AWS4-HMAC-SHA256\n" + timestamp + "\n" + scope + "\n" + digest;
    Secret key{"AWS4" + secret};
    for (std::string_view label : {std::string_view(date), std::string_view(region), std::string_view("s3"),
                                   std::string_view("aws4_request")}) {
        auto next = crypto::hmac_sha256_raw(bytes(key.text), key.text.size(), bytes(label), label.size());
        if (next.size() != 32) return false;
        erase_bytes(key.text);
        key.text.assign(reinterpret_cast<const char*>(next.data()), next.size());
        erase_bytes(next);
    }
    const auto signature = crypto::hmac_sha256_hex(bytes(key.text), key.text.size(), bytes(input), input.size());
    if (signature.size() != 64) return false;
    r.headers += "Authorization: AWS4-HMAC-SHA256 Credential=" + access + "/" + scope +
        ", SignedHeaders=" + names + ", Signature=" + signature + "\r\n";
    return true;
}

bool env_flag_set(const wchar_t* name) noexcept {
    SetLastError(ERROR_SUCCESS);
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    return needed > 0 || GetLastError() != ERROR_ENVVAR_NOT_FOUND;
}
bool portable_env_locked() noexcept;

unsigned send_https(const Request& r, const std::string& body, std::string& response) {
    if (env_flag_set(L"COOP_OFFLINE") || env_flag_set(L"COOP_PURE_OFFLINE") || portable_env_locked()) return 0;
    using Handle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
    const auto deadline = GetTickCount64() + 20000;
    Handle session(WinHttpOpen(L"CoopTools/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0),
                   WinHttpCloseHandle);
    // Only fall back when opening the session. Never replay a signed PUT.
    if (!session) session.reset(WinHttpOpen(L"CoopTools/1", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 3000, 4000, 5000, 5000)) return 0;
    DWORD retries = 1;
    if (!WinHttpSetOption(session.get(), WINHTTP_OPTION_CONNECT_RETRIES, &retries, sizeof(retries))) return 0;
    Handle connection(WinHttpConnect(session.get(), paths::utf8_to_wide(r.host).c_str(), r.port, 0), WinHttpCloseHandle);
    if (!connection) return 0;
    Handle req(WinHttpOpenRequest(connection.get(), paths::utf8_to_wide(r.method).c_str(),
        paths::utf8_to_wide(r.path).c_str(), nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE), WinHttpCloseHandle);
    DWORD disable = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION |
                    WINHTTP_DISABLE_KEEP_ALIVE;
    if (!req || !WinHttpSetOption(req.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable))) return 0;
    const DWORD n = static_cast<DWORD>(body.size());
    auto headers = paths::utf8_to_wide(r.headers);
    const BOOL sent = WinHttpSendRequest(req.get(), headers.c_str(), static_cast<DWORD>(headers.size()),
        n ? const_cast<char*>(body.data()) : nullptr, n, n, 0);
    erase_bytes(headers);
    if (!sent || !WinHttpReceiveResponse(req.get(), nullptr)) return 0;
    DWORD status{}, size = sizeof(status);
    if (!WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             nullptr, &status, &size, nullptr)) return 0;
    if (r.method == "PUT" || status != 200) return status;
    std::array<char, 32768> chunk{};
    for (;;) {
        DWORD got{};
        if (GetTickCount64() > deadline || !WinHttpReadData(req.get(), chunk.data(),
                static_cast<DWORD>(chunk.size()), &got)) return 0;
        if (!got) return status;
        if (response.size() + got > crypto::kMaxBackupWireBytes) return 0;
        response.append(chunk.data(), got);
    }
}

bool offline(const Json& cfg) {
    for (auto key : {"offline", "offlineMode", "pureOffline", "pure_offline", "offlineOnly"})
        if (cfg.contains(key) && cfg.get_bool(key, true)) return true;
    return false;
}

bool offline_tree(const Json& root) {
    if (!root.is_object() || offline(root)) return true;
    for (auto section : {"general", "backup", "network", "privacy", "settings", "security"}) {
        const auto* val = root.find(section);
        if (val && (!val->is_object() || offline(*val))) return true;
    }
    return false;
}

bool offline_flag_locked(const fs::path& data_dir) noexcept {
    const DWORD attrs = GetFileAttributesW((data_dir / L"pure_offline.flag").c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) return true;
    const DWORD err = GetLastError();
    return err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND;
}

bool offline_json_file_locked(const fs::path& file) noexcept {
    try {
        const DWORD attrs = GetFileAttributesW(file.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            const DWORD err = GetLastError();
            return err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND;
        }
        if (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) return true;
        Secret raw;
        std::string error;
        Json doc = Json::object();
        if (!paths::read_file_bounded_utf8(file, 16u << 20, raw.text, error) ||
            !json::parse_json(raw.text, doc, error) || !doc.is_object())
            return true;
        return offline_tree(doc);
    } catch (...) {
        return true; // Fail closed on any read or parse error.
    }
}

bool root_dir_locked(const fs::path& root) noexcept {
    if (offline_flag_locked(root)) return true;
    return offline_json_file_locked(root / L"settings.json") ||
           offline_json_file_locked(root / L"config.json") ||
           offline_json_file_locked(root / L"config" / L"config.json");
}

bool portable_env_locked() noexcept {
    try {
        if (env_flag_set(L"COOP_DATA_ROOT")) {
            const std::wstring data_env = paths::get_env_w(L"COOP_DATA_ROOT");
            if (data_env.empty() || root_dir_locked(fs::path(data_env))) return true;
        }
        if (!env_flag_set(L"COOP_PORTABLE_DIR")) return false;
        const std::wstring env_dir = paths::get_env_w(L"COOP_PORTABLE_DIR");
        if (env_dir.empty()) return true;
        const fs::path base(env_dir);
        const DWORD attrs = GetFileAttributesW((base / L"portable.flag").c_str());
        fs::path root = base;
        if (attrs != INVALID_FILE_ATTRIBUTES) {
            if (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) return true;
            root = base / L"data";
        } else {
            const DWORD err = GetLastError();
            if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) return true;
        }
        return root_dir_locked(root);
    } catch (...) {
        return true;
    }
}
} // namespace

Request::~Request() { erase_bytes(headers); }

bool prepare_request(const Json& options, const Json& auth, std::string_view body,
                     const std::string& timestamp, Request& r) {
    erase_bytes(r.headers);
    r.headers.clear();
    r.method.clear();
    r.host.clear();
    r.path.clear();
    r.port = 443;
    const auto name = options.get_string("name");
    bool is_ipv4 = false;
    if (!token(name) || !pack::has_pack_extension(paths::utf8_to_wide(name)) || !paths::is_safe_file_name(name) ||
        !endpoint(options.get_string("endpoint"), r, is_ipv4)) return false;
    const auto provider = options.get_string("provider");
    const auto prefix = options.get_string("prefix");
    if (!path_segments(prefix)) return false;
    r.method = options.get_string("op") == "pack_push" ? "PUT" : "GET";
    if (provider == "s3") {
        const auto bucket = options.get_string("bucket");
        if (!token(bucket) || bucket.find_first_of("_~") != bucket.npos || bucket.front() == '.' ||
            bucket.back() == '.' || bucket.find("..") != bucket.npos) return false;
        if (options.get_bool("virtual_host")) {
            if (is_ipv4) return false;
            std::string vhost_bucket;
            vhost_bucket.reserve(bucket.size());
            for (char ch : bucket) vhost_bucket.push_back(ascii_lower(ch));
            if (!validate_dns_labels(vhost_bucket, false) ||
                vhost_bucket.size() + 1 + r.host.size() > 253) return false;
            r.host = vhost_bucket + "." + r.host;
            if (!validate_dns_labels(r.host, true)) return false;
        } else {
            r.path += "/" + bucket;
        }
    }
    if (!prefix.empty()) r.path += "/" + prefix;
    r.path += "/" + name;
    if (provider == "s3") {
        if (!sign_s3(options, auth, body, timestamp, r)) return false;
    } else if (provider == "webdav") {
        const auto& user = auth.at_or_null("username").as_string();
        const auto& password = auth.at_or_null("password").as_string();
        if (user.empty() || user.find(':') != user.npos || password.empty()) return false;
        Secret pair{user + ":" + password};
        r.headers = "Authorization: Basic " + crypto::base64_encode(bytes(pair.text), pair.text.size()) + "\r\n";
    } else return false;
    if (r.method == "PUT") r.headers += "Content-Type: application/octet-stream\r\n";
    return true;
}

int transfer(const Json& options, const Json& auth, const Exchange& exchange, std::string& result) {
    Json reply = Json::object();
    auto fail = [&](std::string_view code) {
        reply["ok"] = false; reply["errorCode"] = code; reply["error"] = code;
        result = reply.dump(); return 5;
    };
    const bool push = options.get_string("op") == "pack_push";
    if (!push && options.get_string("op") != "pack_pull") return fail("invalid_action");
    const auto provider = options.get_string("provider");
    const bool local = provider == "folder";
    if (!local && provider != "webdav" && provider != "s3") return fail("invalid_provider");
    if (!local && (!options.get_bool("allow_network") || offline(options) ||
        env_flag_set(L"COOP_OFFLINE") || env_flag_set(L"COOP_PURE_OFFLINE")))
        return fail("offline");
    const auto sp = paths::resolve_storage_paths(options.get_string("data_dir"), {}, options.get_string("config_file"));
    if (!paths::safe_storage(sp)) return fail("unsafe_storage");
    const auto locked = [&] {
        return offline_flag_locked(sp.data_dir) || portable_env_locked() ||
               offline_json_file_locked(sp.data_dir / L"settings.json") ||
               offline_json_file_locked(sp.data_dir / L"config.json") ||
               offline_json_file_locked(sp.data_dir / L"config" / L"config.json") ||
               offline_json_file_locked(sp.config_file);
    };
    if (!local && locked()) return fail("offline");
    Json config = Json::object();
    std::error_code ec;
    if (fs::exists(sp.config_file, ec)) {
        Secret raw;
        std::string error;
        if (!paths::read_file_bounded_utf8(sp.config_file, 16u << 20, raw.text, error) ||
            !json::parse_json(raw.text, config, error) || !config.is_object()) return fail("invalid_config");
    } else if (ec) return fail("config_unavailable");
    if (!local && offline_tree(config)) return fail("offline");
    const auto& pass = auth.at_or_null("passphrase").as_string();
    if (pass.empty()) return fail("passphrase_required");
    const auto name = options.get_string("name");
    if (!token(name) || !paths::is_safe_file_name(name) || !pack::has_pack_extension(paths::utf8_to_wide(name))) return fail("unsafe_name");
    const fs::path output = paths::utf8_to_wide(options.get_string("out"));
    if (!push && (!paths::safe_local(output) || !pack::has_pack_extension(output))) return fail("unsafe_output");
    std::string wire, error, incoming;
    if (push) {
        auto scope = pack::scope_from_json(options.at_or_null("scope"));
        scope.include_api_secrets = false;
        scope.include_clipboard = false;
        if (!scope.include_settings && !scope.include_gesture_scripts && !scope.include_todo) return fail("empty_scope");
        auto env = pack::build_snapshot_envelope(config, sp.data_dir, scope);
        env.erase("machineName");
        const auto& summary = env.at_or_null("summary");
        if (!summary.get_bool("hasSettings") && !summary.get_bool("hasTodo") &&
            !summary.get_int("gestureScriptCount")) return fail("empty_scope");
        Secret plain{env.dump()};
        if (!crypto::encrypt_envelope(plain.text, pass, wire, error) || wire.size() > crypto::kMaxBackupWireBytes)
            return fail("encrypt_failed");
    }
    if (local) {
        const fs::path folder = paths::utf8_to_wide(options.get_string("folder"));
        const auto file = folder / paths::utf8_to_wide(name);
        if (!paths::safe_local(folder) || !paths::safe_local(file)) return fail("unsafe_folder");
        if (push) {
            if (!paths::atomic_write_utf8(file, wire)) return fail("write_failed");
        } else if (!paths::read_file_bounded_utf8(file, crypto::kMaxBackupWireBytes, incoming, error))
            return fail("read_failed");
    } else {
        auto stamp = paths::current_utc_iso();
        std::erase(stamp, '-'); std::erase(stamp, ':');
        Request r;
        if (!prepare_request(options, auth, wire, stamp, r)) return fail("invalid_request");
        if (locked() || env_flag_set(L"COOP_OFFLINE") || env_flag_set(L"COOP_PURE_OFFLINE"))
            return fail("offline");
        const auto status = exchange(r, wire, incoming);
        if (status != 200 && !(push && (status == 201 || status == 204))) {
            reply["httpStatus"] = static_cast<std::int64_t>(status); return fail("transfer_failed");
        }
    }
    if (!push) {
        pack::ExtractedBackupPackage pkg;
        if (!pack::verify_and_extract_package(incoming, pass, pkg, error) || !pkg.summary.encrypted)
            return fail("invalid_encrypted_package");
        if (!paths::atomic_write_utf8(output, incoming)) return fail("write_failed");
    }
    reply["ok"] = true; reply["snapshotName"] = name;
    reply["bytesTransferred"] = static_cast<std::int64_t>(push ? wire.size() : incoming.size());
    result = reply.dump(); return 0;
}
} // namespace coop::todo_sync::sync

namespace coop::todo_sync {
int ManualPackSync(std::string_view options, std::string_view credentials, std::string& response) noexcept try {
    json::Json req, auth;
    struct Cleanup {
        json::Json& credentials;
        ~Cleanup() { credentials.wipe_strings(); }
    } cleanup{auth};
    std::string error;
    if (options.size() > 1048576u || credentials.size() > 16384u ||
        !json::parse_json(options, req, error) || !req.is_object() ||
        !json::parse_json(credentials, auth, error) || !auth.is_object()) {
        response = R"({"ok":false,"errorCode":"invalid_options"})"; return 2;
    }
    return sync::transfer(req, auth, sync::send_https, response);
} catch (...) {
    response = R"({"ok":false,"errorCode":"transfer_failed"})"; return 5;
}
} // namespace coop::todo_sync

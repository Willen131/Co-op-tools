// Purpose: Synthetic transport contracts and offline path rejection
// Entry: run_manual_sync_tests
// Layer: L4 todo_sync tests
// Thread: Main test thread, no network
// Ownership: Temporary encrypted bytes and sandbox-only data
// License: GPL-3.0
#include "../src/manual_sync.h"
#include "../src/paths.h"
#include "../src/pack_service.h"
#include "../src/crypto.h"
#include "../register.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>

namespace {
using namespace coop::todo_sync;
using json::Json;
void check(bool ok, const char* label) {
    if (!ok) { std::fprintf(stderr, "FAIL [manual]: %s\n", label); std::abort(); }
}
} // namespace

void run_manual_sync_tests(const std::filesystem::path& root) {
    const auto dir = root / L"manual";
    const auto config = dir / L"config.json";
    const auto out = dir / L"restored.ctpack";
    Json options = Json::object(), auth = Json::object();
    options["op"] = "pack_pull"; options["provider"] = "s3"; options["bucket"] = "test-bucket";
    options["endpoint"] = "https://objects.invalid:8443"; options["prefix"] = "backups";
    options["name"] = "demo.ctpack"; options["data_dir"] = paths::wide_to_utf8(dir.native());
    options["out"] = paths::wide_to_utf8(out.native());
    auth["accessKey"] = "test-id"; auth["secretKey"] = "synthetic-secret";
    auth["passphrase"] = "test-only";
    sync::Request signed_req;
    check(sync::prepare_request(options, auth, "", "20261221T020304Z", signed_req), "S3 request");
    check(signed_req.method == "GET" && signed_req.path == "/test-bucket/backups/demo.ctpack" &&
        signed_req.headers.find("Signature=4fa4d2d6b0e3490bc30b12ada6fdd0b361211eda6815cf06a6848fc91ff57fda")
            != std::string::npos, "independent SigV4 vector");
    int calls = 0;
    std::string result, saved;
    const sync::Exchange exchange = [&](const sync::Request& r, const std::string& body, std::string& response) {
        ++calls;
        check(r.host == "objects.invalid" && r.port == 8443, "origin");
        check(r.headers.find("synthetic-secret") == r.headers.npos && r.headers.find("test-only") == r.headers.npos,
              "no raw secret in headers");
        if (r.method == "PUT") {
            check(r.path == "/backups/demo.ctpack" && r.headers.starts_with("Authorization: Basic dTpw\r\n"), "WebDAV PUT");
            check(body.find("sample-data") == body.npos && body.find("test-only") == body.npos, "encrypted wire");
            saved = body; return 201u;
        }
        check(body.empty() && r.method == "GET" && r.headers.starts_with("x-amz-content-sha256:"), "S3 GET");
        response = saved; return 200u;
    };
    check(sync::transfer(options, auth, exchange, result) && calls == 0, "no consent");
    options["allow_network"] = true;
    options["offline"] = true;
    check(sync::transfer(options, auth, exchange, result) && calls == 0, "offline overrides consent");
    options["offline"] = false;
    auto custom = options;
    custom["config_file"] = "profiles/work/config.json";
    const auto nested = dir / L"config/config.json";
    check(paths::atomic_write_utf8(nested, R"({"pureOffline":true})"), "seed nested offline lock");
    check(sync::transfer(custom, auth, exchange, result) && !calls && result.find("offline") != result.npos,
          "explicit profile cannot bypass nested default offline lock");
    std::filesystem::remove(nested);
    const auto profile = dir / L"profiles/work/config.json";
    check(paths::atomic_write_utf8(profile, R"({"privacy":{"offline":true}})"), "seed profile lock");
    check(sync::transfer(custom, auth, exchange, result) && !calls && result.find("offline") != result.npos,
          "explicit profile offline lock");
    custom["config_file"] = "profiles/../config.json";
    check(sync::transfer(custom, auth, exchange, result) && !calls && result.find("unsafe_storage") != result.npos,
          "reject traversal before transport");
    check(paths::atomic_write_utf8(config, R"({"general":{"pureOffline":true}})"), "offline seed");
    check(sync::transfer(options, auth, exchange, result) && calls == 0 && result.find("offline") != result.npos,
          "offline configuration before transport");
    check(paths::atomic_write_utf8(config, R"({"general":{"example":"sample-data"}})"), "clear cfg");
    const auto offline_flag = dir / L"pure_offline.flag";
    check(paths::atomic_write_utf8(offline_flag, "1\n"), "write pure_offline.flag");
    check(sync::transfer(options, auth, exchange, result) && calls == 0 && result.find("offline") != result.npos,
          "pure_offline.flag blocks s3");
    auto dav_opts = options; dav_opts["provider"] = "webdav"; dav_opts["op"] = "pack_push";
    auto dav_auth = auth; dav_auth["username"] = "u"; dav_auth["password"] = "p";
    check(sync::transfer(dav_opts, dav_auth, exchange, result) && calls == 0 && result.find("offline") != result.npos,
          "pure_offline.flag blocks webdav");
    std::filesystem::remove(offline_flag);
    const auto settings_file = dir / L"settings.json";
    check(paths::atomic_write_utf8(settings_file, R"({"pure_offline":true})"), "settings pure_offline");
    check(sync::transfer(options, auth, exchange, result) && calls == 0 && result.find("offline") != result.npos,
          "settings.json blocks outbound");
    check(paths::atomic_write_utf8(settings_file, "{corrupt"), "corrupt settings");
    check(sync::transfer(options, auth, exchange, result) && calls == 0 && result.find("offline") != result.npos,
          "corrupt settings fails closed");
    for (const char* bad_cfg : {R"({"privacy":null})", R"({"general":"bad"})", R"({"pure_offline":"false"})"}) {
        check(paths::atomic_write_utf8(settings_file, bad_cfg), "ambiguous settings");
        check(sync::transfer(options, auth, exchange, result) && calls == 0 && result.find("offline") != result.npos,
              "ambiguous settings section/value fails closed");
    }
    std::filesystem::remove(settings_file);
    std::filesystem::create_directories(offline_flag);
    check(sync::transfer(options, auth, exchange, result) && calls == 0 && result.find("offline") != result.npos,
          "flag dir fails closed");
    std::filesystem::remove_all(offline_flag);
    SetEnvironmentVariableW(L"COOP_OFFLINE", L"");
    check(sync::transfer(options, auth, exchange, result) && calls == 0 && result.find("offline") != result.npos,
          "empty COOP_OFFLINE env fails closed");
    SetEnvironmentVariableW(L"COOP_OFFLINE", nullptr);
    const auto env_data_root = root / L"env_locked_data";
    check(paths::atomic_write_utf8(env_data_root / L"pure_offline.flag", "1\n"), "env data root flag");
    SetEnvironmentVariableW(L"COOP_DATA_ROOT", env_data_root.c_str());
    check(sync::transfer(options, auth, exchange, result) && calls == 0 && result.find("offline") != result.npos,
          "COOP_DATA_ROOT offline lock overrides explicit data_dir");
    SetEnvironmentVariableW(L"COOP_DATA_ROOT", nullptr);
    std::filesystem::remove_all(env_data_root);
    {
        std::string huge_resp;
        const std::string huge_opts(1048577u, ' ');
        check(ManualPackSync(huge_opts, R"({"passphrase":"x"})", huge_resp) == 2 &&
              huge_resp.find("invalid_options") != std::string::npos,
              "reject oversized ManualPackSync options");
    }
    SetEnvironmentVariableW(L"COOP_PURE_OFFLINE", L"1");
    check(sync::transfer(options, auth, exchange, result) && calls == 0 && result.find("offline") != result.npos,
          "env blocks outbound");
    SetEnvironmentVariableW(L"COOP_PURE_OFFLINE", nullptr);
    check(paths::atomic_write_utf8(config, R"({"general":{"example":"sample-data"},"backup":{"password":"private1"},"profiles":[{"api_key":"private2","nested":"dpapi:private3"}],"search":{"externalApiEnabled":true}})"), "seed");
    for (auto url : {"http://objects.invalid","https://user@objects.invalid","https://objects.invalid/../x",
                     "https://objects.invalid/%2e%2e","https://objects.invalid/?query","https://objects.invalid/#part",
                     "https://localhost","https://sub.localhost","https://LOCALHOST.","https://127.0.0.1",
                     "https://127.0.0.1:8443","https://127.0.0.1.","https://127.1","https://2130706433",
                     "https://0177.0.0.1","https://017.0.0.1","https://0x7f.1","https://0x7f.0x01",
                     "https://0x7f000001","https://0.0.0.0","https://169.254.169.254","https://224.0.0.1",
                     "https://240.0.0.1","https://255.255.255.255","https://[::1]","https://[fe80::1]",
                     "https://-bad.objects.invalid","https://bad-.objects.invalid"}) {
        auto bad = options; bad["endpoint"] = url;
        sync::Request rejected_req;
        check(!sync::prepare_request(bad, auth, "", "20261221T020304Z", rejected_req), "reject unsafe endpoint prepare");
        check(sync::transfer(bad, auth, exchange, result) && !calls && result.find("invalid_request") != result.npos,
              "unsafe endpoint");
    }
    {
        auto ipv4_opts = options; ipv4_opts["endpoint"] = "https://192.168.1.10:9000";
        sync::Request ipv4_req;
        check(sync::prepare_request(ipv4_opts, auth, "", "20261221T020304Z", ipv4_req) &&
              ipv4_req.host == "192.168.1.10" && ipv4_req.port == 9000, "allow non-blocked canonical ipv4 path-style");
        ipv4_opts["virtual_host"] = true;
        check(!sync::prepare_request(ipv4_opts, auth, "", "20261221T020304Z", ipv4_req),
              "reject virtual_host on ipv4 literal");
        check(sync::transfer(ipv4_opts, auth, exchange, result) && !calls, "transfer rejects virtual_host ipv4");
        auto vhost_opts = options; vhost_opts["virtual_host"] = true;
        vhost_opts["bucket"] = "-bad-bucket";
        check(!sync::prepare_request(vhost_opts, auth, "", "20261221T020304Z", ipv4_req), "reject leading hyphen bucket");
        vhost_opts["bucket"] = "bad-bucket-";
        check(!sync::prepare_request(vhost_opts, auth, "", "20261221T020304Z", ipv4_req), "reject trailing hyphen bucket");
        vhost_opts["bucket"] = std::string(63, 'a') + "." + std::string(63, 'b') + "." +
                               std::string(63, 'c') + "." + std::string(55, 'd');
        check(!sync::prepare_request(vhost_opts, auth, "", "20261221T020304Z", ipv4_req), "reject virtual_host > 253");
        vhost_opts["bucket"] = "test-bucket";
        vhost_opts["endpoint"] = "https://OBJECTS.INVALID:8443/base";
        check(sync::prepare_request(vhost_opts, auth, "", "20261221T020304Z", ipv4_req) &&
              ipv4_req.host == "test-bucket.objects.invalid" && ipv4_req.port == 8443 &&
              ipv4_req.path == "/base/backups/demo.ctpack", "valid virtual_host lowercase");
        vhost_opts["virtual_host"] = false;
        vhost_opts["endpoint"] = "https://objects.invalid";
        check(sync::prepare_request(vhost_opts, auth, "", "20261221T020304Z", ipv4_req) &&
              ipv4_req.host == "objects.invalid" && ipv4_req.port == 443 &&
              ipv4_req.path == "/test-bucket/backups/demo.ctpack", "reuse Request resets port and path");
    }
    options["provider"] = "webdav"; options["op"] = "pack_push";
    auth["username"] = "u"; auth["password"] = "p";
    check(!sync::transfer(options, auth, exchange, result) && calls == 1, "one PUT");
    std::string plain, error;
    check(crypto::decrypt_envelope(saved, "test-only", plain, error) && plain.find("sample-data") != plain.npos &&
          plain.find("private") == plain.npos && plain.find("externalApiEnabled") == plain.npos &&
          plain.find("machineName") == plain.npos, "private fields isolated");
    options["provider"] = "s3"; options["op"] = "pack_pull";
    const auto valid = saved;
    saved = plain;
    check(sync::transfer(options, auth, exchange, result) && !std::filesystem::exists(out), "reject cleartext");
    saved = valid;
    auth["passphrase"] = "wrong";
    check(sync::transfer(options, auth, exchange, result) && !std::filesystem::exists(out), "reject wrong key");
    auth["passphrase"] = "test-only";
    check(!sync::transfer(options, auth, exchange, result) && calls == 4, "authenticated pull");
    std::string read;
    check(paths::read_file_bounded_utf8(out, 65536, read, error) && read == valid, "exact ciphertext");
    check(sync::transfer(options, auth, [](const auto&, const auto&, auto&) { return 302u; }, result) &&
          result.find("302") != result.npos, "reject redirect");
    options["provider"] = "folder"; options["offline"] = true;
    options["folder"] = paths::wide_to_utf8((dir / L"folder").native());
    check(paths::atomic_write_utf8(dir / L"pure_offline.flag", "1\n"), "flag for folder");
    SetEnvironmentVariableW(L"COOP_PURE_OFFLINE", L"1");
    options["op"] = "pack_push";
    check(!sync::transfer(options, auth, exchange, result), "offline folder push");
    options["op"] = "pack_pull";
    check(!sync::transfer(options, auth, exchange, result) && calls == 4, "offline folder pull");
    SetEnvironmentVariableW(L"COOP_PURE_OFFLINE", nullptr);
    std::filesystem::remove(dir / L"pure_offline.flag");
    for (auto bad : {R"(\\example.invalid\share\backup.ctpack)", R"(\\?\C:\test)", R"(C:\data\a:stream)",
                     R"(C:\data\..\file)", R"(C:\data\.ssh\id_rsa)", R"(C:\data\.env.local)", R"(C:\dir\NUL.lua)"})
        check(!IsSafeLocalPath(bad), "unsafe local path");
    auto env = pack::build_snapshot_envelope(Json::object(), dir, {});
    env["payload"]["customGestureScripts"]["../outside.lua"] = "return 0";
    env["sha256"] = crypto::sha256_hex(env["payload"].dump());
    check(paths::atomic_write_utf8(out, env.dump()), "crafted pack");
    const auto bad_restore = pack::import_local_package(out, {}, {}, config, dir, Json::object());
    check(!bad_restore.success && bad_restore.error_code == "unsafe_script" &&
          paths::read_file_bounded_utf8(config, 65536, read, error) && read.find("sample-data") != read.npos,
          "reject script traversal before settings writes");
    std::puts("[OK] manual sync contracts passed");
}

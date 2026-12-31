// Purpose: Unit tests for CLI SecurityPolicy, MCP stdio JSON-RPC, and offline framing
// Entry: main
// Layer: L5 cli tests
// Thread: Main test thread
// Ownership: In-memory mock backend and portable sandbox only
// License: GPL-3.0
#include "mcp.h"
#include "pipe_client.h"
#include "policy.h"
#include <coop/foundation.h>
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>

// Exercise the executable's internal parser with a recording backend. No host pipe or
// user config is consulted, even for successful queries.
namespace {
struct RecordingBackend final : coop::cli::SearchBackend {
    static inline coop::cli::Json request;
    static inline int calls{};
    bool is_pipe_available() const noexcept override { return true; }
    bool exchange(const coop::cli::Json& req, coop::cli::Json& out, std::string&) const override {
        ++calls;
        request = req;
        out = coop::cli::Json::object();
        out["ok"] = true;
        out["results"] = coop::cli::Json::array();
        return true;
    }
};
coop::cli::LoadedCliConfig test_search_config() {
    coop::cli::LoadedCliConfig cfg;
    cfg.policy.external_api_enabled = true;
    return cfg;
}
} // namespace

#define wmain cli_test_entry
#define load_cli_config test_search_config
#define WinPipeSearchBackend RecordingBackend
#include "../src/main.cpp"
#undef WinPipeSearchBackend
#undef load_cli_config
#undef wmain

namespace {
using namespace coop::cli;

void require(bool cond, const char* msg) {
    if (!cond) { std::fprintf(stderr, "FAIL [cli]: %s\n", msg); std::abort(); }
}

class MockBackend final : public SearchBackend {
public:
    mutable int calls{};
    mutable std::vector<std::string> scopes;
    mutable std::string last_op;
    bool is_pipe_available() const noexcept override { return false; }
    bool exchange(const Json& req, Json& out, std::string& err) const override {
        ++calls;
        scopes.push_back(req.get_string("root"));
        last_op = req.get_string("op");
        if (last_op == "launcher") { err = "forbidden_op"; return false; }
        if (last_op == "status") {
            out = Json::object(); out["ok"] = true; out["mftVolumes"] = 2; return true;
        }
        Json ok_item = Json::object();
        ok_item["name"] = "README.md"; ok_item["path"] = R"(C:\Work\Coop\README.md)";
        ok_item["kind"] = "file"; ok_item["snippet"] = "hello world"; ok_item["line"] = 1;
        Json secret_item = Json::object();
        secret_item["name"] = "id_ed25519"; secret_item["path"] = R"(C:\Users\alice\.ssh\id_ed25519)";
        secret_item["kind"] = "file";
        Json env_item = Json::object();
        env_item["name"] = ".env"; env_item["path"] = R"(C:\Work\Coop\.env)";
        env_item["kind"] = "file";
        Json launcher_item = Json::object();
        launcher_item["name"] = "bookmark"; launcher_item["path"] = R"(C:\Work\Coop\bm.url)";
        launcher_item["kind"] = "launcher";
        Json arr = Json::array();
        arr.as_array().push_back(secret_item);
        arr.as_array().push_back(env_item);
        arr.as_array().push_back(launcher_item);
        arr.as_array().push_back(ok_item);
        out = Json::object(); out["ok"] = true; out["results"] = std::move(arr);
        return true;
    }
};

void test_raw_utf8() {
    Json parsed;
    std::string error;
    for (const std::string bytes : {"\x80", "\xc0\xaf", "\xc1\xbf", "\xc2", "\xe0\x80\x80",
                                    "\xe2\x28\xa1", "\xed\xa0\x80", "\xed\xbf\xbf", "\xf0\x80\x80\x80",
                                    "\xf0\x9f\x98", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "\xff"}) {
        require(!parse_json("\"" + bytes + "\"", parsed, error) && error.find("UTF-8") != error.npos,
                "invalid raw UTF-8 value");
        require(!parse_json("{\"" + bytes + "\":0}", parsed, error), "invalid raw UTF-8 key");
    }
    const std::string valid = "\xc2\x80\xe0\xa0\x80\xed\x9f\xbf\xee\x80\x80\xf0\x90\x80\x80\xf4\x8f\xbf\xbf";
    require(parse_json("\"" + valid + "\"", parsed, error) && parsed.as_string() == valid,
            "UTF-8 scalar boundaries survive parsing");
    for (const char* badNum : {"1.", "1.e2", "1e", "1e+", "-01"})
        require(!parse_json(badNum, parsed, error), "reject malformed RFC 8259 number");
    require(!parse_json(R"({"a":1,"a":2})", parsed, error), "reject duplicate object keys");
}

void test_extension_queries() {
    for (bool content : {false, true}) {
        const std::string op = content ? "content" : "search";
        RecordingBackend::calls = 0;
        require(run_search_cli({op, "--ext", ".rs,md; cpp\t.h", "two", "-e", ".txt", "words",
                                "--limit", "7"}, content) == 0, "extension list accepted");
        const auto& request = RecordingBackend::request;
        require(RecordingBackend::calls == 1 && request.get_string("op") == (content ? "content" : "files") &&
                request.get_string("query") == "ext:rs;md;cpp;h;txt two words" && request.get_int("limit") == 7,
                "merged extensions reach search exactly once");
        // The prefix 'ext:md ' consumes seven UTF-16 code units.
        const std::string exact = std::string(1015, 'x') + "\xf0\x9f\x98\x80";
        require(run_search_cli({op, exact, "--ext", "md"}, content) == 0 &&
                request.get_string("query") == "ext:md " + exact, "1024 UTF-16 units accepted");
        require(run_search_cli({op, exact + "x", "-e", "md"}, content) == 2, "composed query too long");
        require(run_search_cli({op, "--ext", "md"}, content) == 2, "extension alone is not a query");
        require(run_search_cli({op, "query", "--ext"}, content) == 2, "missing extension");
        for (const auto* bad : {"", " ;,", ".", "..txt", "*.txt", "txt,../rs", "--json", "md,ext:rs"})
            require(run_search_cli({op, "query", "-e", "txt", "--ext", bad}, content) == 2,
                    "malformed extension invalidates whole request");
        require(RecordingBackend::calls == 2, "invalid arguments never reach backend");
    }
}

void test_security_policy() {
    SecurityPolicy p{};
    p.external_api_enabled = true;
    p.allowed_roots = {R"(C:\Work\Coop)"};
    p.extra_exclude_patterns = {R"(C:\Work\Coop\Private)"};

    require(!p.is_path_allowed(R"(C:\Users\alice\.ssh\id_ed25519)"), "block .ssh");
    require(!p.is_path_allowed(R"(C:\Work\Coop\.env)"), "block .env");
    require(!p.is_path_allowed(R"(C:\Work\Coop\.env.production)"), "block .env.*");
    require(!p.is_path_allowed(R"(C:\Work\Coop\prod.pem)"), "block .pem");
    require(!p.is_path_allowed(R"(C:\Work\Coop\server.key)"), "block .key");
    require(!p.is_path_allowed(R"(C:\Work\Coop\Private\secret.txt)"), "block extra exclude");
    require(!p.is_path_allowed(R"(C:\Work\Coop_Secret\a.txt)"), "enforce root boundary");
    require(!p.is_scope_allowed(R"(C:\Work\..\Windows)"), "block traversal");
    require(!p.is_scope_allowed(R"(\\.\PhysicalDrive0)"), "block device path");
    require(p.is_path_allowed(R"(C:\Work\Coop\src\main.cpp)"), "allow valid path");

    require(p.is_path_allowed(R"(\\?\C:\Work\Coop\src\main.cpp)"), "extended drive result");
    require(!p.is_path_allowed(R"(\\?\UNC\server\share\file.txt)"), "extended UNC result");
    require(!p.is_path_allowed(R"(C:\Work\Coop\src\main.cpp:stream)"), "no alternate stream");
    require(!p.is_path_allowed(R"(C:\Work\Coop\login data-wal)"), "browser credential journal");
    require(!p.is_path_allowed(R"(C:\Work\Coop\Microsoft\Edge Dev\User Data\example.txt)"), "browser data");
    require(!p.is_path_allowed(R"(C:\Work\Coop\.env. )"), "trailing alias");
    bool trunc = false;
    const std::string cn = "前缀文本测试中文前缀文本测试中文核心关键词后缀文本测试中文后缀文本测试中文";
    const std::string s = truncate_snippet_utf8(cn, 16, 18, trunc);
    require(trunc && s.find("核心关键词") != std::string::npos, "utf8 snippet truncation");
    p.extra_exclude_patterns={"log","*.log",R"(secret\keys)",R"(\nested\vault\)"};
    require(p.is_path_allowed(R"(C:\Work\Coop\dialog\catalog)") &&
            !p.is_path_allowed(R"(C:\Work\Coop\x.log)") && !p.is_path_allowed(R"(C:\Work\Coop\log\x)") &&
            !p.is_path_allowed(R"(C:\Work\Coop\secret\keys)") &&
            !p.is_path_allowed(R"(C:\Work\Coop\secret\keys\a.txt)") &&
            !p.is_path_allowed(R"(C:\Work\Coop\nested\vault)"), "exact, wildcard and multi-segment exclusions");
    {
        Json malformed = Json::object();
        malformed["search"]["externalApiEnabled"] = true;
        malformed["search"]["externalApiAllowedRoots"] = 123;
        LoadedCliConfig badCfg{};
        apply_config_json(malformed, badCfg);
        require(!badCfg.policy.external_api_enabled, "malformed allowedRoots fails closed");
        Json badEx = Json::object();
        badEx["search"]["externalApiEnabled"] = true;
        badEx["search"]["externalApiExcludePaths"] = Json::array();
        badEx["search"]["externalApiExcludePaths"].as_array().emplace_back("ok");
        badEx["search"]["externalApiExcludePaths"].as_array().emplace_back(99);
        LoadedCliConfig badExCfg{};
        apply_config_json(badEx, badExCfg);
        require(!badExCfg.policy.external_api_enabled, "malformed excludePaths fails closed");
    }
    require(SecurityPolicy::normalize_path("C:/Work//tmp/.././Coop/")==R"(c:\work\coop)","lexical root");
    std::string prefix;
    for(int i=0;i<40;++i) prefix+="😀𠀀";
    for(auto key:{"match_offset","matchOffset"}) {
        Json hits=Json::array(), hit=Json::object();
        hit["path"]=R"(C:\Work\Coop\a.txt)";
        hit["snippet"]=prefix+"MATCH"+std::string(100,'x'); hit[key]=160;
        hits.as_array().push_back(hit);
        std::size_t hidden{};
        auto clean=p.sanitize_results(hits,1,40,hidden);
        require(clean.as_array().at(0).get_string("snippet").find("MATCH")!=std::string::npos,"UTF-16 to UTF-8 center");
    }

    // Installed mode (unins000.exe alongside portable.flag) must report portable=false.
    const auto tmp = std::filesystem::current_path() / (L"coop_cli_port_test_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);
    { std::FILE* f = nullptr; if (_wfopen_s(&f, (tmp / L"portable.flag").c_str(), L"wb") == 0 && f) std::fclose(f); }
    { std::FILE* f = nullptr; if (_wfopen_s(&f, (tmp / L"unins000.exe").c_str(), L"wb") == 0 && f) std::fclose(f); }
    const auto inst_cfg = load_cli_config(tmp);
    std::filesystem::remove_all(tmp, ec);
    require(!inst_cfg.portable, "unins000.exe overrides portable.flag in load_cli_config");
}

void test_mcp_zero_touch_and_filtering() {
    MockBackend backend;
    auto disabled_cfg = []() { LoadedCliConfig c{}; return c; };
    std::istringstream in(
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2024-11-05\"}}\n"
        "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n"
        "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"ping\"}\n"
        "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/list\"}\n"
        "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"search_files\",\"arguments\":{\"query\":\"readme\"}}}\n");
    std::ostringstream out;
    require(run_mcp_loop(in, out, backend, disabled_cfg), "mcp ndjson loop");
    require(backend.calls == 0, "handshake + tools/list + disabled call never touch backend");

    // Verify Content-Length framing and redaction when enabled
    auto enabled_cfg = []() { LoadedCliConfig c{}; c.policy.external_api_enabled = true; c.policy.allowed_roots = {R"(C:\Work\Coop)"}; return c; };
    const std::string call_body = R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"search_files","arguments":{"query":"readme"}}})";
    std::istringstream cl_in("Content-Length: " + std::to_string(call_body.size()) + "\r\n\r\n" + call_body);
    std::ostringstream cl_out;
    require(run_mcp_loop(cl_in, cl_out, backend, enabled_cfg), "mcp content-length loop");
    require(backend.calls == 1 && cl_out.str().starts_with("Content-Length: "), "content-length response framed");
    require(cl_out.str().find(".ssh") == std::string::npos && cl_out.str().find("README.md") != std::string::npos,
            "redacted .ssh/.env/launcher, kept README.md");

    constexpr std::size_t limit = 8u * 1024u * 1024u;
    const std::string ping = R"({"jsonrpc":"2.0","id":1,"method":"ping"})";
    const auto rejected = [&](std::string input, std::size_t bound) {
        std::istringstream source(std::move(input));
        std::ostringstream output;
        require(!run_mcp_loop(source, output, backend, enabled_cfg) && output.str().empty(), "reject bad framing");
        require(source.rdbuf()->pubseekoff(0, std::ios::cur, std::ios::in) <= static_cast<std::streamoff>(bound),
                "stop reading at frame boundary");
    };
    for (const auto* length : {"24x", "+24", "-24", "24 0", "0", "", "8388609", "18446744073709551616"})
        rejected(std::string("Content-Length: ") + length + "\r\n\r\n" + ping, 64);
    rejected("Content-Length: 24\r\ncontent-length: 24\r\n\r\n" + ping, 64);
    rejected("Content-Length: 24\r\n\r\n{}", 64);
    rejected("Content-Length: " + std::string(65536, '0') + "24\n\n" + ping, 8193);
    rejected("Content-Length: 24\nX: " + std::string(65536, 'a') + "\n\n" + ping, 8193);
    std::string headers = "Content-Length: 24\n";
    for (int i = 0; i < 32; ++i) headers += "X: value\n";
    rejected(headers + "\n" + ping, 8193);
    rejected(ping + std::string(limit + 1024, ' '), limit + 1);
    rejected(std::string(limit + 1024, ' ') + ping + "\n", limit + 1);
    std::istringstream edge(ping + std::string(limit - ping.size(), ' ') + "\r\n" +
        "cOnTeNt-LeNgTh:\t" + std::to_string(ping.size()) + " \t\r\nContent-Type: application/json\r\n\r\n" + ping);
    std::ostringstream replies;
    require(run_mcp_loop(edge, replies, backend, disabled_cfg) && replies.str().starts_with("{") &&
            replies.str().find("\nContent-Length: ") != std::string::npos, "8 MiB NDJSON and valid mixed framing");

    // Content-Type header before Content-Length is valid LSP/MCP framing; missing Content-Length must fail.
    std::istringstream ct_first("Content-Type: application/vscode-jsonrpc; charset=utf-8\r\nContent-Length: " +
                                std::to_string(ping.size()) + "\r\n\r\n" + ping);
    std::ostringstream ct_replies;
    require(run_mcp_loop(ct_first, ct_replies, backend, disabled_cfg) &&
            ct_replies.str().starts_with("Content-Length: "), "Content-Type before Content-Length accepted");
    rejected("Content-Type: application/json\r\n\r\n" + ping, 64);

    // JSON-RPC missing method returns -32600; non-string root argument must not bypass scope check.
    Json no_method = Json::object(); no_method["jsonrpc"] = "2.0"; no_method["id"] = 7;
    const auto nm_resp = handle_rpc_message(no_method, backend, enabled_cfg);
    require(nm_resp && nm_resp->at_or_null("error").get_int("code", 0) == -32600, "missing method -> -32600");
    Json bad_root = Json::object();
    bad_root["jsonrpc"] = "2.0"; bad_root["id"] = 8; bad_root["method"] = "tools/call";
    bad_root["params"]["name"] = "search_files";
    bad_root["params"]["arguments"]["query"] = "readme";
    bad_root["params"]["arguments"]["root"] = 123;
    const auto br_resp = handle_rpc_message(bad_root, backend, enabled_cfg);
    require(br_resp && br_resp->at_or_null("result").get_bool("isError", false), "non-string root rejected");
    auto& args = bad_root["params"]["arguments"];
    args["root"] = R"(C:\Work\Coop)";
    args["limit"] = "10";
    require(handle_rpc_message(bad_root, backend, enabled_cfg)->at_or_null("result").get_bool("isError"),
            "MCP rejects nonnumeric limit");
    bad_root["params"]["name"] = "portable_clean";
    require(handle_rpc_message(bad_root, backend, enabled_cfg)->at_or_null("result").get_bool("isError"),
            "MCP cannot dispatch shortcut actions");
    bad_root["jsonrpc"] = "1.0";
    require(handle_rpc_message(bad_root, backend, enabled_cfg)->at_or_null("error").get_int("code") == -32600,
            "wrong JSON-RPC version");
    require(backend.calls == 1, "invalid calls never reach search");
    require(backend.scopes.front()==R"(C:\Work\Coop)","implicit scope sent to search");
    auto two=[&] { auto cfg=enabled_cfg(); cfg.policy.allowed_roots.push_back(R"(C:\Work)"); return cfg; };
    std::istringstream framed("Accept: application/json\r\nX-Request-Id: 42\r\ncontent-length: "+std::to_string(call_body.size())+"\r\n\r\n"+call_body);
    std::ostringstream merged;
    require(run_mcp_loop(framed,merged,backend,two) && backend.calls==3 && backend.scopes.back()==R"(C:\Work)" &&
            merged.str().find("\"count\":1")!=std::string::npos,"merge scoped queries once");
}

void test_stalled_pipe() {
    const auto endpoint = L"CoopTools.Test.M08." + std::to_wstring(GetCurrentProcessId());
    WinPipeSearchBackend backend(endpoint, 100);
    Json req = Json::object(), response;
    std::string error;
    for (auto op : {"launcher", "todo_add", "shortcuts_create", "portable_clean", "pack_push"}) {
        req["op"] = op;
        require(!backend.exchange(req, response, error) && error == "forbidden_op", "read-only pipe gate");
    }
    {
        WinPipeSearchBackend badEnd(L"..\\bad", 100);
        req["op"] = "status";
        require(!badEnd.is_pipe_available() && !badEnd.exchange(req, response, error) &&
                error == "invalid_pipe_endpoint", "reject traversal pipe endpoint");
    }
    // Create a strict current-user SID DACL pipe (matching Search.v1).
    HANDLE rawTok{};
    require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawTok), "open token");
    coop::foundation::UniqueHandle tok(rawTok);
    alignas(TOKEN_USER) BYTE userBuf[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD tokBytes = sizeof(userBuf);
    require(GetTokenInformation(tok.get(), TokenUser, userBuf, tokBytes, &tokBytes), "query token user");
    PSID selfSid = reinterpret_cast<TOKEN_USER*>(userBuf)->User.Sid;
    alignas(ACL) BYTE aclBuf[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE]{};
    auto* acl = reinterpret_cast<PACL>(aclBuf);
    SECURITY_DESCRIPTOR sd{};
    require(InitializeAcl(acl, sizeof(aclBuf), ACL_REVISION) &&
            AddAccessAllowedAce(acl, ACL_REVISION, FILE_GENERIC_READ | FILE_GENERIC_WRITE, selfSid) &&
            InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) &&
            SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE) &&
            SetSecurityDescriptorControl(&sd, SE_DACL_PROTECTED, SE_DACL_PROTECTED), "build user DACL");
    SECURITY_ATTRIBUTES sa{sizeof(sa), &sd, FALSE};
    HANDLE server = CreateNamedPipeW((LR"(\\.\pipe\)" + endpoint).c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS,
        1, 4096, 4096, 0, &sa);
    require(server != INVALID_HANDLE_VALUE, "sandbox named pipe");
    req["op"] = "status";
    const auto start = GetTickCount64();
    const bool ok = backend.exchange(req, response, error);
    const auto elapsed = GetTickCount64() - start;
    CloseHandle(server);
    require(!ok && error == "invalid_response_frame" && elapsed >= 70 && elapsed < 2000, "stalled pipe cancelled");
    // A NULL-DACL (world-accessible) pipe must be rejected before writing any frame.
    const auto openEndpoint = L"CoopTools.Test.M08.Open." + std::to_wstring(GetCurrentProcessId());
    SECURITY_DESCRIPTOR openSd{};
    require(InitializeSecurityDescriptor(&openSd, SECURITY_DESCRIPTOR_REVISION) &&
            SetSecurityDescriptorDacl(&openSd, TRUE, nullptr, FALSE), "build null DACL");
    SECURITY_ATTRIBUTES openSa{sizeof(openSa), &openSd, FALSE};
    HANDLE openServer = CreateNamedPipeW((LR"(\\.\pipe\)" + openEndpoint).c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS,
        1, 4096, 4096, 0, &openSa);
    require(openServer != INVALID_HANDLE_VALUE, "open sandbox named pipe");
    WinPipeSearchBackend openBackend(openEndpoint, 100);
    const bool openOk = openBackend.exchange(req, response, error);
    CloseHandle(openServer);
    require(!openOk && error == "pipe_owner_mismatch", "reject NULL-DACL pipe");
}
} // namespace

int main() {
    test_raw_utf8();
    test_extension_queries();
    test_security_policy();
    test_mcp_zero_touch_and_filtering();
    test_stalled_pipe();
    std::puts("[OK] coop_cli_tests passed");
    return 0;
}

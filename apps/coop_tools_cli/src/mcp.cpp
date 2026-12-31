// Purpose: Read-only stdio JSON-RPC 2.0 MCP server (NDJSON & Content-Length)
// Entry: run_mcp_stdio, run_mcp_loop, handle_rpc_message
// Layer: L5 cli
// Thread: Single stdio loop thread
// Ownership: Zero persistent state; reloads config.json on every tools/call
// License: GPL-3.0
#include "mcp.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <fcntl.h>
#include <io.h>
#include <iostream>
#include <sstream>
#include <vector>

namespace coop::cli {
namespace {
constexpr std::size_t kMaxMcpMessageBytes = 8u * 1024u * 1024u;

Json rpc_result(const Json& id, Json result) {
    Json o = Json::object();
    o["jsonrpc"] = "2.0"; o["id"] = id; o["result"] = std::move(result);
    return o;
}
Json rpc_error(const Json& id, std::int64_t code, std::string_view msg) {
    Json e = Json::object(); e["code"] = code; e["message"] = std::string(msg);
    Json o = Json::object(); o["jsonrpc"] = "2.0"; o["id"] = id; o["error"] = std::move(e);
    return o;
}
Json tool_text_result(std::string_view text, std::optional<Json> structured, bool is_error) {
    Json item = Json::object(); item["type"] = "text"; item["text"] = std::string(text);
    Json content = Json::array(); content.as_array().push_back(std::move(item));
    Json r = Json::object(); r["content"] = std::move(content);
    if (structured) r["structuredContent"] = std::move(*structured);
    if (is_error) r["isError"] = true;
    return r;
}
Json tool_err(std::string_view code, std::string_view message) {
    Json e = Json::object(); e["errorCode"] = std::string(code); e["error"] = std::string(message);
    return tool_text_result(e.dump(2), e, true);
}
Json schema_prop(std::string_view type, std::string_view desc) {
    Json o = Json::object(); o["type"] = std::string(type); o["description"] = std::string(desc);
    return o;
}
Json build_tool_def(std::string_view name, std::string_view desc, Json input_schema) {
    Json ann = Json::object();
    ann["readOnlyHint"] = true; ann["destructiveHint"] = false;
    ann["idempotentHint"] = true; ann["openWorldHint"] = false;
    Json t = Json::object();
    t["name"] = std::string(name); t["description"] = std::string(desc);
    t["inputSchema"] = std::move(input_schema); t["annotations"] = std::move(ann);
    return t;
}
Json build_initialize_result(const Json& req) {
    const std::string proto = req.at_or_null("params").get_string("protocolVersion", kMcpProtocolVersion);
    std::string neg = std::string(kMcpProtocolVersion);
    if (proto == "2024-11-05" || proto == "2025-03-26" || proto == "2025-06-18" || proto == "2025-11-25") neg = proto;
    Json tools_cap = Json::object(); tools_cap["listChanged"] = false;
    Json caps = Json::object(); caps["tools"] = std::move(tools_cap);
    Json info = Json::object(); info["name"] = std::string(kMcpServerName); info["version"] = std::string(kCliVersion);
    Json r = Json::object();
    r["protocolVersion"] = neg; r["capabilities"] = std::move(caps); r["serverInfo"] = std::move(info);
    r["instructions"] = "Co-op Tools read-only local file and content search server. Sensitive credential paths (.ssh, .env, browser profiles, private keys) and launcher bookmarks are strictly blocked.";
    return r;
}
Json build_tools_list() {
    Json sf_props = Json::object();
    sf_props["query"] = schema_prop("string", "Search keywords (1..1024 UTF-16 code units).");
    sf_props["root"] = schema_prop("string", "Optional local absolute directory root.");
    sf_props["limit"] = schema_prop("integer", "Maximum results (1..200, default 30).");
    Json sf_req = Json::array(); sf_req.as_array().emplace_back("query");
    Json sf_schema = Json::object(); sf_schema["type"] = "object"; sf_schema["properties"] = std::move(sf_props); sf_schema["required"] = std::move(sf_req);

    Json sc_props = Json::object();
    sc_props["query"] = schema_prop("string", "Text to search inside indexed documents.");
    sc_props["root"] = schema_prop("string", "Optional local absolute directory root.");
    sc_props["limit"] = schema_prop("integer", "Maximum results (1..100, default 20).");
    sc_props["max_snippet_chars"] = schema_prop("integer", "Max UTF-8 chars per snippet (40..1200, default 240).");
    Json sc_req = Json::array(); sc_req.as_array().emplace_back("query");
    Json sc_schema = Json::object(); sc_schema["type"] = "object"; sc_schema["properties"] = std::move(sc_props); sc_schema["required"] = std::move(sc_req);

    Json st_schema = Json::object(); st_schema["type"] = "object"; st_schema["properties"] = Json::object();

    Json tools = Json::array();
    tools.as_array().push_back(build_tool_def("search_files", "Read-only local file search via CoopTools.Search.v1.", std::move(sf_schema)));
    tools.as_array().push_back(build_tool_def("search_content", "Read-only local document content search with bounded UTF-8 snippets.", std::move(sc_schema)));
    tools.as_array().push_back(build_tool_def("get_index_status", "Query local search index status without launching any service.", std::move(st_schema)));
    Json out = Json::object(); out["tools"] = std::move(tools);
    return out;
}
Json build_empty_list(std::string_view key) {
    Json o = Json::object(); o[std::string(key)] = Json::array(); return o;
}
} // namespace

namespace {
Json dispatch_tool_call(const LoadedCliConfig& cfg, const SearchBackend& backend, std::string_view name, const Json& args) {
    if (!cfg.policy.external_api_enabled)
        return tool_err("API_DISABLED", "External CLI/MCP API is disabled (search.externalApiEnabled=false).");
    if (name == "get_index_status") {
        Json req = Json::object(); req["op"] = "status";
        Json resp; std::string err;
        if (!backend.exchange(req, resp, err)) return tool_err("SERVICE_UNAVAILABLE", err);
        Json out = Json::object();
        out["ok"] = resp.get_bool("ok", false);
        if (resp.contains("mftVolumes")) out["mftVolumes"] = resp.get_int("mftVolumes", 0);
        if (resp.contains("error")) out["error"] = resp.get_string("error");
        return tool_text_result(out.dump(2), out, !out.get_bool("ok", false));
    }
    if (name != "search_files" && name != "search_content")
        return tool_err("UNKNOWN_TOOL", "Unknown tool: " + std::string(name));

    const bool is_content = (name == "search_content");
    const std::string query = args.get_string("query");
    const std::size_t q_u16 = utf16_len(query);
    if (query.empty() || query.find('\0') != query.npos || q_u16 == 0u || q_u16 > 1024u)
        return tool_err("INVALID_QUERY", "query must be 1..1024 UTF-16 code units.");
    std::string root;
    if (const auto* rv = args.find("root")) {
        if (!rv->is_string() || rv->as_string().empty() || rv->as_string().find('\0') != std::string::npos)
            return tool_err("FORBIDDEN_PATH", "Requested root must be a nonempty path.");
        root = rv->as_string();
    }
    if (!cfg.policy.is_scope_allowed(root))
        return tool_err("FORBIDDEN_PATH", "Requested root violates security policy or allowed_roots.");
    const std::size_t max_lim = is_content ? kMaxContentLimit : kMaxFileLimit;
    const std::size_t def_lim = is_content ? kDefaultContentLimit : kDefaultFileLimit;
    for (auto key : {"limit", "max_snippet_chars"})
        if (const auto* n = args.find(key); n && (!n->is_int() || n->as_int() < 1))
            return tool_err("INVALID_ARGUMENT", "Expected a positive integer.");
    const auto raw_lim = args.get_int("limit", static_cast<std::int64_t>(def_lim));
    const std::size_t limit = static_cast<std::size_t>(std::clamp<std::int64_t>(raw_lim, 1, static_cast<std::int64_t>(max_lim)));
    const std::size_t snip_chars = static_cast<std::size_t>(std::clamp<std::int64_t>(
        args.get_int("max_snippet_chars", static_cast<std::int64_t>(kDefaultMaxSnippetChars)),
        static_cast<std::int64_t>(kMinSnippetChars), static_cast<std::int64_t>(kMaxSnippetChars)));

    Json req = Json::object();
    req["op"] = is_content ? "content" : "files";
    req["query"] = query;
    if (!root.empty()) req["root"] = root;
    req["limit"] = static_cast<std::int64_t>(limit);

    Json resp; std::string err;
    if (!cfg.policy.search(backend,req,resp,err)) return tool_err("SERVICE_ERROR", err);
    if (!resp.get_bool("ok", false)) return tool_err("SEARCH_FAILED", resp.get_string("error", "search_failed"));

    std::size_t redacted = 0;
    Json clean = cfg.policy.sanitize_results(resp.at_or_null("results"), limit, snip_chars, redacted);
    Json out = Json::object();
    out["ok"] = true;
    out["count"] = static_cast<std::int64_t>(clean.as_array().size());
    out["redactedCount"] = static_cast<std::int64_t>(redacted);
    out["results"] = std::move(clean);
    return tool_text_result(out.dump(2), out, false);
}

constexpr std::size_t kMaxHeaderBytes = 8192;
constexpr std::size_t kMaxHeaderLines = 32;
enum class ReadResult { Message, End, Invalid };

std::string_view trim_ows(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}
bool is_length(std::string_view name) {
    return std::ranges::equal(name, std::string_view("content-length"), [](unsigned char a, char b) {
        return std::tolower(a) == b;
    });
}

ReadResult read_next_msg(std::istream& in, std::string& body, FramingMode& mode) {
    auto* input = in.rdbuf();
    std::size_t header_bytes = 0, length = 0, lines = 0;
    bool in_headers = false;
    for (;;) {
        body.clear();
        bool header = in_headers;
        bool leading = true;
        for (;;) {
            const auto c = input->sbumpc();
            if (c == std::char_traits<char>::eof()) {
                if (header) return ReadResult::Invalid;
                if (leading) return ReadResult::End;
                break; // Last NDJSON record may omit its newline.
            }
            if (leading && c != ' ' && c != '\t') {
                leading = false;
                if (c!='{' && c!='[' && c!='\r' && c!='\n') { header = true; in_headers = true; }
            }
            if (header && header_bytes + body.size() >= kMaxHeaderBytes) return ReadResult::Invalid;
            if (c == '\n') break;
            if (c == '\r') {
                if (input->sbumpc() != '\n') return ReadResult::Invalid;
                if (header) {
                    ++header_bytes; // Count CR in addition to the line's LF.
                    if (header_bytes + body.size() >= kMaxHeaderBytes) return ReadResult::Invalid;
                }
                break;
            }
            if (body.size() == kMaxMcpMessageBytes) return ReadResult::Invalid;
            body.push_back(static_cast<char>(c));
        }
        const auto line = trim_ows(body);
        if (!header) {
            if (line.empty()) continue;
            mode = FramingMode::Ndjson;
            return ReadResult::Message;
        }
        header_bytes += body.size() + 1;
        if (body.empty()) {
            if (!length) return ReadResult::Invalid;
            break;
        }
        const auto colon = line.find(':');
        if (++lines > kMaxHeaderLines || colon == line.npos || colon == 0) return ReadResult::Invalid;
        const auto name = line.substr(0, colon);
        if (name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") != name.npos)
            return ReadResult::Invalid;
        if (!is_length(name)) continue;
        if (length) return ReadResult::Invalid;
        const auto value = trim_ows(line.substr(colon + 1));
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, length);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !length || length > kMaxMcpMessageBytes)
            return ReadResult::Invalid;
    }
    body.resize(length);
    if (!in.read(body.data(), static_cast<std::streamsize>(length))) return ReadResult::Invalid;
    mode = FramingMode::ContentLength;
    return ReadResult::Message;
}
void write_msg(std::ostream& out, const Json& msg, FramingMode mode) {
    const std::string body = msg.dump();
    if (mode == FramingMode::Ndjson) { out << body << '\n'; }
    else { out << "Content-Length: " << body.size() << "\r\n\r\n" << body; }
    out.flush();
}
} // namespace

std::optional<Json> handle_rpc_message(
    const Json& msg, const SearchBackend& backend, const std::function<LoadedCliConfig()>& config_loader) {
    const auto& request_id = msg.at_or_null("id");
    if (!msg.is_object() || msg.get_string("jsonrpc") != "2.0" ||
        !(request_id.is_null() || request_id.is_string() || request_id.is_int()))
        return rpc_error(nullptr, -32600, "Invalid Request");
    const auto* method_val = msg.find("method");
    const bool valid_method = method_val && method_val->is_string() && !method_val->as_string().empty();
    if (!msg.contains("id")) {
        return valid_method ? std::nullopt : std::optional<Json>(rpc_error(nullptr, -32600, "Invalid Request"));
    }
    const Json id = msg.at_or_null("id");
    if (!valid_method) return rpc_error(id, -32600, "Invalid Request");
    const std::string& method = method_val->as_string();
    // Static DEMAND_START responses: NEVER touch SearchService pipe.
    if (method == "initialize") return rpc_result(id, build_initialize_result(msg));
    if (method == "ping") return rpc_result(id, Json::object());
    if (method == "tools/list") return rpc_result(id, build_tools_list());
    if (method == "resources/list") return rpc_result(id, build_empty_list("resources"));
    if (method == "resources/templates/list") return rpc_result(id, build_empty_list("resourceTemplates"));
    if (method == "prompts/list") return rpc_result(id, build_empty_list("prompts"));
    if (method == "tools/call") {
        const auto& params = msg.at_or_null("params");
        const std::string tool_name = params.get_string("name");
        if (tool_name.empty() || (params.contains("arguments") && !params.at_or_null("arguments").is_object()))
            return rpc_error(id, -32602, "Invalid params");
        const Json args = params.contains("arguments") ? params.at_or_null("arguments") : Json::object();
        const LoadedCliConfig cfg = config_loader();
        return rpc_result(id, dispatch_tool_call(cfg, backend, tool_name, args));
    }
    return rpc_error(id, -32601, "Method not found: " + method);
}

bool run_mcp_loop(std::istream& in, std::ostream& out, const SearchBackend& backend,
                  const std::function<LoadedCliConfig()>& config_loader) {
    std::string raw; FramingMode mode = FramingMode::Ndjson;
    for (;;) {
        const auto read = read_next_msg(in, raw, mode);
        if (read != ReadResult::Message) return read == ReadResult::End;
        Json msg; std::string perr;
        std::optional<Json> resp;
        if (!parse_json(raw, msg, perr)) resp = rpc_error(nullptr, -32700, "Parse error: " + perr);
        else resp = handle_rpc_message(msg, backend, config_loader);
        if (resp) write_msg(out, *resp, mode);
    }
}

int run_mcp_stdio(const SearchBackend& backend) {
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1) return 2;
    std::ios::sync_with_stdio(false);
    return run_mcp_loop(std::cin, std::cout, backend, []() { return load_cli_config(); }) ? 0 : 2;
}
} // namespace coop::cli

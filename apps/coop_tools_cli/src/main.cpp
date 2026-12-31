// Purpose: coop-tools-cli.exe entry (search, content, status, mcp, todo, pack)
// Entry: wmain
// Layer: L5 cli
// Thread: Main thread (synchronous CLI / stdio MCP loop)
// Ownership: Scoped handles, zero system registration, explicit manual pack transfers
// License: GPL-3.0
#include "cli_json.h"
#include "mcp.h"
#include "pipe_client.h"
#include "policy.h"
#include <register.h>
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <charconv>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace coop::cli;

void print_help() {
    std::puts("coop-tools-cli 0.1.0 - Co-op Tools Local Read-Only Search/MCP, To Do & .ctpack CLI");
    std::puts("");
    std::puts("USAGE:");
    std::puts("  coop-tools-cli search <query> [--root DIR] [--ext EXTS] [--limit N] [--json]");
    std::puts("  coop-tools-cli content <query> [--root DIR] [--ext EXTS] [--limit N] [--json]");
    std::puts("  -e, --ext EXTS  Filter by extension (e.g. rs,md or .txt). Repeatable.");
    std::puts("  coop-tools-cli status [--json]");
    std::puts("  coop-tools-cli mcp");
    std::puts("  coop-tools-cli todo <subcommand> [OPTIONS]");
    std::puts("  coop-tools-cli pack <export|inspect|import|sync-status|push|pull> [OPTIONS]");
    std::puts("");
    std::puts("  pack export --out FILE.ctpack [--secrets-stdin | --prompt-passphrase]");
    std::puts("  pack inspect|import --in FILE [--secrets-stdin | --prompt-passphrase]");
    std::puts("    Pipe one UTF-8 JSON line with a nonempty passphrase field or use the hidden console prompt.");
    std::puts("    Never put secrets in arguments. Without either option export is plaintext.");
    std::puts("    Locked inspect reports the unverified envelope only. Encrypted import requires a passphrase.");
    std::puts("  pack push|pull --provider folder|webdav|s3 --name FILE.ctpack --secrets-stdin [--out FILE.ctpack (pull)]");
    std::puts("    folder: --folder DIR | HTTPS: --allow-network --endpoint URL [--prefix SUBDIR]");
    std::puts("    S3: --bucket NAME [--region REGION] [--virtual-host]. --offline blocks remote transfers.");
    std::puts("    One UTF-8 JSON line on stdin: passphrase plus username/password or accessKey/secretKey[/sessionToken].");
    std::puts("TODO SUBCOMMANDS:");
    std::puts("  groups | group create <name> | lists | list create <name> [--group G] [--color C]");
    std::puts("  group|list rename <ref> <name> | group|list delete <ref> [--delete-tasks (list only)]");
    std::puts("  list move <ref> --group <group|none> | step add <task> <title>");
    std::puts("  step done|reopen|rm <task> <index|step-id> | step rename <task> <index|step-id> <title>");
    std::puts("  update <id> [--title T] [--due D|none] [--remind R|none] [--important BOOL] [--my-day BOOL]");
    std::puts("  add/update: --repeat RULE --repeat-days DAYS --repeat-interval N --assignee A --attach FILE --tag-add T");
    std::puts("  tasks [--view V] [--status open|done|all] [--tag T] [--query Q] [--limit N]");
    std::puts("  add <title> [--list L] [--note N] [--due D] [--remind R] [--important] [--my-day] [--step S] [--tag-add T]");
    std::puts("  show <id> | done <id> [--note N|--append-note N] [--agent A] | reopen <id> | note <id> --set S|--append S");
    std::puts("  delete <id> | stats | export [--format markdown|json] [--view V]");
    std::puts("  Todo/pack flags: --data-dir DIR --config [SUBDIR/]config.json --json");
    std::puts("");
    std::puts("SECURITY:");
    std::puts("  Search & MCP are disabled by default (search.externalApiEnabled=false).");
    std::puts("  Sensitive paths (.ssh, .env, private keys, browser profiles) and launcher bookmarks are always blocked.");
}

bool append_extensions(std::string_view input, std::string& extensions) {
    const auto before = extensions.size();
    while (!input.empty()) {
        const auto first = input.find_first_not_of(",; \t");
        if (first == input.npos) break;
        input.remove_prefix(first);
        auto ext = input.substr(0, input.find_first_of(",; \t"));
        input.remove_prefix(ext.size());
        if (ext.starts_with('.')) ext.remove_prefix(1);
        if (ext.empty() || ext.starts_with('-') ||
            ext.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != ext.npos)
            return false;
        if (!extensions.empty()) extensions.push_back(';');
        extensions.append(ext);
    }
    return extensions.size() != before;
}

int run_search_cli(const std::vector<std::string>& args, bool is_content) {
    std::string query, root, extensions;
    std::size_t limit = is_content ? kDefaultContentLimit : kDefaultFileLimit;
    bool json_out = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == "--root" || a == "--scope" || a == "-s") {
            if (!root.empty() || ++i >= args.size() || args[i].empty() || args[i].starts_with("-")) return 2;
            root = args[i];
        } else if (a == "--ext" || a == "-e") {
            if (++i >= args.size() || !append_extensions(args[i], extensions)) {
                std::fputs("[ERROR] expected --ext rs,md or similar\n", stderr); return 2;
            }
        } else if (a == "--limit" || a == "-n") {
            if (++i >= args.size()) { std::fputs("[ERROR] missing --limit\n", stderr); return 2; }
            std::int64_t n = 0;
            const auto& v = args[i];
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
            if (ec != std::errc{} || ptr != v.data() + v.size() || n < 1) {
                std::fputs("[ERROR] invalid --limit\n", stderr); return 2;
            }
            limit = static_cast<std::size_t>(n);
        } else if (a == "--json") json_out = true;
        else if (a == "-h" || a == "--help") { print_help(); return 0; }
        else if (!a.empty() && a[0] == '-') { std::fprintf(stderr, "[ERROR] unknown option: %s\n", a.c_str()); return 2; }
        else { if (!query.empty()) query.push_back(' '); query.append(a); }
    }
    if (!query.empty() && !extensions.empty()) query.insert(0, "ext:" + extensions + " ");
    if (query.empty() || utf16_len(query) > 1024u) {
        std::fputs("[ERROR] query must be 1..1024 UTF-16 code units\n", stderr); return 2;
    }
    const LoadedCliConfig cfg = load_cli_config();
    if (!cfg.policy.external_api_enabled) {
        std::fputs("[ERROR] External CLI/MCP API is disabled (search.externalApiEnabled=false)\n", stderr);
        return 3;
    }
    if (!cfg.policy.is_scope_allowed(root)) {
        std::fputs("[ERROR] requested root violates security policy or allowed_roots\n", stderr); return 3;
    }
    const std::size_t max_lim = is_content ? kMaxContentLimit : kMaxFileLimit;
    limit = std::clamp<std::size_t>(limit, 1u, max_lim);
    Json req = Json::object();
    req["op"] = is_content ? "content" : "files";
    req["query"] = query;
    if (!root.empty()) req["root"] = root;
    req["limit"] = static_cast<std::int64_t>(limit);
    WinPipeSearchBackend backend;
    Json resp; std::string err;
    if (!cfg.policy.search(backend,req,resp,err)) {
        std::fprintf(stderr, "[ERROR] %s\n", err.c_str()); return 4;
    }
    if (!resp.get_bool("ok", false)) {
        std::fprintf(stderr, "[ERROR] %s\n", resp.get_string("error", "search_failed").c_str()); return 4;
    }
    std::size_t redacted = 0;
    Json clean = cfg.policy.sanitize_results(resp.at_or_null("results"), limit, kDefaultMaxSnippetChars, redacted);
    if (json_out) {
        Json out = Json::object();
        out["ok"] = true; out["count"] = static_cast<std::int64_t>(clean.as_array().size());
        out["redactedCount"] = static_cast<std::int64_t>(redacted); out["results"] = std::move(clean);
        std::cout << out.dump() << '\n';
    } else {
        for (const auto& item : clean.as_array()) std::cout << item.get_string("path") << '\n';
        if (redacted > 0) std::fprintf(stderr, "[INFO] redacted %zu restricted result(s)\n", redacted);
    }
    return 0;
}

int run_status_cli(const std::vector<std::string>& args) {
    bool json_out = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--json") json_out = true;
        else if (args[i] == "-h" || args[i] == "--help") { print_help(); return 0; }
        else { std::fprintf(stderr, "[ERROR] unknown option: %s\n", args[i].c_str()); return 2; }
    }
    const LoadedCliConfig cfg = load_cli_config();
    if (!cfg.policy.external_api_enabled) {
        std::fputs("[ERROR] External CLI/MCP API is disabled (search.externalApiEnabled=false)\n", stderr);
        return 3;
    }
    Json req = Json::object(); req["op"] = "status";
    WinPipeSearchBackend backend; Json resp; std::string err;
    if (!backend.exchange(req, resp, err)) { std::fprintf(stderr, "[ERROR] %s\n", err.c_str()); return 4; }
    if (json_out) std::cout << resp.dump() << '\n';
    else std::cout << "[OK] ok=" << (resp.get_bool("ok") ? "true" : "false")
                   << " mftVolumes=" << resp.get_int("mftVolumes", 0) << '\n';
    return resp.get_bool("ok") ? 0 : 4;
}
} // namespace

namespace {
int dispatch_json_cli(const Json& req, bool json_out) {
    std::string resp_raw;
    auto request = req.dump();
    const int rc = coop::todo_sync::DispatchLocalJson(request, resp_raw);
    if (req.contains("passphrase")) SecureZeroMemory(request.data(), request.size());
    if (json_out) { std::cout << resp_raw << '\n'; return rc; }
    Json resp; std::string perr;
    if (!parse_json(resp_raw, resp, perr)) { std::cout << resp_raw << '\n'; return rc; }
    if (!resp.get_bool("ok", resp.get_bool("success", rc == 0))) {
        std::fprintf(stderr, "[ERROR] %s: %s\n",
            resp.get_string("errorCode", "ERROR").c_str(),
            resp.get_string("error", resp.get_string("message", "failed")).c_str());
        return rc ? rc : 5;
    }
    if (resp.contains("markdown")) std::cout << resp.get_string("markdown");
    else std::cout << resp.dump(2) << '\n';
    return rc;
}

int run_todo_cli(const std::vector<std::string>& args) {
    bool json_out = false;
    std::string data_dir, config;
    std::vector<std::string> rest;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto eq = args[i].find('=');
        if (args[i] == "--json") json_out = true;
        else if (args[i].substr(0, eq) == "--data-dir" || args[i].substr(0, eq) == "--config") {
            auto& value = args[i].starts_with("--config") ? config : data_dir;
            if (!value.empty()) return 2;
            if (eq != std::string::npos) value = args[i].substr(eq + 1);
            else if (++i < args.size()) value = args[i];
            if (value.empty() || value.starts_with("--")) return 2;
        } else if (args[i].starts_with("--") && eq != std::string::npos) {
            rest.push_back(args[i].substr(0, eq)); rest.push_back(args[i].substr(eq + 1));
        } else rest.push_back(args[i]);
    }
    if (rest.empty() || rest[0] == "-h" || rest[0] == "--help") { print_help(); return 0; }
    Json req = Json::object();
    if (!data_dir.empty()) req["data_dir"] = data_dir;
    if (!config.empty()) req["config_file"] = config;
    if (rest[0] == "list-create") { rest[0] = "list"; rest.insert(rest.begin() + 1, "create"); }
    const std::string& sub = rest[0];
    const auto join = [&](std::size_t start) {
        std::string value;
        for (std::size_t i = start; i < rest.size(); ++i) {
            if (i != start) value += ' ';
            value += rest[i];
        }
        return value;
    };
    if (sub == "stats" || sub == "groups" || sub == "lists") {
        if (rest.size() != 1) { std::fputs("[ERROR] unexpected todo arguments\n", stderr); return 2; }
        req["op"] = "todo_" + sub;
    }
    else if (sub == "step" && rest.size() >= 4) {
        const auto action = rest[1] == "remove" || rest[1] == "delete" ? "rm" : rest[1];
        req["op"] = "todo_step_" + action; req["id"] = rest[2];
        if (action == "add") req["title"] = join(3);
        else {
            req["step"] = rest[3];
            if (action == "rename" && rest.size() >= 5) req["title"] = join(4);
            else if (rest.size() != 4 || (action != "done" && action != "reopen" && action != "rm")) return 2;
        }
    } else if (sub == "group" || (sub == "list" && rest.size() > 1 && !rest[1].starts_with("-"))) {
        if (rest.size() < 3) return 2;
        auto action = rest[1];
        if (action == "add") action = "create";
        if (action == "rm") action = "delete";
        req["op"] = "todo_" + sub + "_" + action;
        if (action == "create") {
            std::string name;
            for (std::size_t i = 2; i < rest.size(); ++i) {
                const auto& arg = rest[i];
                if (!arg.starts_with("-")) { if (!name.empty()) name += ' '; name += arg; }
                else if (sub == "list" && i + 1 < rest.size() &&
                         (arg == "--group" || arg == "-g" || arg == "--icon" || arg == "--color"))
                    req[arg == "-g" ? "group" : arg.substr(2)] = rest[++i];
                else return 2;
            }
            req["name"] = name;
        } else {
            req["id"] = rest[2];
            if (action == "rename" && rest.size() >= 4) req["name"] = join(3);
            else if (action == "move" && sub == "list" && rest.size() == 5 &&
                     (rest[3] == "--group" || rest[3] == "-g")) req["group"] = rest[4];
            else if (action == "delete") {
                if (rest.size() == 4 && sub == "list" && rest[3] == "--delete-tasks") req["delete_tasks"] = true;
                else if (rest.size() != 3) return 2;
            } else return 2;
        }
    } else if (sub == "tasks" || sub == "ls" || sub == "list") {
        req["op"] = "todo_tasks";
        for (std::size_t i = 1; i < rest.size(); ++i) {
            if ((rest[i] == "--view" || rest[i] == "--list") && i + 1 < rest.size()) req["view"] = rest[++i];
            else if (rest[i] == "--status" && i + 1 < rest.size()) req["status"] = rest[++i];
            else if (rest[i] == "--tag" && i + 1 < rest.size()) req["tag"] = rest[++i];
            else if ((rest[i] == "--query" || rest[i] == "-q") && i + 1 < rest.size()) req["query"] = rest[++i];
            else if ((rest[i] == "--limit" || rest[i] == "-n") && i + 1 < rest.size()) {
                std::int64_t n = 0;
                const auto& v = rest[++i];
                const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
                if (ec != std::errc{} || ptr != v.data() + v.size() || n < 1) {
                    std::fputs("[ERROR] invalid --limit\n", stderr); return 2;
                }
                req["limit"] = n;
            } else { std::fputs("[ERROR] unsupported todo tasks option\n", stderr); return 2; }
        }
    } else if ((sub == "add" || sub == "update") && rest.size() >= 2) {
        const bool adding = sub == "add";
        req["op"] = "todo_" + sub;
        if (!adding) {
            if (rest.size() < 4) return 2;
            req["id"] = rest[1];
        }
        std::string title;
        for (std::size_t i = adding ? 1 : 2; i < rest.size(); ++i) {
            const auto& flag = rest[i];
            if (adding && !flag.starts_with("-")) { if (!title.empty()) title += ' '; title += flag; continue; }
            if (adding && (flag == "--important" || flag == "--my-day")) {
                req[flag == "--important" ? "important" : "my_day"] = true; continue;
            }
            if (++i >= rest.size()) return 2;
            const auto& value = rest[i];
            if (flag == "--list" || flag == "--due" || flag == "--remind" || flag == "--assignee" ||
                (adding && flag == "--note") || (!adding && flag == "--title")) req[flag.substr(2)] = value;
            else if (flag == "--repeat" || flag == "--recur") req["repeat"] = value;
            else if (flag == "--repeat-days") req["repeat_days"] = value;
            else if (flag == "--repeat-interval") {
                int n{};
                const auto r = std::from_chars(value.data(), value.data() + value.size(), n);
                if (r.ec != std::errc{} || r.ptr != value.data() + value.size() || n < 1) return 2;
                req["repeat_interval"] = n;
            } else if (flag == "--important" || flag == "--my-day") {
                if (value != "true" && value != "false" && value != "1" && value != "0") return 2;
                req[flag == "--important" ? "important" : "my_day"] = value == "true" || value == "1";
            } else {
                std::string key;
                if (adding && flag == "--step") key = "steps";
                else if (flag == "--tag-add") key = "tags";
                else if (!adding && flag == "--tag-rm") key = "tags_rm";
                else if (flag == "--attach") key = "attach";
                else return 2;
                if (!req.contains(key)) req[key] = Json::array();
                req[key].as_array().emplace_back(value);
            }
        }
        if (adding) req["title"] = title;
    } else if ((sub == "show" || sub == "delete" || sub == "done" || sub == "reopen" || sub == "note") && rest.size() >= 2) {
        req["op"] = "todo_" + sub; req["id"] = rest[1];
        for (std::size_t i = 2; i < rest.size(); ++i) {
            if (sub == "done" && rest[i] == "--note" && i + 1 < rest.size()) req["note"] = rest[++i];
            else if ((sub == "done" || sub == "reopen") && rest[i] == "--append-note" && i + 1 < rest.size()) req["append_note"] = rest[++i];
            else if ((sub == "done" || sub == "reopen" || sub == "note") && rest[i] == "--agent" && i + 1 < rest.size()) req["agent"] = rest[++i];
            else if (sub == "note" && rest[i] == "--set" && i + 1 < rest.size() && !req.contains("text")) { req["text"] = rest[++i]; req["append"] = false; }
            else if (sub == "note" && rest[i] == "--append" && i + 1 < rest.size() && !req.contains("text")) { req["text"] = rest[++i]; req["append"] = true; }
            else { std::fputs("[ERROR] unsupported todo option\n", stderr); return 2; }
        }
        if (sub == "note" && !req.contains("text")) { std::fputs("[ERROR] todo note requires --set or --append\n", stderr); return 2; }
    } else if (sub == "export") {
        req["op"] = "todo_export";
        for (std::size_t i = 1; i < rest.size(); ++i) {
            if (rest[i] == "--format" && i + 1 < rest.size()) req["format"] = rest[++i];
            else if (rest[i] == "--view" && i + 1 < rest.size()) req["view"] = rest[++i];
            else { std::fputs("[ERROR] unsupported todo export option\n", stderr); return 2; }
        }
    } else { std::fputs("[ERROR] unsupported todo arguments\n", stderr); return 2; }
    return dispatch_json_cli(req, json_out);
}

bool env_var_present(const wchar_t* name) noexcept {
    SetLastError(ERROR_SUCCESS);
    return GetEnvironmentVariableW(name, nullptr, 0) > 0 || GetLastError() != ERROR_ENVVAR_NOT_FOUND;
}

bool read_pack_secret(Json& req, bool prompt) {
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (!prompt) {
        const auto type = GetFileType(input);
        if (type != FILE_TYPE_PIPE && type != FILE_TYPE_DISK) return false;
        char line[16386]{};
        Json auth;
        struct AuthWipe { Json& doc; ~AuthWipe() { doc.wipe_strings(); } } authWipe{auth};
        std::string error;
        const bool read = static_cast<bool>(std::cin.getline(line, sizeof(line)));
        const std::streamsize gc = std::cin.gcount();
        const std::size_t length = (read && gc > 0)
            ? static_cast<std::size_t>(gc - (std::cin.eof() ? 0 : 1))
            : 0u;
        const std::string_view raw_line(line, length);
        const bool valid = read && length > 0 && length <= 16384 &&
            raw_line.find('\0') == std::string_view::npos &&
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line, static_cast<int>(length), nullptr, 0) > 0 &&
            parse_json(raw_line, auth, error) && auth.is_object();
        SecureZeroMemory(line, sizeof(line));
        if (!valid || auth.at_or_null("passphrase").as_string().empty()) return false;
        req["passphrase"] = std::move(auth["passphrase"]);
        return true;
    }

    DWORD mode{};
    if (!GetConsoleMode(input, &mode) ||
        !SetConsoleMode(input, (mode | ENABLE_LINE_INPUT) & ~(ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT)))
        return false;
    wchar_t line[4096]{};
    DWORD count{};
    std::fputs("Passphrase (hidden): ", stderr);
    const BOOL read = ReadConsoleW(input, line, static_cast<DWORD>(std::size(line)), &count, nullptr);
    const BOOL restored = SetConsoleMode(input, mode);
    std::fputc('\n', stderr);
    std::wstring_view value(line, count);
    const bool complete = value.ends_with(L'\n') || value.ends_with(L'\r');
    if (value.ends_with(L'\n')) value.remove_suffix(1);
    if (value.ends_with(L'\r')) value.remove_suffix(1);
    const bool valid = read && restored && complete && !value.empty() &&
        std::ranges::none_of(value, [](wchar_t ch) { return ch < L' '; });
    std::string pass;
    if (valid) pass = wide_to_utf8(value);
    SecureZeroMemory(line, sizeof(line));
    if (pass.empty()) return false;
    req["passphrase"] = std::move(pass);
    return true;
}

int run_pack_cli(const std::vector<std::string>& args) {
    if (args.size() < 2) { print_help(); return 2; }
    bool json_out = false;
    Json req = Json::object();
    struct ReqWipe { Json& doc; ~ReqWipe() { doc.wipe_strings(); } } reqWipe{req};
    Json scope = Json::object();
    const std::string& sub = args[1];
    if (sub == "-h" || sub == "--help") { print_help(); return 0; }
    if (sub == "push" || sub == "pull") {
        req["op"] = "pack_" + sub;
        bool stdin_requested = false;
        for (std::size_t i = 2; i < args.size(); ++i) {
            const auto& flag = args[i];
            if (flag == "--json") continue;
            if (flag == "--secrets-stdin") stdin_requested = true;
            else if (flag == "--allow-network") req["allow_network"] = true;
            else if (flag == "--offline") req["offline"] = true;
            else if (flag == "--virtual-host") req["virtual_host"] = true;
            else if (flag == "--no-todo") scope["includeTodo"] = false;
            else if (flag == "--no-settings") scope["includeSettings"] = false;
            else if (flag == "--no-scripts") scope["includeGestureScripts"] = false;
            else if (flag == "--name" || flag == "--provider" || flag == "--endpoint" || flag == "--prefix" ||
                     flag == "--bucket" || flag == "--region" || flag == "--folder" || flag == "--data-dir" ||
                     flag == "--config" || (sub == "pull" && flag == "--out")) {
                if (++i >= args.size() || args[i].empty() || args[i].starts_with("--")) return 2;
                const auto key = flag == "--data-dir" ? "data_dir" : flag == "--config" ? "config_file" : flag.substr(2);
                if (req.contains(key)) return 2;
                req[key] = args[i];
            } else { std::fputs("[ERROR] invalid sync option\n", stderr); return 2; }
        }
        req["scope"] = std::move(scope);
        std::string response;
        const bool blocked = req.get_string("provider") != "folder" &&
            (!req.get_bool("allow_network") || req.get_bool("offline") ||
             env_var_present(L"COOP_OFFLINE") || env_var_present(L"COOP_PURE_OFFLINE"));
        if (blocked) {
            std::cout << R"({"ok":false,"errorCode":"offline"})" << '\n'; return 5;
        }
        const auto stdin_type = GetFileType(GetStdHandle(STD_INPUT_HANDLE));
        if (!stdin_requested || (stdin_type != FILE_TYPE_PIPE && stdin_type != FILE_TYPE_DISK)) {
            std::fputs("[ERROR] pipe credentials using --secrets-stdin\n", stderr); return 2;
        }
        char line[16386]{};
        const bool read_ok = static_cast<bool>(std::cin.getline(line, sizeof(line)));
        const std::streamsize gc = std::cin.gcount();
        const auto len = (read_ok && gc > 0)
            ? static_cast<std::size_t>(gc - (std::cin.eof() ? 0 : 1))
            : 0u;
        const std::string_view creds(line, len);
        const bool valid_line = read_ok && len > 0 && len <= 16384 &&
            creds.find('\0') == std::string_view::npos &&
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line, static_cast<int>(len), nullptr, 0) > 0;
        const int rc = valid_line ? coop::todo_sync::ManualPackSync(req.dump(), creds, response) : 2;
        SecureZeroMemory(line, sizeof(line));
        if (!response.empty()) std::cout << response << '\n';
        return rc;
    }
    bool read_secret = false, prompt = false;
    if (sub == "export") req["op"] = "pack_export";
    else if (sub == "inspect") req["op"] = "pack_inspect";
    else if (sub == "import") req["op"] = "pack_import";
    else if (sub == "sync-status") req["op"] = "pack_sync_status";
    else { std::fputs("[ERROR] unknown pack subcommand\n", stderr); return 2; }
    for (std::size_t i = 2; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == "--json") json_out = true;
        else if (a == "--secrets-stdin" || a == "--prompt-passphrase") {
            if (sub == "sync-status" || read_secret) return 2;
            read_secret = true;
            prompt = a == "--prompt-passphrase";
        } else if (a == "--out" || a == "--in" || a == "--folder" || a == "--data-dir" || a == "--config" ||
                   a == "--last-synced-id" || a == "--last-synced-hash" || a == "--last-synced-at") {
            if (++i >= args.size() || args[i].empty() || args[i].starts_with("--")) return 2;
            auto key = a.substr(2);
            if (a == "--data-dir") key = "data_dir";
            else if (a == "--config") key = "config_file";
            else if (a == "--last-synced-id") key = "last_synced_snapshot_id";
            else if (a == "--last-synced-hash") key = "last_synced_config_sha256";
            else if (a == "--last-synced-at") key = "last_synced_at_iso";
            if (req.contains(key)) return 2;
            req[key] = args[i];
        } else if (a == "--include-api-secrets") scope["includeApiSecrets"] = true;
        else if (a == "--no-todo") scope["includeTodo"] = false;
        else if (a == "--no-settings") scope["includeSettings"] = false;
        else if (a == "--no-scripts") scope["includeGestureScripts"] = false;
        else if (a != "--offline") { std::fputs("[ERROR] invalid pack option\n", stderr); return 2; }
    }
    if (sub == "export" && scope.get_bool("includeApiSecrets") && !read_secret) {
        std::fputs("[ERROR] API secrets require encrypted export\n", stderr);
        return 2;
    }
    if (read_secret && !read_pack_secret(req, prompt)) {
        std::fputs("[ERROR] expected a hidden console passphrase or redirected --secrets-stdin JSON\n", stderr);
        return 2;
    }
    req["scope"] = std::move(scope);
    return dispatch_json_cli(req, json_out);
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    (void)SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(wide_to_utf8(argv[i]));
    if (args.empty() || args[0] == "-h" || args[0] == "--help" || args[0] == "help") { print_help(); return 0; }
    if (args[0] == "-V" || args[0] == "--version" || args[0] == "version") {
        std::cout << "coop-tools-cli " << kCliVersion << '\n'; return 0;
    }
    if (args[0] == "mcp") {
        if (args.size() != 1) return 2;
        WinPipeSearchBackend backend;
        return run_mcp_stdio(backend);
    }
    if (args[0] == "search") return run_search_cli(args, false);
    if (args[0] == "content") return run_search_cli(args, true);
    if (args[0] == "status") return run_status_cli(args);
    if (args[0] == "todo") return run_todo_cli(args);
    if (args[0] == "pack") return run_pack_cli(args);
    std::fprintf(stderr, "[ERROR] unknown subcommand: %s\n", args[0].c_str());
    return 2;
}

// Purpose: CommandBus module adapter for ToolId::TodoSync (28)
// Entry: coop::todo_sync::Register
// Layer: L4 todo_sync
// Thread: UI thread (synchronous CommandBus dispatch, offline only)
// Ownership: CommandBus owns TodoSyncModule; zero timers/sockets/background threads
// License: GPL-3.0
#include "../register.h"
#include "json.h"
#include "pack_service.h"
#include "paths.h"
#include "shortcuts.h"
#include "todo_store.h"
#include <coop/foundation.h>
#include <coop/platform_win.h>
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <string>

namespace coop::todo_sync {
namespace {
bool is_valid_reply_id(std::string_view s) noexcept {
    if (s.empty() || s.size() > 48u) return false;
    for (unsigned char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!ok) return false;
    }
    return true;
}
struct ScopedJsonWipe {
    json::Json& doc;
    ~ScopedJsonWipe() { doc.wipe_strings(); }
};
struct ScopedStringWipe {
    std::string& text;
    ~ScopedStringWipe() {
        if (!text.empty()) SecureZeroMemory(text.data(), text.size());
        text.clear();
    }
};

void write_reply_frame(std::string_view reply_id, const json::Json& doc) {
    if (!is_valid_reply_id(reply_id)) return;
    const std::string body = doc.dump();
    if (body.empty() || body.size() > 1048576u) return;
    auto pipe = platform_win::open_user_pipe(L"Todo.Reply." + paths::utf8_to_wide(reply_id), true);
    if (!pipe) return;
    coop::foundation::UniqueHandle ev(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!ev) return;
    const std::uint32_t len = static_cast<std::uint32_t>(body.size());
    std::string frame(4u + body.size(), '\0');
    std::memcpy(frame.data(), &len, 4u);
    std::memcpy(frame.data() + 4u, body.data(), body.size());
    HANDLE h = pipe.value().get();
    constexpr ULONGLONG kReplyWriteTimeoutMs = 500u;
    const ULONGLONG deadline = GetTickCount64() + kReplyWriteTimeoutMs;
    std::size_t off = 0u;
    while (off < frame.size()) {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) return;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(frame.size() - off, 65536u));
        (void)ResetEvent(ev.get());
        OVERLAPPED ov{};
        ov.hEvent = ev.get();
        DWORD wr = 0u;
        const BOOL ok = WriteFile(h, frame.data() + off, chunk, &wr, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) return;
            const ULONGLONG waitNow = GetTickCount64();
            const DWORD waitMs = waitNow < deadline ? static_cast<DWORD>(deadline - waitNow) : 0u;
            if (WaitForSingleObject(ev.get(), waitMs) != WAIT_OBJECT_0 ||
                !GetOverlappedResult(h, &ov, &wr, FALSE)) {
                (void)CancelIoEx(h, &ov);
                DWORD cancelled = 0u;
                (void)GetOverlappedResult(h, &ov, &cancelled, TRUE);
                return;
            }
        }
        if (wr == 0u) return;
        off += wr;
    }
}

// Keep the IPC surface independent of future local CLI actions.
bool is_ipc_todo_action(std::string_view op) {
    return op == "todo_list" || op == "todo_add" || op == "todo_done" ||
           op == "todo_reopen" || op == "todo_delete";
}
constexpr int kStoreOpenFailed = -1;
int dispatch_todo_action(const json::Json& req, const paths::StoragePaths& sp, json::Json& resp);

class TodoSyncModule final : public IToolModule {
public:
    Status OnRegister(CommandBus&) noexcept override { return Status::Ok; }
    void OnDismiss() noexcept override {}
    void OnTrimMemory(TrimLevel) noexcept override {}
    void OnPowerStateChange(PowerState) noexcept override {}

    Status OnSummon(const Summon& cmd) noexcept override try {
        const std::string_view payload = cmd.payload;
        if (payload.empty() || payload == "status" || payload == "show") {
            const auto sp = paths::resolve_storage_paths();
            TodoStore store(sp.todo_dir);
            TodoError err;
            if (!store.open(err)) return Status::Failed;
            return Status::Ok;
        }
        if (payload.size() > 1048576u) return Status::InvalidArgument;
        if (payload.front() != '{') return Status::Unsupported;
        json::Json req; std::string perr;
        ScopedJsonWipe wipe_req{req};
        if (!json::parse_json(payload, req, perr) || !req.is_object()) return Status::InvalidArgument;
        const std::string op = req.get_string("op");
        const std::string reply_id = req.get_string("reply");
        const auto sp = paths::resolve_storage_paths(
            req.get_string("data_dir"), req.get_string("todo_dir"), req.get_string("config_file"));

        if (!paths::safe_storage(sp)) return Status::InvalidArgument;
        if (shortcuts::supports(op)) {
            auto reply = json::Json::object();
            const int rc = shortcuts::dispatch(req, sp, reply);
            write_reply_frame(reply_id, reply);
            return rc == 0 ? Status::Ok : rc == 2 ? Status::InvalidArgument : Status::Failed;
        }
        if (op == "status" || op == "stats") {
            TodoStore store(sp.todo_dir); TodoError err;
            if (!store.open(err)) return Status::Failed;
            json::Json resp = TodoStore::stats_to_json(store.compute_stats());
            resp["ok"] = true;
            resp["portable"] = sp.portable;
            write_reply_frame(reply_id, resp);
            return Status::Ok;
        }
        if (is_ipc_todo_action(op)) {
            if (op == "todo_list") req["op"] = "todo_tasks";
            json::Json reply = json::Json::object();
            const int code = dispatch_todo_action(req, sp, reply);
            reply["success"] = code == 0;
            reply["portable"] = sp.portable;
            write_reply_frame(reply_id, reply);
            if (code == 0) return Status::Ok;
            return code == kStoreOpenFailed ? Status::Failed : Status::InvalidArgument;
        }
        if (op == "pack_inspect") {
            const std::string file = req.get_string("file");
            if (file.empty()) return Status::InvalidArgument;
            pack::BackupPackageSummary sum; std::string e;
            if (!pack::inspect_local_package_file(paths::utf8_to_wide(file), req.at_or_null("passphrase").as_string(), sum, e))
                return Status::Failed;
            json::Json resp = json::Json::object(); resp["ok"] = true; resp["summary"] = pack::summary_to_json(sum);
            write_reply_frame(reply_id, resp);
            return Status::Ok;
        }
        if (op == "pack_sync_status") {
            const std::string folder = req.get_string("folder");
            if (folder.empty()) return Status::InvalidArgument;
            json::Json cfg = json::Json::object();
            ScopedJsonWipe wipe_cfg{cfg};
            std::string raw, rerr;
            ScopedStringWipe wipe_raw{raw};
            if (paths::read_file_bounded_utf8(sp.config_file, 8u * 1024u * 1024u, raw, rerr))
                (void)json::parse_json(raw, cfg, rerr);
            const auto res = pack::check_local_folder_sync_status(
                paths::utf8_to_wide(folder), cfg, req.get_string("last_synced_snapshot_id"),
                req.get_string("last_synced_config_sha256"), req.get_string("last_synced_at_iso"),
                pack::BackupScope{}, sp.data_dir);
            json::Json resp = pack::result_to_json(res); resp["ok"] = res.success;
            write_reply_frame(reply_id, resp);
            return res.success ? Status::Ok : Status::InvalidArgument;
        }
        return Status::Unsupported;
    } catch (...) { return Status::Failed; }
};
} // namespace

Status Register(CommandBus& bus) noexcept {
    try {
        return bus.Register(ToolId::TodoSync, std::make_unique<TodoSyncModule>());
    } catch (...) {
        return Status::Failed;
    }
}

namespace {
json::Json task_result(const TodoTask& t) {
    auto task = TodoStore::task_to_json(t);
    task["steps_total"] = static_cast<std::int64_t>(t.steps.size());
    task["steps_done"] = static_cast<std::int64_t>(std::count_if(t.steps.begin(), t.steps.end(),
        [](const TodoStep& step) { return step.completed; }));
    return task;
}

int dispatch_todo_action(const json::Json& req, const paths::StoragePaths& sp, json::Json& resp) {
    const std::string op = req.get_string("op");
    TodoStore store(sp.todo_dir); TodoError err;
    if (!store.open(err)) {
        resp["ok"] = false; resp["errorCode"] = err.code_str(); resp["error"] = err.message;
        return kStoreOpenFailed;
    }
    const auto fail = [&]() {
        resp["ok"] = false; resp["errorCode"] = err.code_str(); resp["error"] = err.message; return 5;
    };
    const auto invalid = [&](const char* key) {
        err = {TodoErrorCode::InvalidInput, std::string("invalid field: ") + key};
        return fail();
    };
    for (const char* key : {"title", "note", "append_note", "agent", "remind", "due", "assignee",
                            "repeat", "repeat_days", "tag", "list", "view", "query", "status"}) {
        if (req.contains(key) && !req.at_or_null(key).is_string()) return invalid(key);
    }
    for (const char* key : {"important", "my_day", "delete_tasks", "append"}) {
        if (req.contains(key) && !req.at_or_null(key).is_bool()) return invalid(key);
    }
    for (const char* key : {"repeat_interval", "limit"}) {
        if (req.contains(key) && !req.at_or_null(key).is_int()) return invalid(key);
    }
    for (const char* key : {"steps", "tags", "tags_rm", "attach"}) {
        const auto* values = req.find(key);
        if (values && (!values->is_array() || !std::ranges::all_of(values->as_array(), &json::Json::is_string)))
            return invalid(key);
    }
    if (op == "todo_done" && req.contains("note") && req.contains("append_note")) return invalid("append_note");
    const auto id = req.get_string("id");
    if (op == "todo_group_rename") {
        TodoListGroup group;
        if (!store.rename_group(id, req.get_string("name"), group, err)) return fail();
        resp["ok"] = true; resp["group"] = TodoStore::group_to_json(group); return 0;
    }
    if (op == "todo_list_rename" || op == "todo_list_move") {
        TodoList list;
        if (op == "todo_list_move") {
            const auto group = req.get_string("group");
            if (group.empty()) { err = {TodoErrorCode::InvalidInput, "group required"}; return fail(); }
            if (!store.move_list(id, group == "none" ? std::string_view{} : std::string_view(group), list, err)) return fail();
        } else if (!store.rename_list(id, req.get_string("name"), list, err)) return fail();
        resp["ok"] = true; resp["list"] = TodoStore::list_to_json(list); return 0;
    }
    if (op == "todo_list_delete" || op == "todo_group_delete") {
        if (op == "todo_list_delete" ? !store.delete_list(id, req.get_bool("delete_tasks"), err)
                                     : !store.delete_group(id, err)) return fail();
        resp["ok"] = true; return 0;
    }
    if (op.starts_with("todo_step_")) {
        TodoTask task; TodoStep step; bool already = false;
        const auto ref = req.get_string("step"), title = req.get_string("title");
        if (op == "todo_step_add") {
            if (!store.add_step(id, title, task, step, err)) return fail();
        } else if (op == "todo_step_done" || op == "todo_step_reopen") {
            const bool done = op == "todo_step_done";
            if (!store.set_step_done(id, ref, done, task, err, &step, &already)) return fail();
            resp[done ? "already_completed" : "already_open"] = already;
        } else if (op == "todo_step_rename") {
            if (!store.rename_step(id, ref, title, task, err, &step)) return fail();
        } else if (op == "todo_step_rm") {
            if (!store.remove_step(id, ref, task, err, &step)) return fail();
        } else { err = {TodoErrorCode::InvalidInput, "unknown step action"}; return fail(); }
        auto& item = resp[op == "todo_step_rm" ? "removed_step" : "step"];
        item["id"] = step.id; item["title"] = step.title; item["completed"] = step.completed;
        resp["ok"] = true; resp["task"] = task_result(task); return 0;
    }
    if (op == "todo_stats") { resp["ok"] = true; resp["stats"] = TodoStore::stats_to_json(store.compute_stats()); return 0; }
    if (op == "todo_groups") {
        json::Json arr = json::Json::array();
        for (const auto& g : store.database().groups) {
            auto group = TodoStore::group_to_json(g);
            const auto& lists = store.database().lists;
            group["list_count"] = static_cast<std::int64_t>(std::count_if(lists.begin(), lists.end(),
                [&](const auto& l) { return l.group_id == g.id; }));
            arr.as_array().push_back(std::move(group));
        }
        resp["ok"] = true; resp["groups"] = std::move(arr); return 0;
    }
    if (op == "todo_group_create") {
        TodoListGroup g;
        if (!store.create_group(req.get_string("name"), g, err)) { resp["ok"] = false; resp["errorCode"] = err.code_str(); resp["error"] = err.message; return 5; }
        resp["ok"] = true; resp["group"] = TodoStore::group_to_json(g); return 0;
    }
    if (op == "todo_lists") {
        json::Json arr = json::Json::array();
        for (const auto& l : store.database().lists) arr.as_array().push_back(TodoStore::list_to_json(l));
        resp["ok"] = true; resp["lists"] = std::move(arr); return 0;
    }
    if (op == "todo_list_create") {
        TodoList l;
        const auto grp = req.contains("group") ? std::optional<std::string_view>(req.at_or_null("group").as_string()) : std::nullopt;
        const auto col = req.contains("color") ? std::optional<std::string_view>(req.at_or_null("color").as_string()) : std::nullopt;
        if (!store.create_list(req.get_string("name"), grp, col, req.at_or_null("icon").as_string(), l, err)) { resp["ok"] = false; resp["errorCode"] = err.code_str(); resp["error"] = err.message; return 5; }
        resp["ok"] = true; resp["list"] = TodoStore::list_to_json(l); return 0;
    }
    if (op == "todo_tasks") {
        TaskQueryFilter f{}; f.view = req.get_string("view", "all");
        f.limit = static_cast<std::size_t>(std::max<std::int64_t>(1, req.get_int("limit", 100)));
        std::string view_l = trim_utf8(f.view);
        std::transform(view_l.begin(), view_l.end(), view_l.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::string st = trim_utf8(req.get_string("status", view_l == "completed" ? "done" : "open"));
        std::transform(st.begin(), st.end(), st.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (st == "open") f.status = TaskStatusFilter::Open;
        else if (st == "done") f.status = TaskStatusFilter::Done;
        else if (st == "all") f.status = TaskStatusFilter::All;
        else return invalid("status");
        if (req.contains("query")) f.query = req.get_string("query");
        if (req.contains("tag")) f.tag = req.get_string("tag");
        std::string vn; std::size_t total = 0; bool trunc = false;
        const auto tasks = store.query_tasks(f, vn, total, trunc);
        json::Json arr = json::Json::array();
        for (const auto& t : tasks) arr.as_array().push_back(task_result(t));
        resp["ok"] = true; resp["view"] = vn; resp["total"] = static_cast<std::int64_t>(total);
        resp["truncated"] = trunc; resp["tasks"] = std::move(arr); return 0;
    }
    if (op == "todo_update" || op == "todo_add") {
        UpdateTaskPatch patch;
        if (req.contains("title")) patch.title = req.get_string("title");
        if (req.contains("list")) patch.list = req.get_string("list");
        const auto nullable = [&](const char* key, auto& field) {
            if (!req.contains(key)) return;
            const auto val = req.get_string(key);
            field.emplace();
            if (!val.empty() && val != "none" && val != "clear") *field = val;
        };
        nullable("due", patch.due); nullable("remind", patch.remind); nullable("assignee", patch.assignee);
        if (req.contains("important")) patch.important = req.get_bool("important");
        if (req.contains("my_day")) patch.my_day = req.get_bool("my_day");
        if (req.contains("repeat")) {
            RecurrenceRule rule{};
            if (!parse_recurrence_strict(req.get_string("repeat"), rule, err)) return fail();
            patch.recurrence = rule;
        }
        if (req.contains("repeat_interval")) {
            const auto n = req.get_int("repeat_interval");
            if (n < 1 || n > 3650) { err = {TodoErrorCode::InvalidInput, "invalid repeat interval"}; return fail(); }
            patch.recurrence_interval = static_cast<unsigned>(n);
        }
        if (req.contains("repeat_days")) {
            auto& days = patch.recurrence_weekdays.emplace();
            if (!parse_repeat_days(req.get_string("repeat_days"), days, err)) return fail();
        }
        const auto collect = [&](const char* key, auto& dst) {
            if (const auto* values = req.find(key))
                for (const auto& value : values->as_array()) dst.push_back(value.as_string());
        };
        collect("tags", patch.tags_add); collect("tags_rm", patch.tags_rm); collect("attach", patch.attach_paths);
        if (op == "todo_update") {
            TodoTask t;
            if (!store.update_task(id, patch, t, err)) return fail();
            resp["ok"] = true; resp["task"] = task_result(t); return 0;
        }
        AddTaskRequest add{};
        add.recurrence = patch.recurrence; add.recurrence_interval = patch.recurrence_interval;
        if (patch.recurrence_weekdays) add.recurrence_weekdays = *patch.recurrence_weekdays;
        if (patch.assignee) add.assignee = *patch.assignee;
        add.attach_paths = std::move(patch.attach_paths);
        add.title = req.get_string("title");
        if (req.contains("list")) add.list = req.get_string("list");
        if (req.contains("note")) add.note = req.get_string("note");
        if (req.contains("due")) add.due_expr = req.get_string("due");
        if (req.contains("remind")) add.remind_expr = req.get_string("remind");
        add.important = req.get_bool("important", false); add.my_day = req.get_bool("my_day", false);
        collect("steps", add.steps);
        add.extra_tags = std::move(patch.tags_add);
        TodoTask t;
        if (!store.add_task(add, t, err)) { resp["ok"] = false; resp["errorCode"] = err.code_str(); resp["error"] = err.message; return 5; }
        resp["ok"] = true; resp["task"] = task_result(t); return 0;
    }
    if (op == "todo_show") {
        TodoTask t;
        if (!store.get_task(req.get_string("id"), t, err)) { resp["ok"] = false; resp["errorCode"] = err.code_str(); resp["error"] = err.message; return 5; }
        resp["ok"] = true; resp["task"] = task_result(t); return 0;
    }
    if (op == "todo_done") {
        DoneTaskResult dr;
        const auto note = req.contains("note") ? std::optional<std::string_view>(req.at_or_null("note").as_string()) : std::nullopt;
        const auto app = req.contains("append_note") ? std::optional<std::string_view>(req.at_or_null("append_note").as_string()) : std::nullopt;
        const auto ag = req.contains("agent") ? std::optional<std::string_view>(req.at_or_null("agent").as_string()) : std::nullopt;
        if (!store.done_task(req.get_string("id"), note, app, ag, dr, err)) { resp["ok"] = false; resp["errorCode"] = err.code_str(); resp["error"] = err.message; return 5; }
        resp["ok"] = true; resp["task"] = task_result(dr.task);
        resp["already_completed"] = dr.already_completed;
        if (dr.next_task) resp["next_task"] = task_result(*dr.next_task);
        return 0;
    }
    if (op == "todo_reopen") {
        TodoTask t; bool already = false;
        const auto app = req.contains("append_note") ? std::optional<std::string_view>(req.at_or_null("append_note").as_string()) : std::nullopt;
        const auto ag = req.contains("agent") ? std::optional<std::string_view>(req.at_or_null("agent").as_string()) : std::nullopt;
        if (!store.reopen_task(req.get_string("id"), app, ag, t, already, err)) { resp["ok"] = false; resp["errorCode"] = err.code_str(); resp["error"] = err.message; return 5; }
        resp["ok"] = true; resp["task"] = task_result(t); resp["already_open"] = already; return 0;
    }
    if (op == "todo_note") {
        TodoTask t;
        const auto ag = req.contains("agent") ? std::optional<std::string_view>(req.at_or_null("agent").as_string()) : std::nullopt;
        if (!store.mutate_note(req.get_string("id"), req.get_string("text"), req.get_bool("append", false), ag, t, err)) {
            resp["ok"] = false; resp["errorCode"] = err.code_str(); resp["error"] = err.message; return 5;
        }
        resp["ok"] = true; resp["task"] = task_result(t); return 0;
    }
    if (op == "todo_delete") {
        TodoTask rm;
        if (!store.delete_task(req.get_string("id"), rm, err)) { resp["ok"] = false; resp["errorCode"] = err.code_str(); resp["error"] = err.message; return 5; }
        resp["ok"] = true; resp["deleted_id"] = rm.id; return 0;
    }
    if (op == "todo_export") {
        const std::string fmt = req.get_string("format", "markdown");
        resp["ok"] = true; resp["format"] = fmt;
        if (fmt == "json") resp["database"] = store.database().to_json();
        else resp["markdown"] = store.export_markdown(req.contains("view") ? std::optional<std::string_view>(req.at_or_null("view").as_string()) : std::nullopt);
        return 0;
    }
    resp["ok"] = false; resp["errorCode"] = "UNSUPPORTED"; resp["error"] = "unknown todo op: " + op;
    return 2;
}
} // namespace

int DispatchLocalJson(std::string_view request_json, std::string& out_response_json) noexcept try {
    json::Json req; std::string perr;
    ScopedJsonWipe wipe_req{req};
    json::Json resp = json::Json::object();
    if (request_json.size() > 4194304u) {
        out_response_json = R"({"ok":false,"errorCode":"PAYLOAD_TOO_LARGE"})";
        return 2;
    }
    if (!json::parse_json(request_json, req, perr) || !req.is_object()) {
        resp["ok"] = false; resp["errorCode"] = "INVALID_JSON"; resp["error"] = perr;
        out_response_json = resp.dump();
        return 2;
    }
    const std::string op = req.get_string("op");
    const auto sp = paths::resolve_storage_paths(
        req.get_string("data_dir"), req.get_string("todo_dir"), req.get_string("config_file"));
    if (!paths::safe_storage(sp)) {
        out_response_json = R"({"ok":false,"errorCode":"UNSAFE_PATH"})"; return 2;
    }
    if (shortcuts::supports(op)) {
        const int rc = shortcuts::dispatch(req, sp, resp);
        out_response_json = resp.dump();
        return rc;
    }
    if (op.starts_with("todo_")) {
        const int rc = dispatch_todo_action(req, sp, resp);
        resp["success"] = rc == 0;
        resp["portable"] = sp.portable;
        out_response_json = resp.dump();
        return rc == kStoreOpenFailed ? 5 : rc;
    }
    if (op == "pack_export") {
        pack::BackupScope sc = pack::scope_from_json(req.at_or_null("scope"));
        json::Json cfg = json::Json::object();
        ScopedJsonWipe wipe_cfg{cfg};
        std::string raw, rerr;
        ScopedStringWipe wipe_raw{raw};
        if (paths::read_file_bounded_utf8(sp.config_file, 8u * 1024u * 1024u, raw, rerr))
            (void)json::parse_json(raw, cfg, rerr);
        const auto& pass = req.at_or_null("passphrase").as_string();
        const auto out_file = paths::utf8_to_wide(req.get_string("out"));
        const auto res = pack::export_local_package(out_file, sc, !pass.empty(), pass, cfg, sp.data_dir);
        out_response_json = pack::result_to_json(res).dump();
        return res.success ? 0 : 5;
    }
    if (op == "pack_inspect") {
        pack::BackupPackageSummary sum; std::string err;
        const bool ok = pack::inspect_local_package_file(
            paths::utf8_to_wide(req.get_string("in")), req.at_or_null("passphrase").as_string(), sum, err);
        resp["ok"] = ok;
        if (ok) resp["summary"] = pack::summary_to_json(sum);
        else { resp["errorCode"] = err; resp["error"] = err; }
        out_response_json = resp.dump();
        return ok ? 0 : 5;
    }
    if (op == "pack_import") {
        pack::BackupScope sc = pack::scope_from_json(req.at_or_null("scope"));
        json::Json local_backup = json::Json::object();
        std::string raw, rerr;
        ScopedStringWipe wipe_raw{raw};
        if (paths::read_file_bounded_utf8(sp.config_file, 8u * 1024u * 1024u, raw, rerr)) {
            json::Json cfg;
            ScopedJsonWipe wipe_cfg{cfg};
            if (json::parse_json(raw, cfg, rerr) && cfg.contains("backup")) local_backup = cfg.at_or_null("backup");
        }
        const auto res = pack::import_local_package(
            paths::utf8_to_wide(req.get_string("in")), sc, req.at_or_null("passphrase").as_string(),
            sp.config_file, sp.data_dir, local_backup);
        out_response_json = pack::result_to_json(res).dump();
        return res.success ? 0 : 5;
    }
    if (op == "pack_sync_status") {
        json::Json cfg = json::Json::object();
        ScopedJsonWipe wipe_cfg{cfg};
        std::string raw, rerr;
        ScopedStringWipe wipe_raw{raw};
        if (paths::read_file_bounded_utf8(sp.config_file, 8u * 1024u * 1024u, raw, rerr))
            (void)json::parse_json(raw, cfg, rerr);
        const auto res = pack::check_local_folder_sync_status(
            paths::utf8_to_wide(req.get_string("folder")), cfg,
            req.get_string("last_synced_snapshot_id"),
            req.get_string("last_synced_config_sha256"),
            req.get_string("last_synced_at_iso"),
            pack::BackupScope{}, sp.data_dir);
        out_response_json = pack::result_to_json(res).dump();
        return res.success ? 0 : 5;
    }
    resp["ok"] = false; resp["errorCode"] = "OFFLINE_UNSUPPORTED"; resp["error"] = "unsupported or network op rejected: " + op;
    out_response_json = resp.dump();
    return 2;
} catch (...) {
    out_response_json = R"({"ok":false,"errorCode":"INTERNAL_ERROR","error":"exception in DispatchLocalJson"})";
    return 5;
}
} // namespace coop::todo_sync

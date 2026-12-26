// Purpose: TodoStore CRUD, short-prefix resolution, recurrence, queries, and export
// Entry: TodoStore group/list/task/step methods
// Layer: L4 todo_sync
// Thread: Caller confined (cross-process locked by todo.lock)
// Ownership: Value types owned by TodoStore
// License: GPL-3.0
#include "todo_store.h"
#include "paths.h"
#include <coop/foundation.h>
#include <windows.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <sstream>

namespace coop::todo_sync {
namespace fs = std::filesystem;
namespace {
constexpr std::array<std::string_view, 6> kValidColors = {"blue", "violet", "green", "rose", "amber", "teal"};
std::string low(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}
bool starts_ci(std::string_view hay, std::string_view pfx) {
    if (pfx.size() > hay.size()) return false;
    for (std::size_t i = 0; i < pfx.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(hay[i])) != std::tolower(static_cast<unsigned char>(pfx[i])))
            return false;
    return true;
}
bool contains_ci(std::string_view hay, std::string_view needle) {
    if (needle.empty()) return true;
    return low(hay).find(low(needle)) != std::string::npos;
}
bool is_smart_view(std::string_view v) noexcept {
    return v == kListMyDay || v == kListImportant || v == kListPlanned ||
           v == kListAssigned || v == kListAll || v == kListTasks || v == kListCompleted;
}
int resolve_index_by_ref(const auto& vec, std::string_view ref, std::string_view kind, bool match_name, TodoError& err) {
    const std::string q = trim_utf8(ref);
    if (q.empty()) { err = {TodoErrorCode::InvalidInput, std::string(kind) + " id cannot be empty"}; return -1; }
    for (std::size_t i = 0; i < vec.size(); ++i)
        if (vec[i].id == q) return static_cast<int>(i);
    if (kind == "step" && q.find_first_not_of("0123456789") == std::string::npos) {
        unsigned index{};
        const auto result = std::from_chars(q.data(), q.data() + q.size(), index);
        if (result.ec == std::errc{} && index && index <= vec.size()) return static_cast<int>(index - 1);
        err = {TodoErrorCode::InvalidInput, "step index out of range"};
        return -1;
    }
    if constexpr (requires { vec[0].name; }) {
        if (match_name) {
            std::vector<std::size_t> by_name;
            for (std::size_t i = 0; i < vec.size(); ++i)
                if (low(vec[i].name) == low(q)) by_name.push_back(i);
            if (by_name.size() == 1u) return static_cast<int>(by_name[0]);
            if (by_name.size() > 1u) { err = {TodoErrorCode::AmbiguousId, "ambiguous " + std::string(kind) + " name: " + q}; return -1; }
        }
    } else {
        (void)match_name;
    }
    std::vector<std::size_t> hits;
    for (std::size_t i = 0; i < vec.size(); ++i)
        if (starts_ci(vec[i].id, q)) hits.push_back(i);
    if (hits.size() == 1u) return static_cast<int>(hits[0]);
    if (hits.size() > 1u) { err = {TodoErrorCode::AmbiguousId, "ambiguous " + std::string(kind) + " prefix: " + q}; return -1; }
    err = {TodoErrorCode::NotFound, std::string(kind) + " not found: " + q};
    return -1;
}
bool is_in_my_day_today(const TodoTask& t, const std::string& today_s) {
    return t.in_my_day && (t.my_day_date.empty() || t.my_day_date == today_s);
}
void dedup_push_tag(std::vector<std::string>& tags, std::string_view raw) {
    std::string t = trim_utf8(raw);
    if (t.starts_with('#')) t.erase(t.begin());
    if (t.empty()) return;
    if (std::none_of(tags.begin(), tags.end(), [&](const std::string& x) { return low(x) == low(t); }))
        tags.push_back(std::move(t));
}
} // namespace

template<class Fn>
bool TodoStore::with_write_tx(Fn&& fn, TodoError& err) {
    if (!paths::safe_store(data_dir_)) { err = {TodoErrorCode::InvalidInput, "unsafe store path"}; return false; }
    LockGuard lock;
    if (!lock.acquire(data_dir_, 2000u, err)) return false;
    bool recovered = false;
    if (!reload_if_changed_locked(recovered, err)) return false;
    const TodoDatabase prev = db_;
    const std::size_t prev_entries = wal_entries_;
    std::vector<WalRecord> records;
    if (!fn(records, err)) { db_ = prev; wal_entries_ = prev_entries; return false; }
    if (!commit_records_locked(records, recovered, err)) { db_ = prev; wal_entries_ = prev_entries; return false; }
    return true;
}

bool TodoStore::create_group(std::string_view name, TodoListGroup& out, TodoError& err) {
    const std::string clean = trim_utf8(name);
    if (clean.empty()) { err = {TodoErrorCode::InvalidInput, "group name cannot be empty"}; return false; }
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError&) {
        TodoListGroup g{next_unique_id("grp"), clean, now_utc_rfc3339(), false, now_unix_ms()};
        db_.groups.push_back(g);
        WalRecord r{}; r.op = "upsert_group"; r.group = g; recs.push_back(std::move(r));
        out = std::move(g);
        return true;
    }, err);
}
bool TodoStore::rename_group(std::string_view ref, std::string_view new_name, TodoListGroup& out, TodoError& err) {
    const std::string clean = trim_utf8(new_name);
    if (clean.empty()) { err = {TodoErrorCode::InvalidInput, "group name cannot be empty"}; return false; }
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.groups, ref, "group", true, e);
        if (idx < 0) return false;
        db_.groups[static_cast<std::size_t>(idx)].name = clean;
        out = db_.groups[static_cast<std::size_t>(idx)];
        WalRecord r{}; r.op = "upsert_group"; r.group = out; recs.push_back(std::move(r));
        return true;
    }, err);
}
bool TodoStore::delete_group(std::string_view ref, TodoError& err) {
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.groups, ref, "group", true, e);
        if (idx < 0) return false;
        const std::string gid = db_.groups[static_cast<std::size_t>(idx)].id;
        db_.groups.erase(db_.groups.begin() + idx);
        for (auto& l : db_.lists) if (l.group_id == gid) l.group_id.clear();
        WalRecord r{}; r.op = "delete_group"; r.target_id = gid; recs.push_back(std::move(r));
        return true;
    }, err);
}
bool TodoStore::create_list(std::string_view name, std::optional<std::string_view> group_ref,
                            std::optional<std::string_view> color, std::optional<std::string_view> icon,
                            TodoList& out, TodoError& err) {
    const std::string clean = trim_utf8(name);
    if (clean.empty()) { err = {TodoErrorCode::InvalidInput, "list name cannot be empty"}; return false; }
    std::string col = color ? low(trim_utf8(*color)) : "blue";
    if (std::find(kValidColors.begin(), kValidColors.end(), col) == kValidColors.end()) {
        err = {TodoErrorCode::InvalidInput, "invalid list color: " + col}; return false;
    }
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        std::string gid;
        if (group_ref && !trim_utf8(*group_ref).empty()) {
            const int gidx = resolve_index_by_ref(db_.groups, *group_ref, "group", true, e);
            if (gidx < 0) return false;
            gid = db_.groups[static_cast<std::size_t>(gidx)].id;
        }
        TodoList l{};
        l.id = next_unique_id("list"); l.name = clean; l.color = col;
        l.icon = (icon && !trim_utf8(*icon).empty()) ? trim_utf8(*icon) : "list";
        l.created_at = now_unix_ms(); l.position = now_utc_rfc3339(); l.group_id = gid;
        db_.lists.push_back(l);
        WalRecord r{}; r.op = "upsert_list"; r.list = l; recs.push_back(std::move(r));
        out = std::move(l);
        return true;
    }, err);
}
bool TodoStore::rename_list(std::string_view ref, std::string_view new_name, TodoList& out, TodoError& err) {
    const std::string clean = trim_utf8(new_name);
    if (clean.empty()) { err = {TodoErrorCode::InvalidInput, "list name cannot be empty"}; return false; }
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.lists, ref, "list", true, e);
        if (idx < 0) return false;
        db_.lists[static_cast<std::size_t>(idx)].name = clean;
        out = db_.lists[static_cast<std::size_t>(idx)];
        WalRecord r{}; r.op = "upsert_list"; r.list = out; recs.push_back(std::move(r));
        return true;
    }, err);
}
bool TodoStore::move_list(std::string_view ref, std::optional<std::string_view> group_ref, TodoList& out, TodoError& err) {
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.lists, ref, "list", true, e);
        if (idx < 0) return false;
        std::string gid;
        if (group_ref && !trim_utf8(*group_ref).empty()) {
            const int gidx = resolve_index_by_ref(db_.groups, *group_ref, "group", true, e);
            if (gidx < 0) return false;
            gid = db_.groups[static_cast<std::size_t>(gidx)].id;
        }
        db_.lists[static_cast<std::size_t>(idx)].group_id = gid;
        out = db_.lists[static_cast<std::size_t>(idx)];
        WalRecord r{}; r.op = "upsert_list"; r.list = out; recs.push_back(std::move(r));
        return true;
    }, err);
}
bool TodoStore::delete_list(std::string_view ref, bool delete_tasks, TodoError& err) {
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.lists, ref, "list", true, e);
        if (idx < 0) return false;
        const std::string lid = db_.lists[static_cast<std::size_t>(idx)].id;
        db_.lists.erase(db_.lists.begin() + idx);
        if (delete_tasks) std::erase_if(db_.tasks, [&](const auto& t) { return t.list_id == lid; });
        else for (auto& t : db_.tasks) if (t.list_id == lid) t.list_id = std::string(kListTasks);
        WalRecord r{}; r.op = "delete_list_with_tasks"; r.target_id = lid; r.delete_tasks = delete_tasks;
        recs.push_back(std::move(r));
        return true;
    }, err);
}

bool TodoStore::add_task(const AddTaskRequest& req, TodoTask& out, TodoError& err) {
    const std::string title = normalize_line_breaks(trim_utf8(req.title));
    if (title.empty()) { err = {TodoErrorCode::InvalidInput, "task title cannot be empty"}; return false; }
    const SimpleDate today = local_today();
    std::string due, remind;
    if (req.due_expr && !parse_due_expr(*req.due_expr, today, due, err)) return false;
    if (req.remind_expr && !parse_reminder_expr(*req.remind_expr, remind, err)) return false;
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        std::string list_id(kListTasks);
        if (req.list && !trim_utf8(*req.list).empty()) {
            const std::string lv = low(trim_utf8(*req.list));
            if (lv == kListTasks) list_id = std::string(kListTasks);
            else {
                const int lidx = resolve_index_by_ref(db_.lists, *req.list, "list", true, e);
                if (lidx < 0) return false;
                list_id = db_.lists[static_cast<std::size_t>(lidx)].id;
            }
        }
        const std::int64_t now_ms = now_unix_ms();
        TodoTask t{};
        t.id = next_unique_id("task"); t.list_id = list_id; t.title = title;
        if (req.note) t.note = normalize_line_breaks(*req.note);
        t.important = req.important; t.in_my_day = req.my_day;
        if (t.in_my_day) t.my_day_date = today.format_ymd();
        t.due_date = due; t.reminder_at = remind;
        t.recurrence = req.recurrence.value_or(RecurrenceRule::None);
        t.recurrence_interval = std::max(1u, req.recurrence_interval.value_or(1u));
        t.recurrence_weekdays = req.recurrence_weekdays;
        if (req.assignee) t.assignee = trim_utf8(*req.assignee);
        for (const auto& st : req.steps) {
            const std::string clean = trim_utf8(st);
            if (!clean.empty()) t.steps.push_back({next_unique_id("stp"), clean, false});
        }
        for (const auto& tg : req.extra_tags) dedup_push_tag(t.tags, tg);
        for (const auto& ap : req.attach_paths) {
            const std::string p = trim_utf8(ap);
            if (p.empty()) continue;
            fs::path fp(paths::utf8_to_wide(p));
            if (!paths::safe_local(fp)) { e = {TodoErrorCode::InvalidInput, "unsafe attachment"}; return false; }
            std::error_code ec;
            const auto sz = fs::is_regular_file(fp, ec) ? fs::file_size(fp, ec) : 0u;
            const std::string nm = paths::wide_to_utf8(fp.filename().native());
            t.attachments.push_back({next_unique_id("att"), nm.empty() ? p : nm, p, sz, false, now_ms});
        }
        t.source_app = "coop-tools-cli";
        t.created_at = now_ms; t.updated_at = now_ms; t.position = now_utc_rfc3339();
        db_.tasks.push_back(t);
        WalRecord r{}; r.op = "upsert_task"; r.task = t; recs.push_back(std::move(r));
        out = std::move(t);
        return true;
    }, err);
}

bool TodoStore::get_task(std::string_view ref, TodoTask& out, TodoError& err) const {
    const int idx = resolve_index_by_ref(db_.tasks, ref, "task", false, err);
    if (idx < 0) return false;
    out = db_.tasks[static_cast<std::size_t>(idx)];
    return true;
}

bool TodoStore::update_task(std::string_view ref, const UpdateTaskPatch& patch, TodoTask& out, TodoError& err) {
    const SimpleDate today = local_today();
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.tasks, ref, "task", false, e);
        if (idx < 0) return false;
        auto& t = db_.tasks[static_cast<std::size_t>(idx)];
        if (patch.title) {
            const std::string nt = normalize_line_breaks(trim_utf8(*patch.title));
            if (nt.empty()) { e = {TodoErrorCode::InvalidInput, "task title cannot be empty"}; return false; }
            t.title = nt;
        }
        if (patch.due) {
            if (!*patch.due) t.due_date.clear();
            else if (!parse_due_expr(**patch.due, today, t.due_date, e)) return false;
        }
        if (patch.remind) {
            if (!*patch.remind) { t.reminder_at.clear(); t.reminder_dismissed_at.clear(); }
            else {
                if (!parse_reminder_expr(**patch.remind, t.reminder_at, e)) return false;
                t.reminder_dismissed_at.clear();
            }
        }
        if (patch.important) t.important = *patch.important;
        if (patch.my_day) {
            t.in_my_day = *patch.my_day;
            t.my_day_date = t.in_my_day ? today.format_ymd() : std::string{};
        }
        if (patch.list) {
            const std::string lv = low(trim_utf8(*patch.list));
            if (lv == kListTasks) t.list_id = std::string(kListTasks);
            else {
                const int lidx = resolve_index_by_ref(db_.lists, *patch.list, "list", true, e);
                if (lidx < 0) return false;
                t.list_id = db_.lists[static_cast<std::size_t>(lidx)].id;
            }
        }
        if (patch.assignee) t.assignee = *patch.assignee ? trim_utf8(**patch.assignee) : std::string{};
        if (patch.recurrence) t.recurrence = *patch.recurrence;
        if (patch.recurrence_interval) t.recurrence_interval = std::max(1u, *patch.recurrence_interval);
        if (patch.recurrence_weekdays) t.recurrence_weekdays = *patch.recurrence_weekdays;
        for (const auto& tg : patch.tags_add) dedup_push_tag(t.tags, tg);
        for (const auto& rm : patch.tags_rm) {
            std::string k = low(trim_utf8(rm));
            if (k.starts_with('#')) k.erase(k.begin());
            std::erase_if(t.tags, [&](const std::string& x) { return low(x) == k; });
        }
        for (const auto& ap : patch.attach_paths) {
            const std::string p = trim_utf8(ap);
            if (p.empty()) continue;
            fs::path fp(paths::utf8_to_wide(p));
            if (!paths::safe_local(fp)) { e = {TodoErrorCode::InvalidInput, "unsafe attachment"}; return false; }
            std::error_code ec;
            const auto sz = fs::is_regular_file(fp, ec) ? fs::file_size(fp, ec) : 0u;
            const std::string nm = paths::wide_to_utf8(fp.filename().native());
            t.attachments.push_back({next_unique_id("att"), nm.empty() ? p : nm, p, sz, false, now_unix_ms()});
        }
        t.updated_at = now_unix_ms();
        out = t;
        WalRecord r{}; r.op = "upsert_task"; r.task = t; recs.push_back(std::move(r));
        return true;
    }, err);
}

namespace {
void apply_note(std::string& target, std::string_view text, bool append, std::optional<std::string_view> agent) {
    std::string body = normalize_line_breaks(text);
    if (agent && !trim_utf8(*agent).empty()) body = "[" + trim_utf8(*agent) + "] " + body;
    if (!append) target = std::move(body);
    else if (target.empty()) target = std::move(body);
    else { target.push_back('\n'); target.append(body); }
}
} // namespace

bool TodoStore::done_task(std::string_view ref, std::optional<std::string_view> note,
                          std::optional<std::string_view> append_note, std::optional<std::string_view> agent,
                          DoneTaskResult& out, TodoError& err) {
    out = {};
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.tasks, ref, "task", false, e);
        if (idx < 0) return false;
        auto& t = db_.tasks[static_cast<std::size_t>(idx)];
        out.already_completed = t.completed;
        if (note) apply_note(t.note, *note, false, agent);
        else if (append_note) apply_note(t.note, *append_note, true, agent);
        const std::int64_t now_ms = now_unix_ms();
        std::optional<TodoTask> spawned;
        if (!t.completed) {
            t.completed = true;
            t.completed_at = now_ms;
            t.updated_at = now_ms;
            if (t.recurrence != RecurrenceRule::None) {
                const SimpleDate base = SimpleDate::parse_ymd(t.due_date).value_or(local_today());
                if (const auto next_d = next_due_date(t.recurrence, base, t.recurrence_interval, t.recurrence_weekdays)) {
                    TodoTask next = t;
                    next.id = next_unique_id("task");
                    next.completed = false;
                    next.completed_at = std::nullopt;
                    next.due_date = next_d->format_ymd();
                    next.reminder_dismissed_at.clear();
                    for (auto& st : next.steps) { st.id = next_unique_id("stp"); st.completed = false; }
                    next.created_at = now_ms; next.updated_at = now_ms; next.position = now_utc_rfc3339();
                    spawned = std::move(next);
                }
            }
        } else {
            t.updated_at = now_ms;
        }
        out.task = t;
        WalRecord r{}; r.op = "upsert_task"; r.task = out.task; recs.push_back(std::move(r));
        if (spawned) {
            out.next_task = *spawned;
            db_.tasks.push_back(*spawned);
            WalRecord rn{}; rn.op = "upsert_task"; rn.task = std::move(*spawned); recs.push_back(std::move(rn));
        }
        return true;
    }, err);
}

bool TodoStore::reopen_task(std::string_view ref, std::optional<std::string_view> append_note,
                            std::optional<std::string_view> agent, TodoTask& out, bool& already_open, TodoError& err) {
    already_open = false;
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.tasks, ref, "task", false, e);
        if (idx < 0) return false;
        auto& t = db_.tasks[static_cast<std::size_t>(idx)];
        already_open = !t.completed;
        if (append_note) apply_note(t.note, *append_note, true, agent);
        t.completed = false; t.completed_at = std::nullopt; t.updated_at = now_unix_ms();
        out = t;
        WalRecord r{}; r.op = "upsert_task"; r.task = t; recs.push_back(std::move(r));
        return true;
    }, err);
}

bool TodoStore::mutate_note(std::string_view ref, std::string_view text, bool append,
                            std::optional<std::string_view> agent, TodoTask& out, TodoError& err) {
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.tasks, ref, "task", false, e);
        if (idx < 0) return false;
        auto& t = db_.tasks[static_cast<std::size_t>(idx)];
        apply_note(t.note, text, append, agent);
        t.updated_at = now_unix_ms();
        out = t;
        WalRecord r{}; r.op = "upsert_task"; r.task = t; recs.push_back(std::move(r));
        return true;
    }, err);
}

bool TodoStore::delete_task(std::string_view ref, TodoTask& removed, TodoError& err) {
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.tasks, ref, "task", false, e);
        if (idx < 0) return false;
        removed = db_.tasks[static_cast<std::size_t>(idx)];
        db_.tasks.erase(db_.tasks.begin() + idx);
        WalRecord r{}; r.op = "delete_task"; r.target_id = removed.id; recs.push_back(std::move(r));
        return true;
    }, err);
}

bool TodoStore::add_step(std::string_view task_ref, std::string_view title, TodoTask& out, TodoStep& step, TodoError& err) {
    const std::string clean = trim_utf8(title);
    if (clean.empty()) { err = {TodoErrorCode::InvalidInput, "step title cannot be empty"}; return false; }
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.tasks, task_ref, "task", false, e);
        if (idx < 0) return false;
        auto& t = db_.tasks[static_cast<std::size_t>(idx)];
        step = {next_unique_id("stp"), clean, false};
        t.steps.push_back(step); t.updated_at = now_unix_ms();
        out = t;
        WalRecord r{}; r.op = "upsert_task"; r.task = t; recs.push_back(std::move(r));
        return true;
    }, err);
}

bool TodoStore::set_step_done(std::string_view task_ref, std::string_view step_ref, bool completed, TodoTask& out, TodoError& err, TodoStep* selected, bool* already) {
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.tasks, task_ref, "task", false, e);
        if (idx < 0) return false;
        auto& t = db_.tasks[static_cast<std::size_t>(idx)];
        const int sidx = resolve_index_by_ref(t.steps, step_ref, "step", false, e);
        if (sidx < 0) return false;
        auto& step = t.steps[static_cast<std::size_t>(sidx)];
        if (already) *already = step.completed == completed;
        if (step.completed == completed) {
            if (selected) *selected = step;
            out = t; return true;
        }
        step.completed = completed;
        if (selected) *selected = step;
        t.updated_at = now_unix_ms(); out = t;
        WalRecord r{}; r.op = "upsert_task"; r.task = t; recs.push_back(std::move(r));
        return true;
    }, err);
}

bool TodoStore::rename_step(std::string_view task_ref, std::string_view step_ref, std::string_view new_title, TodoTask& out, TodoError& err, TodoStep* selected) {
    const std::string clean = trim_utf8(new_title);
    if (clean.empty()) { err = {TodoErrorCode::InvalidInput, "step title cannot be empty"}; return false; }
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.tasks, task_ref, "task", false, e);
        if (idx < 0) return false;
        auto& t = db_.tasks[static_cast<std::size_t>(idx)];
        const int sidx = resolve_index_by_ref(t.steps, step_ref, "step", false, e);
        if (sidx < 0) return false;
        t.steps[static_cast<std::size_t>(sidx)].title = clean;
        if (selected) *selected = t.steps[static_cast<std::size_t>(sidx)];
        t.updated_at = now_unix_ms(); out = t;
        WalRecord r{}; r.op = "upsert_task"; r.task = t; recs.push_back(std::move(r));
        return true;
    }, err);
}

bool TodoStore::remove_step(std::string_view task_ref, std::string_view step_ref, TodoTask& out, TodoError& err, TodoStep* selected) {
    return with_write_tx([&](std::vector<WalRecord>& recs, TodoError& e) {
        const int idx = resolve_index_by_ref(db_.tasks, task_ref, "task", false, e);
        if (idx < 0) return false;
        auto& t = db_.tasks[static_cast<std::size_t>(idx)];
        const int sidx = resolve_index_by_ref(t.steps, step_ref, "step", false, e);
        if (sidx < 0) return false;
        if (selected) *selected = t.steps[static_cast<std::size_t>(sidx)];
        t.steps.erase(t.steps.begin() + sidx);
        t.updated_at = now_unix_ms(); out = t;
        WalRecord r{}; r.op = "upsert_task"; r.task = t; recs.push_back(std::move(r));
        return true;
    }, err);
}

std::vector<TodoTask> TodoStore::query_tasks(const TaskQueryFilter& f, std::string& view_name,
                                             std::size_t& total_matched, bool& truncated) const {
    const std::string today_s = local_today().format_ymd();
    std::string view = low(trim_utf8(f.view.empty() ? "all" : f.view));
    std::string target_list_id;
    view_name = view;
    if (!is_smart_view(view)) {
        TodoError tmp;
        const int lidx = resolve_index_by_ref(db_.lists, f.view, "list", true, tmp);
        if (lidx >= 0) {
            target_list_id = db_.lists[static_cast<std::size_t>(lidx)].id;
            view_name = db_.lists[static_cast<std::size_t>(lidx)].name;
        }
    }
    const std::size_t limit = std::clamp<std::size_t>(f.limit ? f.limit : kTodoDefaultListLimit, 1u, kTodoMaxListLimit);
    std::vector<TodoTask> matched;
    for (const auto& t : db_.tasks) {
        if (f.status == TaskStatusFilter::Open && t.completed) continue;
        if (f.status == TaskStatusFilter::Done && !t.completed) continue;
        bool in_view = true;
        if (view == kListMyDay) in_view = is_in_my_day_today(t, today_s);
        else if (view == kListImportant) in_view = t.important;
        else if (view == kListPlanned) in_view = !t.due_date.empty() || !t.reminder_at.empty();
        else if (view == kListAssigned) in_view = !t.assignee.empty();
        else if (view == kListTasks) in_view = t.list_id == kListTasks;
        else if (view == kListCompleted) in_view = t.completed;
        else if (view != kListAll) in_view = !target_list_id.empty() && t.list_id == target_list_id;
        if (!in_view) continue;
        if (f.tag && !trim_utf8(*f.tag).empty()) {
            std::string want = low(trim_utf8(*f.tag));
            if (want.starts_with('#')) want.erase(want.begin());
            const bool has = std::any_of(t.tags.begin(), t.tags.end(), [&](const std::string& tg) { return low(tg) == want; });
            if (!has) continue;
        }
        if (f.query && !trim_utf8(*f.query).empty()) {
            if (!contains_ci(t.title, *f.query) && !contains_ci(t.note, *f.query) && !contains_ci(t.id, *f.query)) continue;
        }
        matched.push_back(t);
    }
    total_matched = matched.size();
    truncated = total_matched > limit;
    if (truncated) matched.resize(limit);
    return matched;
}

TodoStats TodoStore::compute_stats() const noexcept {
    TodoStats s{};
    const std::string today_s = local_today().format_ymd();
    s.groups_count = db_.groups.size();
    s.lists_count = db_.lists.size();
    s.tasks_total = db_.tasks.size();
    for (const auto& t : db_.tasks) {
        s.steps_total += t.steps.size();
        for (const auto& st : t.steps) if (st.completed) ++s.steps_done;
        if (t.completed) { ++s.tasks_completed; ++s.completed; continue; }
        ++s.tasks_open; ++s.all_active;
        if (is_in_my_day_today(t, today_s)) ++s.my_day;
        if (t.important) ++s.important;
        if (!t.due_date.empty() || !t.reminder_at.empty()) ++s.planned;
        if (!t.assignee.empty()) ++s.assigned;
        if (t.list_id == kListTasks) ++s.tasks_inbox;
    }
    return s;
}

std::string TodoStore::export_markdown(std::optional<std::string_view> view) const {
    TaskQueryFilter f{};
    f.view = view ? std::string(*view) : std::string(kListAll);
    f.status = TaskStatusFilter::All;
    f.limit = kTodoMaxListLimit;
    std::string vname; std::size_t total = 0; bool trunc = false;
    const auto tasks = query_tasks(f, vname, total, trunc);
    std::ostringstream oss;
    oss << "# Co-op Tools To Do (" << vname << ", " << total << ")\n\n";
    for (const auto& t : tasks) {
        oss << "- [" << (t.completed ? 'x' : ' ') << "] " << t.title;
        if (t.important) oss << " [*]";
        if (!t.due_date.empty()) oss << " (due: " << t.due_date << ")";
        oss << " `" << t.id << "`\n";
        for (const auto& st : t.steps)
            oss << "  - [" << (st.completed ? 'x' : ' ') << "] " << st.title << "\n";
        if (!t.note.empty()) oss << "  > " << t.note << "\n";
    }
    return oss.str();
}

json::Json TodoStore::stats_to_json(const TodoStats& s) {
    json::Json o = json::Json::object();
    o["groups_count"] = static_cast<std::int64_t>(s.groups_count);
    o["lists_count"] = static_cast<std::int64_t>(s.lists_count);
    o["tasks_total"] = static_cast<std::int64_t>(s.tasks_total);
    o["tasks_open"] = static_cast<std::int64_t>(s.tasks_open);
    o["tasks_completed"] = static_cast<std::int64_t>(s.tasks_completed);
    o["steps_total"] = static_cast<std::int64_t>(s.steps_total);
    o["steps_done"] = static_cast<std::int64_t>(s.steps_done);
    json::Json sc = json::Json::object();
    sc["my_day"] = static_cast<std::int64_t>(s.my_day);
    sc["important"] = static_cast<std::int64_t>(s.important);
    sc["planned"] = static_cast<std::int64_t>(s.planned);
    sc["assigned"] = static_cast<std::int64_t>(s.assigned);
    sc["all_active"] = static_cast<std::int64_t>(s.all_active);
    sc["tasks_inbox"] = static_cast<std::int64_t>(s.tasks_inbox);
    sc["completed"] = static_cast<std::int64_t>(s.completed);
    o["smart_counts"] = std::move(sc);
    return o;
}
} // namespace coop::todo_sync

// Purpose: Todo database schema, WAL record model, date helpers, and store API
// Entry: TodoStore, TodoDatabase, SimpleDate
// Layer: L4 todo_sync
// Thread: Caller confined (cross-process locked by todo.lock)
// Ownership: Value types and owned directory paths
// License: GPL-3.0
#pragma once
#include "json.h"
#include <coop/foundation.h>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace coop::todo_sync {

inline constexpr std::uint32_t kTodoSchemaVersion = 2u;
inline constexpr std::size_t kTodoWalCompactThreshold = 32u;
inline constexpr std::size_t kTodoDefaultListLimit = 100u;
inline constexpr std::size_t kTodoMaxListLimit = 500u;
inline constexpr std::string_view kListMyDay = "my_day";
inline constexpr std::string_view kListImportant = "important";
inline constexpr std::string_view kListPlanned = "planned";
inline constexpr std::string_view kListAssigned = "assigned";
inline constexpr std::string_view kListAll = "all";
inline constexpr std::string_view kListTasks = "tasks";
inline constexpr std::string_view kListCompleted = "completed";

enum class RecurrenceRule { None, Daily, Weekdays, Weekly, Monthly, Yearly };
enum class TodoSortBy { Default, Importance, DueDate, MyDay, Alphabetical, CreatedAt };
enum class TaskStatusFilter { Open, Done, All };
enum class TodoErrorCode { Ok, InvalidInput, NotFound, AmbiguousId, StorageError };

struct TodoError {
    TodoErrorCode code{TodoErrorCode::Ok};
    std::string message;
    explicit operator bool() const noexcept { return code != TodoErrorCode::Ok; }
    std::string_view code_str() const noexcept;
};

struct SimpleDate {
    int year{};
    unsigned month{};
    unsigned day{};
    static std::optional<SimpleDate> from_ymd(int y, unsigned m, unsigned d) noexcept;
    static std::optional<SimpleDate> parse_ymd(std::string_view raw) noexcept;
    std::string format_ymd() const;
    std::int64_t to_days_since_epoch() const noexcept;
    static SimpleDate from_days_since_epoch(std::int64_t days) noexcept;
    SimpleDate add_days(std::int64_t delta) const noexcept;
    unsigned weekday_iso() const noexcept;
};

SimpleDate local_today() noexcept;
std::string now_utc_rfc3339();
std::int64_t now_unix_ms() noexcept;
std::string recurrence_to_str(RecurrenceRule r) noexcept;
RecurrenceRule recurrence_from_loose(std::string_view s) noexcept;
bool parse_recurrence_strict(std::string_view s, RecurrenceRule& out, TodoError& err);
std::optional<SimpleDate> next_due_date(RecurrenceRule r, SimpleDate base, unsigned interval, const std::vector<std::uint8_t>& weekdays);
bool parse_due_expr(std::string_view raw, SimpleDate today, std::string& out, TodoError& err);
bool parse_reminder_expr(std::string_view raw, std::string& out, TodoError& err);
bool parse_repeat_days(std::string_view raw, std::vector<std::uint8_t>& out, TodoError& err);
std::string sort_to_str(TodoSortBy s) noexcept;
TodoSortBy sort_from_loose(std::string_view s) noexcept;

struct ListViewPref { std::string theme_id; TodoSortBy sort_by{TodoSortBy::Default}; bool sort_asc{}; };
struct TodoStep { std::string id, title; bool completed{}; };
struct TodoAttachment { std::string id, name, path; std::uint64_t size_bytes{}; bool is_managed_copy{}; std::int64_t added_at{}; };
struct TodoListGroup { std::string id, name, position; bool collapsed{}; std::int64_t created_at{}; };
struct TodoList {
    std::string id, name, color{"blue"}, icon{"list"}, position, theme_id, group_id;
    std::int64_t created_at{};
    TodoSortBy sort_by{TodoSortBy::Default};
    bool sort_asc{};
};
struct TodoTask {
    std::string id, list_id{"tasks"}, title, note, my_day_date, due_date, reminder_at, reminder_dismissed_at;
    std::string assignee, attached_path, source_app, position;
    bool completed{}, important{}, in_my_day{};
    RecurrenceRule recurrence{RecurrenceRule::None};
    unsigned recurrence_interval{1u};
    std::vector<std::uint8_t> recurrence_weekdays;
    std::vector<TodoStep> steps;
    std::vector<std::string> tags;
    std::vector<TodoAttachment> attachments;
    std::int64_t created_at{}, updated_at{};
    std::optional<std::int64_t> completed_at;
};
struct TodoDatabase {
    std::uint32_t schema_version{kTodoSchemaVersion};
    std::vector<TodoListGroup> groups;
    std::vector<TodoList> lists;
    std::vector<TodoTask> tasks;
    std::map<std::string, ListViewPref> view_prefs;
    static TodoDatabase from_json(const json::Json& v);
    json::Json to_json() const;
};
struct WalRecord {
    std::string op;
    TodoListGroup group;
    TodoList list;
    TodoTask task;
    std::string target_id;
    bool delete_tasks{};
    ListViewPref pref;
    TodoDatabase db;
    static bool from_json(const json::Json& v, WalRecord& out);
    json::Json to_json() const;
};
struct TodoStats {
    std::size_t my_day{}, important{}, planned{}, assigned{}, all_active{}, tasks_inbox{}, completed{};
    std::size_t groups_count{}, lists_count{}, tasks_total{}, tasks_open{}, tasks_completed{};
    std::size_t steps_total{}, steps_done{};
};
struct TaskQueryFilter {
    std::string view{"all"};
    TaskStatusFilter status{TaskStatusFilter::Open};
    std::optional<std::string> tag, query;
    std::size_t limit{kTodoDefaultListLimit};
};
struct AddTaskRequest {
    std::string title;
    std::optional<std::string> list, note, due_expr, remind_expr, assignee;
    bool important{}, my_day{};
    std::vector<std::string> steps, attach_paths, extra_tags;
    std::optional<RecurrenceRule> recurrence;
    std::optional<unsigned> recurrence_interval;
    std::vector<std::uint8_t> recurrence_weekdays;
};
struct UpdateTaskPatch {
    std::optional<std::string> title, list;
    std::optional<std::optional<std::string>> due, remind, assignee;
    std::optional<bool> important, my_day;
    std::optional<RecurrenceRule> recurrence;
    std::optional<unsigned> recurrence_interval;
    std::optional<std::vector<std::uint8_t>> recurrence_weekdays;
    std::vector<std::string> attach_paths, tags_add, tags_rm;
};
struct DoneTaskResult { TodoTask task; bool already_completed{}; std::optional<TodoTask> next_task; };
} // namespace coop::todo_sync

namespace coop::todo_sync {

class TodoStore {
public:
    explicit TodoStore(std::filesystem::path data_dir);
    bool open(TodoError& err);
    const std::filesystem::path& data_dir() const noexcept { return data_dir_; }
    const TodoDatabase& database() const noexcept { return db_; }
    std::size_t wal_entries_since_compact() const noexcept { return wal_entries_; }

    static bool load_compacted_readonly(const std::filesystem::path& todo_dir, TodoDatabase& out_db);
    static void apply_wal_record(TodoDatabase& db, const WalRecord& rec);
    bool compact_now(bool backup_existing, TodoError& err);
    bool replace_all(const TodoDatabase& next_db, TodoError& err);

    // Group ops
    bool create_group(std::string_view name, TodoListGroup& out, TodoError& err);
    bool rename_group(std::string_view ref, std::string_view new_name, TodoListGroup& out, TodoError& err);
    bool delete_group(std::string_view ref, TodoError& err);

    // List ops
    bool create_list(std::string_view name, std::optional<std::string_view> group_ref,
                     std::optional<std::string_view> color, std::optional<std::string_view> icon,
                     TodoList& out, TodoError& err);
    bool rename_list(std::string_view ref, std::string_view new_name, TodoList& out, TodoError& err);
    bool move_list(std::string_view ref, std::optional<std::string_view> group_ref, TodoList& out, TodoError& err);
    bool delete_list(std::string_view ref, bool delete_tasks, TodoError& err);

    // Task ops
    bool add_task(const AddTaskRequest& req, TodoTask& out, TodoError& err);
    bool get_task(std::string_view ref, TodoTask& out, TodoError& err) const;
    bool update_task(std::string_view ref, const UpdateTaskPatch& patch, TodoTask& out, TodoError& err);
    bool done_task(std::string_view ref, std::optional<std::string_view> note,
                   std::optional<std::string_view> append_note, std::optional<std::string_view> agent,
                   DoneTaskResult& out, TodoError& err);
    bool reopen_task(std::string_view ref, std::optional<std::string_view> append_note,
                     std::optional<std::string_view> agent, TodoTask& out, bool& already_open, TodoError& err);
    bool mutate_note(std::string_view ref, std::string_view text, bool append,
                     std::optional<std::string_view> agent, TodoTask& out, TodoError& err);
    bool delete_task(std::string_view ref, TodoTask& removed, TodoError& err);

    // Step ops
    bool add_step(std::string_view task_ref, std::string_view title, TodoTask& out, TodoStep& step, TodoError& err);
    bool set_step_done(std::string_view task_ref, std::string_view step_ref, bool completed,
                       TodoTask& out, TodoError& err, TodoStep* selected = nullptr, bool* already = nullptr);
    bool rename_step(std::string_view task_ref, std::string_view step_ref, std::string_view new_title,
                     TodoTask& out, TodoError& err, TodoStep* selected = nullptr);
    bool remove_step(std::string_view task_ref, std::string_view step_ref, TodoTask& out, TodoError& err, TodoStep* selected = nullptr);

    // Queries & export
    std::vector<TodoTask> query_tasks(const TaskQueryFilter& filter, std::string& view_name,
                                      std::size_t& total_matched, bool& truncated) const;
    TodoStats compute_stats() const noexcept;
    std::string export_markdown(std::optional<std::string_view> view = std::nullopt) const;

    static json::Json task_to_json(const TodoTask& t);
    static json::Json list_to_json(const TodoList& l);
    static json::Json group_to_json(const TodoListGroup& g);
    static json::Json stats_to_json(const TodoStats& s);

private:
    class LockGuard {
        coop::foundation::UniqueHandle handle_;
        bool held_{};
    public:
        LockGuard() = default;
        ~LockGuard();
        LockGuard(const LockGuard&) = delete;
        LockGuard& operator=(const LockGuard&) = delete;
        bool acquire(const std::filesystem::path& dir, unsigned long timeout_ms, TodoError& err);
    };
    struct DiskSig {
        std::uint64_t snap_mtime{}, snap_size{}, wal_mtime{}, wal_size{};
        bool operator==(const DiskSig&) const = default;
    };
    std::filesystem::path data_dir_;
    std::filesystem::path snapshot_path_;
    std::filesystem::path wal_path_;
    TodoDatabase db_;
    std::size_t wal_entries_{};
    DiskSig last_sig_{};

    DiskSig compute_sig() const noexcept;
    bool load_from_disk_locked(TodoDatabase& out_db, std::size_t& out_replayed, bool& out_recovered, TodoError& err, bool readonly = false) const;
    bool compact_locked(bool backup_existing, TodoError& err);
    bool commit_records_locked(const std::vector<WalRecord>& records, bool recovered, TodoError& err);
    bool reload_if_changed_locked(bool& recovered, TodoError& err);
    template<class Fn>
    bool with_write_tx(Fn&& fn, TodoError& err);
};

std::string next_unique_id(std::string_view prefix);
std::string normalize_line_breaks(std::string_view s);
std::string trim_utf8(std::string_view s);

} // namespace coop::todo_sync

// Purpose: Todo date helpers, JSON codec, cross-process lock, and WAL engine
// Entry: SimpleDate, TodoDatabase, WalRecord, TodoStore::open
// Layer: L4 todo_sync
// Thread: Caller confined (cross-process locked by todo.lock)
// Ownership: Scoped Win32 file handles, atomic temp+replace snapshots
// License: GPL-3.0
#include "todo_store.h"
#include "paths.h"
#include <coop/foundation.h>
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <sstream>
#include <thread>

namespace coop::todo_sync {
namespace fs = std::filesystem;

namespace {
std::atomic_uint64_t g_id_seq{1};
std::atomic_uint64_t g_lock_seq{1};
std::atomic_uint64_t g_quarantine_seq{1};

bool is_leap(int y) noexcept { return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0); }
unsigned days_in_month(int y, unsigned m) noexcept {
    switch (m) {
        case 1: case 3: case 5: case 7: case 8: case 10: case 12: return 31u;
        case 4: case 6: case 9: case 11: return 30u;
        case 2: return is_leap(y) ? 29u : 28u;
        default: return 30u;
    }
}
std::string lower_ascii(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}
bool read_small_file(const fs::path& p, std::string& out) {
    std::string err;
    return paths::read_file_bounded_utf8(p, 32u * 1024u * 1024u, out, err);
}
void quarantine_corrupt(const fs::path& snap) {
    std::error_code ec;
    if (!fs::is_regular_file(snap, ec)) return;
    const auto ts = std::to_string(std::max<std::int64_t>(0, now_unix_ms()));
    fs::path dst(snap.native() + L".corrupt." + paths::utf8_to_wide(ts));
    if (fs::exists(dst, ec)) {
        dst = fs::path(dst.native() + L"." + std::to_wstring(g_quarantine_seq.fetch_add(1)));
    }
    fs::rename(snap, dst, ec);
    if (ec) fs::copy_file(snap, dst, fs::copy_options::overwrite_existing, ec);
}
} // namespace

TodoStore::LockGuard::~LockGuard() {
    if (held_ && handle_) {
        OVERLAPPED ov{};
        (void)UnlockFileEx(handle_.get(), 0, 1, 0, &ov);
    }
    held_ = false;
    handle_.reset();
}

bool TodoStore::LockGuard::acquire(const fs::path& dir, unsigned long timeout_ms, TodoError& err) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path lock_path = dir / L"todo.lock";
    const auto start = GetTickCount64();
    for (;;) {
        // Hold the OS file handle and an exclusive byte-range lock for the full transaction.
        // Kernel releases the lock immediately on holder crash; never steal a live holder after 60s.
        coop::foundation::UniqueHandle f(CreateFileW(
            lock_path.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!f) {
            const DWORD gle = GetLastError();
            if (gle != ERROR_ACCESS_DENIED && gle != ERROR_SHARING_VIOLATION) {
                err = {TodoErrorCode::StorageError, "acquire todo.lock failed: " + std::to_string(gle)};
                return false;
            }
        } else {
            BY_HANDLE_FILE_INFORMATION info{};
            if (!GetFileInformationByHandle(f.get(), &info) ||
                (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0 ||
                info.nNumberOfLinks > 1u) {
                err = {TodoErrorCode::StorageError, "unsafe todo.lock handle"};
                return false;
            }
            OVERLAPPED ov{};
            if (LockFileEx(f.get(), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov)) {
                char tok[64]{};
                std::snprintf(tok, sizeof(tok), "%lx-%llx-%llx",
                    static_cast<unsigned long>(GetCurrentProcessId()),
                    static_cast<unsigned long long>(now_unix_ms()),
                    static_cast<unsigned long long>(g_lock_seq.fetch_add(1)));
                const std::string body = "pid=" + std::to_string(GetCurrentProcessId()) + "\ntoken=" + tok + "\n";
                LARGE_INTEGER zero{};
                if (SetFilePointerEx(f.get(), zero, nullptr, FILE_BEGIN)) {
                    DWORD written = 0;
                    (void)WriteFile(f.get(), body.data(), static_cast<DWORD>(body.size()), &written, nullptr);
                    (void)SetEndOfFile(f.get());
                }
                handle_ = std::move(f);
                held_ = true;
                return true;
            }
            const DWORD gle = GetLastError();
            if (gle != ERROR_LOCK_VIOLATION) {
                err = {TodoErrorCode::StorageError, "lock todo.lock failed: " + std::to_string(gle)};
                return false;
            }
        }
        if (GetTickCount64() - start >= timeout_ms) {
            err = {TodoErrorCode::StorageError, "acquire todo.lock timeout"};
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

std::string_view TodoError::code_str() const noexcept {
    switch (code) {
        case TodoErrorCode::Ok: return "OK";
        case TodoErrorCode::InvalidInput: return "INVALID_INPUT";
        case TodoErrorCode::NotFound: return "NOT_FOUND";
        case TodoErrorCode::AmbiguousId: return "AMBIGUOUS_ID";
        case TodoErrorCode::StorageError: return "STORAGE_ERROR";
    }
    return "STORAGE_ERROR";
}
std::string next_unique_id(std::string_view prefix) {
    const auto ts = static_cast<std::uint64_t>(std::max<std::int64_t>(0, now_unix_ms()));
    const auto seq = g_id_seq.fetch_add(1, std::memory_order_relaxed);
    const auto salt = static_cast<std::uint64_t>(GetCurrentProcessId() & 0xFFFFu);
    char buf[96]{};
    std::snprintf(buf, sizeof(buf), "%.*s_%llx_%llx",
        static_cast<int>(prefix.size()), prefix.data(),
        static_cast<unsigned long long>(ts),
        static_cast<unsigned long long>((salt << 12u) | (seq & 0x0FFFu)));
    return buf;
}
std::string normalize_line_breaks(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r') {
            if (i + 1 < s.size() && s[i + 1] == '\n') ++i;
            out.push_back('\n');
        } else out.push_back(s[i]);
    }
    return out;
}
std::string trim_utf8(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return std::string(s.substr(a, b - a));
}
std::optional<SimpleDate> SimpleDate::from_ymd(int y, unsigned m, unsigned d) noexcept {
    if (m < 1u || m > 12u || d < 1u || d > days_in_month(y, m)) return std::nullopt;
    return SimpleDate{y, m, d};
}
std::optional<SimpleDate> SimpleDate::parse_ymd(std::string_view raw) noexcept {
    const std::string s = trim_utf8(raw);
    if (s.size() != 10u || s[4] != '-' || s[7] != '-') return std::nullopt;
    int y = 0; unsigned m = 0, d = 0;
    if (sscanf_s(s.c_str(), "%4d-%2u-%2u", &y, &m, &d) != 3) return std::nullopt;
    return from_ymd(y, m, d);
}
std::string SimpleDate::format_ymd() const {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02u-%02u", year, month, day);
    return buf;
}
std::int64_t SimpleDate::to_days_since_epoch() const noexcept {
    const std::int64_t y = static_cast<std::int64_t>(year) - (month <= 2u ? 1 : 0);
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const auto yoe = static_cast<std::uint64_t>(y - era * 400);
    const auto m = static_cast<std::uint64_t>(month);
    const auto d = static_cast<std::uint64_t>(day);
    const auto doy = (153u * (m > 2u ? m - 3u : m + 9u) + 2u) / 5u + d - 1u;
    const auto doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}
SimpleDate SimpleDate::from_days_since_epoch(std::int64_t days) noexcept {
    const std::int64_t z = days + 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const auto doe = static_cast<std::uint64_t>(z - era * 146097);
    const auto yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    const std::int64_t y = static_cast<std::int64_t>(yoe) + era * 400;
    const auto doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    const auto mp = (5u * doy + 2u) / 153u;
    const auto d = static_cast<unsigned>(doy - (153u * mp + 2u) / 5u + 1u);
    const auto m = static_cast<unsigned>(mp < 10u ? mp + 3u : mp - 9u);
    return {static_cast<int>(y + (m <= 2u ? 1 : 0)), m, d};
}
SimpleDate SimpleDate::add_days(std::int64_t delta) const noexcept {
    return from_days_since_epoch(to_days_since_epoch() + delta);
}
unsigned SimpleDate::weekday_iso() const noexcept {
    const std::int64_t r = ((to_days_since_epoch() + 3) % 7 + 7) % 7;
    return static_cast<unsigned>(r + 1);
}
SimpleDate local_today() noexcept {
    SYSTEMTIME st{}; GetLocalTime(&st);
    return {static_cast<int>(st.wYear), static_cast<unsigned>(st.wMonth), static_cast<unsigned>(st.wDay)};
}
std::int64_t now_unix_ms() noexcept {
    const auto dur = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(dur).count();
}
std::string now_utc_rfc3339() {
    SYSTEMTIME st{}; GetSystemTime(&st);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
        unsigned(st.wYear), unsigned(st.wMonth), unsigned(st.wDay),
        unsigned(st.wHour), unsigned(st.wMinute), unsigned(st.wSecond), unsigned(st.wMilliseconds));
    return buf;
}
std::string recurrence_to_str(RecurrenceRule r) noexcept {
    switch (r) {
        case RecurrenceRule::Daily: return "daily";
        case RecurrenceRule::Weekdays: return "weekdays";
        case RecurrenceRule::Weekly: return "weekly";
        case RecurrenceRule::Monthly: return "monthly";
        case RecurrenceRule::Yearly: return "yearly";
        default: return "none";
    }
}
RecurrenceRule recurrence_from_loose(std::string_view s) noexcept {
    const std::string l = lower_ascii(trim_utf8(s));
    if (l == "daily") return RecurrenceRule::Daily;
    if (l == "weekdays" || l == "workdays") return RecurrenceRule::Weekdays;
    if (l == "weekly") return RecurrenceRule::Weekly;
    if (l == "monthly") return RecurrenceRule::Monthly;
    if (l == "yearly" || l == "annual" || l == "annually") return RecurrenceRule::Yearly;
    return RecurrenceRule::None;
}
bool parse_recurrence_strict(std::string_view s, RecurrenceRule& out, TodoError& err) {
    const std::string l = lower_ascii(trim_utf8(s));
    if (l == "none" || l == "clear" || l == "off") { out = RecurrenceRule::None; return true; }
    if (l == "daily") { out = RecurrenceRule::Daily; return true; }
    if (l == "weekdays" || l == "workdays") { out = RecurrenceRule::Weekdays; return true; }
    if (l == "weekly") { out = RecurrenceRule::Weekly; return true; }
    if (l == "monthly") { out = RecurrenceRule::Monthly; return true; }
    if (l == "yearly" || l == "annual" || l == "annually") { out = RecurrenceRule::Yearly; return true; }
    err = {TodoErrorCode::InvalidInput, "invalid recurrence: " + l};
    return false;
}

std::optional<SimpleDate> next_due_date(RecurrenceRule r, SimpleDate base, unsigned interval, const std::vector<std::uint8_t>& weekdays) {
    const std::int64_t step = std::max(1u, interval);
    switch (r) {
        case RecurrenceRule::None: return std::nullopt;
        case RecurrenceRule::Daily: return base.add_days(step);
        case RecurrenceRule::Weekdays: {
            SimpleDate next = base;
            std::int64_t rem = step;
            while (rem > 0) {
                next = next.add_days(1);
                const unsigned wd = next.weekday_iso();
                if (wd != 6u && wd != 7u) --rem;
            }
            return next;
        }
        case RecurrenceRule::Weekly: {
            std::vector<std::uint8_t> days;
            for (auto d : weekdays) if (d >= 1u && d <= 7u) days.push_back(d);
            std::sort(days.begin(), days.end());
            days.erase(std::unique(days.begin(), days.end()), days.end());
            if (!days.empty()) {
                const unsigned cur = base.weekday_iso();
                for (auto d : days) if (d > cur) return base.add_days(static_cast<std::int64_t>(d - cur));
                return base.add_days(static_cast<std::int64_t>(8u - cur) + (step - 1) * 7 + static_cast<std::int64_t>(days[0] - 1u));
            }
            return base.add_days(7 * step);
        }
        case RecurrenceRule::Monthly: {
            const std::int64_t total = static_cast<std::int64_t>(base.year) * 12 + (static_cast<std::int64_t>(base.month) - 1) + step;
            const int y = static_cast<int>(total / 12 - (total % 12 < 0 ? 1 : 0));
            const unsigned m = static_cast<unsigned>(((total % 12) + 12) % 12 + 1);
            return SimpleDate::from_ymd(y, m, std::min(base.day, days_in_month(y, m)));
        }
        case RecurrenceRule::Yearly: {
            const int y = base.year + static_cast<int>(step);
            return SimpleDate::from_ymd(y, base.month, std::min(base.day, days_in_month(y, base.month)));
        }
    }
    return std::nullopt;
}
bool parse_due_expr(std::string_view raw, SimpleDate today, std::string& out, TodoError& err) {
    const std::string t = trim_utf8(raw);
    if (t.empty()) { err = {TodoErrorCode::InvalidInput, "due date cannot be empty"}; return false; }
    const std::string l = lower_ascii(t);
    if (l == "today") { out = today.format_ymd(); return true; }
    if (l == "tomorrow") { out = today.add_days(1).format_ymd(); return true; }
    if (l == "yesterday") { out = today.add_days(-1).format_ymd(); return true; }
    if (l.starts_with('+')) {
        std::string_view digits = std::string_view(l).substr(1);
        if (digits.ends_with('d')) digits.remove_suffix(1);
        int days = 0;
        if (!digits.empty() && sscanf_s(std::string(digits).c_str(), "%d", &days) == 1 && days >= 0 && days <= 36500) {
            bool all_digits = std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return c >= '0' && c <= '9'; });
            if (all_digits) { out = today.add_days(days).format_ymd(); return true; }
        }
        err = {TodoErrorCode::InvalidInput, "invalid relative due date: " + t};
        return false;
    }
    if (const auto d = SimpleDate::parse_ymd(t)) { out = d->format_ymd(); return true; }
    err = {TodoErrorCode::InvalidInput, "invalid due date: " + t};
    return false;
}
bool parse_reminder_expr(std::string_view raw, std::string& out, TodoError& err) {
    const std::string t = trim_utf8(raw);
    const auto sep = t.find_first_of(" T");
    if (sep == std::string::npos) { err = {TodoErrorCode::InvalidInput, "invalid reminder format"}; return false; }
    const auto d = SimpleDate::parse_ymd(std::string_view(t).substr(0, sep));
    if (!d) { err = {TodoErrorCode::InvalidInput, "invalid reminder date"}; return false; }
    std::string time_s = trim_utf8(std::string_view(t).substr(sep + 1));
    if (time_s.ends_with('Z') || time_s.ends_with('z')) time_s.pop_back();
    unsigned hh = 0, mm = 0, ss = 0;
    const int parsed = sscanf_s(time_s.c_str(), "%2u:%2u:%2u", &hh, &mm, &ss);
    if ((parsed != 2 && parsed != 3) || hh > 23u || mm > 59u || ss > 59u) {
        err = {TodoErrorCode::InvalidInput, "invalid reminder time"};
        return false;
    }
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02u-%02u %02u:%02u", d->year, d->month, d->day, hh, mm);
    out = buf;
    return true;
}
bool parse_repeat_days(std::string_view raw, std::vector<std::uint8_t>& out, TodoError& err) {
    out.clear();
    std::string token;
    std::string s = lower_ascii(raw);
    s.push_back(',');
    for (char c : s) {
        if (c == ',' || c == ';' || c == ' ') {
            const std::string t = trim_utf8(token);
            token.clear();
            if (t.empty()) continue;
            std::uint8_t d = 0;
            if (t == "1" || t == "mon" || t == "monday") d = 1;
            else if (t == "2" || t == "tue" || t == "tuesday") d = 2;
            else if (t == "3" || t == "wed" || t == "wednesday") d = 3;
            else if (t == "4" || t == "thu" || t == "thursday") d = 4;
            else if (t == "5" || t == "fri" || t == "friday") d = 5;
            else if (t == "6" || t == "sat" || t == "saturday") d = 6;
            else if (t == "7" || t == "sun" || t == "sunday") d = 7;
            else { err = {TodoErrorCode::InvalidInput, "invalid repeat weekday: " + t}; return false; }
            out.push_back(d);
        } else token.push_back(c);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return true;
}
std::string sort_to_str(TodoSortBy s) noexcept {
    switch (s) {
        case TodoSortBy::Importance: return "importance";
        case TodoSortBy::DueDate: return "due_date";
        case TodoSortBy::MyDay: return "my_day";
        case TodoSortBy::Alphabetical: return "alphabetical";
        case TodoSortBy::CreatedAt: return "created_at";
        default: return "default";
    }
}
TodoSortBy sort_from_loose(std::string_view s) noexcept {
    const std::string l = lower_ascii(trim_utf8(s));
    if (l == "importance") return TodoSortBy::Importance;
    if (l == "due_date") return TodoSortBy::DueDate;
    if (l == "my_day") return TodoSortBy::MyDay;
    if (l == "alphabetical") return TodoSortBy::Alphabetical;
    if (l == "created_at") return TodoSortBy::CreatedAt;
    return TodoSortBy::Default;
}

namespace {
json::Json pref_to_json(const ListViewPref& p) {
    json::Json o = json::Json::object();
    o["theme_id"] = p.theme_id;
    o["sort_by"] = sort_to_str(p.sort_by);
    o["sort_asc"] = p.sort_asc;
    return o;
}
ListViewPref pref_from_json(const json::Json& v) {
    return {v.get_string("theme_id"), sort_from_loose(v.get_string("sort_by", "default")), v.get_bool("sort_asc", false)};
}
json::Json step_to_json(const TodoStep& s) {
    json::Json o = json::Json::object();
    o["id"] = s.id; o["title"] = s.title; o["completed"] = s.completed;
    return o;
}
bool step_from_json(const json::Json& v, TodoStep& out) {
    if (!v.is_object() || !v.contains("id") || !v.contains("title")) return false;
    out = {v.get_string("id"), v.get_string("title"), v.get_bool("completed", false)};
    return !out.id.empty();
}
json::Json att_to_json(const TodoAttachment& a) {
    json::Json o = json::Json::object();
    o["id"] = a.id; o["name"] = a.name; o["path"] = a.path;
    o["size_bytes"] = a.size_bytes; o["is_managed_copy"] = a.is_managed_copy; o["added_at"] = a.added_at;
    return o;
}
TodoAttachment att_from_json(const json::Json& v, std::size_t idx) {
    TodoAttachment a{};
    if (v.is_string()) {
        a.id = "att_legacy_" + std::to_string(idx);
        a.name = v.as_string();
        return a;
    }
    a.id = v.get_string("id", "att_" + std::to_string(idx));
    a.path = v.get_string("path");
    a.name = v.get_string("name");
    if (a.name.empty() && !a.path.empty()) a.name = paths::wide_to_utf8(fs::path(paths::utf8_to_wide(a.path)).filename().native());
    a.size_bytes = static_cast<std::uint64_t>(std::max<std::int64_t>(0, v.get_int("size_bytes", 0)));
    a.is_managed_copy = v.get_bool("is_managed_copy", false);
    a.added_at = v.get_int("added_at", 0);
    return a;
}
bool group_from_json(const json::Json& v, TodoListGroup& g) {
    if (!v.is_object() || !v.contains("id") || !v.contains("name")) return false;
    g = {v.get_string("id"), v.get_string("name"), v.get_string("position"), v.get_bool("collapsed", false), v.get_int("created_at", 0)};
    return !g.id.empty();
}
bool list_from_json(const json::Json& v, TodoList& l) {
    if (!v.is_object() || !v.contains("id") || !v.contains("name")) return false;
    l.id = v.get_string("id"); l.name = v.get_string("name");
    l.color = v.get_string("color", "blue"); l.icon = v.get_string("icon", "list");
    l.created_at = v.get_int("created_at", 0); l.position = v.get_string("position");
    l.theme_id = v.get_string("theme_id"); l.sort_by = sort_from_loose(v.get_string("sort_by", "default"));
    l.sort_asc = v.get_bool("sort_asc", false); l.group_id = v.get_string("group_id");
    return !l.id.empty();
}
bool task_from_json(const json::Json& v, TodoTask& t) {
    if (!v.is_object() || !v.contains("id") || !v.contains("title")) return false;
    t = {};
    t.id = v.get_string("id"); t.list_id = v.get_string("list_id", kListTasks);
    t.title = v.get_string("title"); t.note = v.get_string("note");
    t.completed = v.get_bool("completed", false); t.important = v.get_bool("important", false);
    t.in_my_day = v.get_bool("in_my_day", false); t.my_day_date = v.get_string("my_day_date");
    t.due_date = v.get_string("due_date"); t.reminder_at = v.get_string("reminder_at");
    t.reminder_dismissed_at = v.get_string("reminder_dismissed_at");
    t.recurrence = recurrence_from_loose(v.get_string("recurrence", "none"));
    t.recurrence_interval = static_cast<unsigned>(std::max<std::int64_t>(1, v.get_int("recurrence_interval", 1)));
    if (const auto* wds = v.find("recurrence_weekdays"); wds && wds->is_array()) {
        for (const auto& item : wds->as_array())
            if (item.is_number() && item.as_int() >= 1 && item.as_int() <= 7)
                t.recurrence_weekdays.push_back(static_cast<std::uint8_t>(item.as_int()));
    }
    t.assignee = v.get_string("assignee");
    if (const auto* st = v.find("steps"); st && st->is_array()) {
        for (const auto& item : st->as_array()) {
            TodoStep s;
            if (step_from_json(item, s)) t.steps.push_back(std::move(s));
        }
    }
    if (const auto* tg = v.find("tags"); tg && tg->is_array()) {
        for (const auto& item : tg->as_array())
            if (item.is_string()) t.tags.push_back(item.as_string());
    }
    if (const auto* at = v.find("attachments"); at && at->is_array()) {
        std::size_t idx = 1;
        for (const auto& item : at->as_array()) {
            auto a = att_from_json(item, idx++);
            if (!a.name.empty()) t.attachments.push_back(std::move(a));
        }
    }
    t.attached_path = v.get_string("attached_path"); t.source_app = v.get_string("source_app");
    t.created_at = v.get_int("created_at", 0); t.updated_at = v.get_int("updated_at", 0);
    if (const auto* ca = v.find("completed_at"); ca && ca->is_number()) t.completed_at = ca->as_int();
    t.position = v.get_string("position");
    return !t.id.empty();
}
} // namespace

json::Json TodoStore::group_to_json(const TodoListGroup& g) {
    json::Json o = json::Json::object();
    o["id"] = g.id; o["name"] = g.name; o["position"] = g.position;
    o["collapsed"] = g.collapsed; o["created_at"] = g.created_at;
    return o;
}
json::Json TodoStore::list_to_json(const TodoList& l) {
    json::Json o = json::Json::object();
    o["id"] = l.id; o["name"] = l.name; o["color"] = l.color; o["icon"] = l.icon;
    o["created_at"] = l.created_at; o["position"] = l.position; o["theme_id"] = l.theme_id;
    o["sort_by"] = sort_to_str(l.sort_by); o["sort_asc"] = l.sort_asc; o["group_id"] = l.group_id;
    return o;
}
json::Json TodoStore::task_to_json(const TodoTask& t) {
    json::Json o = json::Json::object();
    o["id"] = t.id; o["list_id"] = t.list_id; o["title"] = t.title; o["note"] = t.note;
    o["completed"] = t.completed; o["important"] = t.important;
    o["in_my_day"] = t.in_my_day; o["my_day_date"] = t.my_day_date;
    o["due_date"] = t.due_date; o["reminder_at"] = t.reminder_at;
    o["reminder_dismissed_at"] = t.reminder_dismissed_at;
    o["recurrence"] = recurrence_to_str(t.recurrence);
    o["recurrence_interval"] = static_cast<std::int64_t>(t.recurrence_interval);
    json::Json wds = json::Json::array();
    for (auto d : t.recurrence_weekdays) wds.as_array().emplace_back(static_cast<std::int64_t>(d));
    o["recurrence_weekdays"] = std::move(wds);
    o["assignee"] = t.assignee;
    json::Json steps = json::Json::array();
    for (const auto& s : t.steps) steps.as_array().push_back(step_to_json(s));
    o["steps"] = std::move(steps);
    json::Json tags = json::Json::array();
    for (const auto& tg : t.tags) tags.as_array().emplace_back(tg);
    o["tags"] = std::move(tags);
    o["attached_path"] = t.attached_path; o["source_app"] = t.source_app;
    o["created_at"] = t.created_at; o["updated_at"] = t.updated_at;
    o["completed_at"] = t.completed_at ? json::Json(*t.completed_at) : json::Json(nullptr);
    o["position"] = t.position;
    json::Json atts = json::Json::array();
    for (const auto& a : t.attachments) atts.as_array().push_back(att_to_json(a));
    o["attachments"] = std::move(atts);
    return o;
}

TodoDatabase TodoDatabase::from_json(const json::Json& v) {
    TodoDatabase db{};
    if (!v.is_object()) return db;
    const auto sv = v.get_int("schema_version", static_cast<std::int64_t>(kTodoSchemaVersion));
    db.schema_version = sv >= 1 ? static_cast<std::uint32_t>(sv) : kTodoSchemaVersion;
    if (const auto* gs = v.find("groups"); gs && gs->is_array())
        for (const auto& item : gs->as_array()) { TodoListGroup g; if (group_from_json(item, g)) db.groups.push_back(std::move(g)); }
    if (const auto* ls = v.find("lists"); ls && ls->is_array())
        for (const auto& item : ls->as_array()) { TodoList l; if (list_from_json(item, l)) db.lists.push_back(std::move(l)); }
    if (const auto* ts = v.find("tasks"); ts && ts->is_array())
        for (const auto& item : ts->as_array()) { TodoTask t; if (task_from_json(item, t)) db.tasks.push_back(std::move(t)); }
    if (const auto* vp = v.find("view_prefs"); vp && vp->is_object())
        for (const auto& [k, val] : vp->as_object()) db.view_prefs[k] = pref_from_json(val);
    return db;
}
json::Json TodoDatabase::to_json() const {
    json::Json o = json::Json::object();
    o["schema_version"] = static_cast<std::int64_t>(schema_version);
    json::Json gs = json::Json::array(), ls = json::Json::array(), ts = json::Json::array(), vp = json::Json::object();
    for (const auto& g : groups) gs.as_array().push_back(TodoStore::group_to_json(g));
    for (const auto& l : lists) ls.as_array().push_back(TodoStore::list_to_json(l));
    for (const auto& t : tasks) ts.as_array().push_back(TodoStore::task_to_json(t));
    for (const auto& [k, p] : view_prefs) vp[k] = pref_to_json(p);
    o["groups"] = std::move(gs); o["lists"] = std::move(ls); o["tasks"] = std::move(ts); o["view_prefs"] = std::move(vp);
    return o;
}
bool WalRecord::from_json(const json::Json& v, WalRecord& out) {
    if (!v.is_object()) return false;
    out = {}; out.op = v.get_string("op");
    if (out.op == "upsert_group") return v.contains("group") && group_from_json(v.at_or_null("group"), out.group);
    if (out.op == "delete_group") { out.target_id = v.get_string("group_id"); return !out.target_id.empty(); }
    if (out.op == "upsert_list") return v.contains("list") && list_from_json(v.at_or_null("list"), out.list);
    if (out.op == "delete_list") { out.target_id = v.get_string("list_id"); return !out.target_id.empty(); }
    if (out.op == "delete_list_with_tasks") {
        out.target_id = v.get_string("list_id"); out.delete_tasks = v.get_bool("delete_tasks", false);
        return !out.target_id.empty();
    }
    if (out.op == "upsert_task") return v.contains("task") && task_from_json(v.at_or_null("task"), out.task);
    if (out.op == "delete_task") { out.target_id = v.get_string("task_id"); return !out.target_id.empty(); }
    if (out.op == "upsert_view_pref") {
        out.target_id = v.get_string("view_id");
        if (out.target_id.empty() || !v.contains("pref")) return false;
        out.pref = pref_from_json(v.at_or_null("pref"));
        return true;
    }
    if (out.op == "replace_all" && v.contains("db") && v.at_or_null("db").is_object()) {
        out.db = TodoDatabase::from_json(v.at_or_null("db"));
        return true;
    }
    return false;
}
json::Json WalRecord::to_json() const {
    json::Json o = json::Json::object();
    o["op"] = op;
    if (op == "upsert_group") o["group"] = TodoStore::group_to_json(group);
    else if (op == "delete_group") o["group_id"] = target_id;
    else if (op == "upsert_list") o["list"] = TodoStore::list_to_json(list);
    else if (op == "delete_list") o["list_id"] = target_id;
    else if (op == "delete_list_with_tasks") { o["list_id"] = target_id; o["delete_tasks"] = delete_tasks; }
    else if (op == "upsert_task") o["task"] = TodoStore::task_to_json(task);
    else if (op == "delete_task") o["task_id"] = target_id;
    else if (op == "upsert_view_pref") { o["view_id"] = target_id; o["pref"] = pref_to_json(pref); }
    else if (op == "replace_all") o["db"] = db.to_json();
    return o;
}

void TodoStore::apply_wal_record(TodoDatabase& db, const WalRecord& rec) {
    if (rec.op == "upsert_group") {
        auto it = std::find_if(db.groups.begin(), db.groups.end(), [&](const auto& g) { return g.id == rec.group.id; });
        if (it != db.groups.end()) *it = rec.group; else db.groups.push_back(rec.group);
    } else if (rec.op == "delete_group") {
        std::erase_if(db.groups, [&](const auto& g) { return g.id == rec.target_id; });
        for (auto& l : db.lists) if (l.group_id == rec.target_id) l.group_id.clear();
    } else if (rec.op == "upsert_list") {
        auto it = std::find_if(db.lists.begin(), db.lists.end(), [&](const auto& l) { return l.id == rec.list.id; });
        if (it != db.lists.end()) *it = rec.list; else db.lists.push_back(rec.list);
    } else if (rec.op == "delete_list" || rec.op == "delete_list_with_tasks") {
        std::erase_if(db.lists, [&](const auto& l) { return l.id == rec.target_id; });
        if (rec.op == "delete_list_with_tasks" && rec.delete_tasks) {
            std::erase_if(db.tasks, [&](const auto& t) { return t.list_id == rec.target_id; });
        } else {
            for (auto& t : db.tasks) if (t.list_id == rec.target_id) t.list_id = std::string(kListTasks);
        }
    } else if (rec.op == "upsert_task") {
        auto it = std::find_if(db.tasks.begin(), db.tasks.end(), [&](const auto& t) { return t.id == rec.task.id; });
        if (it != db.tasks.end()) *it = rec.task; else db.tasks.push_back(rec.task);
    } else if (rec.op == "delete_task") {
        std::erase_if(db.tasks, [&](const auto& t) { return t.id == rec.target_id; });
    } else if (rec.op == "upsert_view_pref") {
        db.view_prefs[rec.target_id] = rec.pref;
    } else if (rec.op == "replace_all") {
        db = rec.db;
    }
}

TodoStore::TodoStore(fs::path data_dir)
    : data_dir_(std::move(data_dir)),
      snapshot_path_(data_dir_ / L"todo.db.json"),
      wal_path_(data_dir_ / L"todo.wal.jsonl") {}

TodoStore::DiskSig TodoStore::compute_sig() const noexcept {
    DiskSig s{};
    paths::get_regular_file_write_time(snapshot_path_, s.snap_mtime);
    paths::get_regular_file_write_time(wal_path_, s.wal_mtime);
    std::error_code ec;
    if (fs::is_regular_file(snapshot_path_, ec)) s.snap_size = fs::file_size(snapshot_path_, ec);
    ec.clear();
    if (fs::is_regular_file(wal_path_, ec)) s.wal_size = fs::file_size(wal_path_, ec);
    return s;
}

bool TodoStore::load_from_disk_locked(TodoDatabase& out_db, std::size_t& out_replayed, bool& out_recovered, TodoError& err, bool readonly) const {
    out_db = {}; out_replayed = 0; out_recovered = false;
    const fs::path bak_path(snapshot_path_.native() + L".bak");
    auto try_load = [](const fs::path& p, TodoDatabase& dst, bool& corrupt) -> bool {
        corrupt = false;
        std::error_code ec;
        if (!fs::is_regular_file(p, ec)) return false;
        std::string raw;
        if (!read_small_file(p, raw)) { corrupt = true; return false; }
        json::Json parsed; std::string perr;
        if (!json::parse_json(raw, parsed, perr) || !parsed.is_object()) { corrupt = true; return false; }
        dst = TodoDatabase::from_json(parsed);
        return true;
    };
    bool corrupt = false;
    if (!try_load(snapshot_path_, out_db, corrupt)) {
        if (corrupt && !readonly) quarantine_corrupt(snapshot_path_);
        bool bak_corrupt = false;
        if (try_load(bak_path, out_db, bak_corrupt)) out_recovered = true;
    }
    std::error_code ec;
    if (fs::is_regular_file(wal_path_, ec)) {
        std::string wal_raw;
        if (read_small_file(wal_path_, wal_raw)) {
            std::istringstream iss(wal_raw);
            std::string line;
            while (std::getline(iss, line)) {
                const std::string t = trim_utf8(line);
                if (t.empty()) continue;
                json::Json val; std::string perr;
                if (!json::parse_json(t, val, perr)) continue;
                WalRecord rec;
                if (WalRecord::from_json(val, rec)) { apply_wal_record(out_db, rec); ++out_replayed; }
            }
        }
    }
    for (auto& task : out_db.tasks) {
        task.title = normalize_line_breaks(task.title);
        task.note = normalize_line_breaks(task.note);
    }
    err = {};
    return true;
}

bool TodoStore::load_compacted_readonly(const fs::path& todo_dir, TodoDatabase& out_db) {
    out_db = {};
    std::error_code ec;
    if (!paths::safe_store(todo_dir)) return false;
    const fs::path snap = todo_dir / L"todo.db.json";
    const fs::path bak = todo_dir / L"todo.db.json.bak";
    const fs::path wal = todo_dir / L"todo.wal.jsonl";
    const bool has_snap = fs::is_regular_file(snap, ec); ec.clear();
    const bool has_bak = fs::is_regular_file(bak, ec); ec.clear();
    const bool has_wal = fs::is_regular_file(wal, ec) && fs::file_size(wal, ec) > 0u;
    if (!has_snap && !has_bak && !has_wal) return false;
    TodoStore s(todo_dir);
    std::size_t replayed = 0; bool recovered = false; TodoError err;
    return s.load_from_disk_locked(out_db, replayed, recovered, err, true);
}

bool TodoStore::open(TodoError& err) {
    err = {};
    if (!paths::safe_store(data_dir_)) { err = {TodoErrorCode::InvalidInput, "unsafe store path"}; return false; }
    LockGuard lock;
    if (!lock.acquire(data_dir_, 2000u, err)) return false;
    bool recovered = false;
    if (!load_from_disk_locked(db_, wal_entries_, recovered, err)) return false;
    if (recovered) {
        const fs::path bak_path(snapshot_path_.native() + L".bak");
        std::string bak_raw;
        if (read_small_file(bak_path, bak_raw)) (void)paths::atomic_write_utf8(snapshot_path_, bak_raw);
    }
    last_sig_ = compute_sig();
    return true;
}

bool TodoStore::compact_locked(bool backup_existing, TodoError& err) {
    if (backup_existing) {
        std::error_code ec;
        if (fs::is_regular_file(snapshot_path_, ec) && fs::file_size(snapshot_path_, ec) > 0u) {
            std::string existing;
            if (read_small_file(snapshot_path_, existing))
                (void)paths::atomic_write_utf8(fs::path(snapshot_path_.native() + L".bak"), existing);
        }
    }
    if (!paths::atomic_write_utf8(snapshot_path_, db_.to_json().dump(2))) {
        err = {TodoErrorCode::StorageError, "write todo snapshot failed"};
        return false;
    }
    if (!paths::atomic_write_utf8(wal_path_, "")) {
        err = {TodoErrorCode::StorageError, "truncate todo wal failed"};
        return false;
    }
    wal_entries_ = 0;
    last_sig_ = compute_sig();
    return true;
}

bool TodoStore::commit_records_locked(const std::vector<WalRecord>& records, bool recovered, TodoError& err) {
    if (!records.empty()) {
        std::string payload;
        for (const auto& r : records) { payload.append(r.to_json().dump()); payload.push_back('\n'); }
        coop::foundation::UniqueHandle f(CreateFileW(
            wal_path_.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!f) { err = {TodoErrorCode::StorageError, "open todo wal failed"}; return false; }
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(f.get(), &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0 ||
            info.nNumberOfLinks > 1u) {
            err = {TodoErrorCode::StorageError, "unsafe todo wal handle"};
            return false;
        }
        DWORD written = 0;
        if (!WriteFile(f.get(), payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) ||
            written != payload.size() || !FlushFileBuffers(f.get())) {
            err = {TodoErrorCode::StorageError, "append todo wal failed"};
            return false;
        }
        wal_entries_ += records.size();
    }
    last_sig_ = compute_sig();
    if (wal_entries_ >= kTodoWalCompactThreshold || recovered) return compact_locked(!recovered, err);
    return true;
}

bool TodoStore::reload_if_changed_locked(bool& recovered, TodoError& err) {
    recovered = false;
    if (compute_sig() != last_sig_) return load_from_disk_locked(db_, wal_entries_, recovered, err);
    return true;
}

bool TodoStore::compact_now(bool backup_existing, TodoError& err) {
    if (!paths::safe_store(data_dir_)) { err = {TodoErrorCode::InvalidInput, "unsafe store path"}; return false; }
    LockGuard lock;
    if (!lock.acquire(data_dir_, 2000u, err)) return false;
    bool recovered = false;
    if (!reload_if_changed_locked(recovered, err)) return false;
    return compact_locked(backup_existing, err);
}

bool TodoStore::replace_all(const TodoDatabase& next_db, TodoError& err) {
    if (!paths::safe_store(data_dir_)) { err = {TodoErrorCode::InvalidInput, "unsafe store path"}; return false; }
    LockGuard lock;
    if (!lock.acquire(data_dir_, 2000u, err)) return false;
    db_ = next_db;
    return compact_locked(true, err);
}

} // namespace coop::todo_sync

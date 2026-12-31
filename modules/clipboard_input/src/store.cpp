// Purpose: crash-atomic clip eviction, cursor queries and phrase persistence
// Entry: Store
// Layer: L4
// Thread: dedicated connections for history, UI and each background reader
// Ownership: SQLite holds blobs, only selected bodies cross the API
// License: GPL-3.0
#include "core.h"
#include "summarizer.h"
#include "thumb_wic.h"
#include <charconv>
#include <cstdio>
#include <shlobj.h>
#include <limits>

namespace coop::clipboard_input {
namespace {
void sql(int rc) { check(rc == SQLITE_OK); }
struct Stmt {
    sqlite3_stmt* s{};
    Stmt(sqlite3* db, const char* query) { sql(sqlite3_prepare_v2(db, query, -1, &s, nullptr)); }
    ~Stmt() { sqlite3_finalize(s); }
    Stmt(const Stmt&) = delete;
    void setParameter(int i, Id n) { sql(sqlite3_bind_int64(s, i, n)); }
    void setParameter(int i, std::string_view v) {
        sql(sqlite3_bind_text(s, i, v.empty() ? "" : v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT));
    }
    void blob(int i, const std::string& v) {
        sql(sqlite3_bind_blob(s, i, v.data(), static_cast<int>(v.size()), SQLITE_STATIC));
    }
    bool row() {
        const int rc = sqlite3_step(s);
        if (rc == SQLITE_ROW) return true;
        check(rc == SQLITE_DONE);
        return false;
    }
    Id integer(int i = 0) const { return sqlite3_column_int64(s, i); }
    std::string text(int i = 0) const {
        const auto* p = reinterpret_cast<const char*>(sqlite3_column_text(s, i));
        check(p != nullptr);
        return {p, static_cast<size_t>(sqlite3_column_bytes(s, i))};
    }
    std::string bytes(int i) const {
        if (!sqlite3_column_bytes(s, i)) return {};
        const auto* p = static_cast<const char*>(sqlite3_column_blob(s, i));
        check(p != nullptr);
        return {p, static_cast<size_t>(sqlite3_column_bytes(s, i))};
    }
};
void enableForeignKeys(sqlite3* db) {
    sql(sqlite3_exec(db, "PRAGMA foreign_keys=ON;", nullptr, nullptr, nullptr));
    Stmt state(db, "PRAGMA foreign_keys");
    check(state.row() && state.integer() == 1);
}
struct Write {
    const Store& store;
    bool done = false;
    explicit Write(const Store& st) : store(st) { store.exec("BEGIN IMMEDIATE"); }
    void commit() { store.exec("COMMIT"); done = true; }
    ~Write() { if (!done) sqlite3_exec(store.db(), "ROLLBACK", nullptr, nullptr, nullptr); }
};
constexpr auto prune = R"sql(
DELETE FROM clips WHERE pin=0 AND grp='' AND seq <=
 (SELECT seq FROM clips WHERE pin=0 AND grp='' ORDER BY seq DESC LIMIT 1 OFFSET 5000)
)sql";
TextExpanderRule ruleFrom(const Object& o) {
    TextExpanderRule rule;
    rule.id = o.field("id", 80);
    rule.trigger = o.field("trigger", 256);
    rule.replacement = o.field("replacement", 16384);
    require(rule.trigger.find_first_of("\r\n\t") == std::string::npos);
    require(detail::utf8ToUtf16(rule.trigger).size() <= TextExpanderMatcher::kMaxBufferLength);
    rule.label = o.field("label", 256, false);
    rule.hitCount = static_cast<uint32_t>(o.number("hitCount", 0));
    rule.enabled = o.flag("enabled", true);
    const Id mode = o.number("mode", 0);
    require(mode == 0 || mode == 1);
    rule.mode = static_cast<TriggerMode>(mode);
    rule.caseSensitive = o.flag("caseSensitive", false);
    rule.fullwidthSensitive = o.flag("fullwidthSensitive", false);
    rule.keepDelimiter = o.flag("keepDelimiter", true);
    return rule;
}
constexpr auto macros = R"(["{{date}}","{{date_compact}}","{{date_slash}}","{{time}}","{{time_sec}}","{{datetime}}","{{weekday}}","{{date+1d}}","{{date-1d}}","{{clipboard}}","{{clipboard_trim}}","{{cursor}}","{{uuid}}","{{timestamp}}","{{user}}"])";
}
std::filesystem::path dataPath() {
    std::wstring exe(32768, 0);
    const auto n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    check(n && n < exe.size());
    exe.resize(n);
    auto dir = std::filesystem::path(exe).parent_path();
    if (std::filesystem::is_regular_file(dir / L"portable.flag")) dir /= L"data";
    else {
        PWSTR app{};
        check(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &app)));
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owner(app, CoTaskMemFree);
        dir = std::filesystem::path(app) / L"CoopTools";
    }
    std::filesystem::create_directories(dir);
    return dir / L"clipboard.sqlite3";
}
Store::Store(const std::filesystem::path& file) {
    sqlite3* raw{};
    const int rc = sqlite3_open16(file.c_str(), &raw);
    handle.reset(raw);
    sql(rc);
    sql(sqlite3_busy_timeout(db(), 200));
    enableForeignKeys(db());
    exec(R"sql(
        PRAGMA encoding='UTF-8';
        PRAGMA auto_vacuum=INCREMENTAL;
        PRAGMA temp_store=MEMORY;
        PRAGMA cache_size=-1024;
        PRAGMA mmap_size=0;
        PRAGMA journal_mode=WAL;
        PRAGMA journal_size_limit=8388608;
        PRAGMA wal_autocheckpoint=512;
        PRAGMA synchronous=FULL;
        PRAGMA secure_delete=ON;
        PRAGMA trusted_schema=OFF;
        CREATE TABLE IF NOT EXISTS clips(
          id INTEGER PRIMARY KEY AUTOINCREMENT, seq INTEGER UNIQUE NOT NULL, stamp INTEGER NOT NULL,
          kind TEXT NOT NULL, preview TEXT NOT NULL, fingerprint INTEGER NOT NULL, body BLOB NOT NULL,
          name TEXT DEFAULT '' NOT NULL, pin INTEGER DEFAULT 0 NOT NULL, grp TEXT DEFAULT '' NOT NULL);
        CREATE INDEX IF NOT EXISTS transient ON clips(seq) WHERE pin=0 AND grp='';
        CREATE INDEX IF NOT EXISTS duplicates ON clips(fingerprint);
        DROP INDEX IF EXISTS timeline;
        CREATE INDEX IF NOT EXISTS timeline_cover ON clips(pin DESC, seq DESC, kind, stamp, name, grp, preview);
        CREATE TABLE IF NOT EXISTS rich(id INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE,
          html BLOB NOT NULL, rtf BLOB NOT NULL);
        CREATE TABLE IF NOT EXISTS thumbs(id INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE,
          width INTEGER NOT NULL, height INTEGER NOT NULL, png BLOB NOT NULL);
        CREATE TABLE IF NOT EXISTS file_meta(id INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE,
          fileCount INTEGER NOT NULL, parentDir TEXT NOT NULL);
    )sql");
    Write tx(*this);
    bool fresh{};
    {
        Stmt existing(db(), "SELECT 1 FROM sqlite_master WHERE type='table' AND name='rules'");
        fresh = !existing.row();
    }
    if (fresh) exec(R"sql(
        CREATE TABLE rules(id TEXT PRIMARY KEY, value TEXT NOT NULL);
        INSERT INTO rules(id,value)
          SELECT 'seed.'||token,json_object('id','seed.'||token,'trigger',';'||token,
                 'replacement','{{'||token||'}}','hitCount',0,'enabled',json('true'))
          FROM (SELECT 'date' token UNION ALL SELECT 'time' UNION ALL SELECT 'uuid');
    )sql");
    tx.commit();
}
void Store::exec(const char* query) const { sql(sqlite3_exec(db(), query, nullptr, nullptr, nullptr)); }
void Store::reclaim(int maxPages, bool checkpoint) noexcept {
    if (!db()) return;
    if (maxPages > 0) {
        char cmd[48]{};
        const int n = std::snprintf(cmd, sizeof(cmd), "PRAGMA incremental_vacuum(%d);", maxPages);
        if (n > 0) (void)sqlite3_exec(db(), cmd, nullptr, nullptr, nullptr);
    }
    if (checkpoint) (void)sqlite3_exec(db(), "PRAGMA wal_checkpoint(PASSIVE);", nullptr, nullptr, nullptr);
    (void)sqlite3_db_release_memory(db());
}
Object::Object(sqlite3* db, std::string_view json) {
    require(!json.empty() && json.size() <= maxPayload && json.find('\0') == json.npos);
    require(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, json.data(), static_cast<int>(json.size()), nullptr, 0) > 0);
    Stmt valid(db, "SELECT CASE WHEN json_valid(?) THEN json_type(?)='object' ELSE 0 END");
    valid.setParameter(1, json);
    valid.setParameter(2, json);
    require(valid.row() && valid.integer() == 1);
    Stmt st(db, "SELECT key,type,coalesce(value,'') FROM json_each(?)");
    st.setParameter(1, json);
    while (st.row()) {
        auto key = st.text();
        auto val = st.text(2);
        require(values.size() < 32 && key.find('\0') == key.npos && val.find('\0') == val.npos);
        require(values.emplace(key, Value{st.text(1), std::move(val)}).second);
    }
}
std::string Object::field(std::string_view key, size_t max, bool required, std::string_view type) const {
    auto it = values.find(key);
    if (!required && it == values.end()) return {};
    require(it != values.end() && it->second.type == type && it->second.data.size() <= max);
    require(!required || !it->second.data.empty());
    return it->second.data;
}
Id Object::number(std::string_view key, Id fallback) const {
    if (!values.contains(key)) return fallback;
    const auto val = field(key, 20, true, "integer");
    Id result{};
    const auto end = val.data() + val.size();
    auto parsed = std::from_chars(val.data(), end, result);
    require(parsed.ec == std::errc{} && parsed.ptr == end);
    return result;
}
bool Object::flag(std::string_view key, bool fallback) const {
    auto it = values.find(key);
    if (it == values.end()) return fallback;
    require(it->second.type == "true" || it->second.type == "false");
    return it->second.type == "true";
}
Id Store::add(const Clip& clip) {
    require(!clip.bytes.empty() && clip.bytes.size() <= maxBlob && clip.preview.size() <= 2048);
    require(clip.html.size() <= maxBlob && clip.rtf.size() <= maxBlob);
    require(clip.kind == "text" || clip.kind == "files" || clip.kind == "png" || clip.kind == "dib" ||
            clip.kind == "html" || clip.kind == "rtf");
    uint32_t fp = 0;
    for (const unsigned char ch : clip.bytes) fp = fp * 131u + ch;
    const Id fingerprint = static_cast<Id>(fp);
    Write tx(*this);
    Id id = 0;
    {
        Stmt same(db(), "SELECT c.id,c.seq=(SELECT max(seq) FROM clips) FROM clips c LEFT JOIN rich r ON r.id=c.id "
            "WHERE fingerprint=? AND kind=? AND body=? AND coalesce(html,x'')=? AND coalesce(rtf,x'')=? LIMIT 1");
        same.setParameter(1, fingerprint);
        same.setParameter(2, clip.kind);
        same.blob(3, clip.bytes);
        same.blob(4, clip.html);
        same.blob(5, clip.rtf);
        if (same.row()) {
            id = same.integer();
            // The fingerprint only narrows candidates. The SQL blob comparison
            // above must match exactly, including image format and metadata.
            if ((clip.kind == "png" || clip.kind == "dib") && same.integer(1)) return id;
        }
    }
    if (id) {
        Stmt touch(db(), "UPDATE clips SET stamp=?1,seq=(SELECT max(seq)+1 FROM clips),"
            "preview=CASE WHEN kind IN ('files','html','rtf') THEN ?3 ELSE preview END WHERE id=?2");
        touch.setParameter(1, std::time(nullptr));
        touch.setParameter(2, id);
        touch.setParameter(3, clip.preview);
        touch.row();
    } else {
        Stmt add(db(), "INSERT INTO clips(stamp,kind,preview,fingerprint,body,seq) "
            "VALUES(?,?,?,?,?,(SELECT coalesce(max(seq),0)+1 FROM clips))");
        add.setParameter(1, std::time(nullptr));
        add.setParameter(2, clip.kind);
        add.setParameter(3, clip.preview);
        add.setParameter(4, fingerprint);
        add.blob(5, clip.bytes);
        add.row();
        id = sqlite3_last_insert_rowid(db());
        if (!clip.html.empty() || !clip.rtf.empty()) {
            Stmt extra(db(), "INSERT INTO rich VALUES(?,?,?)");
            extra.setParameter(1, id);
            extra.blob(2, clip.html);
            extra.blob(3, clip.rtf);
            extra.row();
        }
        exec(prune);
    }
    tx.commit();
    return id;
}
namespace {
void cacheFiles(sqlite3* db, Id id, const FileSummary& files) {
    Stmt st(db, "INSERT INTO file_meta(id,fileCount,parentDir) "
                "SELECT id,?2,?3 FROM clips WHERE id=?1 AND kind='files' ON CONFLICT(id) DO NOTHING");
    st.setParameter(1, id);
    st.setParameter(2, files.fileCount);
    st.setParameter(3, files.parentDir);
    st.row();
}
bool cacheThumb(sqlite3* db, Id id, Dimensions size, const std::string& png) noexcept {
    try {
        Stmt st(db, "INSERT INTO thumbs(id,width,height,png) "
                    "SELECT id,?2,?3,?4 FROM clips WHERE id=?1 AND kind IN ('png','dib') "
                    "ON CONFLICT(id) DO NOTHING");
        st.setParameter(1, id);
        st.setParameter(2, size.width);
        st.setParameter(3, size.height);
        st.blob(4, png);
        st.row();
        if (sqlite3_changes(db)) return true;
        Stmt exists(db, "SELECT 1 FROM thumbs WHERE id=?");
        exists.setParameter(1, id);
        return exists.row();
    } catch (...) { return false; }
}
}
void Store::record(Clip& item, bool canDecode) {
    FileSummary files;
    try {
        if (item.kind == "files") {
            files = summarizeFiles(item.bytes, item.validatedFileCount);
            item.preview = filePreview(files.firstFileName);
        } else if (item.kind == "html" || item.kind == "rtf") {
            auto summary = summarizeText(item.kind, item.bytes, item.bytes.size());
            if (!summary.text.empty()) item.preview = listPreview(summary.text);
        }
    } catch (...) { /* Keep the capture's fallback and original bytes. */ }
    const auto id = add(item);
    if (id <= 0) return;
    // add has committed (or rolled back its no-op transaction for a latest duplicate).
    try {
        if (files.fileCount) cacheFiles(db(), id, files);
        if (!canDecode || (item.kind != "png" && item.kind != "dib")) return;
        {
            Stmt exists(db(), "SELECT 1 FROM thumbs WHERE id=?");
            exists.setParameter(1, id);
            if (exists.row()) return;
        }
        ImageSlot slot(nullptr);
        PreviewImage image(item);
        cacheThumb(db(), id, image.size, image.png(160));
    } catch (...) { /* Derived data can be retried on detail or the next copy. */ }
}
Clip Store::get(Id id) const {
    Stmt st(db(), "SELECT kind,preview,body,html,rtf FROM clips LEFT JOIN rich USING(id) "
                  "WHERE id=? AND length(body) BETWEEN 1 AND ?");
    st.setParameter(1, id);
    st.setParameter(2, maxBlob);
    require(id > 0 && st.row());
    return {st.text(), st.text(1), st.bytes(2), st.bytes(3), st.bytes(4)};
}
void Store::update(std::string_view op, const Object& o) {
    Write tx(*this);
    Stmt st(db(), op == "rename" ? "UPDATE clips SET name=? WHERE id=?" :
        op == "pin" ? "UPDATE clips SET pin=? WHERE id=?" : "UPDATE clips SET grp=? WHERE id=?");
    if (op == "pin") {
        require(o.values.contains("pinned"));
        st.setParameter(1, o.flag("pinned", false));
    } else {
        const auto key = op == "rename" ? "name" : "group";
        require(o.values.contains(key));
        st.setParameter(1, o.field(key, 256, false));
    }
    st.setParameter(2, o.number("id"));
    st.row();
    require(sqlite3_changes(db()) == 1);
    if (op != "rename") exec(prune);
    tx.commit();
}
std::vector<Id> Store::remove(const Object& o) {
    const bool single = o.values.contains("id");
    require(single != o.values.contains("ids"));
    std::vector<Id> ids;
    if (single) {
        const Id id = o.number("id");
        require(id > 0);
        ids.push_back(id);
    } else {
        Stmt input(db(), "SELECT type,value FROM json_each(?) LIMIT 1001");
        input.setParameter(1, o.field("ids", maxPayload, true, "array"));
        while (input.row()) {
            // Out-of-range JSON integers may be surfaced as a REAL by SQLite.
            require(input.text() == "integer" && sqlite3_column_type(input.s, 1) == SQLITE_INTEGER &&
                    input.integer(1) > 0 && ids.size() < 1000);
            ids.push_back(input.integer(1));
        }
        require(!ids.empty());
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    }
    Write tx(*this);
    Stmt erase(db(), "DELETE FROM clips WHERE id=?");
    for (const Id id : ids) {
        erase.setParameter(1, id);
        erase.row();
        sql(sqlite3_reset(erase.s));
    }
    tx.commit();
    if (ids.size() >= 16) reclaim(64, false);
    // Include already-evicted IDs so a repeated delete also purges stale queue entries.
    return ids;
}
namespace {
Id localMidnightEpoch() {
    SYSTEMTIME local{}, utc{};
    GetLocalTime(&local);
    local.wHour = local.wMinute = local.wSecond = local.wMilliseconds = 0;
    FILETIME stamp{};
    check(TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc) && SystemTimeToFileTime(&utc, &stamp));
    const Id ticks = (static_cast<Id>(stamp.dwHighDateTime) << 32) | stamp.dwLowDateTime;
    return ticks / 10'000'000 - 11'644'473'600LL;
}
}
void Store::clear(const Object& o) {
    const auto scope = o.field("scope", 8);
    const auto format = o.field("format", 5);
    require(scope == "all" || scope == "1h" || scope == "today" || scope == "older_7d");
    require(format == "all" || format == "text" || format == "image" || format == "files");
    const Id now = std::time(nullptr);
    check(now >= 0);
    Id cutoff{};
    if (scope == "1h") cutoff = now - 3600;
    if (scope == "today") cutoff = localMidnightEpoch();
    if (scope == "older_7d") cutoff = now - 604800;
    Write tx(*this);
    Stmt erase(db(), R"sql(
        DELETE FROM clips WHERE pin = 0
          AND (?1='all' OR (?1 IN ('today','1h') AND stamp >= ?2) OR (?1='older_7d' AND stamp < ?2))
          AND (?3='all' OR (?3='text' AND kind IN ('text','html','rtf'))
                        OR (?3='image' AND kind IN ('png','dib')) OR (?3='files' AND kind='files'))
    )sql");
    erase.setParameter(1, scope);
    erase.setParameter(2, cutoff);
    erase.setParameter(3, format);
    erase.row();
    tx.commit();
    reclaim(128, false);
}
std::vector<Id> Store::missing(const Queue& queued) const {
    std::vector<Id> stale;
    if (!queued.total()) return stale;
    // Bound the lookup by the 1000-item queue, irrespective of pinned history size.
    Stmt exists(db(), "SELECT 1 FROM clips WHERE id=?");
    for (auto* entries : {&queued.ids, &queued.consumed}) {
        for (Id id : *entries) {
            exists.setParameter(1, id);
            if (!exists.row()) stale.push_back(id);
            sql(sqlite3_reset(exists.s));
        }
    }
    std::sort(stale.begin(), stale.end());
    return stale;
}
std::string Store::page(const Object& o, const Queue& queue) const {
    return Page(o).render(db(), queue);
}
Page::Page(const Object& o)
    : limit(o.number("limit", 40)), cursor(o.number("cursor", 0)), query(o.field("q", 512, false)),
      filter(o.values.contains("filter") ? o.field("filter", 6) : "all") {
    require(filter == "all" || filter == "text" || filter == "image" || filter == "files" || filter == "pinned");
    require(limit >= 1 && limit <= 100 && cursor >= 0);
}
std::string Page::read(const std::string& file, const Queue& queue, HANDLE cancel) const {
    sqlite3* raw{};
    const auto result = sqlite3_open_v2(file.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> connection(raw, sqlite3_close);
    sql(result);
    sql(sqlite3_busy_timeout(raw, 200));
    sql(sqlite3_exec(raw, "PRAGMA trusted_schema=OFF; PRAGMA temp_store=MEMORY; PRAGMA cache_size=-512; PRAGMA mmap_size=0;", nullptr, nullptr, nullptr));
    sqlite3_progress_handler(raw, 256, [](void* stop) -> int {
        return WaitForSingleObject(stop, 0) != WAIT_TIMEOUT;
    }, cancel);
    return render(raw, queue);
}
std::string Page::render(sqlite3* db, const Queue& queue) const {
    // The ordinary history statement never references body, including on the lookahead row.
    // Encode the pin partition in a JSON-safe integer, preserving unpinned cursors.
    constexpr Id pinBit = Id{1} << 52;
    std::string statement = R"sql(SELECT seq + pin * 4503599627370496,
        CASE
          WHEN kind IN ('png','dib') AND t.id IS NOT NULL THEN
            json_object('id',c.id,'kind',kind,'preview',preview,'name',name,
            'pinned',json(CASE WHEN pin THEN 'true' ELSE 'false' END),'group',grp,'time',stamp,
            'width',t.width,'height',t.height,'hasThumb',json('true'))
          WHEN kind IN ('png','dib') THEN
            json_object('id',c.id,'kind',kind,'preview',preview,'name',name,
            'pinned',json(CASE WHEN pin THEN 'true' ELSE 'false' END),'group',grp,'time',stamp,
            'hasThumb',json('false'))
          WHEN kind='files' AND f.id IS NOT NULL AND length(CAST(f.parentDir AS BLOB))<=2048 THEN
            json_object('id',c.id,'kind',kind,'preview',preview,'name',name,
            'pinned',json(CASE WHEN pin THEN 'true' ELSE 'false' END),'group',grp,'time',stamp,
            'fileCount',f.fileCount,'parentDir',f.parentDir)
          WHEN kind='files' AND f.id IS NOT NULL THEN
            json_object('id',c.id,'kind',kind,'preview',preview,'name',name,
            'pinned',json(CASE WHEN pin THEN 'true' ELSE 'false' END),'group',grp,'time',stamp,
            'fileCount',f.fileCount)
          ELSE
            json_object('id',c.id,'kind',kind,'preview',preview,'name',name,
            'pinned',json(CASE WHEN pin THEN 'true' ELSE 'false' END),'group',grp,'time',stamp)
        END
        FROM clips c LEFT JOIN thumbs t ON t.id=c.id LEFT JOIN file_meta f ON f.id=c.id
        WHERE (pin,seq)<(?4,?1))sql";
    // Apply only fixed predicates before the cursor lookahead. Never interpolate request text.
    if (filter == "text") statement += " AND kind IN ('text','html','rtf')";
    else if (filter == "image") statement += " AND kind IN ('png','dib')";
    else if (filter == "files") statement += " AND kind='files'";
    else if (filter == "pinned") statement += " AND pin=1";
    if (!query.empty()) {
        if (filter == "image" || filter == "files")
            statement += " AND (instr(name,?2) OR instr(preview,?2))";
        else
            statement += " AND (instr(name,?2) OR instr(preview,?2)"
                         " OR (kind='text' AND instr(CAST(body AS TEXT),?2)))";
    }
    statement += " ORDER BY pin DESC, seq DESC LIMIT ?3";
    Stmt st(db, statement.c_str());
    st.setParameter(1, cursor ? cursor % pinBit : pinBit);
    st.setParameter(4, !cursor || cursor >= pinBit ? 1 : 0);
    if (!query.empty()) st.setParameter(2, query);
    st.setParameter(3, limit + 1);
    Id last{}, next{}, count{};
    std::string out;
    out.reserve(static_cast<size_t>(limit) * 256 + queue.ids.size() * 12 + 64);
    out = R"({"items":[)";
    while (st.row()) {
        if (count == limit) { next = last; break; }
        auto item = st.text(1);
        if (out.size() + item.size() > maxPayload - 32768) { next = last; break; }
        if (count++) out += ',';
        last = st.integer();
        out += item;
    }
    out += "],\"next\":" + std::to_string(next) + ",\"queue\":[";
    bool comma = false;
    for (auto id : queue.ids) {
        if (comma) out += ',';
        out += std::to_string(id);
        comma = true;
    }
    return out + "]}";
}
Detail::Detail(const Object& request)
    : id(request.number("id")), variant(request.values.contains("variant") ? request.field("variant", 7) : "both") {
    require(id > 0 && (variant == "thumb" || variant == "preview" || variant == "both"));
}

namespace {
constexpr size_t frameLimit = 524288;
constexpr auto tooLarge = R"({"ok":false,"error":"too_large"})";
bool fitsFrame(size_t bytes) { return bytes + sizeof(DWORD) < frameLimit; }
void activeReply(HANDLE cancel) { check(WaitForSingleObject(cancel, 0) == WAIT_TIMEOUT); }

std::string fileJson(sqlite3* db, Id id, const FileSummary& files) {
    // Quote every path separately so truncation can only occur between complete paths.
    Stmt head(db, "SELECT json_object('id',?1,'kind','files','firstFileName',?2,"
                  "'fileCount',?3,'parentDir',?4)");
    head.setParameter(1, id);
    head.setParameter(2, files.firstFileName);
    head.setParameter(3, files.fileCount);
    head.setParameter(4, files.parentDir);
    check(head.row());
    auto out = head.text();
    out.pop_back();
    out += R"(,"paths":[)";
    size_t count{};
    Stmt quote(db, "SELECT json_quote(?)");
    for (const auto& path : files.paths) {
        quote.setParameter(1, path);
        check(quote.row());
        auto value = quote.text();
        sql(sqlite3_reset(quote.s));
        if (!fitsFrame(out.size() + value.size() + 24)) break;
        if (count++) out += ',';
        out += value;
    }
    if (!count) return tooLarge;
    out += count < files.fileCount ? R"(],"truncated":true})" : R"(],"truncated":false})";
    return out;
}

void repairSummary(sqlite3* db, Id id, std::string_view kind, std::string_view text,
                   const FileSummary* files = nullptr) noexcept {
    try {
        if (text.empty()) return;
        const auto preview = files ? filePreview(text) : listPreview(text);
        bool missing{};
        bool stale{};
        {
            Stmt current(db, "SELECT c.preview,f.id IS NULL FROM clips c LEFT JOIN file_meta f ON f.id=c.id "
                             "WHERE c.id=?1 AND c.kind=?2");
            current.setParameter(1, id);
            current.setParameter(2, kind);
            if (!current.row()) return;
            const auto previous = current.text();
            missing = files && current.integer(1);
            stale = previous != preview && (files || previous == "HTML" || previous == "RTF");
        }
        if (files && missing) cacheFiles(db, id, *files);
        if (!stale) return;
        Stmt repair(db, "UPDATE clips SET preview=?3 WHERE id=?1 AND kind=?2 AND preview<>?3 "
                        "AND (kind='files' OR preview IN ('HTML','RTF'))");
        repair.setParameter(1, id);
        repair.setParameter(2, kind);
        repair.setParameter(3, preview);
        repair.row();
    } catch (...) { /* Cache contention must not suppress a valid response. */ }
}

std::string plainDetail(sqlite3* db, Id id, const std::string& kind, HANDLE cancel) {
    require(kind == "files" || kind == "text" || kind == "html" || kind == "rtf");
    std::string bytes;
    size_t length{};
    {
        Stmt st(db, "SELECT length(body),substr(body,1,?2) FROM clips WHERE id=?1 AND typeof(body)='blob'");
        st.setParameter(1, id);
        st.setParameter(2, summaryWindow);
        require(st.row() && st.integer() > 0);
        length = static_cast<size_t>(st.integer());
        if (length > maxBlob) return tooLarge;
        bytes = st.bytes(1);
    }
    activeReply(cancel);
    if (kind == "files") {
        uint32_t count{};
        if (length > summaryWindow) {
            Stmt meta(db, "SELECT fileCount FROM file_meta WHERE id=? AND fileCount BETWEEN 1 AND 8388608");
            meta.setParameter(1, id);
            if (!meta.row()) return tooLarge;
            count = static_cast<uint32_t>(meta.integer());
        }
        auto files = summarizeFiles(bytes, count);
        repairSummary(db, id, kind, files.firstFileName, &files);
        return fileJson(db, id, files);
    }
    auto summary = summarizeText(kind, bytes, length);
    if (kind != "text") {
        require(!summary.text.empty());
        repairSummary(db, id, kind, summary.text);
    }
    Stmt result(db, "SELECT json_object('id',?1,'kind',?2,'text',?3,'truncated',json(?4))");
    result.setParameter(1, id);
    result.setParameter(2, kind);
    result.setParameter(3, summary.text);
    result.setParameter(4, summary.truncated ? "true" : "false");
    check(result.row());
    return result.text();
}

std::string imageDetail(sqlite3* db, const Detail& request, const std::string& kind,
                        HANDLE cancel, bool canDecode) {
    const auto id = request.id;
    std::string thumb;
    Dimensions size;
    bool cached{};
    {
        Stmt st(db, "SELECT width,height,png FROM thumbs WHERE id=?1 AND width BETWEEN 1 AND 16384 "
                    "AND height BETWEEN 1 AND 16384 AND width*height<=16777216 AND length(png) BETWEEN 33 AND 131072");
        st.setParameter(1, id);
        if (st.row()) {
            size = {static_cast<UINT>(st.integer()), static_cast<UINT>(st.integer(1))};
            thumb = st.bytes(2);
            const auto thumbSize = pngDimensions(thumb);
            require(thumbSize.width <= 160 && thumbSize.height <= 160);
            cached = true;
        }
    }
    std::optional<ImageSlot> slot;
    Clip clip;
    std::optional<PreviewImage> image;
    if (!cached || request.variant != "thumb") {
        check(canDecode);
        slot.emplace(cancel);
        activeReply(cancel);
        clip.kind = kind;
        {
            Stmt st(db, "SELECT CASE WHEN length(body) BETWEEN 1 AND ?2 THEN body END,length(body) "
                        "FROM clips WHERE id=?1 AND typeof(body)='blob' AND kind=?3");
            st.setParameter(1, id);
            st.setParameter(2, maxBlob);
            st.setParameter(3, kind);
            require(st.row());
            if (st.integer(1) > static_cast<Id>(maxBlob)) return tooLarge;
            clip.bytes = st.bytes(0);
        }
        activeReply(cancel);
        image.emplace(clip);
        size = image->size;
        if (!cached) {
            activeReply(cancel);
            thumb = image->png(160);
            activeReply(cancel);
            cached = cacheThumb(db, id, size, thumb);
        }
    }
    // kind is restricted to png/dib. Base64 contains no JSON metacharacters.
    auto out = R"({"id":)" + std::to_string(id) + R"(,"kind":")" + kind +
        R"(","width":)" + std::to_string(size.width) + R"(,"height":)" + std::to_string(size.height) +
        R"(,"hasThumb":)" + (cached ? "true" : "false");
    if (request.variant != "preview") out += R"(,"thumbBase64":")" + encodeBase64(thumb) + '"';
    if (request.variant == "thumb") return out + '}';
    out += R"(,"previewBase64":")";
    for (UINT edge : {480u, 384u, 320u, 256u, 160u}) {
        activeReply(cancel);
        const auto bytes = edge == 160 ? thumb : image->png(edge);
        const size_t encoded = 4 * ((bytes.size() + 2) / 3);
        if (fitsFrame(out.size() + encoded + 2)) return out + encodeBase64(bytes) + "\"}";
    }
    return tooLarge;
}
}

std::string Detail::read(const std::string& file, HANDLE cancel) const {
    WorkerApartment apartment;
    activeReply(cancel);
    sqlite3* raw{};
    const auto result = sqlite3_open_v2(file.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> connection(raw, sqlite3_close);
    sql(result);
    sql(sqlite3_busy_timeout(raw, 75));
    sql(sqlite3_exec(raw, "PRAGMA trusted_schema=OFF; PRAGMA temp_store=MEMORY; PRAGMA cache_size=-512; PRAGMA mmap_size=0; PRAGMA journal_size_limit=8388608; PRAGMA synchronous=FULL; PRAGMA secure_delete=ON;",
                     nullptr, nullptr, nullptr));
    enableForeignKeys(raw);
    sqlite3_progress_handler(raw, 256, [](void* stop) -> int {
        return WaitForSingleObject(stop, 0) != WAIT_TIMEOUT;
    }, cancel);
    try {
        std::string kind;
        {
            Stmt st(raw, "SELECT kind FROM clips WHERE id=?");
            st.setParameter(1, id);
            if (!st.row()) return R"({"ok":false,"error":"not_found"})";
            kind = st.text();
        }
        auto bytes = kind == "png" || kind == "dib"
            ? imageDetail(raw, *this, kind, cancel, SUCCEEDED(apartment.result))
            : plainDetail(raw, id, kind, cancel);
        if (!fitsFrame(bytes.size())) return tooLarge;
        return bytes;
    } catch (const std::invalid_argument&) {
        return R"({"ok":false,"error":"invalid_data"})";
    }
}

Queue Store::queue(const Object& o) const {
    Stmt st(db(), "SELECT j.type,c.id FROM json_each(?) j LEFT JOIN clips c ON c.id=j.value ORDER BY j.key LIMIT 1001");
    st.setParameter(1, o.field("ids", 32768, true, "array"));
    Queue result;
    result.loop = o.flag("loop", false);
    while (st.row()) {
        require(st.text() == "integer" && st.integer(1) > 0 && result.ids.size() < 1000);
        result.ids.push_back(st.integer(1));
    }
    return result;
}
std::string Store::rules() const {
    Stmt st(db(), "SELECT json_group_array(json(value)) FROM rules");
    check(st.row());
    return "{\"items\":" + st.text() + ",\"macros\":" + macros + "}";
}
std::vector<std::wstring> Store::macroList() const {
    Stmt st(db(), "SELECT value FROM json_each(?)");
    st.setParameter(1, macros);
    std::vector<std::wstring> list;
    while (st.row()) list.push_back(detail::utf8ToUtf16(st.text()));
    return list;
}
std::string Store::savePayload(const TextExpanderRule& rule) const {
    Stmt st(db(), R"sql(SELECT json_object('op','save','rule',json_object(
        'id',?,'trigger',?,'replacement',?,'label',?,'mode',?,'enabled',json(?),
        'caseSensitive',json(?),'fullwidthSensitive',json(?),'keepDelimiter',json(?))))sql");
    st.setParameter(1,rule.id);
    st.setParameter(2,rule.trigger);
    st.setParameter(3,rule.replacement);
    st.setParameter(4,rule.label);
    st.setParameter(5,static_cast<int>(rule.mode));
    st.setParameter(6,rule.enabled ? "true" : "false");
    st.setParameter(7,rule.caseSensitive ? "true" : "false");
    st.setParameter(8,rule.fullwidthSensitive ? "true" : "false");
    st.setParameter(9,rule.keepDelimiter ? "true" : "false");
    check(st.row());
    return st.text();
}
std::vector<TextExpanderRule> Store::load() const {
    Stmt st(db(), "SELECT value FROM rules ORDER BY rowid");
    std::vector<TextExpanderRule> out;
    while (st.row()) out.push_back(ruleFrom(Object(db(), st.text())));
    return out;
}
void Store::editRule(std::string_view op, const Object& o) {
    Write tx(*this);
    if (op == "remove") {
        require(o.flag("confirm", false));
        Stmt st(db(), "DELETE FROM rules WHERE id=?");
        st.setParameter(1, o.field("id", 80));
        st.row();
        require(sqlite3_changes(db()) == 1);
    } else {
        const auto json = o.field("rule", 65536, true, "object");
        const auto rule = ruleFrom(Object(db(), json));
        Stmt duplicates(db(), "SELECT 1 FROM rules WHERE id<>? AND json_extract(value,'$.trigger')=? "
            "AND coalesce(json_extract(value,'$.mode'),0)=? LIMIT 1");
        duplicates.setParameter(1,rule.id);
        duplicates.setParameter(2,rule.trigger);
        duplicates.setParameter(3,static_cast<int>(rule.mode));
        require(!duplicates.row());
        Stmt st(db(), "INSERT INTO rules VALUES(?,json_set(?,'$.hitCount',0)) ON CONFLICT(id) DO UPDATE SET "
                      "value=json_set(excluded.value,'$.hitCount',coalesce(json_extract(rules.value,'$.hitCount'),0))");
        st.setParameter(1, rule.id);
        st.setParameter(2, json);
        st.row();
        Stmt size(db(), "SELECT count(*),sum(length(CAST(value AS BLOB))) FROM rules");
        require(size.row() && size.integer() <= 2048 && size.integer(1) <= 1000000);
    }
    tx.commit();
}
void Store::recordHit(std::string_view id) {
    Stmt st(db(), "UPDATE rules SET value=json_set(value,'$.hitCount',"
                  "min(4294967295,coalesce(json_extract(value,'$.hitCount'),0)+1)) WHERE id=?");
    st.setParameter(1,id);
    st.row();
}
std::string Store::preview(const Object& o) const {
    auto result = expand(detail::utf8ToUtf16(o.field("replacement", 16384, false)),
                         detail::utf8ToUtf16(o.field("sample", 16384, false)), true);
    Stmt st(db(), "SELECT json_object('text',?,'left',?)");
    st.setParameter(1, detail::utf16ToUtf8(result.text));
    st.setParameter(2, static_cast<Id>(result.moveLeftSteps));
    check(st.row());
    return st.text();
}
}

// Purpose: Unit tests for TodoStore WAL, recovery, recurrence, and CommandBus
// Entry: main, run_pack_tests
// Layer: L4 todo_sync tests
// Thread: Main test thread
// Ownership: Self-contained portable sandbox directory
// License: GPL-3.0
#include "../register.h"
#include "../src/paths.h"
#include "../src/todo_store.h"
#include <coop/platform_win.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string>

int run_pack_tests(const std::filesystem::path& sandbox);

namespace {
namespace fs = std::filesystem;
using namespace coop::todo_sync;

void require(bool cond, const char* msg) {
    if (!cond) { std::fprintf(stderr, "FAIL: %s\n", msg); std::abort(); }
}

void test_paths_portable_mode(const fs::path& sandbox) {
    const fs::path app = sandbox / L"portable_app";
    fs::create_directories(app);
    require(paths::atomic_write_utf8(app / L"portable.flag", ""), "write portable.flag");
    const auto sp = paths::resolve_storage_paths({}, {}, {}, app);
    require(sp.portable, "portable flag detected");
    require(sp.data_dir == app / L"data", "portable data dir under exe/data");
    require(sp.todo_dir == app / L"data" / L"todo", "portable todo dir");
    require(!paths::is_safe_file_name("../evil.lua"), "block traversal");
    require(!paths::is_safe_file_name("a/b.lua"), "block slash");
    require(!paths::is_safe_file_name("CON.lua"), "block reserved name");
    require(paths::is_safe_file_name("gesture_ok.lua"), "allow safe name");
    const auto nested = paths::resolve_storage_paths({}, {}, "profiles/dev/config.json", app);
    require(paths::safe_storage(nested) && nested.config_file == sp.data_dir / L"profiles/dev/config.json",
            "portable relative config");
    for (const auto& path : {sp.data_dir / L"profiles/../config.json", app / L"data2/config.json",
                            sp.data_dir / L"config.json:ads", sp.data_dir / L"todo/todo.db.json",
                            sp.data_dir / L".ssh/config.json"})
        require(!paths::safe_config(sp.data_dir, path), "config boundary");
    fs::create_directories(sp.data_dir);
    const auto hard = sp.data_dir / L"config.json";
    fs::create_hard_link(app / L"portable.flag", hard);
    require(!paths::safe_config(sp.data_dir, hard), "hard link blocked");
    fs::remove(hard);
    const auto link = sp.data_dir / L"redirect";
    if (CreateSymbolicLinkW(link.c_str(), sandbox.c_str(), SYMBOLIC_LINK_FLAG_DIRECTORY |
                            SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        require(!paths::safe_config(sp.data_dir, link / L"config.json"), "reparse blocked");
        fs::remove(link);
        std::puts("[OK] blocked config directory symlink");
    } else std::puts("[SKIP] no symbolic link privilege");
}

void test_shortcuts(const fs::path& sandbox) {
    const auto data = sandbox / L"links";
    const auto manifest = data / L"shortcuts.json";
    const auto desktop = data / L"桌面/Co-op Tools.lnk";
    const auto programs = data / L"Programs/Co-op Tools.lnk";
    const auto target = paths::current_exe_dir() / L"CoopTools.exe";
    const bool copied = !fs::exists(target);
    if (copied) fs::copy_file(paths::current_exe_dir() / L"coop_todo_sync_tests.exe", target);
    auto req = json::Json::object();
    req["data_dir"] = paths::wide_to_utf8(data.native());
    req["desktop_dir"] = paths::wide_to_utf8(desktop.parent_path().native());
    req["programs_dir"] = paths::wide_to_utf8(programs.parent_path().native());
    std::string body, err;
    const auto call = [&](const char* op) {
        req["op"] = op;
        return DispatchLocalJson(req.dump(), body);
    };
    require(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "COM STA");
    require(call("shortcuts_create") == 0 && call("shortcuts_create") == 0, "create and repeat");
    require(fs::is_regular_file(manifest), "portable manifest");
    for (const auto& path : {desktop, programs}) {
        Microsoft::WRL::ComPtr<IShellLinkW> link;
        Microsoft::WRL::ComPtr<IPersistFile> file;
        wchar_t actual[32768]{};
        require(fs::is_regular_file(path) &&
                SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) &&
                SUCCEEDED(link.As(&file)) && SUCCEEDED(file->Load(path.c_str(), STGM_READ)) &&
                link->GetPath(actual, 32768, nullptr, SLGP_RAWPATH) == S_OK && fs::equivalent(actual, target),
                "GetPath from physical shortcut");
    }
    auto saved = req;
    req.erase("desktop_dir"); req.erase("programs_dir");
    json::Json reply;
    require(!call("shortcuts_status") && json::parse_json(body, reply, err) && reply.get_int("count") == 2,
            "manifest status");
    std::string original;
    json::Json tampered;
    require(paths::read_file_bounded_utf8(manifest, 65536, original, err) &&
            json::parse_json(original, tampered, err), "read manifest");
    const auto foreign = sandbox / L"Co-op Tools.lnk";
    fs::copy_file(desktop, foreign);
    tampered["desktop"]["path"] = paths::wide_to_utf8(foreign.native());
    require(paths::atomic_write_utf8(manifest, tampered.dump()) && call("portable_clean") == 2 &&
            fs::exists(foreign) && fs::exists(programs), "forged manifest cannot redirect deletion");
    require(paths::atomic_write_utf8(manifest, original), "restore sandbox manifest");
    const auto cache = data / L"file_index.bin";
    const auto keep = data / L"cache/keep.txt";
    require(paths::atomic_write_utf8(cache, "CFI1test") && paths::atomic_write_utf8(keep, "private"), "seed cache");
    require(!call("portable_clean") && !fs::exists(desktop) && !fs::exists(programs) && !fs::exists(manifest) &&
            !fs::exists(cache) && fs::exists(keep) && !call("portable_clean"), "precise clean twice");
    req = saved;
    require(paths::atomic_write_utf8(programs, "user") && call("shortcuts_create") && !fs::exists(desktop),
            "do not overwrite untracked link");
    fs::remove(programs);
    require(!call("shortcuts_create") && paths::atomic_write_utf8(desktop, "other") &&
            call("shortcuts_remove") && fs::exists(desktop) && !fs::exists(programs), "protect replacement");
    fs::remove(desktop);
    require(!call("shortcuts_remove") && !fs::exists(manifest), "clean stale record");
    coop::CommandBus bus;
    require(Register(bus) == coop::Status::Ok, "register shortcut IPC");
    for (auto op : {"shortcuts_create", "shortcuts_status", "shortcuts_remove", "portable_clean"}) {
        req["op"] = op;
        const auto payload = req.dump();
        require(bus.Dispatch(coop::Summon{coop::ToolId::TodoSync, payload}) == coop::Status::Ok, "shortcut IPC");
    }
    require(!fs::exists(manifest) && !fs::exists(programs), "IPC cleanup");
    req["programs_dir"] = paths::wide_to_utf8(sandbox.native());
    require(call("shortcuts_create") == 2, "custom folders confined to data");
    req = saved;
    require(paths::atomic_write_utf8(cache, "unrelated") && call("portable_clean") && fs::exists(cache),
            "unknown cache protected");
    if (copied) fs::remove(target);
    CoUninitialize();
    std::puts("[OK] physical COM shortcuts, IPC, fingerprints and portable cleanup");
}

void test_todo_crud_and_recurrence(const fs::path& sandbox) {
    const fs::path dir = sandbox / L"todo_crud";
    std::error_code ec; fs::remove_all(dir, ec);
    TodoStore store(dir); TodoError err;
    require(store.open(err), "open store");

    TodoListGroup grp;
    require(store.create_group("Work", grp, err), "create group");
    TodoList list;
    require(store.create_list("Release", grp.id, "blue", "list", list, err), "create list");

    AddTaskRequest req{};
    req.title = "Ship H-02";
    req.list = list.name;
    req.note = "Initial note";
    req.due_expr = "2026-12-21";
    req.remind_expr = "2026-12-21 09:30";
    req.important = true;
    req.my_day = true;
    req.steps = {"Write tests", "Verify zero warnings"};
    req.extra_tags = {"#release", "h02"};
    req.recurrence = RecurrenceRule::Daily;
    req.recurrence_interval = 1;
    TodoTask t;
    require(store.add_task(req, t, err), "add task");
    require(t.steps.size() == 2u, "two steps");
    require(t.tags.size() == 2u, "two tags");

    require(store.set_step_done(t.id, t.steps[0].id, true, t, err), "step done");
    require(t.steps[0].completed, "step marked completed");

    DoneTaskResult dr;
    require(store.done_task(t.id, std::nullopt, "Verified", "Helium", dr, err), "done task");
    require(dr.task.completed, "task completed");
    require(dr.next_task.has_value(), "recurring task spawned");
    require(dr.next_task->due_date == "2026-12-22", "next daily due date");
    require(!dr.next_task->steps[0].completed, "cloned steps reset to open");

    const auto stats = store.compute_stats();
    require(stats.tasks_completed == 1u && stats.tasks_open == 1u, "stats counts");
    const std::string md = store.export_markdown("all");
    require(md.find("Ship H-02") != std::string::npos, "markdown export contains task");

    TodoTask got;
    require(store.get_task(dr.task.id, got, err), "get task");
    require(got.note.find("[Helium] Verified") != std::string::npos, "agent note appended");
    TodoTask removed;
    require(store.delete_task(dr.next_task->id, removed, err), "delete spawned task");
}

void test_wal_corruption_and_concurrent_update(const fs::path& sandbox) {
    const fs::path dir = sandbox / L"todo_wal";
    std::error_code ec; fs::remove_all(dir, ec);
    TodoStore a(dir); TodoError err;
    require(a.open(err), "open a");
    AddTaskRequest r1{}; r1.title = "Keep from bak"; r1.note = "base";
    TodoTask t1; require(a.add_task(r1, t1, err), "add t1");
    require(a.compact_now(true, err), "compact 1");
    AddTaskRequest r2{}; r2.title = "Trigger bak";
    TodoTask t2; require(a.add_task(r2, t2, err), "add t2");
    require(a.compact_now(true, err), "compact 2");
    require(fs::is_regular_file(dir / L"todo.db.json.bak", ec), "bak created");

    // Concurrent update without lost update
    TodoStore b(dir); require(b.open(err), "open b");
    TodoTask updated;
    require(b.mutate_note(t1.id, "from B", true, "AgentB", updated, err), "b appends note");
    UpdateTaskPatch patch{}; patch.important = true;
    require(a.update_task(t1.id, patch, updated, err), "a sets important on stale view");
    require(updated.important && updated.note.find("[AgentB] from B") != std::string::npos, "no lost update");

    // Corrupt main snapshot + extra WAL record -> must quarantine and recover from .bak + WAL
    require(paths::atomic_write_utf8(dir / L"todo.db.json", "{broken_json"), "corrupt snapshot");
    const std::string extra_wal =
        R"({"op":"upsert_task","task":{"id":"task_wal_extra_1","list_id":"tasks","title":"Recovered WAL task","note":"","completed":false,"important":false,"in_my_day":false,"my_day_date":"","due_date":"","reminder_at":"","reminder_dismissed_at":"","recurrence":"none","recurrence_interval":1,"recurrence_weekdays":[],"assignee":"","steps":[],"tags":[],"attached_path":"","source_app":"coop-tools-cli","created_at":100,"updated_at":100,"completed_at":null,"position":"2026-12-21T00:00:00.000Z","attachments":[]}})" "\n";
    require(paths::atomic_write_utf8(dir / L"todo.wal.jsonl", extra_wal), "write wal");
    TodoStore rec(dir); require(rec.open(err), "recover");
    TodoTask check;
    require(rec.get_task(t1.id, check, err), "bak task recovered");
    require(rec.get_task("task_wal_extra_1", check, err), "wal extra task recovered");
    bool has_quarantine = false;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (paths::wide_to_utf8(e.path().filename().native()).starts_with("todo.db.json.corrupt."))
            has_quarantine = true;
    }
    require(has_quarantine, "corrupt snapshot quarantined");

    // Read-only load must not mutate corrupt snapshot and must recover from .bak-only directory.
    const fs::path ro_dir = sandbox / L"todo_ro_bak";
    fs::remove_all(ro_dir, ec);
    TodoStore ro_seed(ro_dir);
    require(ro_seed.open(err), "open ro_seed");
    AddTaskRequest r3{}; r3.title = "From bak only";
    TodoTask t3; require(ro_seed.add_task(r3, t3, err), "add t3");
    require(ro_seed.compact_now(true, err), "ro compact 1");
    require(ro_seed.compact_now(true, err), "ro compact 2");
    require(paths::atomic_write_utf8(ro_dir / L"todo.db.json", "{corrupt"), "corrupt ro snap");
    TodoDatabase ro_db;
    require(TodoStore::load_compacted_readonly(ro_dir, ro_db) && ro_db.tasks.size() == 1u, "ro loads bak on corrupt snap");
    require(fs::is_regular_file(ro_dir / L"todo.db.json", ec), "ro does not quarantine snap");
    fs::remove(ro_dir / L"todo.db.json", ec);
    fs::remove(ro_dir / L"todo.wal.jsonl", ec);
    TodoDatabase bak_only;
    require(TodoStore::load_compacted_readonly(ro_dir, bak_only) && bak_only.tasks.size() == 1u, "ro loads bak-only store");

    // Stale lock from dead PID (>= 15s old) must be reclaimed during CRUD write transactions.
    const fs::path lock_file = ro_dir / L"todo.lock";
    require(paths::atomic_write_utf8(lock_file, "pid=99999999\ntoken=stale\n"), "seed stale lock");
    HANDLE hl = CreateFileW(lock_file.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(hl != INVALID_HANDLE_VALUE, "open stale lock");
    FILETIME ft{}; GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER ui{}; ui.LowPart = ft.dwLowDateTime; ui.HighPart = ft.dwHighDateTime;
    ui.QuadPart -= 30ULL * 10000000ULL;
    ft.dwLowDateTime = ui.LowPart; ft.dwHighDateTime = ui.HighPart;
    require(SetFileTime(hl, nullptr, nullptr, &ft) != 0, "backdate stale lock");
    CloseHandle(hl);
    AddTaskRequest r4{}; r4.title = "After stale lock";
    TodoTask t4;
    require(ro_seed.add_task(r4, t4, err), "crud write reclaims stale lock");
}

void test_command_bus_registration(const fs::path& sandbox) {
    coop::CommandBus bus;
    require(Register(bus) == coop::Status::Ok, "register TodoSync");
    require(bus.Contains(coop::ToolId::TodoSync), "contains TodoSync");
    const std::string data_dir = paths::wide_to_utf8((sandbox / L"bus_data").native());
    std::string escaped;
    for (char c : data_dir) { if (c == '\\') escaped.append("\\\\"); else escaped.push_back(c); }
    const std::string add_payload = R"({"op":"todo_add","data_dir":")" + escaped + R"(","title":"Bus task","important":true})";
    require(bus.Dispatch(coop::Summon{coop::ToolId::TodoSync, add_payload}) == coop::Status::Ok, "dispatch todo_add");
    const auto send = [&](json::Json request) {
        request["data_dir"] = data_dir;
        const auto payload = request.dump();
        return bus.Dispatch(coop::Summon{coop::ToolId::TodoSync, payload});
    };
    json::Json req = json::Json::object();
    req["op"] = "todo_add"; req["title"] = "Recurring"; req["assignee"] = "Team";
    req["repeat"] = "weekly"; req["repeat_interval"] = 2; req["repeat_days"] = "mon,wed";
    req["remind"] = "2030-01-03 11:00"; req["due"] = "2030-01-03";
    req["steps"] = json::Json::Array{"verify"}; req["tags"] = json::Json::Array{"qa"};
    req["attach"] = json::Json::Array{data_dir + "\\sample.txt"};
    require(send(req) == coop::Status::Ok, "IPC add with CLI fields");
    const auto read_tasks = [&]() {
        TodoStore store(sandbox / L"bus_data" / L"todo"); TodoError err;
        require(store.open(err), "read IPC changes");
        return store.database().tasks;
    };
    const auto tasks = read_tasks();
    require(tasks.size() == 2, "IPC created two tasks");
    const auto& added = tasks.back();
    require(added.assignee == "Team" && added.steps.size() == 1 && added.steps.front().title == "verify" &&
            added.tags == std::vector<std::string>{"qa"} && added.attachments.size() == 1 &&
            added.recurrence_interval == 2 && added.recurrence_weekdays == std::vector<std::uint8_t>{1,3} &&
            added.reminder_at == "2030-01-03 11:00", "IPC preserves CLI fields");
    req["repeat_interval"] = 0;
    require(send(req) == coop::Status::InvalidArgument, "IPC validates repeat interval");
    req["repeat_interval"] = 1; req["steps"] = json::Json::Array{"valid", false};
    require(send(req) == coop::Status::InvalidArgument, "IPC rejects malformed step");
    req["steps"] = json::Json::array(); req["attach"] = json::Json::Array{data_dir + "\\.ssh\\id_rsa"};
    require(send(req) == coop::Status::InvalidArgument && read_tasks().size() == 2, "IPC validates attachments");
    req = json::Json::object(); req["id"] = tasks.front().id; req["agent"] = "qa";
    req["op"] = "todo_done"; req["note"] = "checked";
    require(send(req) == coop::Status::Ok && read_tasks().front().note == "[qa] checked", "IPC done note");
    req.erase("note"); req["op"] = "todo_reopen"; req["append_note"] = "again";
    require(send(req) == coop::Status::Ok && read_tasks().front().note == "[qa] checked\n[qa] again", "IPC reopen note");
    req = json::Json::object(); req["op"] = "todo_list"; req["tag"] = "qa";
    const auto reply_id = "R02" + std::to_string(GetCurrentProcessId());
    auto pipe = coop::platform_win::create_user_pipe(L"Todo.Reply." + paths::utf8_to_wide(reply_id), false);
    require(static_cast<bool>(pipe), "create sandbox IPC reply pipe");
    req["reply"] = reply_id;
    require(send(req) == coop::Status::Ok, "IPC list alias");
    DWORD size{}, read{};
    const auto handle = pipe.value().get();
    require(ReadFile(handle, &size, sizeof(size), &read, nullptr) && read == sizeof(size) && size && size <= 65536,
            "IPC list reply header");
    std::string body(size, '\0'), error;
    json::Json reply;
    require(ReadFile(handle, body.data(), size, &read, nullptr) && read == size && json::parse_json(body, reply, error),
            "IPC list reply body");
    const auto& rows = reply.at_or_null("tasks").as_array();
    require(rows.size() == 1 && rows.front().get_string("id") == added.id && rows.front().get_int("steps_total") == 1,
            "IPC list applies tag and includes step counts");

    // Dual-mode todo_tasks case-insensitive COMPLETED view default & invalid status rejection.
    std::string local_resp;
    json::Json qreq = json::Json::object();
    qreq["op"] = "todo_tasks"; qreq["data_dir"] = data_dir; qreq["view"] = "COMPLETED";
    require(DispatchLocalJson(qreq.dump(), local_resp) == 0, "dispatch COMPLETED view");
    json::Json qjson;
    require(json::parse_json(local_resp, qjson, error) && qjson.at_or_null("tasks").as_array().empty(), "open tasks excluded");
    qreq["op"] = "todo_done"; qreq["id"] = added.id;
    require(DispatchLocalJson(qreq.dump(), local_resp) == 0, "done added task");
    qreq = json::Json::object(); qreq["op"] = "todo_tasks"; qreq["data_dir"] = data_dir; qreq["view"] = "COMPLETED";
    require(DispatchLocalJson(qreq.dump(), local_resp) == 0 && json::parse_json(local_resp, qjson, error) &&
            qjson.at_or_null("tasks").as_array().size() == 1u, "COMPLETED view defaults to done");
    qreq["status"] = "bogus";
    require(DispatchLocalJson(qreq.dump(), local_resp) != 0, "reject invalid todo_tasks status");
    req.erase("reply");
    for (auto op : {"todo_future", "todo_tasks", "todo_export", "todo_update", "todo_group_create",
                    "todo_list_delete", "todo_step_add", "pack_import", "pack_export", "pack_push", "pack_pull"}) {
        req["op"] = op;
        require(send(req) == coop::Status::Unsupported, "IPC rejects non-whitelisted actions");
    }
    require(bus.Dispatch(coop::Summon{coop::ToolId::TodoSync, R"({"op":"remote_webdav_sync"})"}) == coop::Status::Unsupported,
            "reject network sync op");
    require(bus.Dispatch(coop::Dismiss{coop::ToolId::TodoSync}) == coop::Status::Ok, "dismiss");
    require(bus.Dispatch(coop::TrimMemory{coop::TrimLevel::Pressure}) == coop::Status::Ok, "trim");
    require(bus.Dispatch(coop::PowerStateChange{coop::PowerState::Suspend}) == coop::Status::Ok, "power");
}
} // namespace

int main() {
    const fs::path sandbox = paths::current_exe_dir() / L"sandbox_test_data";
    std::error_code ec; fs::remove_all(sandbox, ec); fs::create_directories(sandbox, ec);
    test_paths_portable_mode(sandbox);
    test_shortcuts(sandbox);
    test_todo_crud_and_recurrence(sandbox);
    test_wal_corruption_and_concurrent_update(sandbox);
    test_command_bus_registration(sandbox);
    const int pack_rc = run_pack_tests(sandbox);
    fs::remove_all(sandbox, ec);
    if (pack_rc != 0) return pack_rc;
    std::puts("[OK] coop_todo_sync_tests passed");
    return 0;
}

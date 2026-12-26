// Purpose: Unit tests for AES-256-GCM/DPAPI .ctpack v2 export/import/merge/sync
// Entry: run_pack_tests
// Layer: L4 todo_sync tests
// Thread: Main test thread
// Ownership: Self-contained portable sandbox directory
// License: GPL-3.0
#include "../src/crypto.h"
#include "../src/pack_service.h"
#include "../src/paths.h"
#include "../src/todo_store.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace {
namespace fs = std::filesystem;
using namespace coop::todo_sync;

void require(bool cond, const char* msg) {
    if (!cond) { std::fprintf(stderr, "FAIL [pack]: %s\n", msg); std::abort(); }
}

void test_dpapi_and_aes_gcm() {
    std::string prot, plain;
    require(crypto::dpapi_protect_utf8("secret-token-123", prot), "dpapi v1 protect");
    require(prot.starts_with("dpapi:v1:"), "dpapi v1 prefix");
    require(crypto::dpapi_unprotect_utf8(prot, plain) && plain == "secret-token-123", "dpapi v1 unprotect");

    std::string app_prot, app_plain;
    require(crypto::protect_app_secret_dpapi("sk-test-api-key", app_prot), "app dpapi protect");
    require(app_prot.starts_with("dpapi:"), "app dpapi prefix");
    require(crypto::unprotect_app_secret_dpapi(app_prot, app_plain) && app_plain == "sk-test-api-key", "app dpapi unprotect");

    std::string env, dec, err;
    require(crypto::encrypt_envelope(R"({"hello":"世界"})", "Pass!123", env, err), "aes-gcm encrypt");
    require(crypto::decrypt_envelope(env, "Pass!123", dec, err) && dec == R"({"hello":"世界"})", "aes-gcm decrypt");
    require(!crypto::decrypt_envelope(env, "WrongPass", dec, err) && err == "decrypt_auth_failed", "reject wrong pass");

    // Flip 1 byte in ciphertext base64
    json::Json j; std::string perr;
    require(json::parse_json(env, j, perr), "parse env");
    std::string ct = j.get_string("ciphertext");
    require(!ct.empty(), "non-empty ciphertext");
    ct[0] = (ct[0] == 'A') ? 'B' : 'A';
    j["ciphertext"] = ct;
    require(!crypto::decrypt_envelope(j.dump(), "Pass!123", dec, err), "reject 1-byte tamper");
}

void test_ctpack_roundtrip_and_merge(const fs::path& sandbox) {
    const fs::path src_data = sandbox / L"pack_src";
    const fs::path dst_data = sandbox / L"pack_dst";
    const fs::path pkg_enc = sandbox / L"backup.enc.ctpack";
    const fs::path pkg_plain = sandbox / L"backup.ctpack";
    fs::create_directories(src_data / L"gestures" / L"scripts");
    fs::create_directories(dst_data / L"config");

    TodoStore st(src_data / L"todo"); TodoError terr;
    require(st.open(terr), "open src todo");
    AddTaskRequest tr{}; tr.title = "WAL task in pack"; TodoTask tt;
    require(st.add_task(tr, tt, terr), "add src todo task"); // stays in WAL, not compacted!
    require(paths::atomic_write_utf8(src_data / L"gestures" / L"scripts" / L"demo.lua", "return 1"), "write lua");

    std::string api_enc;
    require(crypto::protect_app_secret_dpapi("sk-portable-999", api_enc), "protect api key");
    json::Json src_cfg = json::Json::object();
    src_cfg["general"]["palette"] = "blue";
    src_cfg["capture"]["savePath"] = "D:\\SourcePc\\Shots";
    src_cfg["translate"]["openaiApiKey"] = api_enc;
    src_cfg["backup"]["folderPath"] = "D:\\SourceBackup";

    pack::BackupScope scope{};
    scope.include_settings = true; scope.include_todo = true;
    scope.include_gesture_scripts = true; scope.include_api_secrets = true;

    // Encrypted export + passphrase-required inspect + wrong-pass reject + full import
    const auto ex = pack::export_local_package(pkg_enc, scope, true, "StrongKey#2026", src_cfg, src_data);
    require(ex.success && ex.summary.todo_task_count == 1 && ex.summary.api_secret_count == 1, "encrypted export");

    pack::BackupPackageSummary locked_sum; std::string ierr;
    require(pack::inspect_local_package_file(pkg_enc, {}, locked_sum, ierr) && locked_sum.encrypted && locked_sum.requires_passphrase,
            "inspect without passphrase flags requires_passphrase");

    // Plain export strips API secrets cleanly
    const auto pex = pack::export_local_package(pkg_plain, scope, false, {}, src_cfg, src_data);
    require(pex.success && pex.summary.api_secret_count == 0, "plain export strips api secrets");

    // Seed destination with local path, /backup, new field, and *Migrated sentinel
    json::Json dst_cfg = json::Json::object();
    dst_cfg["general"]["palette"] = "clay";
    dst_cfg["general"]["newFeatureFlag"] = true;
    dst_cfg["general"]["legacyV2Migrated"] = true;
    dst_cfg["capture"]["savePath"] = "E:\\TargetPc\\Shots";
    dst_cfg["backup"]["folderPath"] = "E:\\TargetBackup";
    const fs::path dst_cfg_file = dst_data / L"config" / L"config.json";
    require(paths::atomic_write_utf8(dst_cfg_file, dst_cfg.dump(2)), "write dst cfg");

    const auto im = pack::import_local_package(pkg_enc, scope, "StrongKey#2026", dst_cfg_file, dst_data, dst_cfg.at_or_null("backup"));
    require(im.success && im.restored_todo_tasks == 1 && im.restored_gesture_scripts == 1 && im.restored_api_secrets == 1,
            "encrypted import restores todo+lua+api secret");
    require(!im.pre_restore_backup_path.empty(), "pre-restore config backup created");

    std::string mraw, merr; json::Json merged;
    require(paths::read_file_bounded_utf8(dst_cfg_file, 1024 * 1024, mraw, merr) && json::parse_json(mraw, merged, merr), "read merged cfg");
    require(merged["general"].get_string("palette") == "blue", "palette restored");
    require(merged["general"].get_bool("newFeatureFlag", false), "new local key preserved");
    require(!merged["general"].get_bool("legacyV2Migrated", true), "absent *Migrated sentinel reset to false");
    require(merged["capture"].get_string("savePath") == "E:\\TargetPc\\Shots", "local path preserved");
    require(merged["backup"].get_string("folderPath") == "E:\\TargetBackup", "local /backup preserved");
    std::string re_plain;
    require(crypto::unprotect_app_secret_dpapi(merged["translate"].get_string("openaiApiKey"), re_plain) && re_plain == "sk-portable-999",
            "api secret re-encrypted with local DPAPI");

    // Folder sync status transitions
    const fs::path sync_dir = sandbox / L"sync_folder";
    fs::create_directories(sync_dir);
    auto st0 = pack::check_local_folder_sync_status(sync_dir, src_cfg, "", "", "", scope, src_data);
    require(st0.sync_state == "no_remote", "no_remote");
    const std::string fp = pack::compute_normalized_config_fingerprint(src_cfg);
    require(paths::atomic_write_utf8(sync_dir / L"cooptools-backup-1.ctpack", "{}"), "seed snap 1");
    auto st1 = pack::check_local_folder_sync_status(sync_dir, src_cfg, "cooptools-backup-1.ctpack", fp, "2099-01-01T00:00:00Z", scope, src_data);
    require(st1.sync_state == "in_sync", "in_sync");
    auto st2 = pack::check_local_folder_sync_status(sync_dir, merged, "cooptools-backup-0.ctpack", fp, "2099-01-01T00:00:00Z", scope, src_data);
    require(st2.sync_state == "conflict", "conflict when both local dirty and remote newer");

    // Fresh machine (empty last_synced_id) seeing an existing remote snapshot should pull, not report in_sync.
    const fs::path fresh_data = sandbox / L"fresh_sync_data";
    fs::create_directories(fresh_data);
    auto st_fresh = pack::check_local_folder_sync_status(sync_dir, src_cfg, "", "", "", scope, fresh_data);
    require(st_fresh.sync_state == "pull_recommended" && st_fresh.remote_has_newer_snapshot,
            "fresh machine with remote pack recommends pull");

    // Gesture script modification after last_synced_at_iso must mark local dirty.
    const fs::path script_data = sandbox / L"script_sync_data";
    fs::create_directories(script_data / L"gestures" / L"scripts");
    require(paths::atomic_write_utf8(script_data / L"gestures" / L"scripts" / L"edge.lua", "return 2"), "write edge lua");
    pack::BackupScope script_scope{};
    script_scope.include_settings = false; script_scope.include_todo = false; script_scope.include_gesture_scripts = true;
    auto st_script = pack::check_local_folder_sync_status(
        sync_dir, src_cfg, "cooptools-backup-1.ctpack", fp, "2020-01-01T00:00:00Z", script_scope, script_data);
    require(st_script.sync_state == "push_recommended" && st_script.local_has_unsynced_changes,
            "modified gesture script marks local dirty");

    // Legacy raw config.json compatibility
    const std::string raw_legacy = R"({"general":{"palette":"clay"}})";
    pack::ExtractedBackupPackage lpkg; std::string lerr;
    require(pack::verify_and_extract_package(raw_legacy, {}, lpkg, lerr) && lpkg.summary.format == pack::kLegacyConfigJsonFormat,
            "legacy raw config.json accepted");
}
} // namespace

void run_manual_sync_tests(const std::filesystem::path& root);

int run_pack_tests(const fs::path& sandbox) {
    test_dpapi_and_aes_gcm();
    run_manual_sync_tests(sandbox);
    test_ctpack_roundtrip_and_merge(sandbox);
    std::puts("[OK] pack_tests passed");
    return 0;
}

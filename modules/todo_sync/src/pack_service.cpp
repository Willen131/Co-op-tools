// Purpose: Offline .ctpack v2 build, verify, inspect, export, import, and folder sync
// Entry: coop::todo_sync::pack
// Layer: L4 todo_sync
// Thread: Caller confined
// Ownership: Scoped files, atomic writes, pre-restore snapshots
// License: GPL-3.0
#include "pack_service.h"
#include "crypto.h"
#include "paths.h"
#include "todo_store.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <vector>

namespace coop::todo_sync::pack {
bool has_pack_extension(const fs::path& file) {
    return _wcsicmp(file.extension().c_str(), L".ctpack") == 0;
}

namespace {
constexpr std::size_t kMaxAuxJsonBytes = 8u * 1024u * 1024u;
constexpr std::string_view kPreRestoreCfgPrefix = "config.pre-restore-";
constexpr std::string_view kPreRestoreTodoPrefix = "todo.db.pre-restore-";

void secure_wipe_string(std::string& s) noexcept {
    if (!s.empty()) SecureZeroMemory(s.data(), s.size());
    s.clear();
}
struct ScopedStringWipe {
    std::string& text;
    ~ScopedStringWipe() { secure_wipe_string(text); }
};
struct ScopedJsonWipe {
    json::Json& doc;
    ~ScopedJsonWipe() { doc.wipe_strings(); }
};
void wipe_extracted_package(ExtractedBackupPackage& pkg) noexcept {
    pkg.config_json.wipe_strings();
    pkg.portable_secrets_json.wipe_strings();
    pkg.text_expander_rules_json.wipe_strings();
    pkg.translate_history_json.wipe_strings();
    pkg.translate_vocab_json.wipe_strings();
    pkg.custom_scripts_json.wipe_strings();
    pkg.todo_db_json.wipe_strings();
    pkg.clipboard_json.wipe_strings();
}
struct ScopedPackageWipe {
    ExtractedBackupPackage& pkg;
    ~ScopedPackageWipe() { wipe_extracted_package(pkg); }
};
BackupPackageSummary summary_from_envelope(const json::Json& env, bool encrypted) {
    BackupPackageSummary s{};
    s.format = env.get_string("format", kBackupFormatV2);
    s.schema_version = static_cast<int>(env.get_int("schemaVersion", kBackupSchemaVersion));
    s.min_reader_version = static_cast<int>(env.get_int("minReaderVersion", kBackupMinReaderVersion));
    s.config_schema_version = static_cast<int>(env.get_int("configSchemaVersion", kConfigSchemaVersion));
    s.encrypted = encrypted;
    s.requires_passphrase = false;
    s.app_version = env.get_string("appVersion");
    s.exported_at = env.get_string("exportedAt");
    s.machine_name = env.get_string("machineName");
    s.content_fingerprint = env.get_string("contentFingerprint");
    s.scope = scope_from_json(env.at_or_null("scope"));
    const auto& sum = env.at_or_null("summary");
    if (sum.is_object()) {
        s.has_settings = sum.get_bool("hasSettings", false);
        s.api_secret_count = static_cast<int>(sum.get_int("apiSecretCount", 0));
        s.workflow_count = static_cast<int>(sum.get_int("workflowCount", 0));
        s.text_expander_rule_count = static_cast<int>(sum.get_int("textExpanderRuleCount", 0));
        s.translate_history_count = static_cast<int>(sum.get_int("translateHistoryCount", 0));
        s.translate_vocab_count = static_cast<int>(sum.get_int("translateVocabCount", 0));
        s.gesture_script_count = static_cast<int>(sum.get_int("gestureScriptCount", 0));
        s.has_todo = sum.get_bool("hasTodo", false);
        s.todo_task_count = static_cast<int>(sum.get_int("todoTaskCount", 0));
        s.todo_list_count = static_cast<int>(sum.get_int("todoListCount", 0));
        s.todo_group_count = static_cast<int>(sum.get_int("todoGroupCount", 0));
        s.has_clipboard = sum.get_bool("hasClipboard", false);
        const auto& cc = sum.at_or_null("clipboardCounts");
        if (cc.is_object()) {
            s.clipboard_counts.text = static_cast<int>(cc.get_int("text", 0));
            s.clipboard_counts.color = static_cast<int>(cc.get_int("color", 0));
            s.clipboard_counts.image = static_cast<int>(cc.get_int("image", 0));
            s.clipboard_counts.file = static_cast<int>(cc.get_int("file", 0));
            s.clipboard_counts.skipped_images = static_cast<int>(cc.get_int("skippedImages", 0));
        }
    }
    s.scope.include_settings = s.has_settings;
    s.scope.include_api_secrets = s.api_secret_count > 0;
    s.scope.include_gesture_scripts = s.gesture_script_count > 0;
    s.scope.include_todo = s.has_todo;
    s.scope.include_clipboard = s.has_clipboard;
    return s;
}

// Read-only producer ID from the upstream backup schema. Never emit its brand.
bool matches_format(std::string_view value, std::string_view expected) {
    if (value == expected) return true;
    const auto suffix = expected.substr(expected.find('-'));
    return value.size() == 9 + suffix.size() && value.ends_with(suffix) &&
           crypto::sha256_hex(value.substr(0, 9)) == "fce722a578b416fba5a4ff85465cab5229edded14864298832b1ffdd7ae80219";
}

// Check the wire structure without deriving a key or claiming authentication.
bool validate_envelope(const json::Json& outer, std::string& error) {
    if (!matches_format(outer.get_string("format"), crypto::kBackupEnvelopeFormat)) {
        error = "unsupported_envelope"; return false;
    }
    const auto& version = outer.at_or_null("schemaVersion");
    const auto* minimum = outer.find("minReaderVersion");
    if (!version.is_int() || version.as_int() != crypto::kBackupSchemaVersion ||
        (minimum && (!minimum->is_int() || minimum->as_int() < 1 || minimum->as_int() > version.as_int()))) {
        error = "unsupported_backup_schema"; return false;
    }
    if (outer.get_string("cipher") != "aes-256-gcm") { error = "unsupported_cipher"; return false; }
    if (outer.get_string("kdf") != "pbkdf2-hmac-sha256") { error = "unsupported_kdf"; return false; }
    const auto& iterations = outer.at_or_null("iterations");
    if (!iterations.is_int() || iterations.as_int() < 10000 || iterations.as_int() > 2000000) {
        error = "invalid_kdf_iterations"; return false;
    }
    const auto decoded_size = [&](const char* key) -> std::size_t {
        const auto& value = outer.at_or_null(key).as_string();
        if (value.empty() || value.size() % 4 != 0) return 0;
        const auto padding = value.ends_with("==") ? 2u : value.ends_with('=') ? 1u : 0u;
        const auto data = std::string_view(value).substr(0, value.size() - padding);
        if (data.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/") != data.npos)
            return 0;
        return value.size() / 4 * 3 - padding;
    };
    const auto bytes = decoded_size("ciphertext");
    if (decoded_size("salt") != 16 || decoded_size("nonce") != 12 || decoded_size("tag") != 16 ||
        !bytes || bytes > crypto::kMaxBackupPayloadBytes) {
        error = "corrupted_envelope_fields"; return false;
    }
    return true;
}

json::Json portable_todo(TodoDatabase db) {
    for (auto& task : db.tasks) {
        task.attached_path.clear();
        task.attachments.clear();
    }
    return db.to_json();
}

bool ends_with_lua_ci(std::string_view name) noexcept {
    if (name.size() < 4u) return false;
    const auto s = name.substr(name.size() - 4u);
    return s[0] == '.' && std::tolower(static_cast<unsigned char>(s[1])) == 'l' &&
           std::tolower(static_cast<unsigned char>(s[2])) == 'u' &&
           std::tolower(static_cast<unsigned char>(s[3])) == 'a';
}
bool has_any_clipboard_subtype(const BackupScope& s) noexcept {
    return s.include_clipboard && (s.clipboard_text || s.clipboard_color || s.clipboard_image || s.clipboard_file);
}
bool has_any_selection(const BackupScope& s) noexcept {
    return s.include_settings || s.include_gesture_scripts || s.include_todo || has_any_clipboard_subtype(s);
}
bool looks_like_legacy_config(const json::Json& obj) {
    if (!obj.is_object() || obj.as_object().empty() || obj.contains("format") || obj.contains("payload")) return false;
    static constexpr std::array<const char*, 20> kRoots = {
        "general","appearance","hotkeys","gesture","gestures","clipboard","search","screenshot",
        "capture","ocr","recording","plugins","windowKit","workflows","translate","textExpander",
        "quickLook","tray","todo","backup"
    };
    for (const char* k : kRoots) if (obj.contains(k)) return true;
    return false;
}
int count_workflows(const json::Json& cfg) noexcept {
    const auto* wf = cfg.find("workflows");
    if (!wf || !wf->is_object()) return 0;
    const auto* items = wf->find("items");
    return (items && items->is_array()) ? static_cast<int>(items->as_array().size()) : 0;
}
int count_list_field(const json::Json& doc, std::initializer_list<const char*> keys) noexcept {
    if (doc.is_array()) return static_cast<int>(doc.as_array().size());
    if (!doc.is_object()) return 0;
    for (const char* k : keys) {
        if (const auto* f = doc.find(k); f && f->is_array()) return static_cast<int>(f->as_array().size());
    }
    return 0;
}
ClipboardBackupCounts count_clipboard(const json::Json& clip) {
    ClipboardBackupCounts c{};
    if (!clip.is_object()) return c;
    if (const auto* entries = clip.find("entries"); entries && entries->is_array()) {
        for (const auto& e : entries->as_array()) {
            if (!e.is_object()) continue;
            const std::string k = e.get_string("kind");
            if (k == "text") ++c.text;
            else if (k == "color") ++c.color;
            else if (k == "image") ++c.image;
            else if (k == "file" || k == "files") ++c.file;
        }
    }
    if (const auto* counts = clip.find("counts"); counts && counts->is_object())
        c.skipped_images = std::max(0, static_cast<int>(counts->get_int("skippedImages", 0)));
    return c;
}
bool try_read_json_file(const fs::path& p, json::Json& out) {
    out = nullptr;
    std::string raw, err;
    if (!paths::read_file_bounded_utf8(p, kMaxAuxJsonBytes, raw, err)) return false;
    json::Json parsed;
    if (!json::parse_json(raw, parsed, err) || (!parsed.is_object() && !parsed.is_array())) return false;
    remove_private_fields(parsed);
    out = std::move(parsed);
    return true;
}
bool restore_aux_json(const fs::path& target, std::string_view prefix, const json::Json& payload) {
    std::error_code ec;
    if (!paths::safe_local(target)) return false;
    if (fs::is_regular_file(target, ec) && !ec) {
        const fs::path pre = target.parent_path() /
            paths::utf8_to_wide(std::string(prefix) + paths::current_local_stamp_compact() + "-" + next_unique_id("restore") + ".json");
        if (!paths::safe_local(pre) || !fs::copy_file(target, pre, fs::copy_options::none, ec)) return false;
    }
    json::Json clean = payload;
    remove_private_fields(clean);
    return paths::atomic_write_utf8(target, clean.dump(2));
}
} // namespace

BackupScope sanitize_scope(const BackupScope& raw) noexcept {
    BackupScope out = raw;
    out.clipboard_max_image_kb = std::clamp(out.clipboard_max_image_kb, 64, 16384);
    out.clipboard_max_total_image_mb = std::clamp(out.clipboard_max_total_image_mb, 1, 48);
    out.clipboard_max_items = std::clamp(out.clipboard_max_items, 10, 5000);
    return out;
}

json::Json scope_to_json(const BackupScope& raw) {
    const BackupScope s = sanitize_scope(raw);
    json::Json o = json::Json::object();
    o["includeSettings"] = s.include_settings;
    o["includeGestureScripts"] = s.include_gesture_scripts;
    o["includeTodo"] = s.include_todo;
    o["includeClipboard"] = s.include_clipboard;
    o["includeApiSecrets"] = s.include_api_secrets;
    o["preserveMachineLocalPaths"] = s.preserve_machine_local_paths;
    o["clipboardText"] = s.clipboard_text;
    o["clipboardColor"] = s.clipboard_color;
    o["clipboardImage"] = s.clipboard_image;
    o["clipboardFile"] = s.clipboard_file;
    o["clipboardMaxImageKb"] = s.clipboard_max_image_kb;
    o["clipboardMaxTotalImageMb"] = s.clipboard_max_total_image_mb;
    o["clipboardMaxItems"] = s.clipboard_max_items;
    return o;
}
BackupScope scope_from_json(const json::Json& v, const BackupScope& fb) {
    if (!v.is_object()) return sanitize_scope(fb);
    BackupScope s = fb;
    s.include_settings = v.get_bool("includeSettings", s.include_settings);
    s.include_gesture_scripts = v.get_bool("includeGestureScripts", s.include_gesture_scripts);
    s.include_todo = v.get_bool("includeTodo", s.include_todo);
    s.include_clipboard = v.get_bool("includeClipboard", s.include_clipboard);
    s.include_api_secrets = v.get_bool("includeApiSecrets", s.include_api_secrets);
    s.preserve_machine_local_paths = v.get_bool("preserveMachineLocalPaths", s.preserve_machine_local_paths);
    s.clipboard_text = v.get_bool("clipboardText", s.clipboard_text);
    s.clipboard_color = v.get_bool("clipboardColor", s.clipboard_color);
    s.clipboard_image = v.get_bool("clipboardImage", s.clipboard_image);
    s.clipboard_file = v.get_bool("clipboardFile", s.clipboard_file);
    s.clipboard_max_image_kb = static_cast<int>(v.get_int("clipboardMaxImageKb", s.clipboard_max_image_kb));
    s.clipboard_max_total_image_mb = static_cast<int>(v.get_int("clipboardMaxTotalImageMb", s.clipboard_max_total_image_mb));
    s.clipboard_max_items = static_cast<int>(v.get_int("clipboardMaxItems", s.clipboard_max_items));
    return sanitize_scope(s);
}
json::Json summary_to_json(const BackupPackageSummary& s) {
    json::Json o = json::Json::object();
    o["format"] = s.format; o["schemaVersion"] = s.schema_version;
    if (s.requires_passphrase) {
        o["encrypted"] = true; o["requiresPassphrase"] = true;
        o["verified"] = false; o["verification"] = "unverified_envelope_only";
        return o;
    }
    o["minReaderVersion"] = s.min_reader_version;
    o["configSchemaVersion"] = s.config_schema_version; o["encrypted"] = s.encrypted;
    o["requiresPassphrase"] = s.requires_passphrase; o["appVersion"] = s.app_version;
    o["exportedAt"] = s.exported_at; o["machineName"] = s.machine_name;
    o["contentFingerprint"] = s.content_fingerprint; o["scope"] = scope_to_json(s.scope);
    o["hasSettings"] = s.has_settings; o["apiSecretCount"] = s.api_secret_count;
    o["workflowCount"] = s.workflow_count; o["textExpanderRuleCount"] = s.text_expander_rule_count;
    o["translateHistoryCount"] = s.translate_history_count; o["translateVocabCount"] = s.translate_vocab_count;
    o["gestureScriptCount"] = s.gesture_script_count; o["hasTodo"] = s.has_todo;
    o["todoTaskCount"] = s.todo_task_count; o["todoListCount"] = s.todo_list_count;
    o["todoGroupCount"] = s.todo_group_count; o["hasClipboard"] = s.has_clipboard;
    json::Json cc = json::Json::object();
    cc["text"] = s.clipboard_counts.text; cc["color"] = s.clipboard_counts.color;
    cc["image"] = s.clipboard_counts.image; cc["file"] = s.clipboard_counts.file;
    cc["skippedImages"] = s.clipboard_counts.skipped_images;
    o["clipboardCounts"] = std::move(cc);
    return o;
}
json::Json result_to_json(const BackupOperationResult& r) {
    json::Json o = json::Json::object();
    o["success"] = r.success; o["errorCode"] = r.error_code; o["message"] = r.message;
    o["snapshotName"] = r.snapshot_name; o["bytesTransferred"] = r.bytes_transferred;
    o["preRestoreBackupPath"] = r.pre_restore_backup_path;
    o["preRestoreTodoBackupPath"] = r.pre_restore_todo_backup_path;
    o["restoredGestureScripts"] = r.restored_gesture_scripts; o["restoredTodoTasks"] = r.restored_todo_tasks;
    o["restoredClipboardItems"] = r.restored_clipboard_items; o["restoredTextExpanderRules"] = r.restored_text_expander_rules;
    o["restoredTranslateHistory"] = r.restored_translate_history; o["restoredTranslateVocab"] = r.restored_translate_vocab;
    o["restoredApiSecrets"] = r.restored_api_secrets;
    o["syncState"] = r.sync_state; o["syncDirection"] = r.sync_direction;
    o["remoteLatestSnapshotId"] = r.remote_latest_snapshot_id;
    o["remoteLatestModifiedAt"] = r.remote_latest_modified_at;
    o["remoteLatestMachine"] = r.remote_latest_machine;
    o["localHasUnsyncedChanges"] = r.local_has_unsynced_changes;
    o["remoteHasNewerSnapshot"] = r.remote_has_newer_snapshot;
    if (r.has_summary) o["summary"] = summary_to_json(r.summary);
    return o;
}

json::Json build_snapshot_envelope(
    const json::Json& full_config_json,
    const fs::path& data_dir,
    const BackupScope& raw_scope,
    const ClipboardBackupProvider* clipboard_provider,
    std::string* out_clipboard_warning,
    bool allow_portable_api_secrets) {
    if (out_clipboard_warning) out_clipboard_warning->clear();
    const BackupScope scope = sanitize_scope(raw_scope);
    json::Json payload = json::Json::object();
    bool has_settings = false, has_todo = false, has_clip = false;
    int secret_cnt = 0, wf_cnt = 0, te_cnt = 0, th_cnt = 0, tv_cnt = 0, gs_cnt = 0;
    int td_tasks = 0, td_lists = 0, td_groups = 0;
    ClipboardBackupCounts clip_counts{};
    std::string fingerprint;

    if (scope.include_settings) {
        json::Json cfg = full_config_json.is_object() ? full_config_json : json::Json::object();
        cfg.erase("backup"); cfg.erase("update");
        fingerprint = compute_normalized_config_fingerprint(cfg);
        json::Json portable_secrets;
        secret_cnt = sanitize_and_extract_api_secrets(cfg, allow_portable_api_secrets && scope.include_api_secrets, portable_secrets);
        if (secret_cnt > 0 && portable_secrets.is_object() && !portable_secrets.as_object().empty())
            payload["portableSecrets"] = std::move(portable_secrets);
        wf_cnt = count_workflows(cfg);
        payload["config"] = std::move(cfg);
        has_settings = true;
        if (!data_dir.empty()) {
            json::Json aux;
            if (try_read_json_file(data_dir / L"config" / L"text_expander_rules.json", aux)) {
                te_cnt = count_list_field(aux, {"rules"}); payload["textExpanderRules"] = std::move(aux);
            }
            if (try_read_json_file(data_dir / L"translate" / L"history.json", aux)) {
                th_cnt = count_list_field(aux, {"items","history","entries"}); payload["translateHistory"] = std::move(aux);
            }
            if (try_read_json_file(data_dir / L"translate" / L"vocab.json", aux)) {
                tv_cnt = count_list_field(aux, {"items","history","entries"}); payload["translateVocab"] = std::move(aux);
            }
        }
    }
    if (scope.include_gesture_scripts) {
        json::Json scripts = json::Json::object();
        std::error_code ec;
        if (!data_dir.empty() && paths::safe_local(data_dir / L"gestures" / L"scripts") && fs::is_directory(data_dir / L"gestures" / L"scripts", ec)) {
            for (const auto& entry : fs::directory_iterator(data_dir / L"gestures" / L"scripts", ec)) {
                if (ec || !paths::safe_local(entry.path()) || !entry.is_regular_file(ec)) continue;
                const std::string nm = paths::wide_to_utf8(entry.path().filename().native());
                if (!ends_with_lua_ci(nm) || !paths::is_safe_file_name(nm)) continue;
                std::string text, rerr;
                if (paths::read_file_bounded_utf8(entry.path(), 256u * 1024u, text, rerr)) scripts[nm] = std::move(text);
            }
        }
        gs_cnt = static_cast<int>(scripts.as_object().size());
        payload["customGestureScripts"] = std::move(scripts);
    }
    if (scope.include_todo && !data_dir.empty()) {
        TodoDatabase db;
        if (TodoStore::load_compacted_readonly(data_dir / L"todo", db)) {
            td_tasks = static_cast<int>(db.tasks.size());
            td_lists = static_cast<int>(db.lists.size());
            td_groups = static_cast<int>(db.groups.size());
            payload["todo"] = portable_todo(std::move(db));
            has_todo = true;
        }
    }
    if (has_any_clipboard_subtype(scope)) {
        if (clipboard_provider && clipboard_provider->export_snapshot) {
            json::Json clip_payload; std::string cerr;
            if (clipboard_provider->export_snapshot(scope, clip_payload, cerr)) {
                clip_counts = count_clipboard(clip_payload);
                payload["clipboard"] = std::move(clip_payload);
                has_clip = true;
            } else if (out_clipboard_warning) *out_clipboard_warning = cerr.empty() ? "clipboard_export_failed" : cerr;
        } else if (out_clipboard_warning) *out_clipboard_warning = "clipboard_provider_unavailable";
    }

    std::string payload_dump = payload.dump();
    ScopedStringWipe wipe_payload_dump{payload_dump};
    const std::string checksum = crypto::sha256_hex(payload_dump);
    json::Json env = json::Json::object();
    env["format"] = std::string(kBackupFormatV2);
    env["schemaVersion"] = kBackupSchemaVersion;
    env["minReaderVersion"] = kBackupMinReaderVersion;
    env["configSchemaVersion"] = kConfigSchemaVersion;
    env["encrypted"] = false;
    env["appVersion"] = "0.1.0";
    env["exportedAt"] = paths::current_utc_iso();
    env["machineName"] = paths::local_machine_name_utf8();
    env["contentFingerprint"] = fingerprint;
    env["scope"] = scope_to_json(scope);
    json::Json sum = json::Json::object();
    sum["hasSettings"] = has_settings; sum["apiSecretCount"] = secret_cnt; sum["workflowCount"] = wf_cnt;
    sum["textExpanderRuleCount"] = te_cnt; sum["translateHistoryCount"] = th_cnt; sum["translateVocabCount"] = tv_cnt;
    sum["gestureScriptCount"] = gs_cnt; sum["hasTodo"] = has_todo;
    sum["todoTaskCount"] = td_tasks; sum["todoListCount"] = td_lists; sum["todoGroupCount"] = td_groups;
    sum["hasClipboard"] = has_clip;
    json::Json cc = json::Json::object();
    cc["text"] = clip_counts.text; cc["color"] = clip_counts.color; cc["image"] = clip_counts.image;
    cc["file"] = clip_counts.file; cc["skippedImages"] = clip_counts.skipped_images;
    sum["clipboardCounts"] = std::move(cc);
    env["summary"] = std::move(sum);
    env["sha256"] = checksum;
    env["payload"] = std::move(payload);
    return env;
}

bool verify_and_extract_package(std::string_view raw_bytes, std::string_view passphrase,
                                ExtractedBackupPackage& out_pkg, std::string& out_error) {
    out_pkg = {}; out_error.clear();
    bool ok = false;
    struct FailWipe {
        ExtractedBackupPackage& pkg;
        const bool& succeeded;
        ~FailWipe() { if (!succeeded) wipe_extracted_package(pkg); }
    } fail_wipe{out_pkg, ok};
    if (raw_bytes.empty() || raw_bytes.size() > crypto::kMaxBackupWireBytes) {
        out_error = raw_bytes.empty() ? "invalid_backup_json" : "payload_too_large";
        return false;
    }
    json::Json outer; std::string perr;
    if (!json::parse_json(raw_bytes, outer, perr) || !outer.is_object()) {
        out_error = "invalid_backup_json"; return false;
    }
    const bool was_enc = outer.get_bool("encrypted", false);
    json::Json plain;
    ScopedJsonWipe wipe_plain{plain};
    if (was_enc) {
        if (!validate_envelope(outer, out_error)) return false;
        std::string plain_text;
        ScopedStringWipe wipe_plain_text{plain_text};
        if (!crypto::decrypt_envelope(raw_bytes, passphrase, plain_text, out_error)) return false;
        if (!json::parse_json(plain_text, plain, perr) || !plain.is_object()) {
            out_error = "invalid_decrypted_payload"; return false;
        }
    } else {
        plain = std::move(outer);
    }

    const std::string fmt = plain.get_string("format");
    for (const auto* key : {"schemaVersion", "minReaderVersion"}) {
        if (!fmt.empty() && plain.contains(key) && (!plain.at_or_null(key).is_int() ||
            plain.get_int(key) < 1 || plain.get_int(key) > 2147483647)) {
            out_error = "unsupported_backup_schema"; return false;
        }
    }
    const int sv = static_cast<int>(plain.get_int("schemaVersion", 0));
    const int min_r = static_cast<int>(plain.get_int("minReaderVersion", sv));
    if (matches_format(fmt, kBackupFormatV2)) {
        if (!is_supported_v2_schema(kBackupFormatV2, sv, min_r, out_error)) return false;
        const auto* pl = plain.find("payload");
        if (!pl || !pl->is_object()) { out_error = "unsupported_backup_schema"; return false; }
        const std::string exp_sha = plain.get_string("sha256");
        std::string pl_dump = pl->dump();
        ScopedStringWipe wipe_pl_dump{pl_dump};
        const std::string act_sha = crypto::sha256_hex(pl_dump);
        if (exp_sha.empty() || !crypto::constant_time_equal(exp_sha, act_sha)) {
            out_error = "checksum_mismatch"; return false;
        }
        auto& s = out_pkg.summary;
        s.format = std::string(kBackupFormatV2); s.schema_version = sv; s.min_reader_version = min_r;
        s.config_schema_version = static_cast<int>(plain.get_int("configSchemaVersion", kConfigSchemaVersion));
        s.encrypted = was_enc; s.requires_passphrase = false;
        s.app_version = plain.get_string("appVersion"); s.exported_at = plain.get_string("exportedAt");
        s.machine_name = plain.get_string("machineName"); s.content_fingerprint = plain.get_string("contentFingerprint");
        s.scope = scope_from_json(plain.at_or_null("scope"));
        if (const auto* cfg = pl->find("config"); cfg && cfg->is_object()) {
            out_pkg.config_json = *cfg; out_pkg.config_json.erase("backup");
            s.has_settings = true; s.workflow_count = count_workflows(out_pkg.config_json);
            if (s.content_fingerprint.empty()) s.content_fingerprint = compute_normalized_config_fingerprint(out_pkg.config_json);
        }
        if (const auto* ps = pl->find("portableSecrets"); ps && ps->is_object()) {
            out_pkg.portable_secrets_json = *ps; s.api_secret_count = static_cast<int>(ps->as_object().size());
        }
        if (const auto* te = pl->find("textExpanderRules"); te && (te->is_object() || te->is_array())) {
            out_pkg.text_expander_rules_json = *te; s.text_expander_rule_count = count_list_field(*te, {"rules"});
        }
        if (const auto* th = pl->find("translateHistory"); th && (th->is_object() || th->is_array())) {
            out_pkg.translate_history_json = *th; s.translate_history_count = count_list_field(*th, {"items","history","entries"});
        }
        if (const auto* tv = pl->find("translateVocab"); tv && (tv->is_object() || tv->is_array())) {
            out_pkg.translate_vocab_json = *tv; s.translate_vocab_count = count_list_field(*tv, {"items","history","entries"});
        }
        if (const auto* gs = pl->find("customGestureScripts"); gs && gs->is_object()) {
            out_pkg.custom_scripts_json = *gs; s.gesture_script_count = static_cast<int>(gs->as_object().size());
        }
        if (const auto* td = pl->find("todo"); td && td->is_object()) {
            const TodoDatabase db = TodoDatabase::from_json(*td);
            const auto consistent = [&](const char* key, std::size_t count) {
                const auto* items = td->find(key);
                return !items || (items->is_array() && items->as_array().size() == count);
            };
            if (!td->contains("tasks") || !consistent("tasks", db.tasks.size()) ||
                !consistent("lists", db.lists.size()) || !consistent("groups", db.groups.size())) {
                out_error = "invalid_todo_payload"; return false;
            }
            out_pkg.todo_db_json = portable_todo(db); s.has_todo = true;
            s.todo_task_count = static_cast<int>(db.tasks.size());
            s.todo_list_count = static_cast<int>(db.lists.size());
            s.todo_group_count = static_cast<int>(db.groups.size());
        }
        if (const auto* cl = pl->find("clipboard"); cl && cl->is_object()) {
            out_pkg.clipboard_json = *cl; s.has_clipboard = true; s.clipboard_counts = count_clipboard(*cl);
        }
        s.scope.include_settings = s.has_settings;
        s.scope.include_api_secrets = s.api_secret_count > 0;
        s.scope.include_gesture_scripts = s.gesture_script_count > 0;
        s.scope.include_todo = s.has_todo;
        s.scope.include_clipboard = s.has_clipboard;
        ok = true;
        return true;
    }
    if (matches_format(fmt, kBackupFormatV1) && sv == kLegacyBackupSchemaVersion) {
        const auto* pl = plain.find("payload");
        if (!pl || !pl->is_object()) { out_error = "unsupported_backup_schema"; return false; }
        const std::string exp_sha = plain.get_string("sha256");
        std::string pl_dump = pl->dump();
        ScopedStringWipe wipe_pl_dump{pl_dump};
        if (exp_sha.empty() || !crypto::constant_time_equal(exp_sha, crypto::sha256_hex(pl_dump))) {
            out_error = "checksum_mismatch"; return false;
        }
        const auto* cfg = pl->find("config");
        if (!cfg || !cfg->is_object()) { out_error = "missing_config_payload"; return false; }
        out_pkg.config_json = *cfg; out_pkg.config_json.erase("backup");
        if (const auto* gs = pl->find("customGestureScripts"); gs && gs->is_object()) out_pkg.custom_scripts_json = *gs;
        auto& s = out_pkg.summary;
        s.format = std::string(kBackupFormatV1); s.schema_version = kLegacyBackupSchemaVersion;
        s.encrypted = was_enc; s.has_settings = true;
        s.workflow_count = count_workflows(out_pkg.config_json);
        s.gesture_script_count = static_cast<int>(out_pkg.custom_scripts_json.as_object().size());
        s.scope.include_settings = true; s.scope.include_gesture_scripts = s.gesture_script_count > 0;
        s.scope.include_todo = false; s.scope.include_clipboard = false;
        ok = true;
        return true;
    }
    if (fmt.empty() && looks_like_legacy_config(plain)) {
        out_pkg.config_json = std::move(plain); out_pkg.config_json.erase("backup");
        auto& s = out_pkg.summary;
        s.format = std::string(kLegacyConfigJsonFormat); s.encrypted = was_enc; s.has_settings = true;
        s.workflow_count = count_workflows(out_pkg.config_json);
        s.scope.include_settings = true; s.scope.include_gesture_scripts = false;
        s.scope.include_todo = false; s.scope.include_clipboard = false;
        ok = true;
        return true;
    }
    out_error = "unsupported_backup_schema";
    return false;
}

bool inspect_package_bytes(std::string_view raw_bytes, std::string_view passphrase,
                           BackupPackageSummary& out_summary, std::string& out_error) {
    out_summary = {}; out_error.clear();
    if (raw_bytes.empty() || raw_bytes.size() > crypto::kMaxBackupWireBytes) {
        out_error = raw_bytes.empty() ? "invalid_backup_json" : "payload_too_large";
        return false;
    }
    json::Json outer; std::string perr;
    if (!json::parse_json(raw_bytes, outer, perr) || !outer.is_object()) {
        out_error = "invalid_backup_json"; return false;
    }
    if (outer.get_bool("encrypted", false) && passphrase.empty()) {
        if (!validate_envelope(outer, out_error)) return false;
        out_summary.format = std::string(crypto::kBackupEnvelopeFormat);
        out_summary.schema_version = crypto::kBackupSchemaVersion;
        out_summary.encrypted = true; out_summary.requires_passphrase = true;
        return true;
    }
    ExtractedBackupPackage pkg{};
    ScopedPackageWipe wipe_pkg{pkg};
    if (!verify_and_extract_package(raw_bytes, passphrase, pkg, out_error)) return false;
    out_summary = std::move(pkg.summary);
    return true;
}

bool inspect_local_package_file(const fs::path& src, std::string_view passphrase,
                                BackupPackageSummary& out_summary, std::string& out_error) {
    std::string raw;
    ScopedStringWipe wipe_raw{raw};
    if (!paths::read_file_bounded_utf8(src, crypto::kMaxBackupWireBytes, raw, out_error)) return false;
    return inspect_package_bytes(raw, passphrase, out_summary, out_error);
}

BackupOperationResult export_local_package(
    const fs::path& target_file, const BackupScope& raw_scope, bool encrypt, std::string_view passphrase,
    const json::Json& full_config_json, const fs::path& data_dir, const ClipboardBackupProvider* clipboard_provider) {
    BackupOperationResult res{};
    if (!paths::safe_local(target_file) || !has_pack_extension(target_file)) { res.error_code = "invalid_target_path"; res.message = "empty target path"; return res; }
    const BackupScope scope = sanitize_scope(raw_scope);
    if (!has_any_selection(scope)) { res.error_code = "empty_backup_scope"; res.message = "nothing selected"; return res; }
    if (encrypt && passphrase.empty()) { res.error_code = "empty_passphrase"; res.message = "passphrase required"; return res; }
    std::string clip_err;
    json::Json env = build_snapshot_envelope(full_config_json, data_dir, scope, clipboard_provider,
                                             &clip_err, encrypt && scope.include_api_secrets);
    ScopedJsonWipe wipe_env{env};
    if (!clip_err.empty() && clipboard_provider && clipboard_provider->export_snapshot) {
        res.error_code = clip_err; res.message = clip_err; return res;
    }
    std::string plain = env.dump(2);
    ScopedStringWipe wipe_plain{plain};
    if (plain.size() > crypto::kMaxBackupPayloadBytes) { res.error_code = "payload_too_large"; return res; }
    res.summary = summary_from_envelope(env, encrypt);
    std::string wire;
    if (encrypt) {
        if (!crypto::encrypt_envelope(plain, passphrase, wire, res.error_code)) {
            res.message = res.error_code; return res;
        }
        if (wire.size() > crypto::kMaxBackupWireBytes) { res.error_code = "payload_too_large"; return res; }
    } else wire = std::move(plain);
    if (!paths::atomic_write_utf8(target_file, wire)) {
        res.error_code = "file_write_failed"; res.message = "write .ctpack failed"; return res;
    }
    res.success = true; res.has_summary = true;
    res.snapshot_name = paths::wide_to_utf8(target_file.filename().native());
    res.bytes_transferred = static_cast<std::uint64_t>(wire.size());
    return res;
}

BackupOperationResult import_local_package(
    const fs::path& source_file, const BackupScope& raw_scope, std::string_view passphrase,
    const fs::path& target_config_file, const fs::path& data_dir, const json::Json& current_backup_subtree,
    const ClipboardBackupProvider* clipboard_provider, const std::function<void()>& on_todo_restored) {
    BackupOperationResult res{};
    std::string raw;
    ScopedStringWipe wipe_raw{raw};
    if (!paths::read_file_bounded_utf8(source_file, crypto::kMaxBackupWireBytes, raw, res.error_code)) {
        res.message = res.error_code; return res;
    }
    ExtractedBackupPackage pkg{};
    ScopedPackageWipe wipe_pkg{pkg};
    if (!verify_and_extract_package(raw, passphrase, pkg, res.error_code)) { res.message = res.error_code; return res; }
    const BackupScope scope = sanitize_scope(raw_scope);
    if (!paths::safe_local(data_dir) ||
        (scope.include_settings && (!paths::safe_config(data_dir, target_config_file) ||
            !paths::safe_local(data_dir / L"config" / L"text_expander_rules.json") ||
            !paths::safe_local(data_dir / L"translate" / L"history.json") ||
            !paths::safe_local(data_dir / L"translate" / L"vocab.json"))) ||
        (scope.include_todo && !paths::safe_store(data_dir / L"todo"))) {
        res.error_code = "unsafe_restore_path"; return res;
    }
    if (scope.include_gesture_scripts && pkg.custom_scripts_json.is_object()) {
        for (const auto& [name, val] : pkg.custom_scripts_json.as_object()) {
            if (!val.is_string() || val.as_string().size() > 256u * 1024u ||
                !paths::is_safe_file_name(name) || !ends_with_lua_ci(name) ||
                !paths::safe_local(data_dir / L"gestures" / L"scripts" / paths::utf8_to_wide(name))) {
                res.error_code = "unsafe_script"; return res;
            }
        }
    }
    bool applied = false;
    if (scope.include_settings && pkg.summary.has_settings && !target_config_file.empty()) {
        std::error_code ec; json::Json local_cfg = json::Json::object();
        ScopedJsonWipe wipe_local_cfg{local_cfg};
        if (fs::is_regular_file(target_config_file, ec)) {
            std::string lraw, lerr;
            ScopedStringWipe wipe_lraw{lraw};
            if (!paths::read_file_bounded_utf8(target_config_file, 16u * 1024u * 1024u, lraw, lerr) ||
                !json::parse_json(lraw, local_cfg, lerr) || !local_cfg.is_object()) {
                res.error_code = "invalid_local_config"; return res;
            }
            const fs::path pre = target_config_file.parent_path() /
                paths::utf8_to_wide(std::string(kPreRestoreCfgPrefix) + paths::current_local_stamp_compact() + "-" + next_unique_id("restore") + ".json");
            if (!paths::safe_local(pre) || !fs::copy_file(target_config_file, pre, fs::copy_options::none, ec)) {
                res.error_code = "config_backup_failed"; return res;
            }
            res.pre_restore_backup_path = paths::wide_to_utf8(pre.native());
        }
        const ConfigMergeResult mr = merge_restored_config_json(
            local_cfg, pkg.config_json, local_cfg.contains("backup") ? local_cfg.at_or_null("backup") : current_backup_subtree,
            pkg.portable_secrets_json,
            {scope.preserve_machine_local_paths, scope.include_api_secrets && pkg.summary.encrypted});
        res.restored_api_secrets = mr.restored_api_secrets;
        if (!paths::atomic_write_utf8(target_config_file, mr.merged_config.dump(2))) {
            res.error_code = "write_config_failed"; return res;
        }
        applied = true;
    }
    if (scope.include_settings && !data_dir.empty()) {
        if (pkg.text_expander_rules_json.is_object() || pkg.text_expander_rules_json.is_array()) {
            if (!restore_aux_json(data_dir / L"config" / L"text_expander_rules.json", "text_expander_rules.pre_restore_", pkg.text_expander_rules_json))
                { res.error_code = "write_text_expander_rules_failed"; return res; }
            res.restored_text_expander_rules = pkg.summary.text_expander_rule_count; applied = true;
        }
        if (pkg.translate_history_json.is_object() || pkg.translate_history_json.is_array()) {
            if (!restore_aux_json(data_dir / L"translate" / L"history.json", "translate_history.pre_restore_", pkg.translate_history_json))
                { res.error_code = "write_translate_history_failed"; return res; }
            res.restored_translate_history = pkg.summary.translate_history_count; applied = true;
        }
        if (pkg.translate_vocab_json.is_object() || pkg.translate_vocab_json.is_array()) {
            if (!restore_aux_json(data_dir / L"translate" / L"vocab.json", "translate_vocab.pre_restore_", pkg.translate_vocab_json))
                { res.error_code = "write_translate_vocab_failed"; return res; }
            res.restored_translate_vocab = pkg.summary.translate_vocab_count; applied = true;
        }
    }
    if (scope.include_gesture_scripts && pkg.custom_scripts_json.is_object() && !data_dir.empty()) {
        for (const auto& [name, val] : pkg.custom_scripts_json.as_object()) {
            if (!val.is_string() || !paths::is_safe_file_name(name) || !ends_with_lua_ci(name)) continue;
            if (paths::atomic_write_utf8(data_dir / L"gestures" / L"scripts" / paths::utf8_to_wide(name), val.as_string()))
                { ++res.restored_gesture_scripts; applied = true; }
            else { res.error_code = "write_script_failed"; return res; }
        }
    }
    if (scope.include_todo && pkg.summary.has_todo && !data_dir.empty()) {
        const fs::path todo_dir = data_dir / L"todo";
        TodoDatabase old_db;
        if (TodoStore::load_compacted_readonly(todo_dir, old_db)) {
            const fs::path pre = todo_dir / paths::utf8_to_wide(
                std::string(kPreRestoreTodoPrefix) + paths::current_local_stamp_compact() + "-" + next_unique_id("restore") + ".json");
            if (!paths::atomic_write_utf8(pre, old_db.to_json().dump(2))) { res.error_code = "todo_backup_failed"; return res; }
            res.pre_restore_todo_backup_path = paths::wide_to_utf8(pre.native());
        }
        TodoStore store(todo_dir); TodoError err;
        if (!store.replace_all(TodoDatabase::from_json(pkg.todo_db_json), err)) {
            res.error_code = "write_todo_failed"; return res;
        }
        res.restored_todo_tasks = pkg.summary.todo_task_count;
        if (on_todo_restored) on_todo_restored();
        applied = true;
    }
    if (has_any_clipboard_subtype(scope) && pkg.summary.has_clipboard && clipboard_provider && clipboard_provider->import_snapshot) {
        int imported = 0; std::string cerr;
        if (!clipboard_provider->import_snapshot(scope, pkg.clipboard_json, imported, cerr)) {
            res.error_code = cerr.empty() ? "clipboard_import_failed" : cerr; return res;
        }
        res.restored_clipboard_items = imported; applied = true;
    }
    if (!applied) { res.error_code = "empty_restore_scope"; res.message = "nothing matched restore scope"; return res; }
    res.success = true; res.has_summary = true; res.summary = std::move(pkg.summary);
    res.snapshot_name = paths::wide_to_utf8(source_file.filename().native());
    return res;
}

BackupOperationResult check_local_folder_sync_status(
    const fs::path& folder_path, const json::Json& full_config_json,
    const std::string& last_synced_id, const std::string& last_synced_sha,
    const std::string& last_synced_iso, const BackupScope& scope, const fs::path& data_dir) {
    BackupOperationResult res{}; res.success = true;
    std::error_code ec;
    if (!paths::safe_local(folder_path)) {
        res.success = false; res.error_code = "unsafe_folder"; return res;
    }
    if (!fs::is_directory(folder_path, ec)) {
        res.sync_state = "no_remote"; res.sync_direction = "none"; return res;
    }
    std::string latest_name; std::uint64_t latest_wt = 0;
    for (const auto& e : fs::directory_iterator(folder_path, ec)) {
        if (ec || !paths::safe_local(e.path()) || !e.is_regular_file(ec)) continue;
        const std::string nm = paths::wide_to_utf8(e.path().filename().native());
        if (!has_pack_extension(e.path())) continue;
        std::uint64_t wt = 0;
        if (paths::get_regular_file_write_time(e.path(), wt) && (wt > latest_wt || (wt == latest_wt && nm > latest_name))) {
            latest_wt = wt; latest_name = nm;
        }
    }
    const std::string local_fp = compute_normalized_config_fingerprint(full_config_json);
    const bool local_dirty = (!last_synced_sha.empty() && local_fp != last_synced_sha) ||
                             has_scope_data_modified_after_sync(scope, data_dir, last_synced_iso);
    if (latest_name.empty()) {
        res.sync_state = "no_remote"; res.sync_direction = "push";
        res.local_has_unsynced_changes = true; return res;
    }
    res.remote_latest_snapshot_id = latest_name;
    const bool remote_newer = latest_name != last_synced_id;
    res.local_has_unsynced_changes = local_dirty; res.remote_has_newer_snapshot = remote_newer;
    if (local_dirty && remote_newer) { res.sync_state = "conflict"; res.sync_direction = "conflict"; }
    else if (remote_newer) { res.sync_state = "pull_recommended"; res.sync_direction = "pull"; }
    else if (local_dirty) { res.sync_state = "push_recommended"; res.sync_direction = "push"; }
    else { res.sync_state = "in_sync"; res.sync_direction = "none"; }
    return res;
}
} // namespace coop::todo_sync::pack

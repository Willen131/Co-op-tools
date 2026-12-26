// Purpose: Backup schema compat, controlled deep-merge, and API secret portability
// Entry: coop::todo_sync::pack
// Layer: L4 todo_sync
// Thread: Caller confined
// Ownership: Value types, local DPAPI re-encryption only
// License: GPL-3.0
#include "pack_service.h"
#include "crypto.h"
#include "paths.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <utility>

namespace coop::todo_sync::pack {
namespace {
struct SecretSpec { std::string_view section, key, portable_id; };
constexpr std::array<SecretSpec, 4> kManagedSecrets = {{
    {"translate", "openaiApiKey", "translate.openaiApiKey"},
    {"translate", "deeplApiKey", "translate.deeplApiKey"},
    {"translate", "claudeApiKeyEnc", "translate.claudeApiKey"},
    {"ocr", "customVlmApiKeyEnc", "ocr.customVlmApiKey"},
}};
constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kLegacyPlainSecrets = {{
    {"translate", "claudeApiKey"},
    {"ocr", "customVlmApiKey"},
}};
constexpr std::array<std::pair<std::string_view, std::string_view>, 9> kLocalPathFields = {{
    {"capture", "savePath"}, {"capture", "saveDirectory"}, {"capture", "defaultSavePath"},
    {"capture", "recordingSavePath"}, {"capture", "recordingOutputDir"}, {"capture", "screenshotSavePath"},
    {"general", "customDataDir"}, {"general", "fileManagerCustomPath"}, {"search", "customIndexPath"},
}};
struct ScopedStringWipe {
    std::string& text;
    ~ScopedStringWipe() {
        if (!text.empty()) SecureZeroMemory(text.data(), text.size());
        text.clear();
    }
};
bool is_dpapi_token(std::string_view v) noexcept {
    return v.starts_with(crypto::kAppSecretDpapiPrefix) || v.starts_with(crypto::kDpapiV1Prefix);
}
bool is_managed_secret(std::string_view sec, std::string_view key) noexcept {
    for (const auto& s : kManagedSecrets) if (sec == s.section && key == s.key) return true;
    for (const auto& s : kLegacyPlainSecrets) if (sec == s.first && key == s.second) return true;
    return false;
}
bool is_local_path_field(std::string_view sec, std::string_view key) noexcept {
    for (const auto& p : kLocalPathFields) if (sec == p.first && key == p.second) return true;
    return false;
}
bool is_migration_sentinel(std::string_view key, const json::Json& v) noexcept {
    return v.is_bool() && key.size() > 8u && key.ends_with("Migrated");
}
void deep_merge_obj(json::Json& target, const json::Json& incoming, std::string_view top_sec,
                    int depth, bool preserve_local_paths, int& preserved_paths) {
    if (!target.is_object() || !incoming.is_object() || depth > 12) return;
    if (depth >= 1) {
        for (auto& [k, v] : target.as_object()) {
            if (is_migration_sentinel(k, v) && v.as_bool() && !incoming.contains(k)) v = false;
        }
    }
    for (const auto& [k, val] : incoming.as_object()) {
        if (depth == 0 && (k == "backup" || k == "update")) continue;
        const std::string_view sec = (depth == 0) ? std::string_view(k) : top_sec;
        if (depth == 1 && is_managed_secret(sec, k)) continue;
        if (depth == 1 && preserve_local_paths && is_local_path_field(sec, k)) {
            if (const auto* ex = target.find(k); ex && ex->is_string() && !ex->as_string().empty()) {
                ++preserved_paths;
                continue;
            }
        }
        if (depth == 1 && sec == "translate" && k == "profiles" && val.is_array()) {
            const json::Json::Array prev = (target.contains(k) && target[k].is_array()) ? target[k].as_array() : json::Json::Array{};
            json::Json next_arr = json::Json::array();
            for (const auto& item : val.as_array()) {
                if (!item.is_object()) continue;
                json::Json ni = item;
                const std::string id = ni.get_string("id"), kind = ni.get_string("kind");
                const json::Json* pm = nullptr;
                for (const auto& p : prev) if (p.is_object() && p.get_string("id") == id && p.get_string("kind") == kind) { pm = &p; break; }
                if (pm && !id.empty()) {
                    for (const auto* key : {"apiKeyEnc", "appIdEnc"})
                        if (pm->contains(key)) ni[key] = pm->at_or_null(key);
                }
                next_arr.as_array().push_back(std::move(ni));
            }
            target[k] = std::move(next_arr);
            continue;
        }
        if (val.is_object()) {
            if (!target[k].is_object()) target[k] = json::Json::object();
            deep_merge_obj(target[k], val, sec, depth + 1, preserve_local_paths, preserved_paths);
        } else if (target.contains(k) && target[k].is_object()) continue;
        else target[k] = val;
    }
}
} // namespace

bool is_supported_v2_schema(std::string_view format, int schema_version, int min_reader_version, std::string& out_error) {
    out_error.clear();
    if (format != kBackupFormatV2) { out_error = "unsupported_backup_schema"; return false; }
    if (schema_version < kBackupSchemaVersion) { out_error = "unsupported_backup_schema"; return false; }
    const int min_reader = (min_reader_version > 0) ? min_reader_version : schema_version;
    if (min_reader > kBackupSchemaVersion) { out_error = "backup_requires_newer_app"; return false; }
    return true;
}

void remove_private_fields(json::Json& value) {
    if (value.is_array()) {
        for (auto& item : value.as_array()) remove_private_fields(item);
    } else if (value.is_object()) {
        auto& obj = value.as_object();
        for (auto it = obj.begin(); it != obj.end();) {
            std::string key;
            for (unsigned char ch : it->first)
                if (std::isalnum(ch)) key.push_back(static_cast<char>(std::tolower(ch)));
            bool sensitive = key == "backup" || key == "update" || key == "appid" || key == "appidenc" ||
                key == "externalapienabled" || key == "externalapiallowedroots" || key == "externalapiexcludepaths" ||
                key == "offline" || key == "offlinemode" || key == "pureoffline" || key == "offlineonly" || key == "autostart";
            for (const auto* part : {"apikey","password","passwd","passphrase","secret","token","credential",
                                     "privatekey","accesskey","authorization","cookie"})
                if (key.find(part) != std::string::npos) sensitive = true;
            if (sensitive || (it->second.is_string() && is_dpapi_token(it->second.as_string()))) {
                it->second.wipe_strings();
                it = obj.erase(it);
            } else {
                remove_private_fields(it->second);
                ++it;
            }
        }
    } else if (value.is_string() && is_dpapi_token(value.as_string())) {
        value.wipe_strings();
        value = nullptr;
    }
}

int sanitize_and_extract_api_secrets(json::Json& in_out_config, bool allow_extract_plain, json::Json& out_portable_secrets) {
    out_portable_secrets = json::Json::object();
    if (!in_out_config.is_object()) return 0;
    int extracted = 0;
    auto pull = [&](json::Json& obj, std::string_view key, const std::string& portable_id) {
        const std::string key_name(key);
        auto* f = obj.find(key_name);
        if (!f || !f->is_string()) return;
        std::string raw = f->as_string();
        ScopedStringWipe wipe_raw{raw};
        f->wipe_strings();
        obj.erase(key_name);
        if (allow_extract_plain && !raw.empty() && !out_portable_secrets.contains(portable_id)) {
            std::string plain;
            ScopedStringWipe wipe_plain{plain};
            if (is_dpapi_token(raw)) {
                if (crypto::unprotect_app_secret_dpapi(raw, plain) && !plain.empty()) {
                    out_portable_secrets[portable_id] = plain;
                    ++extracted;
                }
            } else {
                out_portable_secrets[portable_id] = raw;
                ++extracted;
            }
        }
    };
    for (const auto& s : kManagedSecrets) {
        if (auto* sec = in_out_config.find(std::string(s.section)); sec && sec->is_object())
            pull(*sec, s.key, std::string(s.portable_id));
    }
    for (const auto& s : kLegacyPlainSecrets) {
        if (auto* sec = in_out_config.find(std::string(s.first)); sec && sec->is_object()) {
            const std::string pid = (s.first == "translate") ? "translate.claudeApiKey" : "ocr.customVlmApiKey";
            pull(*sec, s.second, pid);
        }
    }
    if (auto* tr = in_out_config.find("translate"); tr && tr->is_object()) {
        if (auto* profs = tr->find("profiles"); profs && profs->is_array()) {
            for (auto& prof : profs->as_array()) {
                if (!prof.is_object()) continue;
                const std::string pid = prof.get_string("id");
                const std::string base = pid.empty() ? "" : ("translate.profile." + pid);
                for (const auto& [fk, suf] : std::array<std::pair<std::string_view, std::string_view>, 4>{{
                        {"apiKeyEnc",".apiKey"},{"apiKey",".apiKey"},{"appIdEnc",".appId"},{"appId",".appId"}}}) {
                    if (!base.empty()) pull(prof, fk, base + std::string(suf));
                    else prof.erase(std::string(fk));
                }
            }
        }
    }
    remove_private_fields(in_out_config);
    return extracted;
}

std::string compute_normalized_config_fingerprint(const json::Json& full_config_json) {
    json::Json norm = full_config_json.is_object() ? full_config_json : json::Json::object();
    norm.erase("backup");
    norm.erase("update");
    json::Json dummy;
    (void)sanitize_and_extract_api_secrets(norm, false, dummy);
    for (const auto& p : kLocalPathFields) {
        if (auto* sec = norm.find(std::string(p.first)); sec && sec->is_object()) sec->erase(std::string(p.second));
    }
    return crypto::sha256_hex(norm.dump());
}

ConfigMergeResult merge_restored_config_json(
    const json::Json& local_config,
    const json::Json& restored_config,
    const json::Json& current_local_backup_subtree,
    const json::Json& portable_secrets,
    const ConfigMergeOptions& options) {
    ConfigMergeResult res{};
    json::Json base = local_config.is_object() ? local_config : json::Json::object();
    json::Json incoming = restored_config.is_object() ? restored_config : json::Json::object();
    remove_private_fields(incoming);
    deep_merge_obj(base, incoming, {}, 0, options.preserve_machine_local_paths, res.preserved_local_paths);

    if (options.apply_portable_api_secrets && portable_secrets.is_object() && !portable_secrets.as_object().empty()) {
        for (const auto& s : kManagedSecrets) {
            const auto* pv = portable_secrets.find(std::string(s.portable_id));
            if (!pv || !pv->is_string() || pv->as_string().empty()) continue;
            std::string enc;
            if (crypto::protect_app_secret_dpapi(pv->as_string(), enc)) {
                base[std::string(s.section)][std::string(s.key)] = std::move(enc);
                ++res.restored_api_secrets;
            }
        }
        if (auto* tr = base.find("translate"); tr && tr->is_object()) {
            if (auto* profs = tr->find("profiles"); profs && profs->is_array()) {
                for (auto& prof : profs->as_array()) {
                    if (!prof.is_object()) continue;
                    const std::string id = prof.get_string("id");
                    if (id.empty()) continue;
                    for (const auto& [suf, ek] : std::array<std::pair<std::string_view, std::string_view>, 2>{{
                            {".apiKey","apiKeyEnc"},{".appId","appIdEnc"}}}) {
                        const auto* pv = portable_secrets.find("translate.profile." + id + std::string(suf));
                        if (!pv || !pv->is_string() || pv->as_string().empty()) continue;
                        std::string enc;
                        if (crypto::protect_app_secret_dpapi(pv->as_string(), enc)) {
                            prof[std::string(ek)] = std::move(enc);
                            ++res.restored_api_secrets;
                        }
                    }
                }
            }
        }
    }
    base.erase("backup");
    if (current_local_backup_subtree.is_object() && !current_local_backup_subtree.as_object().empty())
        base["backup"] = current_local_backup_subtree;
    res.merged_config = std::move(base);
    return res;
}

bool has_scope_data_modified_after_sync(const BackupScope& scope, const fs::path& data_dir, std::string_view last_synced_iso) {
    if (data_dir.empty()) return false;
    std::uint64_t synced_ticks = 0;
    const bool has_sync = paths::parse_utc_iso_to_filetime(last_synced_iso, synced_ticks);
    const std::uint64_t threshold = has_sync ? (synced_ticks + 10000000ULL) : 0ULL;
    auto check = [&](const fs::path& p, bool need_non_empty) {
        std::uint64_t wt = 0; bool non_empty = false;
        if (!paths::get_regular_file_write_time(p, wt, &non_empty)) return false;
        if (need_non_empty && !non_empty) return false;
        return !has_sync || wt >= threshold;
    };
    if (scope.include_settings) {
        if (check(data_dir / L"config" / L"text_expander_rules.json", false) ||
            check(data_dir / L"translate" / L"history.json", false) ||
            check(data_dir / L"translate" / L"vocab.json", false)) return true;
    }
    if (scope.include_todo) {
        if (check(data_dir / L"todo" / L"todo.db.json", false) ||
            check(data_dir / L"todo" / L"todo.wal.jsonl", true)) return true;
    }
    if (scope.include_gesture_scripts) {
        const fs::path scripts_dir = data_dir / L"gestures" / L"scripts";
        std::error_code ec;
        if (paths::safe_local(scripts_dir) && fs::is_directory(scripts_dir, ec)) {
            for (const auto& entry : fs::directory_iterator(scripts_dir, ec)) {
                if (ec || !entry.is_regular_file(ec)) continue;
                const std::string nm = paths::wide_to_utf8(entry.path().filename().native());
                if (nm.size() < 4u || !paths::is_safe_file_name(nm)) continue;
                const auto ext = nm.substr(nm.size() - 4u);
                if (ext[0] == '.' && std::tolower(static_cast<unsigned char>(ext[1])) == 'l' &&
                    std::tolower(static_cast<unsigned char>(ext[2])) == 'u' &&
                    std::tolower(static_cast<unsigned char>(ext[3])) == 'a' && check(entry.path(), false))
                    return true;
            }
        }
    }
    return false;
}

} // namespace coop::todo_sync::pack

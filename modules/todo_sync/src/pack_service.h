// Purpose: Offline .ctpack v2 backup, merge-compat, and folder sync service API
// Entry: coop::todo_sync::pack
// Layer: L4 todo_sync
// Thread: Caller confined
// Ownership: Value structs and optional DIP callbacks
// License: GPL-3.0
#pragma once
#include "json.h"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace coop::todo_sync::pack {

namespace fs = std::filesystem;

inline constexpr int kBackupSchemaVersion = 2;
inline constexpr int kBackupMinReaderVersion = 2;
inline constexpr int kConfigSchemaVersion = 1;
inline constexpr int kLegacyBackupSchemaVersion = 1;
inline constexpr std::string_view kBackupFormatV2 = "cooptools-backup-pack";
inline constexpr std::string_view kBackupFormatV1 = "cooptools-config-backup";
inline constexpr std::string_view kLegacyConfigJsonFormat = "legacy-config-json";
inline constexpr std::string_view kBackupFilePrefix = "cooptools-backup-";
inline constexpr std::string_view kBackupFileExtension = ".ctpack";
inline constexpr std::string_view kEncryptedBackupFileExtension = ".enc.ctpack";

bool has_pack_extension(const fs::path& file);

struct BackupScope {
    bool include_settings{true};
    bool include_gesture_scripts{true};
    bool include_todo{true};
    bool include_clipboard{false};
    bool include_api_secrets{false};
    bool preserve_machine_local_paths{true};
    bool clipboard_text{true};
    bool clipboard_color{true};
    bool clipboard_image{false};
    bool clipboard_file{false};
    int clipboard_max_image_kb{2048};
    int clipboard_max_total_image_mb{16};
    int clipboard_max_items{500};
};

struct ClipboardBackupCounts { int text{}, color{}, image{}, file{}, skipped_images{}; };

struct BackupPackageSummary {
    std::string format;
    int schema_version{}, min_reader_version{}, config_schema_version{};
    bool encrypted{}, requires_passphrase{};
    std::string app_version, exported_at, machine_name, content_fingerprint;
    BackupScope scope;
    bool has_settings{};
    int api_secret_count{}, workflow_count{}, text_expander_rule_count{};
    int translate_history_count{}, translate_vocab_count{}, gesture_script_count{};
    bool has_todo{};
    int todo_task_count{}, todo_list_count{}, todo_group_count{};
    bool has_clipboard{};
    ClipboardBackupCounts clipboard_counts;
};

struct ExtractedBackupPackage {
    BackupPackageSummary summary;
    json::Json config_json{json::Json::object()};
    json::Json portable_secrets_json{json::Json::object()};
    json::Json text_expander_rules_json{nullptr};
    json::Json translate_history_json{nullptr};
    json::Json translate_vocab_json{nullptr};
    json::Json custom_scripts_json{json::Json::object()};
    json::Json todo_db_json{json::Json::object()};
    json::Json clipboard_json{json::Json::object()};
};

struct ClipboardBackupProvider {
    std::function<bool(const BackupScope&, json::Json&, std::string&)> export_snapshot;
    std::function<bool(const BackupScope&, const json::Json&, int&, std::string&)> import_snapshot;
};

struct BackupOperationResult {
    bool success{};
    std::string error_code, message, snapshot_name;
    std::string pre_restore_backup_path, pre_restore_todo_backup_path;
    std::uint64_t bytes_transferred{};
    int restored_gesture_scripts{}, restored_todo_tasks{}, restored_clipboard_items{};
    int restored_text_expander_rules{}, restored_translate_history{}, restored_translate_vocab{};
    int restored_api_secrets{};
    std::string sync_state, sync_direction;
    std::string remote_latest_snapshot_id, remote_latest_modified_at, remote_latest_machine;
    bool local_has_unsynced_changes{}, remote_has_newer_snapshot{}, has_summary{};
    BackupPackageSummary summary;
};

struct ConfigMergeOptions { bool preserve_machine_local_paths{true}; bool apply_portable_api_secrets{false}; };
struct ConfigMergeResult { json::Json merged_config{json::Json::object()}; int restored_api_secrets{}, preserved_local_paths{}; };

BackupScope sanitize_scope(const BackupScope& raw) noexcept;
json::Json scope_to_json(const BackupScope& s);
BackupScope scope_from_json(const json::Json& v, const BackupScope& fallback = {});
json::Json summary_to_json(const BackupPackageSummary& s);
json::Json result_to_json(const BackupOperationResult& r);

// Merge & compat helpers (pack_merge.cpp)
bool is_supported_v2_schema(std::string_view format, int schema_version, int min_reader_version, std::string& out_error);
void remove_private_fields(json::Json& value);
int sanitize_and_extract_api_secrets(json::Json& in_out_config, bool allow_extract_plain, json::Json& out_portable_secrets);
std::string compute_normalized_config_fingerprint(const json::Json& full_config_json);
ConfigMergeResult merge_restored_config_json(
    const json::Json& local_config,
    const json::Json& restored_config,
    const json::Json& current_local_backup_subtree,
    const json::Json& portable_secrets,
    const ConfigMergeOptions& options);
bool has_scope_data_modified_after_sync(const BackupScope& scope, const fs::path& data_dir, std::string_view last_synced_iso);

// Offline pack & local folder sync operations (pack_service.cpp)
json::Json build_snapshot_envelope(
    const json::Json& full_config_json,
    const fs::path& data_dir,
    const BackupScope& scope,
    const ClipboardBackupProvider* clipboard_provider = nullptr,
    std::string* out_clipboard_warning = nullptr,
    bool allow_portable_api_secrets = false);

bool verify_and_extract_package(
    std::string_view raw_or_encrypted_bytes,
    std::string_view passphrase_utf8,
    ExtractedBackupPackage& out_pkg,
    std::string& out_error);

bool inspect_package_bytes(
    std::string_view raw_or_encrypted_bytes,
    std::string_view passphrase_utf8,
    BackupPackageSummary& out_summary,
    std::string& out_error);

bool inspect_local_package_file(
    const fs::path& source_file,
    std::string_view passphrase_utf8,
    BackupPackageSummary& out_summary,
    std::string& out_error);

BackupOperationResult export_local_package(
    const fs::path& target_file,
    const BackupScope& scope,
    bool encrypt,
    std::string_view passphrase_utf8,
    const json::Json& full_config_json,
    const fs::path& data_dir,
    const ClipboardBackupProvider* clipboard_provider = nullptr);

BackupOperationResult import_local_package(
    const fs::path& source_file,
    const BackupScope& restore_scope,
    std::string_view passphrase_utf8,
    const fs::path& target_config_file,
    const fs::path& data_dir,
    const json::Json& current_local_backup_subtree,
    const ClipboardBackupProvider* clipboard_provider = nullptr,
    const std::function<void()>& on_todo_restored = {});

BackupOperationResult check_local_folder_sync_status(
    const fs::path& folder_path,
    const json::Json& full_config_json,
    const std::string& last_synced_snapshot_id,
    const std::string& last_synced_config_sha256,
    const std::string& last_synced_at_iso,
    const BackupScope& scope,
    const fs::path& data_dir);

} // namespace coop::todo_sync::pack

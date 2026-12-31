// Purpose: Config schema v1 and immutable UI metadata
// Entry: coop_settings_v1, coop::FindSetting
// Layer: L3 plugin SDK
// Thread: Any
// Ownership: Static UTF-8 strings and arrays, never free
// License: GPL-3.0
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct CoopChoice {
    const char *value, *label_key, *zh, *en;
} CoopChoice;

typedef struct CoopSetting {
    const char *id, *page_id, *tab_id, *domain, *field_path, *rpc_method, *default_json;
    const char *hotkey_or_action, *locked_by_flag, *unit, *secondary_action;
    const char *label_key, *desc_key, *label_zh, *label_en, *desc_zh, *desc_en;
    const char *keywords, *section_zh, *section_en;
    const char *parent_id, *parent_domain, *parent_field, *hint_zh, *hint_en;
    const char *kind, *level;
    int32_t min_val, max_val, step_val, danger_action;
    const char *condition, *arguments_json, *on_unmet;
    const CoopChoice* choices;
    size_t choices_count;
    int32_t import_only; // Retired keys must never appear as writable settings.
} CoopSetting;

const CoopSetting* coop_settings_v1(size_t* count);
#ifdef __cplusplus
}
#include <span>
#include <string_view>
namespace coop {
[[nodiscard]] std::span<const CoopSetting> SettingsSchema() noexcept;
[[nodiscard]] const CoopSetting* FindSetting(std::string_view id) noexcept;
} // namespace coop
#endif

// Purpose: Register TodoSync domain with CommandBus and expose local JSON dispatch
// Entry: coop::todo_sync::Register, DispatchLocalJson
// Layer: L4 todo_sync
// Thread: UI thread
// Ownership: CommandBus owns registered module instance
// License: GPL-3.0
#pragma once
#include <coop/PluginSdk.h>
#include <string>
#include <string_view>

namespace coop::todo_sync {
[[nodiscard]] Status Register(CommandBus& bus) noexcept;
// Shared path boundary for CLI scopes, results and pack files.
[[nodiscard]] bool IsSafeLocalPath(std::string_view path) noexcept;
// Separate explicit one-shot entry. Never dispatched by CommandBus or MCP.
[[nodiscard]] int ManualPackSync(std::string_view options, std::string_view credentials, std::string& response) noexcept;
// Local JSON dispatch (offline only). Portable actions also available via TodoSync IPC:
// shortcuts_create, shortcuts_status, shortcuts_remove, portable_clean. Creation targets
// CoopTools.exe beside portable.flag. Supply both desktop_dir and programs_dir as absolute
// directories within data_dir for a sandbox. Removal needs only the original data_dir.
[[nodiscard]] int DispatchLocalJson(std::string_view request_json, std::string& out_response_json) noexcept;
} // namespace coop::todo_sync

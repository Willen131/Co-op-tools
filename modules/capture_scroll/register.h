// Purpose: Register capture scroll commands.
// Entry: Register.
// Thread: Host UI.
// Ownership: CommandBus.
// Dependencies: coop_plugin_sdk.
// Failure: propagate errors at the module boundary.
#pragma once
#include <coop/PluginSdk.h>
namespace coop::capture_scroll {
[[nodiscard]] Status Register(CommandBus&) noexcept;
}

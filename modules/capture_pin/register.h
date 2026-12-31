// Purpose: Register capture pin commands.
// Entry: Register.
// Thread: Host UI.
// Ownership: CommandBus.
// Dependencies: coop_plugin_sdk.
// Failure: propagate errors at the module boundary.
#pragma once
#include <coop/PluginSdk.h>
namespace coop::capture_pin {
[[nodiscard]] Status Register(CommandBus&) noexcept;
}

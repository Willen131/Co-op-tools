// Purpose: Register all four inspector tools
// Entry: Register
// Layer: L4 dev_inspector
// Thread: UI thread
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#pragma once
#include <coop/PluginSdk.h>
namespace coop::dev_inspector {
[[nodiscard]] Status Register(CommandBus &) noexcept;
}

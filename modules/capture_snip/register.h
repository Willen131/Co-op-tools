// Purpose: Screenshot module registration
// Entry: Register
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#pragma once
#include <coop/PluginSdk.h>
namespace coop::capture_snip {
Status Register(CommandBus &) noexcept;
}

// Purpose: Register file, content, launcher and preview commands
// Entry: Register
// Layer: L4 search
// Thread: UI, asynchronous work on private workers
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#pragma once
#include <coop/PluginSdk.h>
namespace coop::search_omni {
Status Register(CommandBus&) noexcept;
int runIFilterWorkerMain(bool enableTestFaults) noexcept;
}

// Purpose: register clipboard and text expander together
// Entry: Register
// Layer: L4
// Thread: host UI
// Ownership: CommandBus owns both adapters
// License: GPL-3.0
#pragma once
#include <coop/PluginSdk.h>
namespace coop::clipboard_input {
[[nodiscard]] Status Register(CommandBus&) noexcept;
}

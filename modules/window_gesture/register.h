// Purpose: Register input and window tools atomically
// Entry: register.h
// Layer: L4 window_gesture
// Thread: UI-Thread
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#pragma once
#include <coop/PluginSdk.h>

namespace coop::window_gesture {
using SuperPanelLauncher = bool (*)() noexcept;
void SetSuperPanelLauncher(SuperPanelLauncher fn) noexcept;
[[nodiscard]] Status Register(CommandBus&) noexcept;
}

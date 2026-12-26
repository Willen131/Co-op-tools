// Purpose: Register present_assist domain tools (Spotlight, Keycast) with CommandBus
// Entry: coop::present_assist::Register
// Layer: L4 present_assist
// Thread: UI thread
// Ownership: CommandBus owns registered module instances; atomic rollback on failure
// License: GPL-3.0
#pragma once
#include <coop/PluginSdk.h>

namespace coop::present_assist {
[[nodiscard]] Status Register(CommandBus& bus) noexcept;
} // namespace coop::present_assist

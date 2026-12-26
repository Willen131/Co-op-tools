// Purpose: Register Recorder and AutoZoom
// Entry: Register
// Layer: L4 capture_studio
// Thread: Host UI
// Ownership: Bus owns both adapters
// License: GPL-3.0
#pragma once
#include <coop/PluginSdk.h>

namespace coop::capture_studio {
// Empty or "show" opens controls. Only an explicit Record click starts capture.
// "stop" ends recording, "theme clay light" updates palette and appearance.
[[nodiscard]] Status Register(CommandBus& bus) noexcept;
}

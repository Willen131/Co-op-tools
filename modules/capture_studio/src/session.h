// Purpose: Inject a private recording provider for end-to-end sandbox tests
// Entry: registerSession
// Layer: L4 capture_studio
// Thread: UI creates the session, worker invokes provider
// Ownership: Function pointer remains valid for process lifetime
// License: GPL-3.0
#pragma once
#include "../register.h"
#include "media.h"
namespace coop::capture_studio {
using Source=decltype(&recordMonitor);
Status registerSession(CommandBus&,Source) noexcept;
}

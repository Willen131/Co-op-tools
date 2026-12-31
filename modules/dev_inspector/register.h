// Purpose: Register all four inspector tools
// Entry: Register
// Layer: L4 dev_inspector
// Thread: UI thread
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#pragma once
#include <coop/PluginSdk.h>
#include <windows.h>
namespace coop::dev_inspector {
[[nodiscard]] Status Register(CommandBus &) noexcept;
// WU02-only launch proof. Verifier and inner Job are borrowed; inherited
// controller and outer-job capabilities belong to the validation attempt.
[[nodiscard]] bool BindPickerScope(HANDLE verifier,HANDLE inner,HANDLE controller,HANDLE outer) noexcept;
// ST01-only launch proof. Verifier, inner Job and outer Job are borrowed from r.st01Scope.
[[nodiscard]] bool BindSt01PickerScope(HANDLE verifier,HANDLE inner,HANDLE outer) noexcept;
}

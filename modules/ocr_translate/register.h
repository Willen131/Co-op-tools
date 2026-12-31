// Purpose: Register OCR and translation commands and expose workspace launcher bridge
// Entry: Register, SetWorkspaceLauncher
// Layer: L4 ocr_translate
// Thread: UI-Thread
// Ownership: request-scoped values and RAII resources
// License: GPL-3.0
#pragma once
#include <coop/PluginSdk.h>
#include <string_view>

namespace coop::ocr_translate {
void SetWorkspaceLauncher(void (*launcher)(std::wstring_view) noexcept) noexcept;
[[nodiscard]] Status Register(CommandBus&) noexcept;
}

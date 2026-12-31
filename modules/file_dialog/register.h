// Purpose: Register file_dialog domain tools (DialogJump, FileLocksmith) with CommandBus
// Entry: coop::file_dialog::Register
// Layer: L4 file_dialog
// Thread: UI thread
// Ownership: CommandBus owns registered module instances; atomic rollback on failure
// License: GPL-3.0
#pragma once
#include <coop/PluginSdk.h>
#include <filesystem>

namespace coop::file_dialog {
[[nodiscard]] Status Register(CommandBus& bus, const std::filesystem::path& data = {}) noexcept;
} // namespace coop::file_dialog

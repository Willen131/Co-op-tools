// Purpose: Borrowed IPC views and bounded frame codec
// Entry: DecodeCommand, EncodeCommand
// Layer: L3 plugin SDK
// Thread: Any
// Ownership: Decoded strings borrow the input span
// License: GPL-3.0
#pragma once
#include "KernelIpc.h"
#include "PluginSdk.h"
#include <optional>
#include <span>

namespace coop {
struct Request {
    std::uint32_t sequence;
    Command command;
};
[[nodiscard]] std::optional<Request> DecodeCommand(std::span<const std::uint8_t>) noexcept;
[[nodiscard]] std::size_t EncodeCommand(const Request&, std::span<std::uint8_t>) noexcept;
[[nodiscard]] std::size_t EncodeReply(std::uint32_t sequence, Status, std::span<std::uint8_t>) noexcept;
} // namespace coop

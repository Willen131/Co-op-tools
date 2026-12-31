#pragma once
// Purpose: CommandBus IPC client (OCR/Pin) and single-instance WM_COPYDATA.
// Entry: send_command_bus_ocr, send_command_bus_pin, try_forward_to_existing.
// Layer: L5 ui_host
// Thread: pipe I/O runs synchronously with short timeouts on a detached-free helper.
// Ownership: owning UTF-8 buffers; RAII UniqueHandle for named pipes.
// License: GPL-3.0

#include <windows.h>
#include <cstdint>
#include <string>
#include <string_view>

namespace coop::viewer {

struct IpcDispatchResult {
    bool ok = false;
    uint16_t statusDetail = 0;
    std::wstring message;
};

inline constexpr uint32_t kDefaultIpcTimeoutMs = 2500u;

[[nodiscard]] std::string build_ocr_payload_json(std::wstring_view imagePath, std::string_view jobId);
[[nodiscard]] IpcDispatchResult send_command_bus_ocr(
    std::wstring_view imagePath,
    HANDLE cancelEvent = nullptr,
    uint32_t timeoutMs = kDefaultIpcTimeoutMs,
    std::wstring_view endpoint = L"Kernel.v1") noexcept;
[[nodiscard]] IpcDispatchResult send_command_bus_pin(
    std::wstring_view imagePath,
    HANDLE cancelEvent = nullptr,
    uint32_t timeoutMs = kDefaultIpcTimeoutMs,
    std::wstring_view endpoint = L"Kernel.v1") noexcept;
[[nodiscard]] bool try_forward_to_existing_viewer(std::wstring_view imagePath) noexcept;

} // namespace coop::viewer

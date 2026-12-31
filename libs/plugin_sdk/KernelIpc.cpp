// Purpose: Length checked little-endian IPC framing
// Entry: coop_dispatch_frame_v1
// Layer: L3 plugin SDK
// Thread: Caller thread, dispatch on UI
// Ownership: No retained views or allocations
// License: GPL-3.0
#include <coop/KernelIpc.hpp>
#include <cstring>
#include <windows.h>

namespace {
using Bytes = std::span<const std::uint8_t>;
using Buffer = std::span<std::uint8_t>;
constexpr std::uint32_t Magic = 0x504f4f43; // COOP
template<class T>
T Read(Bytes data, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, data.data() + offset, sizeof(T));
    return value; // Windows x64 / ARM64 are little-endian.
}
template<class T>
void Put(Buffer data, std::size_t offset, T value) noexcept {
    std::memcpy(data.data() + offset, &value, sizeof(T));
}
void Header(Buffer data, std::uint16_t op, coop::ToolId tool, std::uint16_t detail,
            std::uint32_t seq, std::uint32_t size) noexcept {
    Put(data, 0, Magic);
    Put(data, 4, std::uint16_t{1});
    Put(data, 6, op);
    Put(data, 8, tool);
    Put(data, 10, detail);
    Put(data, 12, seq);
    Put(data, 16, size);
}
bool Utf8(std::string_view text) noexcept {
    return text.empty() || (text.size() <= COOP_MAX_PAYLOAD &&
        text.find('\0') == std::string_view::npos &&
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                            static_cast<int>(text.size()), nullptr, 0) > 0);
}
} // namespace

namespace coop {
std::optional<Request> DecodeCommand(Bytes data) noexcept {
    if (data.size() < COOP_HEADER_BYTES || Read<std::uint32_t>(data, 0) != Magic ||
        Read<std::uint16_t>(data, 4) != 1) return {};
    const auto op = Read<std::uint16_t>(data, 6);
    const auto tool = Read<ToolId>(data, 8);
    const auto detail = Read<std::uint16_t>(data, 10);
    const auto seq = Read<std::uint32_t>(data, 12);
    const auto size = Read<std::uint32_t>(data, 16);
    if (size > COOP_MAX_PAYLOAD || size != data.size() - COOP_HEADER_BYTES) return {};
    if (op == COOP_SUMMON && FindTool(tool) && detail == 0) {
        const std::string_view payload(reinterpret_cast<const char*>(data.data() + COOP_HEADER_BYTES), size);
        if (Utf8(payload)) return Request{seq, Summon{tool, payload}};
    }
    if (size) return {};
    if (op == COOP_DISMISS && FindTool(tool) && detail == 0) return Request{seq, Dismiss{tool}};
    if (tool != ToolId::Invalid) return {};
    if (op == COOP_TRIM && detail <= static_cast<unsigned>(TrimLevel::Critical))
        return Request{seq, TrimMemory{static_cast<TrimLevel>(detail)}};
    if (op == COOP_POWER && detail <= static_cast<unsigned>(PowerState::Resume))
        return Request{seq, PowerStateChange{static_cast<PowerState>(detail)}};
    return {};
}

std::size_t EncodeCommand(const Request& request, Buffer out) noexcept {
    if (out.size() < COOP_HEADER_BYTES) return 0;
    auto& cmd = request.command;
    if (auto* s = std::get_if<Summon>(&cmd)) {
        if (!FindTool(s->tool) || !Utf8(s->payload) || s->payload.size() > out.size() - COOP_HEADER_BYTES)
            return 0;
        if (!s->payload.empty())
            std::memmove(out.data() + COOP_HEADER_BYTES, s->payload.data(), s->payload.size());
        Header(out, COOP_SUMMON, s->tool, 0, request.sequence, static_cast<std::uint32_t>(s->payload.size()));
        return COOP_HEADER_BYTES + s->payload.size();
    }
    if (auto* d = std::get_if<Dismiss>(&cmd)) {
        if (!FindTool(d->tool)) return 0;
        Header(out, COOP_DISMISS, d->tool, 0, request.sequence, 0);
    } else if (auto* t = std::get_if<TrimMemory>(&cmd)) {
        if (t->level > TrimLevel::Critical) return 0;
        Header(out, COOP_TRIM, ToolId::Invalid, static_cast<std::uint16_t>(t->level), request.sequence, 0);
    } else {
        const auto p = std::get<PowerStateChange>(cmd);
        if (p.state > PowerState::Resume) return 0;
        Header(out, COOP_POWER, ToolId::Invalid, static_cast<std::uint16_t>(p.state), request.sequence, 0);
    }
    return COOP_HEADER_BYTES;
}
std::size_t EncodeReply(std::uint32_t sequence, Status status, Buffer out) noexcept {
    if (out.size() < COOP_HEADER_BYTES) return 0;
    Header(out, COOP_ACK, ToolId::Invalid, static_cast<std::uint16_t>(status), sequence, 0);
    return COOP_HEADER_BYTES;
}
} // namespace coop

extern "C" size_t coop_dispatch_frame_v1(void* bus, const uint8_t* frame, size_t size,
                                          uint8_t* reply, size_t capacity) {
    if (!bus || !frame || !reply || size > COOP_HEADER_BYTES + COOP_MAX_PAYLOAD ||
        capacity < COOP_HEADER_BYTES) return 0;
    const auto req = coop::DecodeCommand({frame, size});
    if (!req) return 0;
    const auto status = static_cast<coop::CommandBus*>(bus)->Dispatch(req->command);
    return coop::EncodeReply(req->sequence, status, {reply, capacity});
}

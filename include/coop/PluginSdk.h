// Purpose: Module lifecycle and synchronous commands
// Entry: CommandBus::Register, Dispatch
// Layer: L3 plugin SDK
// Thread: UI thread
// Ownership: Bus owns each registered module
// License: GPL-3.0
#pragma once
#include "ToolId.h"
#include <memory>
#include <variant>

namespace coop {
class CommandBus;
enum class Status : std::uint16_t {
    Ok, InvalidArgument, AlreadyRegistered, NotRegistered, Busy, Unsupported, Failed
};
enum class TrimLevel : std::uint8_t { Idle, Pressure, Critical };
enum class PowerState : std::uint8_t { Normal, BatterySaver, Suspend, Resume };
struct Summon { ToolId tool; std::string_view payload{}; };
struct Dismiss { ToolId tool; };
struct TrimMemory { TrimLevel level; };
struct PowerStateChange { PowerState state; };
using Command = std::variant<Summon, Dismiss, TrimMemory, PowerStateChange>;

struct IToolModule {
    virtual ~IToolModule() = default;
    virtual Status OnRegister(CommandBus&) noexcept { return Status::Ok; }
    virtual Status OnSummon(const Summon&) noexcept = 0;
    virtual void OnDismiss() noexcept = 0;
    virtual void OnTrimMemory(TrimLevel) noexcept = 0;
    virtual void OnPowerStateChange(PowerState) noexcept = 0;
    // Exit only. Detach input callbacks without waiting, doing I/O or dismissing UI.
    virtual void OnUnhook() noexcept {}
};

class CommandBus final {
public:
    CommandBus() = default;
    ~CommandBus();
    CommandBus(const CommandBus&) = delete;
    CommandBus& operator=(const CommandBus&) = delete;
    [[nodiscard]] Status Register(ToolId, std::unique_ptr<IToolModule>) noexcept;
    [[nodiscard]] Status Unregister(ToolId) noexcept;
    [[nodiscard]] bool Contains(ToolId) const noexcept;
    [[nodiscard]] Status Dispatch(const Command&) noexcept;
    // Begin shutdown. Only the final input stop commands remain admissible.
    [[nodiscard]] Status Unhook() noexcept;
    [[nodiscard]] Status Shutdown() noexcept;
private:
    void unhookSlots() noexcept;
    void destroySlots() noexcept;
    std::array<std::unique_ptr<IToolModule>, kTools.size()> modules_{};
    std::array<bool, kTools.size()> busy_{};
    // Nonblocking admission for concurrent callers. Module callbacks still
    // belong on their owner thread. Quiesce producers before destruction.
    mutable bool mutating_{};
    bool broadcasting_{};
    bool unhooked_{};
    bool closed_{false};
};
} // namespace coop

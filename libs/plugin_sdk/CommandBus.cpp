// Purpose: Synchronous dispatch and safe lifecycle transitions
// Entry: CommandBus
// Layer: L3 plugin SDK
// Thread: UI thread
// Ownership: Each slot uniquely owns one module
// License: GPL-3.0
#include <coop/PluginSdk.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <utility>
#include <vector>

namespace coop {
namespace {
// Reuse the existing byte as an admission gate. Same-thread nested commands
// still use the per-tool guards. Competing threads never wait except ~CommandBus.
class Admission {
    static inline thread_local Admission* top{};
    Admission* previous = top;
    bool& gate;
    bool admitted{};
public:
    explicit Admission(bool& flag, bool wait = false) noexcept : gate(flag) {
        for (auto* p = top; p; p = p->previous)
            if (&p->gate == &gate) { admitted = true; return; }
        auto ref = std::atomic_ref(gate);
        for (;;) {
            bool expected = false;
            if (ref.compare_exchange_strong(expected, true, std::memory_order_acquire)) {
                admitted = true;
                top = this;
                return;
            }
            if (!wait) return;
            ref.wait(true, std::memory_order_relaxed);
        }
    }
    explicit operator bool() const noexcept { return admitted; }
    ~Admission() {
        if (top != this) return;
        top = previous;
        auto ref = std::atomic_ref(gate);
        ref.store(false, std::memory_order_release);
        ref.notify_all();
    }
};
static_assert(std::atomic_ref<bool>::is_always_lock_free &&
              std::atomic_ref<bool>::required_alignment <= alignof(bool));
static_assert(kTools.size() <= 64);

// Wait-free per-bus registered bitmask so Contains() never reports false under concurrent Dispatch.
struct BusMaskSlot {
    std::atomic<const CommandBus*> bus{nullptr};
    std::atomic<std::uint64_t> mask{0};
};
std::array<BusMaskSlot, 256> g_bus_masks{};
std::atomic<std::uint32_t> g_bus_mask_overflow{0};
std::mutex g_overflow_mutex;
std::vector<const CommandBus*> g_overflow_buses;
const char g_claiming_sentinel = 0;

const CommandBus* claiming_tag() noexcept {
    return reinterpret_cast<const CommandBus*>(&g_claiming_sentinel);
}

std::uint64_t compute_mask(const std::array<std::unique_ptr<IToolModule>, kTools.size()>& modules) noexcept {
    std::uint64_t mask = 0;
    for (std::size_t i = 0; i < modules.size(); ++i) {
        if (modules[i]) mask |= (std::uint64_t{1} << i);
    }
    return mask;
}

void overflow_mark(const CommandBus* self) noexcept {
    std::lock_guard lock(g_overflow_mutex);
    if (std::ranges::find(g_overflow_buses, self) != g_overflow_buses.end()) return;
    try {
        g_overflow_buses.push_back(self);
    } catch (...) {
        // Conservatively bump overflow count on OOM so Contains() still takes the safe fallback.
    }
    g_bus_mask_overflow.fetch_add(1, std::memory_order_release);
}

void overflow_unmark(const CommandBus* self) noexcept {
    if (g_bus_mask_overflow.load(std::memory_order_acquire) == 0) return;
    std::lock_guard lock(g_overflow_mutex);
    if (auto it = std::ranges::find(g_overflow_buses, self); it != g_overflow_buses.end()) {
        g_overflow_buses.erase(it);
        g_bus_mask_overflow.fetch_sub(1, std::memory_order_release);
    }
}

void mask_set(const CommandBus* self, std::uint64_t fullMask) noexcept {
    for (auto& slot : g_bus_masks) {
        if (slot.bus.load(std::memory_order_acquire) == self) {
            slot.mask.store(fullMask, std::memory_order_release);
            return;
        }
    }
    const auto* claiming = claiming_tag();
    for (auto& slot : g_bus_masks) {
        const CommandBus* empty = nullptr;
        if (slot.bus.compare_exchange_strong(empty, claiming, std::memory_order_acq_rel)) {
            slot.mask.store(fullMask, std::memory_order_relaxed);
            slot.bus.store(self, std::memory_order_release);
            overflow_unmark(self);
            return;
        }
    }
    overflow_mark(self);
}

void mask_clear(const CommandBus* self, std::size_t idx) noexcept {
    const auto bit = std::uint64_t{1} << idx;
    for (auto& slot : g_bus_masks) {
        if (slot.bus.load(std::memory_order_acquire) == self) {
            slot.mask.fetch_and(~bit, std::memory_order_release);
            return;
        }
    }
}

void mask_release(const CommandBus* self) noexcept {
    for (auto& slot : g_bus_masks) {
        if (slot.bus.load(std::memory_order_acquire) == self) {
            slot.bus.store(claiming_tag(), std::memory_order_relaxed);
            slot.mask.store(0, std::memory_order_relaxed);
            slot.bus.store(nullptr, std::memory_order_release);
            break;
        }
    }
    overflow_unmark(self);
}

struct ScopedFlag {
    bool& flag;
    const bool was_set;
    explicit ScopedFlag(bool& value) noexcept : flag(value), was_set(std::exchange(value, true)) {}
    ~ScopedFlag() { flag = was_set; }
};
constexpr auto Index(ToolId id) noexcept {
    return static_cast<std::size_t>(id) - 1;
}
constexpr ToolId hookOwners[]{
    ToolId::ColorPicker, ToolId::AudioCleanPaste, ToolId::AwakeNightDimmer,
    ToolId::Pin, ToolId::ScrollCapture, ToolId::Spotlight, ToolId::Keycast,
    ToolId::Clipboard, ToolId::TextExpander, ToolId::MouseGesture, ToolId::KeyboardRemap,
    ToolId::SnapZones, ToolId::Workspaces, ToolId::AltTab, ToolId::LuaAutomation
};

constexpr auto shutdownOrder = [] {
    std::array<std::size_t, kTools.size()> order{};
    std::size_t next{};
    for (auto id : hookOwners) order[next++] = Index(id);
    for (const auto& tool : kTools)
        if (std::ranges::find(hookOwners, tool.id) == std::end(hookOwners))
            order[next++] = Index(tool.id);
    return order;
}();

bool isStopCommand(const Summon& cmd) noexcept {
    if (cmd.tool == ToolId::TextExpander) return cmd.payload == "unhook";
    return (cmd.tool == ToolId::Spotlight || cmd.tool == ToolId::Keycast) && cmd.payload == "stop";
}
} // namespace

CommandBus::~CommandBus() {
    Admission admission(mutating_, true);
    if (!closed_) destroySlots();
}

Status CommandBus::Unhook() noexcept {
    Admission admission(mutating_);
    if (!admission || broadcasting_ || std::ranges::any_of(busy_, std::identity{}))
        return Status::Busy;
    ScopedFlag guard(broadcasting_);
    unhookSlots();
    return Status::Ok;
}

void CommandBus::unhookSlots() noexcept {
    if (std::exchange(unhooked_, true)) return;
    for (auto i : shutdownOrder)
        if (modules_[i]) modules_[i]->OnUnhook();
}

Status CommandBus::Shutdown() noexcept {
    Admission admission(mutating_);
    if (!admission || broadcasting_ || std::ranges::any_of(busy_, std::identity{}))
        return Status::Busy;
    if (closed_) return Status::Ok;
    destroySlots();
    return Status::Ok;
}

void CommandBus::destroySlots() noexcept {
    ScopedFlag guard(broadcasting_);
    unhookSlots();
    // Keep every slot and registration visible throughout the dismissal sweep.
    for (auto i : shutdownOrder)
        if (modules_[i]) modules_[i]->OnDismiss();
    for (std::size_t i = 0; i < modules_.size(); ++i) {
        auto& slot = modules_[i];
        if (!slot) continue;
        slot.reset();
        mask_clear(this, i);
    }
    mask_release(this);
    closed_ = true;
}

bool CommandBus::Contains(ToolId id) const noexcept {
    if (!FindTool(id)) return false;
    const auto bit = std::uint64_t{1} << Index(id);
    for (const auto& slot : g_bus_masks) {
        if (slot.bus.load(std::memory_order_acquire) == this)
            return (slot.mask.load(std::memory_order_acquire) & bit) != 0;
    }
    if (g_bus_mask_overflow.load(std::memory_order_acquire) == 0) return false;
    Admission admission(mutating_);
    return admission && modules_[Index(id)] != nullptr;
}

Status CommandBus::Register(ToolId id, std::unique_ptr<IToolModule> module) noexcept {
    Admission admission(mutating_);
    if (!admission) return Status::Busy;
    ScopedFlag guard(broadcasting_);
    // Parameters outlive local guards. A rejected module may call back from its destructor.
    auto candidate = std::move(module);
    if (closed_) return Status::Failed;
    if (!candidate || !FindTool(id)) return Status::InvalidArgument;
    if (guard.was_set || std::ranges::any_of(busy_, std::identity{})) return Status::Busy;
    if (unhooked_) return Status::Failed;
    if (Contains(id)) return Status::AlreadyRegistered;
    auto result = candidate->OnRegister(*this);
    if (result == Status::Ok) {
        modules_[Index(id)] = std::move(candidate);
        mask_set(this, compute_mask(modules_));
    }
    return result;
}

Status CommandBus::Unregister(ToolId id) noexcept {
    Admission admission(mutating_);
    if (!admission) return Status::Busy;
    if (!FindTool(id)) return Status::InvalidArgument;
    if (broadcasting_ || std::ranges::any_of(busy_, std::identity{})) return Status::Busy;
    if (!Contains(id)) return Status::NotRegistered;
    if (unhooked_) return Status::Busy;
    ScopedFlag guard(broadcasting_);
    auto& slot = modules_[Index(id)];
    slot->OnDismiss();
    slot.reset();
    mask_clear(this, Index(id));
    return Status::Ok;
}

Status CommandBus::Dispatch(const Command& cmd) noexcept {
    Admission admission(mutating_);
    if (!admission || broadcasting_) return Status::Busy;
    const auto* summon = std::get_if<Summon>(&cmd);
    if (unhooked_ && !closed_ && (!summon || !isStopCommand(*summon))) return Status::Busy;
    const auto* trim = std::get_if<TrimMemory>(&cmd);
    const auto* power = std::get_if<PowerStateChange>(&cmd);
    if (trim || power) {
        if ((trim && trim->level > TrimLevel::Critical) ||
            (power && power->state > PowerState::Resume)) return Status::InvalidArgument;
        if (std::ranges::any_of(busy_, std::identity{})) return Status::Busy;
        ScopedFlag guard(broadcasting_);
        for (auto& slot : modules_) {
            if (!slot) continue;
            if (trim) slot->OnTrimMemory(trim->level);
            else slot->OnPowerStateChange(power->state);
        }
        return Status::Ok;
    }
    const ToolId id = summon ? summon->tool : std::get<Dismiss>(cmd).tool;
    if (!FindTool(id)) return Status::InvalidArgument;
    if (!Contains(id)) return Status::NotRegistered;
    const auto index = Index(id);
    if (busy_[index]) return Status::Busy;
    ScopedFlag guard(busy_[index]);
    if (summon) return modules_[index]->OnSummon(*summon);
    modules_[index]->OnDismiss();
    return Status::Ok;
}
} // namespace coop

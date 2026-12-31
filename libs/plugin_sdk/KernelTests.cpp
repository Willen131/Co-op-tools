// Purpose: Release-safe SDK invariant checks
// Entry: main
// Layer: L3 plugin SDK
// Thread: Single-threaded
// Ownership: Test owns all fixtures
// License: GPL-3.0
#include <coop/KernelIpc.hpp>
#include <coop/SettingsSchema.h>
#include <algorithm>
#include <cstdio>
#include <iterator>
#include <set>
#include <string>
#include <thread>
#include <chrono>
#include <atomic>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "failed at %d: %s\n", __LINE__, #x); return 1; } } while (false)
using namespace coop;
namespace {
struct Probe final : IToolModule {
    CommandBus* owner{};
    Status* destructorStatus{};
    ~Probe() override {
        if (destructorStatus) *destructorStatus = owner->Dispatch(Dismiss{ToolId::Pin});
    }
    unsigned trims{}, power{}, dismissals{}, calls{};
    Status reentry{}, removal{}, nested{};
    bool reject{};
    Status OnRegister(CommandBus& bus) noexcept override {
        owner = &bus;
        return reject ? Status::Failed : Status::Ok;
    }
    Status OnSummon(const Summon& s) noexcept override {
        ++calls;
        reentry = owner->Dispatch(s);
        removal = owner->Unregister(s.tool);
        nested = owner->Dispatch(Dismiss{ToolId::Pin});
        return s.payload == "测试" ? Status::Ok : Status::Unsupported;
    }
    void OnDismiss() noexcept override { ++dismissals; }
    void OnTrimMemory(TrimLevel level) noexcept override { if (level == TrimLevel::Critical) ++trims; }
    void OnPowerStateChange(PowerState state) noexcept override { if (state == PowerState::Suspend) ++power; }
};

int shutdown_invariants() {
    constexpr ToolId hooks[]{
        ToolId::ColorPicker, ToolId::AudioCleanPaste, ToolId::AwakeNightDimmer,
        ToolId::Pin, ToolId::ScrollCapture, ToolId::Spotlight, ToolId::Keycast, ToolId::Clipboard,
        ToolId::TextExpander, ToolId::MouseGesture, ToolId::KeyboardRemap, ToolId::SnapZones,
        ToolId::Workspaces, ToolId::AltTab, ToolId::LuaAutomation
    };
    struct Trace {
        std::array<ToolId, kTools.size()> dismissed{};
        size_t count{}, unhooks{};
        bool ordered{true}, busy{true};
        unsigned summons{}, dismissals{};
    } trace;
    CommandBus bus;
    struct Module final : IToolModule {
        CommandBus& owner;
        Trace& log;
        ToolId id;
        Module(CommandBus& b, Trace& t, ToolId tool) : owner(b), log(t), id(tool) {}
        Status OnSummon(const Summon&) noexcept override {
            ++log.summons;
            log.busy &= owner.Shutdown() == Status::Busy;
            return Status::Ok;
        }
        void OnUnhook() noexcept override {
            log.ordered &= log.dismissals == 0 && log.count == 0;
            ++log.unhooks;
        }
        void OnDismiss() noexcept override {
            log.busy &= owner.Shutdown() == Status::Busy;
            if (log.unhooks) log.ordered &= log.unhooks == kTools.size();
            if (log.dismissals < log.dismissed.size()) log.dismissed[log.dismissals] = id;
            ++log.dismissals;
        }
        ~Module() override {
            log.ordered &= log.dismissals == kTools.size() && log.unhooks == kTools.size();
            ++log.count;
        }
        void OnTrimMemory(TrimLevel) noexcept override {}
        void OnPowerStateChange(PowerState) noexcept override {}
    };
    for (const auto& tool : kTools)
        CHECK(bus.Register(tool.id, std::make_unique<Module>(bus, trace, tool.id)) == Status::Ok);
    CHECK(bus.Dispatch(Summon{ToolId::Snip}) == Status::Ok);
    CHECK(trace.busy && trace.summons == 1 && trace.count == 0 && trace.dismissals == 0);
    for (const auto& tool : kTools) CHECK(bus.Contains(tool.id));
    CHECK(bus.Dispatch(Dismiss{ToolId::Pin}) == Status::Ok);
    CHECK(trace.busy && trace.count == 0 && trace.dismissals == 1 && trace.dismissed[0] == ToolId::Pin);
    trace.dismissals = 0; // Ordinary Dismiss leaves the module registered.
    for (const auto& tool : kTools) {
        CHECK(bus.Contains(tool.id));
        CHECK(bus.Dispatch(Summon{tool.id}) == Status::Ok);
    }
    CHECK(trace.busy && trace.summons == kTools.size() + 1 && trace.count == 0);
    CHECK(bus.Shutdown() == Status::Ok);
    CHECK(trace.ordered && trace.busy && trace.unhooks == kTools.size());
    CHECK(trace.count == kTools.size() && trace.dismissals == kTools.size());
    size_t index{};
    for (auto id : hooks) CHECK(trace.dismissed[index++] == id);
    for (const auto& tool : kTools) {
        CHECK(!bus.Contains(tool.id));
        CHECK(bus.Dispatch(Dismiss{tool.id}) == Status::NotRegistered);
        if (std::ranges::find(hooks, tool.id) == std::end(hooks))
            CHECK(trace.dismissed[index++] == tool.id);
    }
    CHECK(index == kTools.size() && bus.Shutdown() == Status::Ok);
    CHECK(trace.count == kTools.size() && trace.dismissals == kTools.size());
    CHECK(bus.Register(ToolId::Pin, std::make_unique<Probe>()) == Status::Failed);
    CHECK(!bus.Contains(ToolId::Pin));
    return 0;
}
}

int main() {
    CHECK(shutdown_invariants() == 0);
    {
        struct Held final : IToolModule {
            std::atomic_bool entered{}, done{};
            Status OnSummon(const Summon&) noexcept override {
                entered.store(true);
                entered.notify_one();
                done.wait(false);
                return Status::Ok;
            }
            void OnDismiss() noexcept override {}
            void OnTrimMemory(TrimLevel) noexcept override {}
            void OnPowerStateChange(PowerState) noexcept override {}
        };
        CommandBus gate;
        auto held = std::make_unique<Held>();
        auto& state = *held;
        CHECK(gate.Register(ToolId::Snip, std::move(held)) == Status::Ok);
        Status first{};
        std::jthread owner([&] { first = gate.Dispatch(Summon{ToolId::Snip}); });
        state.entered.wait(false);
        bool exclusive = true;
        for (int i = 0; i < 20; ++i) {
            exclusive &= gate.Contains(ToolId::Snip);
            exclusive &= !gate.Contains(ToolId::Pin);
            exclusive &= gate.Dispatch(Summon{ToolId::Snip}) == Status::Busy;
            exclusive &= gate.Dispatch(Dismiss{ToolId::Snip}) == Status::Busy;
            exclusive &= gate.Dispatch(TrimMemory{TrimLevel::Idle}) == Status::Busy;
            exclusive &= gate.Unregister(ToolId::Snip) == Status::Busy;
            exclusive &= gate.Shutdown() == Status::Busy;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        state.done.store(true);
        state.done.notify_one();
        owner.join();
        CHECK(exclusive && first == Status::Ok);
        CHECK(gate.Dispatch(Dismiss{ToolId::Snip}) == Status::Ok);
    }
    {
        std::atomic_bool entered{}, finished{}, dismissedAfterFinish{};
        struct DrainProbe final : IToolModule {
            std::atomic_bool& entered;
            std::atomic_bool& finished;
            std::atomic_bool& dismissedAfterFinish;
            DrainProbe(std::atomic_bool& e, std::atomic_bool& f, std::atomic_bool& d) noexcept
                : entered(e), finished(f), dismissedAfterFinish(d) {}
            Status OnSummon(const Summon&) noexcept override {
                entered.store(true, std::memory_order_release);
                entered.notify_one();
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                finished.store(true, std::memory_order_release);
                return Status::Ok;
            }
            void OnDismiss() noexcept override {
                dismissedAfterFinish.store(finished.load(std::memory_order_acquire), std::memory_order_release);
            }
            void OnTrimMemory(TrimLevel) noexcept override {}
            void OnPowerStateChange(PowerState) noexcept override {}
        };
        auto draining = std::make_unique<CommandBus>();
        CHECK(draining->Register(
            ToolId::Snip,
            std::make_unique<DrainProbe>(entered, finished, dismissedAfterFinish)) == Status::Ok);
        Status first{};
        std::jthread owner([&] { first = draining->Dispatch(Summon{ToolId::Snip}); });
        entered.wait(false);
        draining.reset();
        owner.join();
        CHECK(first == Status::Ok && dismissedAfterFinish.load(std::memory_order_acquire));
    }
    {
        Status reentered = Status::Failed;
        CommandBus guarded;
        CHECK(guarded.Register(ToolId::Pin, std::make_unique<Probe>()) == Status::Ok);
        auto rejected = std::make_unique<Probe>();
        rejected->reject = true;
        rejected->destructorStatus = &reentered;
        CHECK(guarded.Register(ToolId::Ocr, std::move(rejected)) == Status::Failed);
        CHECK(reentered == Status::Busy);
        CHECK(guarded.Dispatch(Dismiss{ToolId::Pin}) == Status::Ok);
    }
    CommandBus bus;
    auto probe = std::make_unique<Probe>();
    auto& p = *probe;
    auto pin = std::make_unique<Probe>();
    auto& other = *pin;
    CHECK(bus.Register(ToolId::Snip, std::move(probe)) == Status::Ok);
    CHECK(bus.Register(ToolId::Pin, std::move(pin)) == Status::Ok);
    CHECK(bus.Register(ToolId::Pin, std::make_unique<Probe>()) == Status::AlreadyRegistered);
    auto rejected = std::make_unique<Probe>();
    rejected->reject = true;
    CHECK(bus.Register(ToolId::Ocr, std::move(rejected)) == Status::Failed);
    CHECK(!bus.Contains(ToolId::Ocr));
    CHECK(bus.Dispatch(Dismiss{ToolId::Ocr}) == Status::NotRegistered);
    CHECK(bus.Dispatch(Dismiss{ToolId::Invalid}) == Status::InvalidArgument);
    std::array<std::uint8_t, 128> data{}, reply{};
    for (const auto& tool : kTools) {
        CHECK(FindTool(tool.id) == &tool && FindTool(tool.key) == &tool);
        auto n = EncodeCommand({19, Summon{tool.id, tool.key}}, data);
        auto req = DecodeCommand({data.data(), n});
        CHECK(req && req->sequence == 19 && std::get<Summon>(req->command).tool == tool.id);
        CHECK(std::get<Summon>(req->command).payload == tool.key);
    }
    const auto dispatch = [&](size_t n) {
        return coop_dispatch_frame_v1(&bus, data.data(), n, reply.data(), reply.size());
    };
    auto n = EncodeCommand({0x10203040, Summon{ToolId::Snip, "测试"}}, data);
    CHECK(n == 26 && data[8] == 7 && data[12] == 0x40 && data[16] == 6);
    for (size_t i = 0; i < n; ++i) CHECK(dispatch(i) == 0);
    CHECK(dispatch(n + 1) == 0);
    CHECK(!coop_dispatch_frame_v1(&bus, data.data(), n, reply.data(), 19));
    for (auto offset : {0, 4, 6, 8, 10, 16, 20}) {
        auto& b = data[static_cast<size_t>(offset)];
        auto saved = b;
        b = 255;
        CHECK(dispatch(n) == 0);
        b = saved;
    }
    CHECK(p.calls == 0 && dispatch(n) == 20 && p.calls == 1);
    CHECK(reply[7] == 128 && reply[10] == 0 && reply[12] == 0x40 && reply[15] == 0x10);
    CHECK(p.reentry == Status::Busy && p.removal == Status::Busy && p.nested == Status::Ok);
    CHECK(other.dismissals == 1);
    CHECK(dispatch(EncodeCommand({2, Dismiss{ToolId::Snip}}, data)) == 20 && p.dismissals == 1);
    CHECK(dispatch(EncodeCommand({3, TrimMemory{TrimLevel::Critical}}, data)) == 20);
    CHECK(dispatch(EncodeCommand({4, PowerStateChange{PowerState::Suspend}}, data)) == 20);
    CHECK(p.trims == 1 && other.trims == 1 && p.power == 1 && other.power == 1);
    CHECK(bus.Unregister(ToolId::Snip) == Status::Ok && !bus.Contains(ToolId::Snip));
    CHECK(dispatch(EncodeCommand({5, Dismiss{ToolId::Snip}}, data)) == 20 && reply[10] == 3);
    CHECK(!EncodeCommand({6, Summon{ToolId::Ocr, std::string_view("x\0y", 3)}}, data));
    CHECK(!EncodeCommand({7, Summon{ToolId::Ocr, "x"}}, {data.data(), 20}));
    std::set<std::string_view> ids;
    size_t count{};
    size_t retired{};
    CHECK(coop_settings_v1(&count) == SettingsSchema().data() && count >= 351);
    for (auto& s : SettingsSchema()) {
        CHECK(*s.id && ids.insert(s.id).second && FindSetting(s.id) == &s);
        CHECK(!*s.parent_id || FindSetting(s.parent_id));
        CHECK(*s.default_json && s.step_val > 0);
        if (s.import_only) {
            ++retired;
            CHECK(!*s.rpc_method && std::string_view(s.default_json) == "false");
        }
        if (std::string_view(s.kind) == "Choice") CHECK(s.choices && s.choices_count);
    }
    CHECK(retired == 4 && FindSetting("gen-privacy-ping")->import_only);
    CHECK(std::string_view(FindSetting("gen-autostart")->rpc_method) == "autoStart.set");
    CHECK(std::string_view(FindSetting("gen-palette")->default_json) == "\"clay\"");
    CHECK(!FindSetting("missing"));
    std::printf("%zu tools, %zu settings, command and wire checks passed\n", kTools.size(), count);
}

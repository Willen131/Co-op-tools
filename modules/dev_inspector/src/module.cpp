// Purpose: Atomic registration and rollback
// Entry: Register
// Layer: L4 dev_inspector
// Thread: UI thread
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#include "internal.h"
#include "../picker_scope.h"
namespace coop::dev_inspector {
bool BindPickerScope(HANDLE verifier,HANDLE inner,HANDLE controller,HANDLE outer) noexcept {
    return picker_scope::authenticatePickerScope(verifier,inner,controller,outer);
}
bool BindSt01PickerScope(HANDLE verifier,HANDLE inner,HANDLE outer) noexcept {
    return picker_scope::authenticateSt01PickerScope(verifier,inner,outer);
}
Status Register(CommandBus &bus) noexcept {
    constexpr std::pair<ToolId, Factory> tools[]{{ToolId::ColorPicker, picker},
                                                 {ToolId::PortProcessKiller, processes},
                                                 {ToolId::AwakeNightDimmer, awake},
                                                 {ToolId::AudioCleanPaste, audio}};
    size_t count = 0;
    Status result = fail;
    try {
        for (auto [id, create] : tools) {
            result = bus.Register(id, create());
            if (result != ok)
                break;
            ++count;
        }
    } catch (...) {
        result = fail;
    }
    if (result != ok)
        while (count)
            (void)bus.Unregister(tools[--count].first);
    return result;
}
} // namespace coop::dev_inspector

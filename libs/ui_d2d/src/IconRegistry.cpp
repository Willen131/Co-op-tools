// Layer: L2 libs/ui_d2d (Visual Primitives & Floating HUD Engine)
// Role: Implements lookup and enumeration over the 73 compiled SVG path icons and 32 kernel tool keys.
// Dependencies: IconRegistry.h, generated IconData.inc.
// Thread Affinity: Pure immutable static tables; safe on any thread.
// Ownership: Static read-only tables; zero runtime allocation.
// Invariants: Table order matches IconId enum 1:1 and kToolIconMap covers all 32 kernel keys.

#include "coop/ui_d2d/IconRegistry.h"

#include <iterator>

namespace coop::ui_d2d {
namespace {

#include "IconData.inc"

static_assert(std::size(kIconTable) == static_cast<size_t>(IconId::Count),
              "IconData.inc must match IconId::Count exactly");
consteval bool IconTableMatchesEnumOrder() noexcept {
    for (size_t i = 0; i < std::size(kIconTable); ++i) {
        if (static_cast<size_t>(kIconTable[i].id) != i) {
            return false;
        }
    }
    return true;
}
static_assert(IconTableMatchesEnumOrder(),
              "kIconTable order must match IconId enum values 1:1");
static_assert(std::size(kToolIconMap) == 32u,
              "kToolIconMap must cover all 32 kernel_contract.md tool keys");

} // namespace

const IconDescriptor& GetIconDescriptor(IconId id) noexcept {
    const auto idx = static_cast<size_t>(id);
    if (idx >= std::size(kIconTable)) {
        return kIconTable[0];
    }
    return kIconTable[idx];
}

std::optional<IconId> FindIconBySlug(std::string_view slug) noexcept {
    for (const auto& entry : kIconTable) {
        if (entry.slug == slug) {
            return entry.id;
        }
    }
    return std::nullopt;
}

std::optional<IconId> FindIconByToolKey(std::string_view toolKey) noexcept {
    for (const auto& entry : kToolIconMap) {
        if (entry.toolKey == toolKey) {
            return entry.iconId;
        }
    }
    return std::nullopt;
}

std::span<const ToolIconMapping> AllToolIconMappings() noexcept {
    return {kToolIconMap, std::size(kToolIconMap)};
}

std::span<const IconDescriptor> AllIcons() noexcept {
    return {kIconTable, std::size(kIconTable)};
}

} // namespace coop::ui_d2d

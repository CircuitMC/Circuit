// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

// Item registry of the reference rules: every item of the supported versions,
// from public item lists (see tools/compile_item_registry.py). The rules give
// behavior to some; the others are inert and can be stored, moved, dropped
// and picked up.
namespace circuit::gameplay::items {

struct ItemInfo {
    std::string_view name;   // e.g. "minecraft:stone"
    std::uint8_t max_stack;  // 1, 16 or 64
    std::uint16_t max_damage; // durability; 0 for items without
};

// Indexed by id - 1.
std::span<const ItemInfo> registry() noexcept;

constexpr bool valid(std::uint16_t id) noexcept { return id >= 1 && id <= max_id; }
inline const ItemInfo* info(std::uint16_t id) noexcept { return valid(id) ? &registry()[id - 1u] : nullptr; }
inline std::uint8_t max_stack(std::uint16_t id) noexcept { return valid(id) ? registry()[id - 1u].max_stack : 0; }
// Both supported protocols number max_stack_size and max_damage 1 and 2.
// An explicit removal suppresses the item default even without an override.
inline bool removes_limit(const contracts::ComponentPatch& patch, std::uint16_t type) noexcept {
    if (patch.empty() || (patch.protocol() != 769 && patch.protocol() != 772)) return false;
    for (const auto id : patch.removed())
        if (id == type) return true;
    return false;
}
inline std::uint8_t max_stack(const contracts::ItemStack& s) noexcept {
    if (const auto m = s.components.typed().max_stack_size) return *m;
    if (removes_limit(s.components, 1)) return valid(s.item) ? 1 : 0;
    return max_stack(s.item);
}
inline std::int32_t max_damage(const contracts::ItemStack& s) noexcept {
    if (const auto m = s.components.typed().max_damage) return *m;
    if (removes_limit(s.components, 2)) return 0;
    return valid(s.item) ? registry()[s.item - 1u].max_damage : 0;
}
std::optional<std::uint16_t> by_name(std::string_view name) noexcept;

} // namespace circuit::gameplay::items

namespace circuit::gameplay {
// An item's burn time in a furnace, in ticks; 0 when it is no fuel (furnace.cpp;
// checked against both official servers for every item). Smokers and blast
// furnaces burn half of it.
std::int32_t fuel_burn_time(std::uint16_t item);
} // namespace circuit::gameplay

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
// What one slot of a player or one drop may hold. Copying a map or a book that
// carries a stack limit of its own can make more than that limit: both
// official servers then keep, save and load the whole stack
// (tools/probe items/stack_ownership).
inline std::uint8_t most_held(const contracts::ItemStack& s) noexcept {
    return s.components.typed().max_stack_size ? contracts::max_stack_size : max_stack(s.item);
}
inline std::int32_t max_damage(const contracts::ItemStack& s) noexcept {
    if (const auto m = s.components.typed().max_damage) return *m;
    if (removes_limit(s.components, 2)) return 0;
    return valid(s.item) ? registry()[s.item - 1u].max_damage : 0;
}
// Damage and its maximum are independent components. The simulation counter
// is the effective damage, clamped to the maximum and limited to 16 bits.
// A missing maximum leaves the counter at zero. A separate component delta
// keeps a nonnegative raw Int when that counter would lose information.
[[nodiscard]] bool valid_damage(const contracts::ItemStack&) noexcept;
[[nodiscard]] std::optional<std::int32_t> raw_damage(const contracts::ItemStack&) noexcept;
[[nodiscard]] bool has_damage(const contracts::ItemStack&) noexcept;

// Join or split a protocol patch at a stack boundary. The damage delta omits
// an inherited zero. A removal remains in rest. Assignment requires an empty
// counter and a patch with damage already split off. The maximum may exceed
// 65,535 in stored data only when the effective counter still fits.
struct DamageParts {
    std::optional<std::int32_t> damage;
    contracts::ComponentPatch rest;
};
[[nodiscard]] bool assign_damage(contracts::ItemStack&, std::int32_t protocol,
                                 std::optional<std::int32_t> delta) noexcept;
[[nodiscard]] std::optional<DamageParts> split_damage(const contracts::ItemStack&) noexcept;

// Set the effective wear of an item with damage and a positive 16-bit limit.
// Clamp to that limit, replacing any exceptional raw value. The caller decides
// whether to break a worn item. Both setters return success, including a
// no-op, or false without changing the stack if validation or allocation fails.
[[nodiscard]] bool set_damage(contracts::ItemStack&, std::int32_t value) noexcept;

// Wear needs an active damage component and a representable limit. It never
// consumes unbreakable items. A successful charge clears a broken stack and
// returns true for any slot change, including breakage.
[[nodiscard]] std::int32_t wear_limit(const contracts::ItemStack&) noexcept;
[[nodiscard]] bool apply_wear(contracts::ItemStack&, std::int32_t amount) noexcept;

std::optional<std::uint16_t> by_name(std::string_view name) noexcept;

} // namespace circuit::gameplay::items

namespace circuit::gameplay {
// An item's burn time in a furnace, in ticks; 0 when it is no fuel (furnace.cpp;
// checked against both official servers for every item). Smokers and blast
// furnaces burn half of it.
std::int32_t fuel_burn_time(std::uint16_t item);
} // namespace circuit::gameplay

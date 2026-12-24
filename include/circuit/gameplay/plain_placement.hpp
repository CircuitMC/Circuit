// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/conduit.hpp>

namespace circuit::gameplay {
// These items place one block in an adjacent cell. Their
// item and block names agree. Actions that can instead interact with a
// host or place additional cells need their own command validation.
[[nodiscard]] constexpr bool plain_placement_item(std::uint16_t item) noexcept {
    switch (item) {
    case items::sniffer_egg: case items::turtle_egg:
    case items::dried_ghast: case items::conduit:
    case items::copper_bulb: case items::exposed_copper_bulb:
    case items::weathered_copper_bulb: case items::oxidized_copper_bulb:
    case items::waxed_copper_bulb: case items::waxed_exposed_copper_bulb:
    case items::waxed_weathered_copper_bulb: case items::waxed_oxidized_copper_bulb:
        return true;
    default: return false;
    }
}

[[nodiscard]] inline bool plain_placement_destination(std::uint16_t item, BlockState state) {
    return state.is_air() || (item == items::dried_ghast && (state.is(BlockType::water) || is_lava(state))) ||
        (item == items::conduit &&
        (state.is(BlockType::water) || is_lava(state) || conduit::replaces_plant(state)));
}
[[nodiscard]] inline bool plain_placement_matches(std::uint16_t item, BlockState state) noexcept {
    if (!plain_placement_item(item) || !state.is(BlockType::other)) return false;
    const auto id = registry::block_of(state.registry_state());
    const auto* held = items::info(item);
    return id && held && held->name.substr(std::string_view{"minecraft:"}.size()) == registry::game_name(*id);
}
} // namespace circuit::gameplay

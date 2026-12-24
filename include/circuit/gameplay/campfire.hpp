// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/block_registry.hpp>

namespace circuit::gameplay {

struct GameData;
namespace recipes { struct Cooking; }
[[nodiscard]] const recipes::Cooking* campfire_recipe(const GameData*, std::uint16_t item);

[[nodiscard]] inline bool is_campfire(BlockState state) noexcept {
    if (!state.is(BlockType::other)) return false;
    const auto id = registry::block_of(state.registry_state());
    if (!id) return false;
    const auto name = registry::game_name(*id);
    return name == "campfire" || name == "soul_campfire";
}

} // namespace circuit::gameplay

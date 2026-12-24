// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {

using PotSides = std::array<std::uint16_t, 4>;
inline constexpr PotSides brick_sides{items::brick, items::brick, items::brick, items::brick};

[[nodiscard]] inline bool is_decorated_pot(BlockState state) noexcept {
    if (!state.is(BlockType::other)) return false;
    const auto block = registry::block_of(state.registry_state());
    return block && registry::game_name(*block) == "decorated_pot";
}

} // namespace circuit::gameplay

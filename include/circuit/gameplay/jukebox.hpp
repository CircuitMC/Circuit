// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {

// The registry's jukebox has two states, with the empty one as default.
// Keeping registry state words also preserves old, opaque jukebox records.
[[nodiscard]] inline std::optional<bool> jukebox_record(BlockState state) noexcept {
    if (!state.is(BlockType::other)) return {};
    const auto block = registry::block_of(state.registry_state());
    if (!block || registry::game_name(*block) != "jukebox") return {};
    return registry::block(*block).default_state != state.registry_state();
}

[[nodiscard]] inline bool jukebox_matches(BlockState state, const BlockEntity& be) noexcept {
    const auto flag = jukebox_record(state);
    return flag && be.jukebox_ticks && be.slots.size() == 1 && *flag == !be.slots.front().empty();
}

} // namespace circuit::gameplay

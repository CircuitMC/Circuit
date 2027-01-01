// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/server/anvil.hpp>

namespace circuit::server {

// Some blocks have no mutable record until configured. Their initial
// fields are still visible to data and block tests.
inline std::optional<protocol::nbt::Tag> implicit_block_data(gameplay::BlockState state, contracts::BlockPos pos, bool modern) {
    if (!state.is(gameplay::BlockType::other)) return {};
    const auto type = gameplay::registry::block_entity_type(state.registry_state());
    if (type != "enchanting_table" && type != "bed" && type != "skull" && type != "banner" && type != "mob_spawner") return {};
    using protocol::nbt::Tag;
    auto root = anvil::default_block_entity(state.registry_state(), modern ? "1.21.8" : "1.21.4");
    root.set("x", Tag::int_(pos.x));
    root.set("y", Tag::int_(pos.y));
    root.set("z", Tag::int_(pos.z));
    return root;
}

} // namespace circuit::server

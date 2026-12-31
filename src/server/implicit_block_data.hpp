// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server {

// A plain bed or enchanting table has no mutable record in the simulation.
// Its identity and coordinates are still visible to data and block tests.
inline std::optional<protocol::nbt::Tag> implicit_block_data(gameplay::BlockState state, contracts::BlockPos pos, bool modern) {
    if (!state.is(gameplay::BlockType::other)) return {};
    const auto type = gameplay::registry::block_of(state.registry_state());
    if (!type) return {};
    const auto name = gameplay::registry::game_name(*type);
    if (name != "enchanting_table" && !name.ends_with("_bed")) return {};
    using protocol::nbt::Tag;
    auto root = Tag::compound();
    if (modern) root.set("components", Tag::compound());
    root.set("x", Tag::int_(pos.x));
    root.set("y", Tag::int_(pos.y));
    root.set("z", Tag::int_(pos.z));
    root.set("id", Tag::string(name == "enchanting_table" ? "minecraft:enchanting_table" : "minecraft:bed"));
    return root;
}

} // namespace circuit::server

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/command_block.hpp>
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/block.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server {


// A physical inventory alone cannot distinguish a dropper from
// a dispenser or a trapped chest from an ordinary chest.
inline void apply_container_variant(protocol::nbt::Tag& root, gameplay::BlockState state) {
    using protocol::nbt::Tag;
    if (state.is(gameplay::BlockType::crafter)) root.set("triggered", Tag::int_(state.flag() ? 1 : 0));
    if (state.is(gameplay::BlockType::furnace) && state.variant())
        root.set("id", Tag::string(state.variant() == 1 ? "minecraft:smoker" : "minecraft:blast_furnace"));
    if (state.variant() != 1) return;
    if (state.is(gameplay::BlockType::dispenser)) root.set("id", protocol::nbt::Tag::string("minecraft:dropper"));
    if (state.is(gameplay::BlockType::chest)) root.set("id", protocol::nbt::Tag::string("minecraft:trapped_chest"));
}

// The edit packet carries just the memory. Disk and /data additionally
// identify the block and its absolute coordinates.
[[nodiscard]] protocol::nbt::Tag command_block_data(const contracts::CommandMemory&, int protocol,
                                                    std::optional<contracts::BlockPos> pos = {});
[[nodiscard]] std::optional<contracts::CommandMemory> read_command_data(const protocol::nbt::Tag&, int protocol,
                                                                      bool placing = false, bool chain = false);
[[nodiscard]] contracts::Blob command_text(const protocol::nbt::Tag&);
// Normalize only fields recognized by the command block loader.
// Coordinates and the block entity type belong to the host cell.
[[nodiscard]] std::optional<contracts::CommandMemory> changed_command_data(
    const protocol::nbt::Tag&, int protocol);
} // namespace circuit::server

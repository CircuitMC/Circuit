// SPDX-License-Identifier: AGPL-3.0-only
// What a play session can bring into a state must also be readable again:
// a save that its own check refuses stops the server.
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/storage/world_directory.hpp>
#include <format>

namespace {
using namespace circuit::test;
using namespace circuit::contracts;
using namespace circuit::gameplay;
namespace storage = circuit::storage;
using storage::Checkpoint;
constexpr auto ow = DimensionId::overworld;
constexpr circuit::entity::Uuid ns{83, 6};
constexpr BlockPos place{3, -60, 5};
const Path root = "/history";

Checkpoint world(const char* release, BlockEntity content, BlockState block) {
    Checkpoint c{release, std::string(portal_rules), 7, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 1;
    auto& level = c.state.level(ow);
    level.chunks.push_back({.pos = {0, 0}});
    level.blocks.push_back({place, block.raw()});
    level.block_entities.push_back({place, std::move(content)});
    level.next_block_entity_order = 1;
    return c;
}

// Both save formats, each read back by a server that starts again.
void survives(const Checkpoint& c, std::string_view what) {
    const auto read = storage::decode_checkpoint(storage::encode_checkpoint(c));
    require(read.has_value(), read ? "" : std::format("{}: {}", what, read.error()));
    require(*read == c, what);
    for (const bool columns : {false, true}) {
        MemoryFilesystem fs;
        {
            storage::WorldDirectory dir(fs, root, c.bundle_id, c.rules_id, ns);
            const auto saved = columns ? dir.checkpoint_columns(c) : dir.checkpoint(c);
            require(saved.has_value(), saved ? "" : std::format("{}: {}", what, saved.error()));
        }
        storage::WorldDirectory dir(fs, root, c.bundle_id, c.rules_id, ns);
        const auto found = dir.recover();
        require(found && *found && (**found).checkpoint == c, what);
    }
}

BlockEntity furnace() {
    BlockEntity box{BlockType::furnace, 0, std::vector<ItemStack>(3), 0};
    box.cook_total = 200;
    return box;
}

CIRCUIT_TEST("saves hold recipes and random sequences with names from nested pack folders") {
    std::string nested = "demo:";
    while (nested.size() < 700) nested += "deeply_nested_folder/";
    const auto longest = nested + std::string(circuit::protocol::max_string_units - nested.size(), 'x');
    for (const auto* release : {"java-1.21.4", "java-1.21.8"})
        for (const auto& name : {nested + "glass", longest}) {
            auto box = furnace();
            box.recipes_used = {{name, 3}, {"minecraft:stone", 1}};
            auto c = world(release, std::move(box), blocks::furnace(blocks::FurnaceKind::furnace, Direction::north));
            c.state.level(ow).sequences = {{name, RandomSequence{17, 23}}, {"minecraft:blocks/stone", RandomSequence{5, 7}}};
            survives(c, std::format("a name of {} bytes", name.size()));
        }
}

CIRCUIT_TEST("saves hold every recipe that a furnace remembers") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"})
        for (const int count : {4096, 4097, 20000}) {
            auto box = furnace();
            for (int i = 0; i < count; ++i) box.recipes_used.emplace_back(std::format("demo:r{:05}", i), i + 1);
            survives(world(release, std::move(box), blocks::furnace(blocks::FurnaceKind::furnace, Direction::north)),
                     std::format("{} recipes", count));
        }
}

CIRCUIT_TEST("saves hold uninterpreted block entity data up to the size of a chunk") {
    const auto block = BlockState::registered(registry::block(registry::find_block("1.21.8", "beehive").value()).default_state);
    for (const std::size_t size : {std::size_t{1} << 21, (std::size_t{1} << 21) + 1, std::size_t{5} << 20}) {
        BlockEntity box{BlockType::other, 0, {}, 0};
        box.saved = Blob(std::vector<std::byte>(size, std::byte{7}));
        survives(world("java-1.21.8", std::move(box), block), std::format("{} bytes", size));
    }
}
} // namespace

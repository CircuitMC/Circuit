// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/flat_columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/storage/world_directory.hpp>
#include <format>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
using storage::Checkpoint;
using storage::FlatColumns;
using storage::WorldDirectory;
constexpr auto ow = DimensionId::overworld;
constexpr circuit::entity::Uuid ns{42, 51};
const Path root = "/features";
const FlatColumns platform{.void_start_platform = true};
const FlatColumns tree{{}, {{"minecraft:dirt", 1}}, false, FlatTree{"minecraft:oak_log", "minecraft:oak_leaves", 3, 1, 2}};
const FlatColumns grove{{}, {{"minecraft:dirt", 1}}, false, FlatTree{"minecraft:oak_log", "minecraft:oak_leaves", 4, 1, 2, 1, 2}};

CIRCUIT_TEST("flat column policies compare every option that can change generated cells") {
    const FlatColumns rows{{}, tree.layers};
    require(rows == FlatColumns{.layers = tree.layers} && rows != tree && tree != grove && FlatColumns{} != platform,
            "existing layer and void defaults remain distinct from each feature");
    auto changed = grove;
    std::swap(changed.tree->height_rand_a, changed.tree->height_rand_b);
    require(changed != grove, "each height draw is part of the policy");
    changed = grove;
    changed.tree->leaves = "minecraft:birch_leaves";
    require(changed != grove, "a different provider must not reuse a previous classification");
}

CIRCUIT_TEST("switching compact policies reclassifies unchanged columns and never regenerates an edit") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        Checkpoint c{id, std::string(player_rules), 41, {}, {}};
        c.state.entity_namespace = ns;
        c.state.next_entity_id = 1;
        c.state.time = 5;
        auto& level = c.state.level(ow);
        const auto dirt = expand_flat_layers(bundle, tree.layers).value().front();
        // One empty outer column, one mined-out platform column, and an
        // isolated owner matching each tree policy. No neighbor is present.
        for (const ChunkPos pos : {ChunkPos{-4, -1}, {}, {4, 0}, {7, -2}}) {
            level.chunks.push_back({pos, 3, ChunkLevel::unloaded, 34, 34, 2});
            if (pos.x < 4) continue;
            const auto origin = chunk_origin(pos);
            for (int x = 0; x < 16; ++x)
                for (int z = 0; z < 16; ++z)
                    level.blocks.emplace_back(BlockPos{origin.x + x, bundle.world.min_y, origin.z + z}, dirt.raw());
            const auto cells = pos.x == 4 ? flat_decorations(bundle, tree.layers, *tree.tree).value()
                                          : FlatGrove::compile(bundle, grove.layers, *grove.tree, c.seed).value().column(pos);
            for (const auto& [local, state] : cells)
                level.blocks.emplace_back(BlockPos{origin.x + local.x, local.y, origin.z + local.z}, state.raw());
        }
        canonicalize(c.state);

        MemoryFilesystem disk;
        WorldDirectory writer(disk, root, id, c.rules_id, ns);
        std::uint32_t generation{};
        const auto save = [&](std::optional<FlatColumns> policy, std::byte expected) {
            if (generation) {
                writer.append({++c.state.time, {}}, true).value();
                writer.mark_dirty(c.state.time, {});
                writer.prepare_columns(c, policy).value();
            }
            std::string warning;
            writer.checkpoint_columns(c, &warning, policy).value();
            const auto* index = disk.bytes(root / std::format("gen-{:020}-{:010}.bin", c.state.time, ++generation));
            require(index && index->at(7) == expected && warning.empty(), "the new policy determines the index version");
            auto copy = disk.crashed();
            const auto current = WorldDirectory(copy, root, id, c.rules_id, ns).recover().value().value();
            require(current.checkpoint == c && current.inputs.empty() && current.notes.empty(),
                    "reopen does not depend on the current generator or select the preceding generation");
        };
        save(FlatColumns{}, std::byte{3});
        save(platform, std::byte{4});
        save(tree, std::byte{5});
        save(grove, std::byte{6});
        save(tree, std::byte{5});
        save(platform, std::byte{4});
        save({}, std::byte{1});
    }
}
} // namespace

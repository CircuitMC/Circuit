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

CIRCUIT_TEST("reserved platform and tree policies reject every write path before publication") {
    MemoryFilesystem disk;
    const Checkpoint c{"java-1.21.4", std::string(player_rules), 41, {}, {}};
    WorldDirectory writer(disk, root, c.bundle_id, c.rules_id, ns);
    for (const auto& feature : {platform, tree, grove}) {
        require(!storage::detail::FlatRows::resolve(c, feature), "cannot bypass the gate by requesting a template directly");
        for (const auto& result : {writer.prepare_columns(c, feature), writer.checkpoint_columns(c, nullptr, feature),
                                   writer.checkpoint_with_prefix(c, {1, {}}, nullptr, feature)})
            require(!result && result.error().contains("flat feature storage is not active"), "explicit rejection");
    }
    require(!writer.owned() && !disk.operations(), "no lock, file creation or publication");
}
} // namespace

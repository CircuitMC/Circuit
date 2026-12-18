// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/block_registry.hpp>

namespace {
using namespace circuit::test;

CIRCUIT_TEST("scheduled registry keys use the block schema independently of state and time") {
    constexpr BlockPos pos{-1, 5, 4};
    constexpr ScheduledTick old{pos, BlockType::other, 7, -2, 123};
    static_assert(old.registry_target == 0 && old.suborder == 123 && old.priority == -2);
    static_assert(ScheduledTick{pos}.registry_target == 0 && ScheduledTick{}.registry_target == 0);
    const auto oak = registry_block("oak_leaves", {{"distance", "1"}});
    const auto wet = registry_block("oak_leaves", {{"distance", "2"}, {"waterlogged", "true"}});
    const auto birch = registry_block("birch_leaves");
    const auto target = registry_tick_target(oak);
    const ScheduledTick precise{pos, BlockType::other, 7, -2, 123, target};
    require(target != 0 && target == registry_tick_target(wet) && target != registry_tick_target(birch) &&
                registry_tick_target(blocks::air()) == 0, "default state of this block schema");
    require(matches_tick_target(precise, wet) && !matches_tick_target(precise, birch) &&
                !matches_tick_target(precise, blocks::stone()), "property changes keep the target, replacement does not");
    require(matches_tick_target(old, oak) && matches_tick_target(old, birch) && !matches_tick_target(old, blocks::stone()),
            "a coarse historical tick keeps the historical match");
    require(!tick_before(precise, old) && !tick_before(old, precise), "target is not a scheduling priority");

    WorldDump left;
    left.level(DimensionId::overworld).ticks.push_back({TickList::block, old});
    auto right = left;
    auto& job = right.level(DimensionId::overworld).ticks.front().tick;
    job = precise;
    require(digest(left) != digest(right) && first_difference(left, right).contains("target="), "identity participates in comparisons");
    job.registry_target = 0;
    require(left == right && digest(left) == digest(right), "restoring zero restores the coarse digest");
}

CIRCUIT_TEST("precise scheduled targets require the release and an executable registry block") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& current = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto& previous = **BundleRegistry::select_for_replay(id, player_rules);
        ScheduledTick job{{}, BlockType::other};
        for (auto name : {"sand", "soul_sand", "bubble_column", "cactus", "big_dripleaf", "farmland", "fire",
                          "frosted_ice", "birch_leaves", "pointed_dripstone", "cauldron", "water_cauldron",
                          "open_eyeblossom", "potted_closed_eyeblossom"}) {
            job.registry_target = registry_tick_target(registry_block(name));
            require(job.registry_target && valid_tick_target(current, TickList::block, job), name);
            require(!valid_tick_target(previous, TickList::block, job) && !valid_tick_target(current, TickList::fluid, job),
                    "no identity on a historical or fluid record");
        }
        job.block = BlockType::water;
        require(!valid_tick_target(current, TickList::block, job), "no registry key on typed records");
        job.block = BlockType::other;
        for (auto bad : {registry_tick_target(registry_block("dirt")), registry_tick_target(registry_block("wheat")),
                         registry_block("oak_leaves", {{"distance", "1"}}).registry_state(), UINT32_MAX}) {
            job.registry_target = bad;
            require(bad && !valid_tick_target(current, TickList::block, job), "no unhandled block, property variant or invalid ID");
        }
        job.registry_target = 0;
        require(valid_tick_target(current, TickList::block, job) && valid_tick_target(previous, TickList::block, job) &&
                    valid_tick_target(current, TickList::fluid, job), "no inference from the current cell");
    }
}

} // namespace

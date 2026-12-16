// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;

WorldDump terrain() {
    WorldDump state;
    state.next_entity_id = 1;
    for (const auto id : level_order) {
        auto& level = state.level(id);
        // Reverse column order and interleave two sections within each column.
        for (int column = 3; column >= -3; --column) {
            level.chunks.push_back({{column, 0}, 0, ChunkLevel::unloaded});
            for (int z = 15; z >= 0; --z)
                for (int x = 0; x < 16; ++x)
                    for (int y : {16, 15})
                        level.blocks.emplace_back(BlockPos{16 * column + x, y, z}, blocks::stone().raw());
        }
    }
    return state;
}

CIRCUIT_TEST("snapshot order matches a full sort across bulk loads, sparse edits and restarts") {
    for (const auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(release);
        const auto start = terrain();
        auto expected = start;
        canonicalize(expected);
        auto strict = runtime::strict_engine_factory()(bundle, 7, {}, &start);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &expected);
        require(strict->dump() == expected && oracle->dump() == expected, "canonical blocks from unsorted input");

        Admissions admit;
        const auto step = [&](std::vector<Command> input = {}) {
            strict->advance(input);
            oracle->advance(input);
            const auto got = strict->dump(), full = oracle->dump();
            require(got == full && digest(got) == digest(full), "same ordered world as full canonicalization");
            require(strict->trace() == oracle->trace() && strict->events() == oracle->events(), "ordered effects");
            require(strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                    "matching net changes and dirty columns");
            return got;
        };
        const auto dimension = [](auto i) { return level_order[i % level_order.size()]; };
        step(admit({ticket(1, {}, 1), ticket(2, {}, 1), ticket(3, {}, 1)}, dimension));
        // Replace one column per level. The new rows interleave the old
        // records near the beginning, middle and end of the snapshot.
        const BlockPos left{-32, 15, 8}, middle{0, 16, 8}, right{32, 15, 8};
        auto saved = step(admit({place(left, blocks::air()), place(middle, blocks::chest()), place(right, blocks::glass()),
                                 place(left, blocks::glass())}, dimension));
        require(state_at(saved, left) == blocks::glass() && block_entity_at(saved, middle, DimensionId::the_nether) &&
                state_at(saved, right, DimensionId::the_end) == blocks::glass(), "final writes in three dimensions");
        strict = runtime::strict_engine_factory()(bundle, 7, {}, &saved);
        require(strict->dump() == saved, "already ordered input survives restore");
        step();
        step();
        // One newly appended row lies after every retained position.
        const BlockPos last{64, 16, 8};
        step(admit({ticket(4, {4, 0}, 0)}));
        const auto added = step(admit({place(last, blocks::stone())}));
        require(added.overworld().blocks.back().first == last, "ordered extension");
        const auto removed = step(admit({place(last, blocks::air())}));
        require(removed.overworld().blocks == saved.overworld().blocks, "empty replacement leaves the ordered prefix intact");
    }
}

CIRCUIT_TEST("snapshot order preserves rejection of duplicate columns and block entities") {
    for (const auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(release);
        const auto reject = [&](const WorldDump& state) {
            try {
                runtime::strict_engine_factory()(bundle, 7, {}, &state);
            } catch (const std::invalid_argument&) {
                return;
            }
            require(false, "duplicate accepted on restore");
        };
        WorldDump state;
        state.next_entity_id = 1;
        auto& level = state.level(DimensionId::overworld);
        level.chunks.push_back({{}, 0, ChunkLevel::unloaded});
        level.chunks.push_back(level.chunks.front());
        reject(state);
        level.chunks.pop_back();
        level.block_entities.resize(2);
        reject(state);
    }
}
} // namespace

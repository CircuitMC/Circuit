// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/flat_columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::storage;
using namespace circuit::storage::detail;

CIRCUIT_TEST("inhabited times survive inline terrain, empty secondary dimensions and column edits") {
    constexpr auto main = DimensionId::overworld;
    constexpr auto end = DimensionId::the_end;
    const Path root = "/inhabited";
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Checkpoint c{id, std::string(portal_rules), 39, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{49, 113};
        c.state.next_entity_id = 1;
        for (auto dim : {main, end}) {
            auto& level = c.state.level(dim);
            for (int x : {-1, 0}) level.chunks.push_back({.pos = {x, 0}, .generation = 1});
            if (dim == main)
                for (int x = -16; x < 16; ++x)
                    for (int z = 0; z < 16; ++z) level.blocks.emplace_back(BlockPos{x, 0, z}, blocks::stone().raw());
        }
        MemoryFilesystem disk;
        const FlatColumns flat{0, {}};
        std::set<std::string> damaged;
        const auto save = [&](const ColumnIndex& previous, const std::set<ChunkKey>* dirty) {
            auto out = stage_columns(disk, root, 1, c, previous, dirty, damaged, flat).value();
            ColumnIndex index;
            bool unsupported{};
            const auto got = load_columns(disk, root, 1, out.bytes, 55, index, unsupported, damaged);
            require(got && *got == c && !unsupported && index == out.columns, "every entry round-trips");
            return out;
        };
        const auto base = save({}, nullptr);
        require(base.columns.empty(), "all terrain regenerates");
        c.state.level(main).chunks.front().inhabited_time = 1853;
        c.state.level(end).chunks.back().inhabited_time = 208;
        const auto marked = save({}, nullptr);
        require(marked.columns.empty() && marked.bytes != base.bytes &&
                marked.bytes.size() < base.bytes.size() + 64, "only a short counter per inline record");
        const auto writes = disk.writes();
        const std::set<ChunkKey> clean;
        require(save(marked.columns, &clean).bytes == marked.bytes && disk.writes() == writes, "no rewrite on clean save");
        const std::set<ChunkKey> change{{main, {-1, 0}}, {end, {0, 0}}};
        auto& ground = c.state.level(main).blocks.front().second;
        ground = blocks::glass().raw();
        const auto mixed = save(marked.columns, &change);
        require(mixed.columns.size() == 1 && mixed.columns.contains({main, {-1, 0}}),
                "only the edited terrain uses a separate file");
        const auto payload = mixed.columns.begin()->second;
        c.state.level(end).chunks.back().inhabited_time = INT64_MAX;
        const std::set<ChunkKey> later{{end, {0, 0}}};
        const auto updated = save(mixed.columns, &later);
        require(updated.columns == mixed.columns && updated.bytes != mixed.bytes &&
                updated.columns.begin()->second == payload, "a changed counter does not rewrite another column");
        ground = blocks::stone().raw();
        c.state.level(end).chunks.back().inhabited_time = 208;
        const auto pristine = save(updated.columns, &change);
        require(pristine.columns.empty() && pristine.bytes == marked.bytes,
                "undoing the only terrain change restores the exact compact generation");
        c.state.level(main).chunks.front().inhabited_time = 0;
        c.state.level(end).chunks.back().inhabited_time = 0;
        const auto cleared = save(marked.columns, &change);
        require(cleared.columns.empty() && cleared.bytes == base.bytes, "clearing the counters restores the old generation");
    }
}
} // namespace

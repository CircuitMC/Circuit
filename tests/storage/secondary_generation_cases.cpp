// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/flat_columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/protocol/codec.hpp>
#include <array>

namespace {
using namespace circuit::test;
using namespace circuit::storage;
using namespace circuit::storage::detail;
namespace protocol = circuit::protocol;
constexpr auto home = DimensionId::overworld, lower = DimensionId::the_nether, outer = DimensionId::the_end;
const Path world_root = "/shoreline";

Terrain::Handle shoreline(const VersionBundle& release, bool discharge) {
    const auto make = [&](DimensionId dimension, std::string biome) {
        auto layout = release;
        layout.world = release.shape(dimension);
        const auto height = static_cast<std::size_t>(layout.world.height);
        const std::array names{std::move(biome)};
        auto field = BiomeField::create(layout, 49, names, [height](ChunkPos) {
            return BiomeField::Cells(height * 4);
        }).value();
        const std::array palette{std::string("minecraft:stone"), std::string("minecraft:water"),
                                 std::string("minecraft:lava")};
        auto ground = Terrain::create(layout, 49, palette, [height](ChunkPos pos) {
            Terrain::Cells cells(height * 256);
            std::fill_n(cells.begin() + 19 * 256, 512, 1);
            const auto i = 20 * 256 + 6 * 16;
            if (pos.z == 0 && pos.x == -1) cells[i + 15] = 2;
            if (pos.z == 0 && pos.x == 0) cells[i] = cells[i + 1] = 0;
            return cells;
        }, field).value();
        return Terrain::with_fluid_contacts(ground, [](ChunkPos) {
            return [](BlockPos) { return true; };
        }, discharge ? 4 : 0).value();
    };
    auto source = make(home, "minecraft:plains");
    source = Terrain::with_dimension(release, source, lower, make(lower, "minecraft:nether_wastes")).value();
    return Terrain::with_dimension(release, source, outer, make(outer, "minecraft:the_end")).value();
}

Checkpoint waterside(const VersionBundle& release, const Terrain& root, bool primary) {
    Checkpoint c{std::string(release.id), std::string(portal_rules), 49, {}, {}};
    c.state.entity_namespace = circuit::entity::Uuid{123, 45};
    c.state.next_entity_id = 1;
    for (const auto id : circuit::contracts::level_order) {
        if (id == home && !primary) continue;
        auto& level = c.state.level(id);
        const auto& source = *root.select(id);
        const auto y = source.shape().min_y + 20;
        for (int x : {-1, 0}) {
            const ChunkPos pos{x, 0};
            level.chunks.push_back({.pos = pos, .generation = 1, .inhabited_time = 321});
            const auto cells = source.column(pos);
            for (std::size_t i = 0; i < cells.size(); ++i) {
                if (!cells[i]) continue;
                const BlockPos p{16 * x + static_cast<int>(i % 16), source.shape().min_y + static_cast<int>(i / 256),
                                 static_cast<int>(i / 16 % 16)};
                level.blocks.emplace_back(p, source.palette()[cells[i]].raw());
            }
        }
        auto& e = level.entities.emplace_back();
        e.id = {c.state.next_entity_id++};
        e.uuid = {15, e.id.value};
        e.position = {-.5, y + 2., 6.5};
        e.item().stack = {items::stone, 1};
        require(e.set_item_thrower(circuit::entity::Uuid{13, 14}), "shared drop source");
        // Only the actual queue survives. It may differ from the
        // generator's initial queue or already have drained completely.
        level.ticks = {{TickList::fluid, {{0, y, 6}, BlockType::water, 77, -1, 4, fluid_ticks::flowing_water}},
                       {TickList::fluid, {{-1, y, 6}, BlockType::water, 85, 2, 3, fluid_ticks::water}}};
        level.next_suborder = 5;
    }
    canonicalize(c.state);
    return c;
}

CIRCUIT_TEST("generated dimension residents and flowing updates keep independent owners across mixed generations") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool primary : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        FlatColumns policy;
        policy.terrain = shoreline(bundle, true);
        auto c = waterside(bundle, *policy.terrain, primary);
        MemoryFilesystem disk;
        std::set<std::string> damaged;
        const auto save = [&](const ColumnIndex& prior = {}, const std::set<ChunkKey>* dirty = nullptr) {
            return stage_columns(disk, world_root, 1, c, prior, dirty, damaged, policy).value();
        };
        const auto verify = [&](const circuit::storage::detail::Generation& saved) {
            bool incompatible{};
            ColumnIndex index;
            const auto read = load_columns(disk, world_root, 1, saved.bytes, 55, index, incompatible, damaged,
                                           [&](const auto&) { return shoreline(bundle, true); });
            require(read && *read == c && encode_checkpoint(*read) == encode_checkpoint(c) &&
                    !incompatible && index == saved.columns && damaged.empty(), "exact cold regeneration");
        };
        const auto reject = [&](const protocol::Bytes& bytes, bool discharge = true) {
            bool incompatible{};
            ColumnIndex index;
            const auto read = load_columns(disk, world_root, 1, bytes, 55, index, incompatible, damaged,
                                           [&](const auto&) { return shoreline(bundle, discharge); });
            require(!read && incompatible && damaged.empty(), "never replace a changed or inconsistent field");
        };
        const auto initial = save();
        require(initial.columns.empty() && initial.bytes.at(7) == (primary ? std::byte{14} : std::byte{16}),
                "no redundant terrain, even with the same coordinates in three levels");
        verify(initial);
        reject(initial.bytes, false);
        protocol::Reader reader(initial.bytes);
        (void)reader.raw(16).value();
        (void)reader.raw(reader.length(initial.bytes.size()).value()).value();
        if (primary) require(reader.u8() == 16 && reader.varint() == 1, "one overworld resident before the secondary profile");
        const auto inner = initial.bytes.size() - reader.remaining();
        require(reader.u8() == (primary ? 17 : 1) && reader.varint() == 4, "primary queue is independently marked");
        require(reader.string(64).value().size() == 64, "first terrain digest");
        const auto counts = initial.bytes.size() - reader.remaining();
        require(reader.varint() == 1 && reader.varint() == 1, "one local resident and one source");
        require(reader.string(64).value().size() == 64, "adjacent terrain digest");
        const auto adjacent = initial.bytes.size() - reader.remaining();
        require(reader.varint() == 0 && reader.varint() == 1, "one horizontal flow across the edge");
        auto bad = initial.bytes;
        bad.at(counts) = std::byte{};
        bad.at(adjacent) = std::byte{1};
        reject(bad);
        bad = initial.bytes;
        bad.at(counts + 1) = std::byte{2};
        bad.at(adjacent + 1) = std::byte{};
        reject(bad);
        if (primary) {
            bad = initial.bytes;
            bad.at(inner) = std::byte{13};
            reject(bad);
        }
        auto& below = c.state.level(lower);
        auto& changed = below.blocks.front().second;
        const auto old = changed;
        changed = blocks::glass().raw();
        const auto mixed = save();
        require(mixed.columns.size() == 1 && mixed.columns.contains({lower, {-1, 0}}), "a real edit keeps its file");
        verify(mixed);
        const std::set<ChunkKey> none, dirty{{lower, {-1, 0}}};
        verify(save(mixed.columns, &none));
        changed = old;
        const auto restored = save(mixed.columns, &dirty);
        require(restored.columns.empty() && restored.bytes == initial.bytes, "reverted edit recovers the original bytes");
        auto& job = below.ticks.front().tick;
        job.registry_target = fluid_ticks::water;
        const auto stale = save();
        require(stale.columns.size() == 1 && stale.columns.contains({lower, {0, 0}}), "stale source timer keeps the file");
        verify(stale);
        job.registry_target = fluid_ticks::flowing_water;
        for (auto id : {lower, outer}) c.state.level(id).ticks.clear();
        const auto drained = save();
        verify(drained);
        require(drained.columns.empty(), "residents do not cause regenerated ticks");
        for (auto id : {lower, outer}) c.state.level(id).entities.clear();
        const auto previous = save();
        verify(previous);
        protocol::Reader earlier(previous.bytes);
        (void)earlier.raw(16).value();
        (void)earlier.raw(earlier.length(previous.bytes.size()).value()).value();
        require(primary ? earlier.u8() == 15 : previous.bytes.at(7) == std::byte{15},
                "no redundant secondary state marker");
        if (primary) {
            std::erase_if(c.state.levels, [](const auto& level) { return level.dimension != home; });
            auto& main = c.state.level(home);
            main.entities.clear();
            const auto streams = save();
            require(streams.bytes.at(7) == std::byte{17}, "standalone horizontal stream profile");
            verify(streams);
            main.ticks.erase(main.ticks.begin());
            const auto legacy = save();
            require(legacy.bytes.at(7) == std::byte{13}, "source-only updates still use generation 13");
            verify(legacy);
            bad = legacy.bytes;
            bad.at(7) = std::byte{17};
            reject(bad);
        }
    }
}
} // namespace

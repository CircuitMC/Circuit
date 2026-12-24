// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/ship_pack.hpp"
#include "../../src/server/structure_treasure.hpp"
#include <circuit/gameplay/physics.hpp>

namespace circuit::test {
namespace {
namespace ship = ship_sample;

void cargo(const Terrain& source, BlockPos p, std::string_view table, std::int64_t seed, bool wet,
           Direction facing = Direction::west, std::string_view marker = {}) {
    const auto pos = chunk_of(p);
    const auto cells = source.column(pos);
    const auto at = [&](BlockPos where) {
        const auto index = (where.y - source.shape().min_y) * 256 + (where.z & 15) * 16 + (where.x & 15);
        return source.palette()[cells.at(index)];
    };
    const auto boxes = source.initial_blocks(pos, cells);
    const auto& box = boxes.at(p);
    require(at(p) == blocks::chest(facing).with_flag(wet) && box.valid_loot() &&
            box.loot.id() == table && box.loot.seed == seed && box.slots.size() == 27 &&
            std::ranges::all_of(box.slots, [](const auto& slot) { return !slot.count; }),
            "a single sealed chest with the slice's seed and wet state");
    if (!marker.empty()) {
        const auto raw = physics::registry_state_of(at(p.relative(facing)));
        const auto key = raw ? registry::block_of(*raw) : std::nullopt;
        require(key && registry::game_name(*key) == marker.substr(10),
                "the adjusted origin determines the block palette");
    }
}

CIRCUIT_TEST("submerged shipwrecks use the original seafloor, clip markers and retain three independent loot streams") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        ship::populate(pack, bundle, false, 60);
        require(!ship::make(pack, bundle, false).value()->structures(), "structure generation disabled");
        const auto source = Terrain::cache_columns(ship::make(pack, bundle).value());
        const auto pass = source->structures();
        require(pass && ship::y(pass->initial({}).value().structures()) == 90, "initial marker");
        const auto plan = pass->column({}, ship::empty).value();
        require(ship::y(plan.index) == 48 && plan.writes.empty() && plan.index.references().size() == 1,
                "the staged overlay already owns the ship cells");
        require(server::jigsaw::surface_order(jigsaw::load(bundle, pack)).at("lab:frame") == 3,
                "surface order includes inactive vanilla roots");
        cargo(*source, {4,50,15}, "minecraft:chests/shipwreck_map", 1408922500495249939LL, true,
              Direction::west, "minecraft:yellow_concrete");
        cargo(*source, {4,50,9}, "minecraft:chests/shipwreck_supply", -1328291232012483270LL, true);
        cargo(*source, {4,50,27}, "minecraft:chests/shipwreck_treasure", 3694748995706777669LL, true);
    }
}

CIRCUIT_TEST("beached shipwrecks select height and palette per target and share the reference stream across starts") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        ship::populate(pack, bundle, true, -64);
        const auto source = Terrain::cache_columns(ship::make(pack, bundle).value());
        const auto first = source->structures()->column({}, ship::empty).value();
        require(ship::y(first.index) == 43, "half height plus a two-block sink");
        cargo(*source, {4,45,9}, "minecraft:chests/shipwreck_supply", 9052592840990276635LL, false,
              Direction::west, "minecraft:gray_concrete");
        cargo(*source, {4,45,15}, "minecraft:chests/shipwreck_map", -6479815566351600087LL, false);
        cargo(*source, {4,47,27}, "minecraft:chests/shipwreck_treasure", -3506773294612398005LL, false,
              Direction::west, "minecraft:light_blue_concrete");
        const auto both = source->structures()->column({-3,0}, ship::empty).value();
        require(both.index.references().size() == 1 &&
                both.index.references().front().origins == std::vector<ChunkPos>{{-4,0},{-2,0}},
                "two signed origins reach the same column");
        cargo(*source, {-48,45,15}, "minecraft:chests/shipwreck_treasure", -253246914117153134LL, false,
              Direction::south);
        cargo(*source, {-40,47,15}, "minecraft:chests/shipwreck_treasure", 5493614661780016667LL, false,
              Direction::north);
    }
}

CIRCUIT_TEST("the shipwreck biome sample distinguishes the ocean floor from the fluid surface") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool shore : {false,true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        ship::populate(pack, bundle, shore, 60, true);
        const auto pass = ship::make(pack, bundle).value()->structures();
        require(pass && pass->predict({}).value().empty() == shore, "different vertical biome cells");
    }
}

CIRCUIT_TEST("shipwreck template decoding rejects unmatched chests, conflicting palettes and invalid data versions") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        ship::populate(pack, bundle, false, 60);
        auto invalid = ship::marker(bundle);
        invalid.set("DataVersion", ship::Tag::int_(0));
        for (const auto& bad : {ship::marker(bundle, true), ship::marker(bundle, false, true), invalid}) {
            jigsaw::save(pack, "data/minecraft/structure/shipwreck/upsidedown_full.nbt", bad);
            require(!ship::make(pack, bundle), "a broken variant rejects the whole pool");
        }
        pack.replace(jigsaw::frame, R"("is_beached":false)", R"("is_beached":true)");
        pack.save();
        require(ship::make(pack, bundle).has_value(), "the shore pool excludes upside-down ships");
        pack.replace(jigsaw::frame, R"("is_beached":true)", R"("is_beached":1)");
        pack.save();
        require(!ship::make(pack, bundle), "wrong field type");
    }
}
} // namespace
} // namespace circuit::test

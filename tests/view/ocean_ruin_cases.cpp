// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/ruin_pack.hpp"
#include <circuit/gameplay/physics.hpp>

namespace circuit::test {
namespace {
namespace reef = ruin_sample;
namespace ship = ship_sample;

CIRCUIT_TEST("ocean ruins resolve observed satellite rotations, three cold layers and references in empty gaps") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (const bool cold : {false,true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        reef::write(pack,bundle,cold);
        const auto source = Terrain::cache_columns(ship::make(pack,bundle).value());
        const auto plans = source->structures();
        require(static_cast<bool>(plans), "ocean survey available");
        const auto owner = plans->initial(reef::owner).value();
        const auto layers = cold ? 3u : 1u;
        const auto original = reef::levels(owner.structures());
        require(original == std::vector<int>(layers * 6, 90), "unsettled cluster");
        const auto& parts = owner.structures().start("lab:frame")->pieces;
        require(parts[0].box.low == BlockPos{0,90,16} && parts[0].box.high == BlockPos{15,105,31} &&
                parts[layers].box.low == BlockPos{22,90,4} && parts[2*layers].box.low == BlockPos{-20,90,21} &&
                parts[2*layers].box.high == BlockPos{-14,96,26}, "rotated footprints");
        const auto gap = plans->column(reef::gap, ship::empty).value();
        require(gap.index.references().size() == 1 &&
                gap.index.references().front().origins == std::vector<ChunkPos>{reef::owner} &&
                reef::levels(gap.origins.at(reef::owner).structures()) == original,
                "the cluster envelope registers a reference without moving a piece");
        require(source->initial_blocks(reef::gap,source->column(reef::gap)).empty() &&
                source->initial_entities(reef::gap,0).empty(), "no fixtures in the gap");
        const auto settled = plans->column(reef::owner,ship::empty).value();
        auto actual = original;
        std::fill_n(actual.begin(),layers,48);
        require(reef::levels(settled.index) == actual, "only the main building touches its owner");
        require(!owner.structures().settle_ruins(bundle, {{"lab:frame",{48,48}}}), "incorrect site count");
        auto wrong = original;
        wrong.front() = 4096;
        require(!owner.structures().settle_ruins(bundle, {{"lab:frame",wrong}}), "impossible floor");
        wrong.front() = 57;
        const auto forged = owner.structures().settle_ruins(bundle, {{"lab:frame",wrong}}).value();
        require(!ship_sample::resume(*plans, reef::owner, owner.with_index(bundle, forged).value()),
                "an internally valid record must also agree with the original terrain");
    }
}

CIRCUIT_TEST("ocean data markers preserve the chest stream, brush seed, water and single resident footprint") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (const bool cold : {false,true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        reef::write(pack,bundle,cold);
        const auto field = Terrain::cache_columns(ship::make(pack,bundle).value());
        const auto cargo = [&](BlockPos pos, bool large, std::int64_t seed) {
            const auto chunk = chunk_of(pos);
            const auto cells = field->column(chunk);
            const auto boxes = field->initial_blocks(chunk,cells);
            const auto& box = boxes.at(pos);
            const auto i = (pos.y - field->shape().min_y) * 256 + (pos.z & 15) * 16 + (pos.x & 15);
            require(field->palette()[cells.at(i)] == blocks::chest().with_flag(cold) && box.valid_loot() &&
                    box.loot.seed == seed && box.slots.size() == 27 &&
                    box.loot.id() == (large ? "minecraft:chests/underwater_ruin_big"
                                            : "minecraft:chests/underwater_ruin_small"), "sealed north-facing chest");
        };
        cargo({1,49,18}, true, -995529174656607994LL);
        cargo({23,49,6}, false, -1385624908854992559LL);
        cargo({-16,49,22}, false, 6079780394907571951LL);
        const auto bodies = field->initial_entities(reef::outer,0);
        require(bodies.size() == 1 && bodies[0].kind == EntityKind::drowned &&
                bodies[0].position == Vec3{-17.5,49,24.5} && bodies[0].zombie().persistent &&
                bodies[0].zombie().yaw == 0 && bodies == field->initial_entities(reef::outer,60000),
                "only the column owning the drowned marker creates the actor");
        const auto boxes = field->initial_blocks(reef::owner,field->column(reef::owner));
        require(boxes.size() == (cold ? 7u : 6u), "later layers may replace earlier brushable cells");
        const auto& box = boxes.at({1,48,17});
        require(box.saved.empty() && box.treasure && box.valid_treasure() && !box.treasure->strokes &&
                box.treasure->table == (cold ? "minecraft:archaeology/ocean_ruin_cold" :
                                                "minecraft:archaeology/ocean_ruin_warm") &&
                box.treasure->seed == 38127881218037917LL && box.treasure->item.empty(),
                "independent archaeology loot stream, sealed until the first stroke");
    }
}

CIRCUIT_TEST("ocean ruin loading checks all alternatives before initial materialization") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        reef::write(pack,bundle,false);
        const auto name = "data/minecraft/structure/underwater_ruin/warm_5.nbt";
        jigsaw::save(pack,name,reef::geometry(bundle,false,false,true,"unhandled"));
        require(!ship::make(pack,bundle), "unknown data marker");
        jigsaw::save(pack,name,reef::geometry(bundle,false,true,true));
        require(!ship::make(pack,bundle), "wrong extent in the small pool");
        jigsaw::save(pack,name,reef::geometry(bundle,false,false,true));
        pack.replace(jigsaw::frame, R"("large_probability":1)", R"("large_probability":1.1)");
        pack.save();
        require(!ship::make(pack,bundle), "out-of-range probability");
    }
}
} // namespace
} // namespace circuit::test

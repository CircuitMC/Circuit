// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/trial_cells.hpp"
#include "../../src/server/trial_blocks.hpp"
#include <circuit/gameplay/physics.hpp>

namespace circuit::test {
namespace {

CIRCUIT_TEST("underground room density falls off from the nearest face or corner in three dimensions") {
    const StructureBox room{{-8,1,-8},{0,9,0}};
    for (auto [density,height] : std::array{std::pair{-.1,19},std::pair{-.2,17},std::pair{-.4,14},std::pair{-.6,12}}) {
        std::vector<double> result(384*256,density);
        server::jigsaw::encapsulate({},result,room,-64);
        const auto at = [&](int x,int y,int z) { return result[(64+y)*256+z*16+x]; };
        require(at(0,height,0)>0 && at(0,height+1,0)<=0 && at(0,1,0)>0 && at(0,9,0)>0,
                "observed top on a constant-density layer");
        require(at(12,9,0)==density && at(0,-11,0)==density && at(0,9,12)==density,
                "no contribution at twelve blocks from the box");
        require(at(3,6,4)==at(0,14,0) && at(3,13,0)==at(5,9,0),"equal radial distances");
    }
}

CIRCUIT_TEST("underground loot consumes the column stream for empty inventory hosts too") {
    for (const auto* id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        trial_sample::containers(pack,bundle);
        const auto ground = ship_sample::make(pack,bundle).value();
        constexpr ChunkPos pos{-1,-1};
        const auto objects = ground->initial_blocks(pos,ground->column(pos));
        require(objects.size()==7,"one object per cell");
        constexpr std::int64_t draws[]{0,1789490728334125590LL,2216814406074730455LL,0,
            -7897200060628992072LL,554766423695535181LL,-2812690012147952144LL};
        for (int i=0; i<7; ++i) {
            const auto& box = objects.at({-5,i+2,-5});
            require(box.loot.seed==draws[i] && box.valid_loot() && box.valid_pot(),
                    "observed signed seed or ordinary inventory");
        }
        require(objects.at({-5,4,-5}).pot_sherds && objects.at({-5,4,-5}).slots.size()==1 &&
                objects.at({-5,5,-5}).slots.size()==5 && objects.at({-5,6,-5}).slots.size()==9,
                "three different host capacities");
    }
}

CIRCUIT_TEST("trial processors use positional draws and protect substrate tags before allocating objects") {
    for (const auto* id : {"java-1.21.4","java-1.21.8"}) for (bool protect : {false,true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        trial_sample::lamps(pack,bundle,protect);
        const auto resources = trial_sample::resources(pack,bundle);
        const auto field = server::read_spatial_preset(bundle,resources,"lab:hollow",jigsaw::seed,true,
                                                        ClimateTies::column,true).value();
        const ChunkPos pos{-1,-1};
        const auto cells = field->column(pos);
        const auto objects = field->initial_blocks(pos,cells);
        const auto block = [&](int z) {
            const auto i = (2-field->shape().min_y)*256 + (z&15)*16 + 8;
            const auto raw = physics::registry_state_of(field->palette()[cells.at(i)]).value();
            return registry::game_name(registry::block_of(raw).value());
        };
        if (protect) {
            require(objects.empty() && block(-8)=="stone","preserved stone never acquires a template record");
            continue;
        }
        require(block(-8)=="waxed_exposed_copper_bulb" && block(-7)=="waxed_oxidized_copper_bulb" &&
                block(-6)=="waxed_oxidized_copper_bulb" && block(-5)=="waxed_copper_bulb",
                "three sequential predicates at four negative coordinates");
        require(objects.size()==7 && objects.at({-5,3,-5}).trial && objects.at({-5,5,-5}).trial,
                "two special objects, two bed halves and three chests");
        require(objects.at({-5,4,-5}).loot.seed==7047400314175714745LL &&
                objects.at({-5,6,-5}).loot.seed==1789490728334125590LL &&
                objects.at({-5,8,-5}).loot.seed==2216814406074730455LL,"non-containers do not draw loot seeds");
    }
}

} // namespace
} // namespace circuit::test

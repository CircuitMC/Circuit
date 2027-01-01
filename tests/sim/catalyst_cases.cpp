// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/sculk_spread.hpp>
#include <circuit/gameplay/living.hpp>

namespace {
using namespace circuit::test;
constexpr PlayerKey victim{57, 9};
constexpr BlockPos listener{4,64,6}, base{7,63,6}, origin{7,64,6};
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

struct Site : dispenser::Rack {
    explicit Site(const char* game) : Rack(game, DimensionId::overworld) {
        std::vector<CommandBody> floor{SetGameRule{"doMobSpawning",0}, SetGameRule{"doMobLoot",0}};
        for (int x = 1; x <= 14; ++x) for (int z = 2; z <= 10; ++z)
            floor.emplace_back(place({x,63,z}, blocks::stone()));
        step(std::move(floor));
        step({place(listener, block("sculk_catalyst")), PlayerPresence{victim,{7.5,64,6.5}}, PlayerMode{victim,0}});
    }
    BlockState block(std::string_view name) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(registry::block(id).default_state);
    }
    BlockState at(BlockPos p) const { return strict->block(level, p).value(); }
    auto events(TraceKind k) const { return of_kind(strict->events(), k); }
    bool property(BlockPos p, std::string_view key) const {
        const auto state = at(p);
        if (!state.is(BlockType::other)) return false;
        for (const auto& [k,v] : registry::properties(state.registry_state()))
            if (k == key) return v == "true";
        return false;
    }
    auto died(int levels, bool keep = false) {
        return step({SetGameRule{"keepInventory",keep}, ChangeExperience{victim,levels,true,true},
                     PlayerHurt{victim,1000,static_cast<std::uint8_t>(Harm::kill)}});
    }
};

CIRCUIT_TEST("sculk catalysts intercept a player death and continue spreading across a saved turn") {
    for (auto version : versions) for (int levels : {1,7,15,30}) {
        Site rig(version);
        auto world = rig.died(levels);
        require(rig.events(TraceKind::catalyst_bloom).size() == 1 && rig.property(listener,"bloom"), "one bloom");
        require(rig.at(base) == rig.block("sculk") && rig.at(origin).is_air(), "one support converted");
        for (auto side : {Direction::north,Direction::south,Direction::west,Direction::east})
            require(rig.property(origin.relative(side),"down"), "adjacent exposed surface");
        const auto& first = *block_entity_at(world,listener)->catalyst;
        require(first.size() == 1 && first.front().charge == std::min(levels * 7, 100) - 1 &&
                first.front().update_delay == 1 && first.front().faces == 1, "capped level reward less first conversion");
        require(std::ranges::none_of(world.overworld().entities, [](const auto& e) {
            return e.kind == EntityKind::experience_orb;
        }), "no second award as orbs");
        rig.open(world);
        auto delayed = rig.step();
        require(rig.events(TraceKind::catalyst_bloom).empty() && rig.events(TraceKind::sculk_spread).empty() &&
                rig.events(TraceKind::sculk_charge).size() == 1, "delayed wake only updates the charge");
        const auto& second = *block_entity_at(delayed,listener)->catalyst;
        require(second.size() == 1 && !second.front().update_delay && second.front().charge == first.front().charge,
                "cursor timing after restore");
        for (int n = 0; n < 8; ++n) rig.step();
        require(!rig.property(listener,"bloom"), "scheduled clear survives restore");
    }
}

CIRCUIT_TEST("nearest sculk catalyst receives a death and saved inventory gives only a bloom") {
    constexpr BlockPos nearer{8,64,6};
    for (auto version : versions) {
        Site rig(version);
        rig.step({place(nearer, rig.block("sculk_catalyst"))});
        const auto state = rig.died(9, true);
        const auto heard = rig.events(TraceKind::catalyst_bloom);
        require(heard.size() == 1 && heard.front().pos == nearer && rig.property(nearer,"bloom") &&
                !rig.property(listener,"bloom"), "nearest only");
        require(block_entity_at(state,nearer)->catalyst->empty() && rig.at(base) == blocks::stone() &&
                rig.strict->player(victim)->xp_level == 9, "reward retained by player");
        Site far(version);
        far.step({PlayerPresence{victim,{13.5,64.,6.5}}});
        far.died(7);
        require(far.events(TraceKind::catalyst_bloom).empty(), "ninth cell outside radius");
    }
}

CIRCUIT_TEST("sculk charge merge keeps the first cursor on ties and a smaller overflowing representative") {
    for (auto game : versions) {
        Site rig(game);
        auto state = rig.strict->dump();
        catalyst::Cursors input{{origin,901,5,1,2}, {origin,510,6,0,4}, {origin,100,2,1,8}};
        for (auto& [p,b] : state.level(DimensionId::overworld).block_entities)
            if (p == listener) b.catalyst = catalyst::Record(input);
        rig.open(state);
        auto after = rig.step();
        const auto& work = *block_entity_at(after,listener)->catalyst;
        require(work.size() == 2 && work.front().charge == 901 && work.back().charge == 610 &&
                work.back().faces == 4 && work.back().update_delay == 1 && !work.back().decay_delay,
                "merge below 1000 without replacing remembered faces");
        auto effects = rig.events(TraceKind::sculk_charge);
        require(effects.size() == 1 && effects.front().a == 1511 && effects.front().b == 4, "one sum per position");
    }
}

CIRCUIT_TEST("saved sculk charges outside the build height expire without invalid block effects") {
    for (auto game : versions) {
        Site rig(game);
        const auto shape = rig.bundle.shape(rig.level);
        const BlockPos top{7,shape.min_y + shape.height - 1,6}, below{7,shape.min_y - 1,6};
        auto state = rig.step({place(top,blocks::stone())});
        catalyst::Cursors input{{top.relative(Direction::up),7,1,0,1}, {below,5,1,0,2}, {top,9,1,0,4}};
        for (auto& [p,b] : state.level(rig.level).block_entities)
            if (p == listener) b.catalyst = catalyst::Record(input);
        rig.open(state);
        auto delayed = rig.step();
        for (auto& cursor : input) cursor.update_delay = 0;
        require(*block_entity_at(delayed,listener)->catalyst == input, "all three cursors wait one tick");
        auto effects = rig.events(TraceKind::sculk_charge);
        require(effects.size() == 1 && effects.front().pos == top && effects.front().a == 9, "only the top block shows charge");
        rig.open(delayed);
        const auto after = rig.step();
        require(block_entity_at(after,listener)->catalyst->empty(), "all three expire after restart");
        effects = rig.events(TraceKind::sculk_charge);
        require(effects.size() == 1 && effects.front().pos == top && !effects.front().a, "only the top block clears");
    }
}

CIRCUIT_TEST("hand placed sculk vein can occupy multiple supported faces and restores still water") {
    for (auto version : versions) {
        Site rig(version);
        constexpr BlockPos lower{7,63,8}, cell{7,64,8}, rear{7,64,7};
        auto click = PlayerUse{victim,hotbar_first,lower,Direction::up,Direction::north,Direction::north,false,true,3,3};
        rig.step({place(cell,blocks::water_source()), place(rear,blocks::stone()),
                  SetPlayerSlot{victim,hotbar_first,{items::sculk_vein,3}},click});
        require(rig.property(cell,"down") && rig.property(cell,"waterlogged"), "wet floor");
        click.face = Direction::south;
        click.pos = cell;
        rig.step({click});
        require(rig.property(cell,"north") && rig.property(cell,"down"), "added rear support");
        rig.step({place(lower,blocks::air())});
        require(rig.property(cell,"north") && !rig.property(cell,"down"), "retained rear support");
        rig.step({place(rear,blocks::air())});
        require(rig.at(cell) == blocks::water_source(), "wet face removal");
    }
}
} // namespace

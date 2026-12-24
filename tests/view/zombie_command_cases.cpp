// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/zombie_summon.hpp"
#include "../support/engine_under_test.hpp"

namespace circuit::test::avatar {
namespace {
using enum view::ZombieType;
constexpr auto nether = DimensionId::the_nether;

CIRCUIT_TEST("zombie summon separates natural rolls from explicit state and validates both equipment layouts") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const bool early = bundle.protocol == 769;
        const server::Wire wire(bundle.protocol);
        constexpr std::array<std::string_view, 3> here{"2", "~2", "~-.5"};
        const auto parse = [&](std::string_view tag) {
            return view::zombie_summon(bundle, wire, zombie, level, spawn, here, tag);
        };
        const auto random = view::zombie_summon(bundle, wire, drowned, level, spawn, {}, {});
        require(random && random->drowned && random->natural && random->position == spawn, "bare command");
        require(parse("")->natural && !parse("{}")->natural && parse("{}")->position == Vec3{2.5, 2, 0},
                "only a missing compound requests natural rolls");
        const auto gear = early ?
            "HandItems:[{id:iron_sword,count:1},{}],ArmorItems:[{},{},{},{id:iron_helmet}]" :
            "equipment:{head:{id:iron_helmet}, mainhand:{id:iron_sword,count:1}}";
        const auto equipped = parse(std::string("{NoAI:1b,NoGravity:1b,PersistenceRequired:1b,IsBaby:1b,") +
            "CanPickUpLoot:1b,LeftHanded:1b,CanBreakDoors:1b,Rotation:[90f,-30f],Health:9.5f,Fire:12s," +
            "Motion:[.5d,0d,-.25d]," + gear + "}");
        require(equipped && equipped->slots == 33 && equipped->equipment == std::vector<ItemStack>{
                    {items::iron_sword, 1}, {items::iron_helmet, 1}} && equipped->baby &&
                equipped->no_ai && equipped->no_gravity && equipped->persistent && equipped->can_pick_up_loot &&
                equipped->left_handed && equipped->can_break_doors && equipped->yaw == 90 &&
                equipped->pitch == -30 && equipped->health == 9.5f && equipped->fire == 12 &&
                equipped->velocity == Vec3{.5, 0, -.25}, "canonical slot order and retained flags");
        for (auto bad : {"{Motion:[1d,2d]}", "{Motion:[1d,2d,82d]}", "{Rotation:[0f,91f]}", "{Health:21f}",
                         "{NoAI:2b}", "{IsBaby:-1b}", "{Unknown:0b}", "{Passengers:[{}]}", "[]", "{} trailing",
                         "{HandItems:[{},{}],equipment:{}}", "{ArmorItems:[{},{}]}", "{HandItems:[{},{} ,{}]}",
                         "{equipment:{belt:{id:stone}}}", "{equipment:{feet:{id:air}}}",
                         "{HandItems:[{id:iron_sword,count:2},{}]}", "{equipment:{mainhand:{id:iron_sword,count:2}}}",
                         "{HandItems:[{id:stone,Other:1},{}]}", "{equipment:{mainhand:{id:stone,Other:1}}}"})
            require(!parse(bad), bad);
        require(!parse(early ? "{equipment:{}}" : "{HandItems:[{},{}]}"), "no cross-release fallback");
        constexpr std::array<std::string_view, 3> edge{"30000001", "1", "1"};
        require(!view::zombie_summon(bundle, wire, zombie, level, spawn, edge, {}), "outside world border");
        const auto& prior = **BundleRegistry::select_for_replay(version, player_rules);
        require(!view::zombie_summon(prior, wire, zombie, level, spawn, here, "{}"), "requires v15");
    }
}

CIRCUIT_TEST("zombie summon and execute in share validation and target only the selected world") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.queue.admit(ticket(903, {}, 0), nether).value();
        h.tick({SetDifficulty{2}});
        h.tick();
        h.selected({});
        for (auto bad : {"summon zombie 1 1", "summon zombie 0 -140000 0", "summon zombie 100000 1 0",
                         "summon zombie 3 0 ~ {NoAI:2b}", "summon drowned 3 0 3 {} extra",
                         "execute in missing run summon zombie 2 2 2", "execute in the_nether run summon zombie ~ -140000 ~",
                         "execute in the_nether run summon drowned 100000 64 0",
                         "execute in the_nether run summon cow 2 60 2", "execute in the_end run summon zombie 3 60 3",
                         "execute in the_nether run summon zombie 2 60 2 {equipment:{head:{id:air}}}"})
            h.command(bad);
        h.tick();
        const auto empty = h.engine->dump();
        require(empty.overworld().entities.empty() && empty.level(nether).entities.empty() &&
                empty.level(DimensionId::the_end).entities.empty(), "no effect in a fallback dimension");
        h.command("summon minecraft:zombie 2 ~ 3 {IsBaby:1b,NoAI:1b,NoGravity:1b,Health:12f}");
        h.command("execute in minecraft:the_nether run summon drowned ~ ~60 ~ {NoAI:1b,NoGravity:1b}");
        h.tick();
        const auto after = h.engine->dump();
        const auto& local = after.overworld().entities;
        const auto& remote = after.level(nether).entities;
        require(local.size() == 1 && local.front().kind == gameplay::EntityKind::zombie &&
                local.front().position == Vec3{2.5, 0, 3.5} && local.front().zombie().baby &&
                local.front().zombie().health == 12.f && remote.size() == 1 &&
                remote.front().kind == gameplay::EntityKind::drowned && remote.front().position == Vec3{.0625, 60, .0625},
                "integer centering and destination-scaled relative origin");
        const auto born = h.selected({h.packet("add_entity")});
        require(born.size() == 1, "only the local creature is visible");
        auto packet = protocol::open_packet(born.front()).value();
        packet.fields.varint().value();
        packet.fields.uuid().value();
        require(packet.fields.varint().value() == (h.bundle.protocol == 769 ? 143 : 145), "zombie registry entry");
    }
}
} // namespace
} // namespace circuit::test::avatar

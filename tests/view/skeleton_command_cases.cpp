// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/zombie_summon.hpp"
#include "../support/engine_under_test.hpp"

namespace circuit::test::avatar {
namespace {
using enum SkeletonSpecies;
using gameplay::EntityKind;
constexpr auto nether = DimensionId::the_nether;

CIRCUIT_TEST("skeleton command validates the species, defaults and release-specific equipment before admission") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const server::Wire wire(bundle.protocol);
        const bool early = bundle.protocol == 769;
        require(view::skeleton_type("minecraft:skeleton") == skeleton && view::skeleton_type("stray") == stray &&
                view::skeleton_type("minecraft:bogged") == bogged && view::skeleton_type("wither_skeleton") == SkeletonSpecies::wither_skeleton &&
                !view::skeleton_type("other:skeleton") && !view::skeleton_type("skeleton_horse"),
                "the three archers and the wither skeleton");
        constexpr std::array<std::string_view, 3> at{"2", "1", "-2.25"};
        const auto parse = [&](SkeletonSpecies type, std::string_view literal) {
            return view::skeleton_summon(bundle, wire, type, level, spawn, at, literal);
        };
        for (const auto type : {skeleton, stray, bogged}) {
            const auto random = parse(type, "");
            const auto exact = parse(type, "{}");
            require(random && random->natural && random->health == (type == bogged ? 16.f : 20.f) &&
                    random->position == Vec3{2.5, 1., -2.25} && random->species == type &&
                    exact && !exact->natural && !exact->slots && exact->health == random->health,
                    "explicit data bypasses natural equipment");
            for (auto invalid : {"{IsBaby:1b}", "{CanBreakDoors:0b}", "{Sheared:1b}", "{Health:21f}",
                                 "{NoAI:2b}", "{Rotation:[0f,100f]}", "{Motion:[0d,1d]}",
                                 "{StrayConversionTime:4}", "{Passengers:[]}"})
                require(!parse(type, invalid), invalid);
            require(!parse(type, early ? "{equipment:{}}" : "{HandItems:[{},{}]}"), "version-specific equipment");
        }
        const auto geared = parse(bogged, early ?
            "{sheared:1b,NoAI:1b,HandItems:[{},{id:bow}],ArmorItems:[{},{},{},{id:iron_helmet}]}" :
            "{sheared:1b,NoAI:1b,equipment:{head:{id:iron_helmet},offhand:{id:bow}}}");
        require(geared && geared->sheared && geared->no_ai && geared->slots == 34 &&
                geared->equipment == std::vector<ItemStack>{{items::bow, 1}, {items::iron_helmet, 1}},
                "offhand bow, helmet and sheared state");
        require(!parse(skeleton, "{sheared:0b}") && !parse(stray, "{sheared:1b}") && !parse(bogged, "{Health:17f}") &&
                !parse(bogged, "{sheared:2b}") && !parse(none, "{}"), "fields stay with the right species");
    }
}

CIRCUIT_TEST("skeleton summon publishes the right entity types and never falls back to another dimension") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.queue.admit(ticket(903, {}, 0), nether).value();
        h.tick({SetDifficulty{2}});
        h.tick();
        h.selected({});
        for (auto bad : {"summon skeleton 8 1", "summon stray 0 -140000 0", "summon bogged 1 ~ 2 {Health:18f}",
                         "summon stray 100000 1 0", "summon skeleton 2 1 2 {IsBaby:1b}",
                         "execute in missing run summon bogged 2 60 2",
                         "execute in the_nether run summon stray ~ -140000 ~",
                         "execute in the_nether run summon skeleton 2 60 2 {sheared:1b}"})
            h.command(bad);
        h.tick();
        const auto empty = h.engine->dump();
        require(empty.overworld().entities.empty() && empty.level(nether).entities.empty() &&
                h.selected({h.packet("add_entity")}).empty(), "invalid requests never create a body");
        h.command("summon minecraft:skeleton 1 ~ 3 {NoAI:1b,NoGravity:1b}");
        h.command("summon stray 2 ~ 3 {NoAI:1b,NoGravity:1b}");
        h.command("summon bogged 3 ~ 3 {NoAI:1b,NoGravity:1b,sheared:1b}");
        h.command("execute in minecraft:the_nether run summon bogged ~ ~60 ~ {NoAI:1b,NoGravity:1b}");
        h.tick();
        const auto after = h.engine->dump();
        const auto& bodies = after.overworld().entities;
        const auto& other = after.level(nether).entities;
        require(bodies.size() == 3 && bodies[0].kind == EntityKind::skeleton && bodies[1].kind == EntityKind::stray &&
                bodies[2].kind == EntityKind::bogged && bodies[2].skeleton().health == 16.f && bodies[2].skeleton().sheared &&
                other.size() == 1 && other[0].kind == EntityKind::bogged && !other[0].skeleton().sheared &&
                other[0].position == Vec3{.0625, 60, .0625}, "only the remote bogged uses nether scaling");
        const auto born = h.selected({h.packet("add_entity")});
        require(born.size() == 3, "three local appearances");
        const auto expected = h.bundle.protocol == 769 ? std::array{108, 121, 16} : std::array{110, 123, 16};
        for (std::size_t i = 0; i < born.size(); ++i) {
            auto fields = protocol::open_packet(born[i])->fields;
            fields.varint().value();
            fields.uuid().value();
            require(fields.varint().value() == expected[i], "archer registry order");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/command_target.hpp"
#include "../../src/server/entity_target.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/throwable.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::server;
namespace rt = circuit::runtime;
constexpr auto ow = DimensionId::overworld;
constexpr auto nether = DimensionId::the_nether;

CIRCUIT_TEST("entity selectors distinguish an unavailable view, missing actors and a player expression") {
    const auto& tables = *circuit::protocol::ContentTables::for_protocol(769);
    const auto error = [&](std::string_view token) {
        return match_entity_targets(token, tables, nullptr, ow, {}).error();
    };
    using enum EntityTargetError;
    for (auto word : {"@s", "Alice", "@a", "@e[type=player,limit=1]", "@n[type=minecraft:player]"})
        require(error(word) == not_applicable, "player syntax retains its own resolver");
    require(valid_player_selector("@e[type=player,limit=1]", false) &&
            !valid_player_selector("@e[type=egg,limit=1]", false) &&
            !valid_player_selector("@e[type=player,tag=,limit=1]", false), "no negative or empty filter slips through");
    for (auto word : {"@e[type=egg,limit=0]", "@n[type=egg,type=egg]", "@n[type=!egg]", "@n[type=egg,level=0]",
                      "@n[type=egg,tag=!!a]", "@n[type=egg,dx=nan]", "@n[type=egg,scores={x=1}]",
                      "@n[type=egg,sort=random]", "@n[type=x:unknown]", "@n[type=splash_potion]"})
        require(error(word) == invalid, "no invalid or unsupported option can broaden a selection");
    require(error("@e[type=egg]") == too_many && error("@n[type=egg,limit=2]") == too_many,
            "single target commands check the requested maximum, not the number of entities found");
    require(error("@n[type=egg]") == unavailable && error("A1b2C3d4-55ff-Affe-4321-000000000000") == unavailable,
            "a blocked read cannot resolve to a different target");
}

CIRCUIT_TEST("typed entity selection uses the loaded dimensions, exact UUIDs, boxes and projectile tags") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto& tables = *circuit::protocol::ContentTables::for_protocol(bundle.protocol);
        for (auto factory : {rt::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            WorldDump seed;
            seed.entity_namespace = circuit::entity::Uuid{41, 82};
            seed.next_entity_id = 1;
            rt::EngineOptions options;
            auto data = std::make_shared<GameData>();
            data->splash_effects_of = [](const ItemStack&) { return GameData::SplashEffects{}; };
            options.data = data;
            auto engine = factory(bundle, 53, options, &seed);
            Admissions admit;
            engine->advance(admit({ticket(1, {}, 0), ticket(2, {}, 0)}, [](std::size_t i) { return i ? nether : ow; }));
            const auto launch = [&](std::string_view name, double x, std::vector<std::string> tags = {}) {
                const auto spec = summoned_throw(name, bundle.protocol).value();
                SummonEntity result{std::string(spec.type), {x, 55, 3.5}, {}};
                auto& p = result.projectile.emplace();
                p.item = {spec.item, 1};
                p.tags = std::move(tags);
                if (spec.flight()) p.flight.emplace();
                return result;
            };
            const bool legacy = bundle.protocol == 769;
            engine->advance(admit({launch("snowball", 2.5, {"p", "q"}), launch("snowball", 8.5),
                launch("spectral_arrow", 10.5), launch("arrow", 12.5),
                launch(legacy ? "potion" : "splash_potion", 14.5), launch("snowball", 1.5, {"p"})},
                [](std::size_t i) { return i == 5 ? nether : ow; }));
            const auto before = engine->dump();
            const auto match = [&](std::string_view token, bool multi = false) {
                return match_entity_targets(token, tables, engine.get(), ow, {.5, 55., 3.5}, multi).value();
            };
            const auto all = match("@e[type=snowball,sort=nearest,limit=2147483647]", true);
            require(all.size() == 3 && all[0].dimension == nether && all[1].dimension == ow && all[2].dimension == ow,
                    "global nearest is independent of visit order and limit allocation");
            require(match("@n[type=minecraft:snowball]") == std::vector{all[0]} &&
                    match("@n[type=snowball,distance=..6]") == std::vector{all[1]} &&
                    match("@n[type=snowball,x=0,sort=furthest]") == std::vector{all[2]},
                    "coordinates or distance restrict selection to the execution level");
            require(match("@n[type=snowball,tag=!,tag=p,tag=q]") == std::vector{all[1]} &&
                    match("@n[type=snowball,tag=!q,tag=p]") == std::vector{all[0]} &&
                    match("@n[type=snowball,tag=]") == std::vector{all[2]} &&
                    match("@n[type=snowball,tag=p,tag=!p]").empty(), "empty, required and excluded tags");
            require(match("@n[type=snowball,x=2.624,y=54,z=3,dx=0,dy=2]") == std::vector{all[1]} &&
                    match("@n[type=snowball,x=2.625,y=54,z=3,dx=0,dy=2]").empty() &&
                    match("@n[type=snowball,x=5,y=54,z=3,dx=-3,dy=2]") == std::vector{all[1]},
                    "an overlapping body counts but touching its outer face does not");
            const auto id = all.front().uuid;
            const auto text = circuit::protocol::Uuid{id.high, id.low}.text();
            require(match(text) == std::vector{all.front()} &&
                    match("00000000-0000-0000-0000-000000000000").empty(), "literal UUIDs do not alias local ids");
            const auto spectral = match("@n[type=spectral_arrow]");
            const auto plain = match("@e[type=arrow,limit=1]");
            require(spectral.size() == 1 && plain.size() == 1 && spectral != plain &&
                    match(legacy ? "@n[type=potion]" : "@n[type=splash_potion]").size() == 1,
                    "shares a simulation kind but keeps the published type and version");
            require(engine->dump() == before, "selection never mutates the engine");
            engine->advance(admit({RemoveTicket{2}}, [](std::size_t) { return nether; }));
            require(match(text).empty() && match("@n[type=snowball]") == std::vector{all[1]},
                    "a literal and a selector both lose sight of unloaded targets");
        }
    }
}
} // namespace

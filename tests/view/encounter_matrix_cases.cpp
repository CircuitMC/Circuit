// SPDX-License-Identifier: AGPL-3.0-only
#include "matrix_fixture.hpp"

// What creatures, projectiles, explosions and blocks do to each other and to
// a player. The sessions must accept every record of it.
namespace circuit::test::scene {
namespace {
std::string birth(const std::string& kind, int x = 5, int z = 5) { return std::format("summon {} {}.5 0 {}.5", kind, x, z); }
const std::string clean = "kill @e[type=!player]", ground = "fill 0 -1 0 9 -1 9 stone", clear = "fill 3 0 3 7 3 7 air";

CIRCUIT_TEST("every kind of entity meets a player who fights back") {
    sweep(0, [](Matrix& m) {
        // How the player is equipped and what happens before the fight.
        const std::vector<std::pair<std::string, std::vector<std::string>>> guises{
            {"bare", {"item replace entity @p armor.chest with air", "item replace entity @p weapon.offhand with air"}},
            {"shield", {"item replace entity @p weapon.offhand with shield"}},
            {"thorns", {"item replace entity @p armor.chest with diamond_chestplate[enchantments={thorns:3,protection:4}]"}},
            {"weak", {"damage @p 19 generic_kill"}}};
        std::size_t turn = 0;
        for (const auto& kind : kinds(m, 4)) for (std::size_t i = 0; i < (full() ? guises.size() : 1); ++i) {
            const auto& [name, before] = guises[turn++ % guises.size()];
            const auto what = kind + " against " + name;
            std::vector<std::string> first{ground, "time set 18000", "tp @p 4 0 4 -45 0", "effect give @p instant_health 1 5"};
            if (!m.run(what, first, 1) || !m.run(what, before, 0) || !m.run(what, {birth(kind)}, 0)) continue;
            if (name == "shield") m.h->input(m.h->play("use_item").varint(1).varint(1).f32(-45).f32(0).take());
            m.strike(what, 40);
            m.strike(what, 40);
            m.run(what, {clean, "effect clear @p"}, 1);
        }
    });
}

CIRCUIT_TEST("projectiles and explosions hit every kind of entity") {
    sweep(1, [](Matrix& m) {
        const std::vector<std::string> dangers{
            "summon arrow 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}", "summon spectral_arrow 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}",
            "summon trident 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}", "summon snowball 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}",
            "summon egg 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}", "summon ender_pearl 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}",
            "summon small_fireball 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}", "summon fireball 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}",
            "summon wither_skull 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}", "summon dragon_fireball 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}",
            "summon wind_charge 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}", "summon breeze_wind_charge 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}",
            "summon llama_spit 5.5 4 5.5 {Motion:[0.0,-1.0,0.0]}", "summon shulker_bullet 5.5 2 5.5",
            "summon tnt 5.5 0 6.5 {fuse:2}", "summon creeper 5.5 0 6.5 {ignited:1b,Fuse:2s}", "summon tnt_minecart 5.5 0 6.5 {TNTFuse:2}",
            "summon lightning_bolt 5.5 0 5.5", "summon potion 5.5 3 5.5 {Item:{id:\"minecraft:splash_potion\",count:1,components:{\"minecraft:potion_contents\":{potion:\"minecraft:harming\"}}}}",
            "summon firework_rocket 5.5 0 5.5 {LifeTime:2,FireworksItem:{id:\"minecraft:firework_rocket\",count:1,components:{\"minecraft:fireworks\":{explosions:[{shape:\"burst\",colors:[I;255]}]}}}}"};
        std::size_t turn = 0;
        for (const auto& kind : kinds(m, 4)) for (std::size_t i = 0; i < (full() ? dangers.size() : 1); ++i) {
            const auto& danger = dangers[turn++ % dangers.size()];
            const auto what = kind + " under " + danger.substr(7, danger.find(' ', 7) - 7);
            if (const auto n = m.run(what, {ground, birth(kind)}, 0); n && *n) {
                const auto hit = m.run(what, {danger}, 10);
                if (full() && hit && !*hit) std::cout << m.version << " refused " << danger << '\n';
            }
            m.run(what, {clean}, 0);
        }
    });
}

CIRCUIT_TEST("blocks hurt every kind of entity") {
    sweep(1, [](Matrix& m) {
        const std::vector<std::string> dangers{
            "setblock 5 0 5 lava", "setblock 5 0 5 fire", "setblock 5 0 5 soul_fire", "setblock 5 0 5 cactus", "setblock 5 -1 5 magma_block",
            "setblock 5 0 5 campfire", "setblock 5 0 5 sweet_berry_bush[age=3]", "setblock 5 0 5 powder_snow", "fill 5 0 5 5 3 5 sand",
            "fill 4 0 4 6 3 6 water", "setblock 5 0 5 wither_rose", "setblock 5 5 5 anvil"};
        std::size_t turn = 0;
        for (const auto& kind : kinds(m, 4)) for (std::size_t i = 0; i < (full() ? dangers.size() : 1); ++i) {
            const auto& danger = dangers[turn++ % dangers.size()];
            const auto what = kind + " in " + danger;
            if (m.run(what, {ground, birth(kind)}, 0).value_or(0)) m.run(what, {danger}, 24);
            m.run(what, {clean, clear}, 0);
        }
    });
}

CIRCUIT_TEST("creatures turn into others, silent, riding and named") {
    sweep(1, [](Matrix& m) {
        struct Change {
            std::string kind, tag;
            EntityKind into;
        };
        // The timers leave enough turns to mount first. The last three keep
        // their kind in the lightning.
        const std::vector<Change> changes{
            {"piglin", "TimeInOverworld:270", EntityKind::zombified_piglin}, {"piglin_brute", "TimeInOverworld:270", EntityKind::zombified_piglin},
            {"hoglin", "TimeInOverworld:270", EntityKind::zoglin}, {"zombie", "", EntityKind::drowned}, {"husk", "", EntityKind::zombie},
            {"skeleton", "", EntityKind::stray}, {"zombie_villager", "ConversionTime:30", EntityKind::villager},
            {"pig", "", EntityKind::zombified_piglin}, {"villager", "", EntityKind::villager}, {"mooshroom", "", EntityKind::mooshroom},
            {"creeper", "", EntityKind::creeper}};
        const std::vector<std::string> extras{"", "Silent:1b", "CustomName:\"A\""};
        std::size_t turn = m.version == releases[0] ? 0 : 1;
        for (const auto& [kind, change, into] : changes) for (std::size_t i = 0; i < (full() ? extras.size() : 1); ++i)
            for (const std::string mount : {"", "oak_boat", "bamboo_raft", "minecart"}) {
                const auto& extra = extras[turn++ % extras.size()];
                // The rules seat nothing in a boat that is wider than it.
                if (kind == "hoglin" && mount != "" && mount != "minecart") continue;
                const auto what = std::format("{} {{{}}} {} on {}", kind, change, extra, mount);
                const auto expect = [&](bool ok, std::string_view text) {
                    if (!ok) m.failures[std::format("{}: {}", m.version, text)].insert(what);
                };
                const auto tag = change + (change.empty() || extra.empty() ? "" : ",") + extra;
                // Not every creature takes every tag yet.
                const auto plain = std::format("summon {} 5.5 0 5.5", kind);
                m.run(what, {ground}, 0);
                if (!m.run(what, {tag.empty() ? plain : std::format("{} {{{}}}", plain, tag)}, 0).value_or(0)) {
                    if (full()) std::cout << m.version << " refused the tag of " << what << '\n';
                    expect(change.empty() && m.run(what, {plain}, 0).value_or(0) == 1, "no creature");
                }
                std::vector<std::string> rest;
                if (kind == "zombie" || kind == "husk") rest.push_back("fill 4 0 4 6 2 6 water");
                if (kind == "skeleton") rest.push_back("fill 5 0 5 5 1 5 powder_snow");
                if (!mount.empty()) {
                    rest.push_back(birth(mount));
                    rest.push_back(std::format("ride @e[type={},limit=1] mount @e[type={},limit=1]", kind, mount));
                }
                m.run(what, rest, 0);
                const auto seated = [&] {
                    for (const auto& boat : m.h->bodies(mount == "minecart" ? EntityKind::minecart : EntityKind::boat))
                        for (const auto& seat : boat.vehicle_ride().read().seats) if (seat.creature.value) return true;
                    return false;
                };
                // A creature can board by itself before the command.
                expect(mount.empty() || seated(), "nobody mounts");
                // No command sets the clocks of these.
                m.h->rewrite([&](WorldDump& state) {
                    for (auto& l : state.levels) for (auto& e : l.entities) {
                        if (e.kind == EntityKind::zombie || e.kind == EntityKind::husk) {
                            e.zombie().in_water_time = 600;
                            e.zombie().conversion_time = 2;
                        } else if (e.kind == EntityKind::skeleton) {
                            e.skeleton().in_snow_time = 140;
                            e.skeleton().conversion_time = 2;
                        }
                    }
                });
                if (change.empty() && kind != "zombie" && kind != "husk" && kind != "skeleton")
                    m.run(what, {"summon lightning_bolt 5.5 0 5.5"}, 0);
                m.run(what, {"say wait"}, change.empty() ? 4 : 32);
                expect(!m.h->bodies(into).empty(), "nothing turns");
                m.run(what, {clean, clear}, 24); // until the dead are gone
            }
    });
}

CIRCUIT_TEST("a pig in a vehicle that lightning turns and a breeze hit by a wind charge are shown") {
    sweep(1, [](Matrix& m) {
        for (const std::string vehicle : {"oak_boat", "minecart"}) {
            m.run(vehicle, {ground, "summon pig 5.5 0 5.5 {Silent:1b}", "summon " + vehicle + " 5.5 0 5.5"}, 0);
            m.run(vehicle, {std::format("ride @e[type=pig,limit=1] mount @e[type={},limit=1]", vehicle)}, 0);
            m.run(vehicle, {"summon lightning_bolt 5.5 0 5.5"}, 4);
            require(!m.h->bodies(EntityKind::zombified_piglin).empty(), "the pig turns in " + vehicle);
            m.run(vehicle, {clean, clear}, 24);
        }
        for (const std::string shot : {"wind_charge", "breeze_wind_charge"}) {
            m.run(shot, {ground, "summon breeze 5.5 0 5.5 {NoAI:1b}", "summon " + shot + " 5.5 5 5.5 {Motion:[0.0,-1.0,0.0]}"}, 12);
            const auto hurt = m.h->bodies(EntityKind::breeze);
            require(hurt.size() == 1 && (shot != "wind_charge" || hurt.front().mob().health < 30), "the breeze is hurt by a " + shot);
            m.run(shot, {clean}, 24);
        }
    });
}

CIRCUIT_TEST("a dragon with more health than usual is hurt by everything") {
    sweep(1, [](Matrix& m) {
        for (const std::string health : {"", "{Health:1000.0f}", "{Silent:1b}"})
            for (const std::string danger : {"damage @e[type=ender_dragon,limit=1] 5 arrow by @p", "summon tnt 5.5 3 5.5 {fuse:2}",
                     "summon arrow 5.5 9 5.5 {Motion:[0.0,-2.0,0.0]}", "summon trident 5.5 9 5.5 {Motion:[0.0,-2.0,0.0]}",
                     "summon fireball 5.5 9 5.5 {Motion:[0.0,-2.0,0.0]}", "effect give @e[type=ender_dragon] instant_damage"}) {
                const auto what = "dragon " + health + " under " + danger;
                m.run(what, {ground, "summon ender_dragon 5.5 3 5.5 " + health}, 0);
                m.run(what, {"attribute @e[type=ender_dragon,limit=1] max_health base set 1000", danger}, 8);
                m.strike(what, 4);
                m.run(what, {clean}, 1);
            }
    });
}

CIRCUIT_TEST("a player who dies far above the world comes back") {
    for (auto version : releases) {
        Scene h(version, 0);
        h.tick({SetGameRule{"doImmediateRespawn", 1}});
        h.stand({3.5, 5000, 3.5});
        h.program({0, 0, 3}, "kill @a");
        for (int i = 0; i < 30; ++i) h.tick();
        h.input(h.play("client_command").varint(0).take());
        for (int i = 0; i < 5; ++i) h.tick();
        const auto now = h.engine->player(player);
        require(now && now->avatar && !now->avatar->living.dead && now->avatar->position.y < 320, "back in the world");
    }
}
} // namespace
} // namespace circuit::test::scene

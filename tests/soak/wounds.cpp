// SPDX-License-Identifier: AGPL-3.0-only
#include "wounds.hpp"
#include "rig.hpp"
#include "../../src/gameplay/animal_environment.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <algorithm>
#include <format>
#include <ranges>
#include <set>

namespace circuit::test::soak {
namespace {
using contracts::TraceKind;

// "by" a creature as well as by nothing.
constexpr std::string_view personal[]{"mob_attack", "arrow", "explosion", "indirect_magic", "thorns"};
constexpr std::string_view causes[]{"mob_attack", "arrow", "magic", "wither", "explosion", "fireworks", "on_fire", "fall",
    "cactus", "freeze", "drown", "lava", "lightning_bolt", "generic", "starve", "in_wall", "fly_into_wall",
    "sweet_berry_bush", "hot_floor", "stalagmite", "falling_block", "falling_anvil", "sonic_boom", "dry_out", "thorns",
    "trident", "indirect_magic", "player_attack", "out_of_world"};

std::vector<EntityKind> creatures(const std::string& version) {
    std::vector<EntityKind> out;
    for (unsigned i = 1; i < entity_kind_count; ++i) {
        const auto kind = static_cast<EntityKind>(i);
        if (kind == EntityKind::happy_ghast && version == "java-1.21.4") continue;
        if (entity_descriptor(kind) && animal::woundable(Entity(kind))) out.push_back(kind);
    }
    return out;
}

bool wound(TraceKind kind) {
    using enum TraceKind;
    return contracts::strike::ground_species(kind) != contracts::GroundSpecies{} || kind == animal_environment_hurt ||
           kind == animal_magic_hurt || kind == animal_arrow_burn || kind == animal_lava_hurt || kind == animal_strike ||
           kind == fish_hurt || kind == hostile_hurt || kind == endermite_hurt || kind == slime_hurt ||
           kind == spider_hurt || kind == undead_variant_hurt;
}
} // namespace

// Unlike /damage, drying out has no command record to name the cause.
// A bite has a living attacker even though fish use the projectile wound.
CIRCUIT_TEST("drying out and a zoglin striking a fish keep the source of the wound") {
    namespace cue = contracts::animal_arrow_event;
    using enum TraceKind;
    for (const auto* game : {"java-1.21.4", "java-1.21.8"}) {
        if (!official_jar(std::string_view(game) == "java-1.21.4" ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8")) continue;
        for (const auto kind : {EntityKind::axolotl, EntityKind::dolphin, EntityKind::cod}) {
            Script script;
            script.version = game;
            script.seed = 17;
            script.every = 20;
            Tally tally;
            Rig rig(script, tally);
            rig.run("Alice join");
            rig.run("wait 1");
            if (kind == EntityKind::cod) {
                rig.run("Alice op summon cod 8.5 -60 9.5");
                rig.run("Alice op summon zoglin 6.5 -60 9.5");
            } else if (kind == EntityKind::axolotl) rig.run("Alice op summon axolotl 9.5 -60 3.5 {Air:1s}");
            // The two releases start a summoned dolphin with different moisture.
            else rig.run("Alice op summon dolphin 9.5 -60 3.5 {IsBaby:1b,Moistness:1}");
            bool seen = false;
            for (int t = 0; t < 60 && !seen; ++t) {
                rig.tick();
                const auto& events = rig.engine().events();
                for (std::size_t i = 0; i + 1 < events.size(); ++i) {
                    const auto& sound = events[i];
                    const auto& next = events[i + 1];
                    if (sound.kind != animal_arrow_sound) continue;
                    if (kind == EntityKind::cod) {
                        seen = cue::fish_species(sound.c) == FishSpecies::cod && next.kind == mob_melee_source &&
                               i + 2 < events.size() && events[i + 2].kind == fish_projectile_hurt &&
                               contracts::mob_melee_group(sound, next, events[i + 2]);
                    } else {
                        seen = cue::ground_species(sound.c) == gameplay::ground_species(kind) &&
                               cue::environment(sound.c) == cue::Environment::dry_out &&
                               next.kind == animal_environment_hurt && next.a == sound.a;
                    }
                    if (seen) break;
                }
            }
            rig.finish();
            if (rig.mismatch()) throw std::runtime_error(rig.mismatch()->what());
            require(seen, std::format("{}: missing the wound of the {}", game, entity_kind_name(kind)));
        }
    }
}

void every_wound(const std::string& version) {
    Script script;
    script.version = version;
    script.seed = 17;
    script.every = 1000;
    script.oracle = false;
    Tally tally;
    Rig rig(script, tally);
    const auto kinds = creatures(version);
    std::map<EntityKind, std::array<int, 2>> counted; // wounds, and those without damage
    std::map<contracts::EntityId, EntityKind> names;
    const auto watch = [&] {
        if (rig.mismatch()) throw std::runtime_error(rig.mismatch()->what());
        for (const auto& e : rig.near(contracts::DimensionId::overworld, {0, Rig::floor, 0}, 64)) names[e.id] = e.kind;
        const auto& events = rig.engine().events();
        for (std::size_t i = 0; i < events.size(); ++i) {
            const auto& e = events[i];
            if (!wound(e.kind) || !names.contains({e.a})) continue;
            const bool blow = i + 1 < events.size() && events[i + 1].kind == TraceKind::animal_strike_sound;
            const bool same = blow ? (e.b >> 32) == (e.b & UINT32_MAX) : e.b == e.c;
            ++counted[names[{e.a}]][same];
        }
    };
    const auto wait = [&](int ticks) {
        rig.run("wait 1");
        watch();
        if (ticks > 1) rig.run(std::format("wait {}", ticks - 1));
    };
    const auto op = [&](std::string command) { rig.run("Alice op " + command); };
    const auto x = [](std::size_t i) { return static_cast<int>(i % 10) * 2 - 8; };
    const auto z = [](std::size_t i) { return static_cast<int>(i / 10) * 2 - 7; };
    const auto cast = [&](bool resistance) {
        for (std::size_t i = 0; i < kinds.size(); ++i)
            op(std::format("summon {} {}.5 {} {}.5 {{NoAI:1b,Tags:[\"v\"]}}", entity_kind_name(kinds[i]), x(i), Rig::floor, z(i)));
        op(std::format("summon zombie 14.5 {} 14.5 {{NoAI:1b,Tags:[\"by\"]}}", Rig::floor));
        wait(1);
        if (resistance) op("effect give @e[tag=v] resistance 1000 4");
    };
    const auto clear = [&] {
        op("kill @e[type=!player]");
        rig.run("wait 21");
    };
    const auto hurt = [&](std::string_view type) {
        for (const auto* by : {"", " by @e[tag=by,limit=1]"}) {
            if (*by && !std::ranges::contains(personal, type)) continue;
            op(std::format("execute as @e[tag=v] run damage @s 1 minecraft:{}{}", type, by));
            wait(11);
        }
    };

    rig.run("Alice join");
    rig.run("wait 2");
    for (const auto* rule : {"doMobSpawning false", "doMobLoot false", "mobGriefing false"}) op(std::string("gamerule ") + rule);
    op("time set midnight");
    op("gamemode creative Alice");
    // The smallest creatures have two or three points of health to lose.
    for (const auto& types : causes | std::views::chunk(2)) {
        cast(false);
        for (const auto type : types) hurt(type);
        clear();
    }
    cast(true);
    for (const auto type : causes) hurt(type);
    clear();
    for (const bool resistance : {false, true}) {
        cast(resistance);
        for (std::size_t i = 0; i < kinds.size(); ++i) {
            op(std::format("tp Alice {}.5 {} {}.5", x(i), Rig::floor, z(i) - 1));
            rig.run("wait 1");
            rig.run(std::format("Alice hit {} 0", entity_kind_name(kinds[i])));
            wait(1);
        }
        clear();
    }
    rig.finish();
    if (rig.mismatch()) throw std::runtime_error(rig.mismatch()->what());
    require(kinds.size() > 80, "the creatures of the game");
    for (const auto kind : kinds) {
        const auto [harmed, unharmed] = counted[kind];
        // No effect lasts on a wither.
        require(harmed >= 5 && (unharmed || kind == EntityKind::wither),
                std::format("{}: {} wounds and {} without damage", entity_kind_name(kind), harmed, unharmed));
    }
}

} // namespace circuit::test::soak

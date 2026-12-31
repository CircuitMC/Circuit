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

void every_contact(const std::string& version) {
    using enum EntityKind;
    // As both official servers answer the probe creatures/contact_damage.
    constexpr EntityKind fireproof[]{blaze, ghast, magma_cube, shulker, strider, vex, warden, wither, wither_skeleton, zoglin,
                                     zombified_piglin};
    // A skeleton becomes a stray there, and stands still without a mind.
    constexpr EntityKind warm[]{polar_bear, snow_golem, stray, wither, skeleton};
    constexpr EntityKind tender[]{blaze, magma_cube, strider};
    constexpr EntityKind airborne[]{allay, bat, bee, ghast, happy_ghast, parrot, phantom, vex, wither};
    struct Contact {
        std::string_view block, floor;
        int ticks;
        bool fire, walks{};
    };
    constexpr Contact contacts[]{{"fire", "netherrack", 3, true}, {"soul_fire", "soul_sand", 3, true}, {"campfire", "stone", 3, true},
        {"soul_campfire", "stone", 3, true}, {"lava", "stone", 3, true}, {"lava_cauldron", "stone", 3, true},
        {"", "magma_block", 20, true, true}, {"cactus", "sand", 3, false}, {"powder_snow", "stone", 190, false}};
    const auto kinds = creatures(version);
    for (const auto& contact : contacts) {
        Script script;
        script.version = version;
        script.seed = 17;
        script.every = 40;
        Tally tally;
        Rig rig(script, tally);
        const auto op = [&](std::string command) { rig.run("Alice op " + command); };
        rig.run("Alice join");
        rig.run("wait 2");
        for (const auto* rule : {"doMobSpawning false", "doMobLoot false", "doFireTick false", "mobGriefing false"})
            op(std::string("gamerule ") + rule);
        op("time set midnight");
        op("gamemode creative Alice");
        op(std::format("fill -32 {0} -32 32 {0} 32 {1}", Rig::floor - 1, contact.floor));
        rig.run("Alice fly 1");
        op("tp Alice 8.5 -40 8.5");
        rig.run("wait 1");
        // Only the chunk of a player and its neighbors are simulated.
        for (std::size_t i = 0; i < kinds.size(); ++i) {
            std::string data = contact.walks ? "" : "NoAI:1b";
            if (kinds[i] == slime || kinds[i] == magma_cube) data += data.empty() ? "Size:3" : ",Size:3";
            op(std::format("summon {} {}.5 {} {}.5 {{{}}}", entity_kind_name(kinds[i]), static_cast<int>(i % 11) * 4 - 14, Rig::floor,
                           static_cast<int>(i / 11) * 5 - 14, data));
        }
        rig.run("wait 1");
        if (contact.block == "lava") op("execute at @e[type=!player] run fill ~-1 ~ ~-1 ~1 ~ ~1 glass");
        if (!contact.block.empty()) op(std::format("execute at @e[type=!player] run setblock ~ ~ ~ {}", contact.block));
        std::map<contracts::EntityId, EntityKind> names;
        std::set<EntityKind> hurt, frosted;
        std::map<contracts::EntityId, float> health;
        std::map<EntityKind, float> worst; // the most a single tick took
        for (int turn = 0; turn < contact.ticks; ++turn) {
            for (const auto& e : rig.near(contracts::DimensionId::overworld, {8, Rig::floor, 8}, 64)) {
                names[e.id] = e.kind;
                if (e.frozen_ticks > 0) frosted.insert(e.kind);
                if (!e.has_ground_body()) continue;
                const auto now = e.hostile_mob().health;
                if (const auto old = health.find(e.id); old != health.end())
                    worst[e.kind] = std::max(worst[e.kind], old->second - now);
                health[e.id] = now;
            }
            rig.run("wait 1");
            for (const auto& e : rig.engine().events())
                if (wound(e.kind) && names.contains({e.a})) hurt.insert(names[{e.a}]);
        }
        rig.finish();
        if (rig.mismatch()) throw std::runtime_error(rig.mismatch()->what());
        for (const auto kind : kinds)
            require(std::ranges::contains(names | std::views::values, kind), std::format("{} is there", entity_kind_name(kind)));
        std::string wrong;
        const auto expect = [&](bool right, const std::string& what) { if (!right) wrong += "\n  " + what; };
        for (const auto kind : kinds) {
            const auto name = std::format("{} and {}", entity_kind_name(kind), contact.block.empty() ? contact.floor : contact.block);
            if (contact.walks && std::ranges::contains(airborne, kind)) continue;
            if (contact.block == "powder_snow") {
                expect(frosted.contains(kind) != std::ranges::contains(warm, kind), name + ": frost");
                if (std::ranges::contains(tender, kind)) expect(worst[kind] == 5.f, name + ": five points at once");
                else expect(worst[kind] <= 1.f, name + ": no more than a point");
            } else expect(hurt.contains(kind) != (contact.fire && std::ranges::contains(fireproof, kind)), name + ": a wound");
        }
        require(wrong.empty(), "not as on the official server:" + wrong);
    }
}

void player_contacts(const std::string& version) {
    // As both official servers answer the probe creatures/player_contact.
    struct Contact {
        std::string_view block, floor;
        float hurt; // the health a single wound takes
        bool frost{};
        std::string_view worn{}, effect{};
        bool sneaks{}, moves{};
        int ticks{60};
    };
    constexpr std::string_view walker = "armor.feet with iron_boots[enchantments={frost_walker:2}]";
    const Contact contacts[]{
        {"air", "magma_block", 1},
        {.block = "air", .floor = "magma_block", .hurt = 0, .sneaks = true},
        {.block = "air", .floor = "magma_block", .hurt = 0, .worn = walker},
        {.block = "air", .floor = "magma_block", .hurt = 0, .effect = "fire_resistance"},
        {"campfire", "stone", 1},
        {.block = "campfire", .floor = "stone", .hurt = 1, .sneaks = true},
        {.block = "campfire", .floor = "stone", .hurt = 0, .worn = walker},
        {"campfire[lit=false]", "stone", 0},
        {"soul_campfire", "stone", 2},
        {.block = "powder_snow", .floor = "stone", .hurt = 1, .frost = true, .ticks = 230},
        {.block = "powder_snow", .floor = "stone", .hurt = 0, .worn = "armor.feet with leather_boots", .ticks = 230},
        {.block = "powder_snow", .floor = "stone", .hurt = 0, .worn = "armor.head with leather_helmet", .ticks = 230},
        {.block = "powder_snow", .floor = "stone", .hurt = 1, .frost = true, .worn = "armor.feet with iron_boots", .ticks = 230},
        {"cactus", "sand", 1},
        {.block = "cactus", .floor = "sand", .hurt = 1, .sneaks = true},
        {"sweet_berry_bush[age=3]", "dirt", 0},
        {.block = "sweet_berry_bush[age=3]", .floor = "dirt", .hurt = 1, .moves = true},
        {.block = "sweet_berry_bush[age=3]", .floor = "dirt", .hurt = 1, .sneaks = true, .moves = true},
        {.block = "sweet_berry_bush[age=0]", .floor = "dirt", .hurt = 0, .moves = true},
    };
    struct Lying {
        std::string_view item, block, floor;
        bool stays;
    };
    constexpr Lying items[]{{"stick", "air", "magma_block", true}, {"stick", "campfire", "stone", true},
        {"stick", "fire", "netherrack", false}, {"netherite_ingot", "fire", "netherrack", true},
        {"stick", "cactus", "sand", false}, {"netherite_ingot", "cactus", "sand", false}, {"stick", "lava_cauldron", "stone", false},
        {"stick", "sweet_berry_bush[age=3]", "dirt", true}, {"stick", "powder_snow", "stone", true},
        {"stick", "wither_rose", "dirt", true}};
    Script script;
    script.version = version;
    script.seed = 17;
    script.every = 100;
    Tally tally;
    Rig rig(script, tally);
    const auto op = [&](std::string command) { rig.run("Alice op " + command); };
    rig.run("Alice join");
    rig.run("wait 2");
    for (const auto* line : {"gamerule doMobSpawning false", "gamerule naturalRegeneration false", "time set midnight"}) op(line);
    const auto scene = [&](std::string_view block, std::string_view floor) {
        for (const auto* line : {"kill @e[type=!player]", "clear Alice", "gamemode creative Alice", "tp Alice 14.5 -60 14.5",
                                 "effect clear Alice", "effect give Alice instant_health 1 9", "fill 6 -60 6 10 -58 10 air"}) op(line);
        op(std::format("fill 6 -61 6 10 -61 10 {}", floor));
        rig.run("wait 90"); // the frost of the scene before is gone
        op("effect clear Alice");
        op(std::format("setblock 8 -60 8 {}", block));
    };
    for (const auto& c : contacts) {
        const auto name = std::format("{} on {}{}{}{}{}", c.block, c.floor, c.sneaks ? ", sneaking" : "", c.moves ? ", moving" : "",
                                      c.worn, c.effect);
        scene(c.block, c.floor);
        if (!c.worn.empty()) op(std::format("item replace entity Alice {}", c.worn));
        if (!c.effect.empty()) op(std::format("effect give Alice {} 60", c.effect));
        rig.run(c.sneaks ? "Alice sneak 1" : "Alice sneak 0");
        op("gamemode survival Alice");
        op("tp Alice 8.5 -60 8.5");
        rig.run("wait 1");
        rig.run("Alice move 0 0 0"); // onto the ground
        auto health = 20.f, most = 0.f;
        int frost = 0;
        for (int tick = 0; tick < c.ticks; ++tick) {
            if (c.moves) rig.run(tick % 2 ? "Alice move -0.05 0 0" : "Alice move 0.05 0 0");
            rig.run("wait 1");
            const auto body = rig.avatar(rig.puppets()[0]).value();
            most = std::max(most, health - body.living.health);
            health = body.living.health;
            frost = std::max(frost, body.living.frozen_ticks);
        }
        require(most == c.hurt, std::format("{}: {} points at once", name, most));
        require((frost > 0) == c.frost, name + ": the frost");
    }
    rig.run("Alice sneak 0");
    for (const auto& c : items) {
        scene(c.block, c.floor);
        op(std::format("summon item 8.5 -58.5 8.5 {{Item:{{id:\"minecraft:{}\",count:1}},Motion:[0d,0d,0d]}}", c.item));
        rig.run("wait 60");
        const auto lies = std::ranges::any_of(rig.near(contracts::DimensionId::overworld, {8.5, Rig::floor, 8.5}, 4),
                                              [](const Entity& e) { return e.kind == EntityKind::item; });
        require(lies == c.stays, std::format("{} and {} on {}", c.item, c.block, c.floor));
    }
    rig.finish();
    if (rig.mismatch()) throw std::runtime_error(rig.mismatch()->what());
}

void blasted_things(const std::string& version) {
    // As both official servers answer the probe creatures/blast_and_griefing.
    struct Blast {
        std::string_view source, owner;
        bool by_creature;
    };
    constexpr Blast blasts[]{{"creeper ~ ~ ~ {ignited:1b,Fuse:1s,NoAI:1b}", "", true},
        {"wither_skull ~ ~0.1 ~ {Motion:[0d,-0.5d,0d],Owner:[I;1,2,3,4]}", "wither", true},
        {"wither_skull ~ ~0.1 ~ {Motion:[0d,-0.5d,0d]}", "", false},
        {"fireball ~ ~0.1 ~ {Motion:[0d,-0.5d,0d],ExplosionPower:1b,Owner:[I;1,2,3,4]}", "ghast", true},
        {"fireball ~ ~0.1 ~ {Motion:[0d,-0.5d,0d],ExplosionPower:1b}", "", false}};
    using enum EntityKind;
    constexpr std::pair<EntityKind, std::string_view> things[]{{item, "item 8.5 -60 9.3 {Item:{id:\"minecraft:stick\",count:1}}"},
        {experience_orb, "experience_orb 8.5 -60 9.3 {Value:1}"}, {minecart, "minecart 8.5 -60 9.3"}, {boat, "oak_boat 8.5 -60 9.3"},
        {armor_stand, "armor_stand 8.5 -60 9.3"}, {item_frame, "item_frame 8 -60 9 {Facing:2b}"}};
    for (const auto& blast : blasts) {
        Script script;
        script.version = version;
        script.seed = 17;
        script.every = 100;
        Tally tally;
        Rig rig(script, tally);
        const auto op = [&](std::string command) { rig.run("Alice op " + command); };
        rig.run("Alice join");
        rig.run("wait 2");
        for (const auto* line : {"gamerule doMobSpawning false", "gamerule doEntityDrops false", "gamemode creative Alice",
                                 "time set midnight", "fill 0 -61 0 16 -61 16 obsidian", "setblock 8 -60 10 obsidian",
                                 "tp Alice 14.5 -60 2.5"}) op(line);
        rig.run("wait 1");
        for (const bool griefing : {true, false}) for (const auto& [kind, thing] : things) {
            op("kill @e[type=!player]");
            rig.run("wait 21");
            op("kill @e[type=!player]");
            op(std::format("gamerule mobGriefing {}", griefing));
            if (!blast.owner.empty())
                op(std::format("summon {} 14.5 -50 14.5 {{NoAI:1b,NoGravity:1b,UUID:[I;1,2,3,4]}}", blast.owner));
            op(std::format("summon {}", thing));
            rig.run("wait 1");
            const auto find = [&] {
                const auto near = rig.near(contracts::DimensionId::overworld, {8.5, Rig::floor, 8.5}, 4);
                const auto found = std::ranges::find(near, kind, &Entity::kind);
                return found == near.end() ? std::nullopt : std::optional(found->position);
            };
            const auto before = find();
            const auto name = std::format("{} and {}{}", entity_kind_name(kind), blast.source, griefing ? "" : ", no griefing");
            require(before.has_value(), name + ": is there");
            op(std::format("execute positioned 8.5 -60 8.2 run summon {}", blast.source));
            rig.run("wait 5");
            const bool spared = !griefing && kind != experience_orb && (blast.by_creature || (kind != minecart && kind != boat));
            const auto after = find();
            require(after.has_value() == spared && (!spared || after->z == before->z), name);
        }
        rig.finish();
        if (rig.mismatch()) throw std::runtime_error(rig.mismatch()->what());
    }
}

} // namespace circuit::test::soak

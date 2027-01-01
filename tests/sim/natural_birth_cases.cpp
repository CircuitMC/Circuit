// SPDX-License-Identifier: AGPL-3.0-only
// What undead and spiders are born with, and the help that wounded zombies call.
#include "species_scene.hpp"
#include <circuit/contracts/world_operation.hpp>
#include <circuit/gameplay/creature_attributes.hpp>
#include <functional>

namespace {
using namespace circuit::test;
using namespace circuit::test::species;
using circuit::contracts::AttributeKey;

// Within four standard deviations of a share.
void share(int count, int total, double expected, std::string_view what) {
    const double spread = std::sqrt(total * expected * (1. - expected));
    require(std::abs(count - total * expected) <= 4. * spread + .5,
            std::format("{}: {} of {}, {} expected", what, count, total, total * expected));
}

CommandBody born(EntityKind kind, Vec3 at) {
    if (kind == EntityKind::spider) return circuit::contracts::SpawnSpider{.position = at, .natural = true};
    if (kind == EntityKind::skeleton || kind == EntityKind::wither_skeleton)
        return circuit::contracts::SpawnSkeleton{.species = skeleton_species(kind), .position = at, .natural = true};
    return circuit::contracts::SpawnZombie{.position = at, .natural = true, .drowned = kind == EntityKind::drowned,
                                           .zombified_piglin = kind == EntityKind::zombified_piglin};
}

std::vector<Entity> births(std::string_view game, EntityKind kind, std::uint8_t difficulty, int total) {
    Scene scene(game);
    scene.step({SetDifficulty{difficulty}, SetDayTime{64 * 24000 + 18000}, SetGameRule{"maxEntityCramming", 0}});
    std::vector<Entity> out;
    while (static_cast<int>(out.size()) < total) {
        auto state = scene.step(std::vector<CommandBody>(200, born(kind, feet)));
        auto& bodies = state.level(level).entities;
        out.insert(out.end(), bodies.begin(), bodies.end());
        bodies.clear();
        scene.open(state);
    }
    return out;
}

const circuit::contracts::AttributeModifier* bonus(const Entity& e, AttributeKey key, std::string_view id) {
    if (const auto* entry = e.saved_attributes().find(key))
        for (const auto& m : entry->modifiers) if (m.id == id) return &m;
    return nullptr;
}

// Counted in creatures/births on both official servers: with a full moon on
// day 64 the local difficulty gives .875 on Hard and .25 on Normal.
CIRCUIT_TEST("the local difficulty decides the gear, the keen eyes and the leaders of undead births") {
    for (const auto game : games) for (const int difficulty : {1, 3}) {
        const double special = difficulty == 3 ? .875 : 0.;
        for (const auto kind : {EntityKind::zombie, EntityKind::drowned, EntityKind::skeleton, EntityKind::wither_skeleton}) {
            const int total = difficulty == 3 ? 3000 : 400;
            const auto all = births(game, kind, static_cast<std::uint8_t>(difficulty), total);
            int armored{}, full{}, picks{}, doors{}, keen{}, leaders{};
            for (const auto& e : all) {
                const auto& u = e.undead();
                const auto& gear = u.loadout.get().equipment;
                const auto pieces = std::ranges::count_if(std::span(gear).subspan(2, 4), [](const auto& s) { return !s.empty(); });
                armored += pieces > 0;
                full += pieces == 4;
                picks += u.can_pick_up_loot;
                if (!e.zombie_family()) continue;
                doors += e.zombie().can_break_doors;
                if (const auto* m = bonus(e, AttributeKey::follow_range, "minecraft:zombie_random_spawn_bonus")) {
                    ++keen;
                    require(m->amount > 1. && m->amount <= 1.5 * special, "keen eyes");
                }
                const auto* calls = bonus(e, AttributeKey::spawn_reinforcements, "minecraft:leader_zombie_bonus");
                const auto* health = bonus(e, AttributeKey::max_health, "minecraft:leader_zombie_bonus");
                require(!calls == !health, "a leader has both");
                if (!calls) continue;
                ++leaders;
                require(calls->amount >= .5 && calls->amount <= .75 && health->amount >= 1. && health->amount <= 4. &&
                        u.health == 20.f && e.maximum_health() >= 40.f && e.maximum_health() <= 100.f && e.zombie().can_break_doors,
                        "a leader can have up to five times the health but starts with the usual one");
            }
            const int n = static_cast<int>(all.size());
            const bool dressed = kind == EntityKind::zombie || kind == EntityKind::skeleton;
            share(armored, n, dressed ? .15 * special : 0., "armored");
            if (dressed && special > 0.) share(full, armored, .729, "complete sets");
            share(picks, n, .55 * special, "pick up gear");
            if (kind == EntityKind::skeleton || kind == EntityKind::wither_skeleton) continue;
            share(leaders, n, .05 * special, "leaders");
            share(doors, n, 1. - (1. - .1 * special) * (1. - .05 * special), "break doors");
            share(keen, n, special > 0. ? 1. - 1. / (1.5 * special) : 0., "keen eyes");
        }
    }
}

CIRCUIT_TEST("some spiders of Hard difficulty are born with an endless effect") {
    for (const auto game : games) for (const int difficulty : {2, 3}) {
        const int total = difficulty == 3 ? 4000 : 400;
        std::array<int, 32> found{};
        int blessed{};
        for (const auto& e : births(game, EntityKind::spider, static_cast<std::uint8_t>(difficulty), total))
            for (const auto& effect : e.animal_effects()) {
                require(effect.levels.size() == 1 && effect.levels[0].amplifier == 0 &&
                        effect.levels[0].duration == circuit::gameplay::effects::infinite, "level I without an end");
                ++found[effect.id];
                ++blessed;
            }
        share(blessed, total, difficulty == 3 ? .0875 : 0., "blessed");
        if (!blessed) continue;
        share(found[0], blessed, .4, "speed");
        for (const int id : {4, 9, 13}) share(found[static_cast<std::size_t>(id)], blessed, .2, "strength, regeneration, invisibility");
    }
}

struct Call {
    EntityKind kind{EntityKind::zombie};
    std::uint8_t difficulty{3};
    bool spawning{true}, attacked{true}, dark{true}, killed{};
    float health{1000.f};
};

// How many of 40 wounds brought another creature of the kind.
int calls(std::string_view game, const Call& c) {
    rt::EngineOptions flat;
    flat.overworld_floor_y = 63;
    Scene scene(game, 2, flat);
    scene.with_player();
    auto state = scene.step({SetDifficulty{c.difficulty}, SetDayTime{c.dark ? 18000 : 6000}, born(c.kind, {58.5, 64, 8.5})});
    auto& caller = state.level(level).entities.back();
    const auto id = caller.id;
    caller.undead().persistent = caller.undead().no_ai = true;
    caller.undead().can_pick_up_loot = false;
    require(circuit::gameplay::import_attributes(caller, {{AttributeKey::spawn_reinforcements, 1., {}}, {AttributeKey::max_health, 1000., {}},
                                                          {AttributeKey::knockback_resistance, 1., {}}}, scene.bundle.protocol), "always calls");
    caller.undead().health = c.health;
    caller.undead().activity.target = c.killed ? visitor : decltype(visitor){};
    const auto base = state;
    int came{};
    for (int i = 0; i < 40; ++i) {
        auto next = base;
        auto& body = *std::ranges::find(next.level(level).entities, id, &Entity::id);
        body.own_random = circuit::gameplay::LevelRandom(900 + i).state();
        scene.open(next);
        StoredPlacement action{{1, 64, 1}, {1, 64, 1}, 0, false, {}, {}};
        action.return_only = true;
        circuit::contracts::DamageAction what{{id, body.uuid.high, body.uuid.low, level}, 1.f, c.attacked ? "minecraft:player_attack" : "minecraft:generic"};
        if (c.attacked) what.direct = what.cause = circuit::contracts::BoundActor{{}, visitor.hi, visitor.lo, level};
        if (c.killed) action.actors.push_back({id, body.uuid.high, body.uuid.low, level});
        else action.operation = std::move(what);
        const auto after = scene.step({SetGameRule{"doMobSpawning", c.spawning}, std::move(action)});
        for (const auto& e : after.level(level).entities) {
            const auto* cost = bonus(e, AttributeKey::spawn_reinforcements, "minecraft:reinforcement_callee_charge");
            if (!cost) continue;
            ++came;
            const auto far = [](double offset) { return offset == 0. || (std::abs(offset) >= 7. && std::abs(offset) <= 40.); };
            const double away = std::hypot(e.position.x - feet.x, e.position.z - feet.z);
            require(e.kind == body.kind && cost->amount == -.05f && far(e.position.x - 58.) && far(e.position.z - 8.) && e.position.y == 64. && away >= 7. &&
                    !e.undead().persistent, "another of its kind, 7 to 40 blocks away along each axis or level with it");
            // Its sight range is 35 blocks with a part of chance. Beyond it, it forgets the player in its first turn.
            require(away > 30. || e.undead().activity.target == visitor, std::format("it goes for the player {} blocks away", away));
            const auto* paid = bonus(*std::ranges::find(after.level(level).entities, id, &Entity::id),
                                     AttributeKey::spawn_reinforcements, "minecraft:reinforcement_caller_charge");
            require(paid && paid->amount == -.05f, "the caller pays");
        }
    }
    return came;
}

// creatures/reinforcements and creatures/reinforcement_places.
CIRCUIT_TEST("a wounded zombie calls help on Hard where its kind could be born") {
    for (const auto game : games) {
        const int zombies = calls(game, {}), piglins = calls(game, {.kind = EntityKind::zombified_piglin, .dark = false});
        require(zombies >= 30 && piglins >= 36, std::format("nearly every wound: {} and {} of 40", zombies, piglins));
        const int none[]{calls(game, {.difficulty = 2}), calls(game, {.spawning = false}), calls(game, {.attacked = false}),
                         calls(game, {.dark = false}), calls(game, {.kind = EntityKind::drowned})};
        require(std::ranges::all_of(none, [](int n) { return !n; }),
                std::format("Normal {}, no natural spawning {}, no attacker {}, daylight {}, drowned {}", none[0], none[1], none[2], none[3], none[4]));
        const int dying = calls(game, {.health = 1.f}), killed = calls(game, {.killed = true});
        require(dying >= 30 && killed >= 30, std::format("the last wound and /kill call as well: {} and {} of 40", dying, killed));
    }
}

// An undead creature nobody watches leaves with one chance in 800 a turn once
// it was idle for 600. Under water it turns after 900. Both official releases
// were recorded with the first of the two (tests/fixtures/commands/life-*).
CIRCUIT_TEST("an unwatched husk in a puddle leaves or turns, whichever comes first") {
    for (const auto game : games) {
        rt::EngineOptions flat;
        flat.overworld_floor_y = 63;
        Scene scene(game, 7, flat);
        auto state = scene.step();
        std::vector<CommandBody> water;
        for (int i = 0; i < 60; ++i) {
            const BlockPos at{-24 + i % 10 * 4, 64, -10 + i / 10 * 4};
            auto& e = put(state, EntityKind::husk, {at.x + .5, 64., at.z + .5}, 1000 + i * 7919);
            e.undead().persistent = e.undead().no_gravity = false;
            e.undead().activity.idle_ticks = 90;
            water.push_back(place(at, blocks::water_source()));
            water.push_back(place({at.x, 65, at.z}, blocks::water_source()));
        }
        scene.open(state);
        scene.step(std::move(water));
        scene.with_player();
        const auto count = [&](EntityKind kind) {
            const auto now = scene.strict->dump();
            return std::ranges::count(now.level(level).entities, kind, &Entity::kind);
        };
        for (int i = 0; i < 500; ++i) scene.step();
        require(count(EntityKind::husk) == 60, "none leaves before 600 idle turns");
        for (int i = 0; i < 420; ++i) scene.step();
        const auto turned = count(EntityKind::zombie);
        // 392 turns at risk leave 37 of 60 on average, 3.8 to either side.
        require(!count(EntityKind::husk) && turned > 24 && turned < 50, std::format("{} of 60 turned", turned));
    }
}
} // namespace

// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/gameplay/glide.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/contracts/animal_health.hpp>
#include <circuit/contracts/cauldron_contact.hpp>
#include <circuit/contracts/splash_extinguish.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <iterator>
#include <tuple>
#include <cmath>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto level = DimensionId::overworld;

struct Range {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    rt::EngineOptions options;
    Admissions admit;

    explicit Range(std::string_view game) : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{11, 79};
        seed.next_entity_id = 1;
        open(seed);
        step({ticket(2, {}, 1)});
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
        require(strict->dump() == oracle->dump(), "identical restored state");
    }
    WorldDump step(std::vector<CommandBody> commands = {}, DimensionId host = level) {
        const auto list = admit(std::move(commands), [host](std::size_t) { return host; });
        strict->advance(list);
        oracle->advance(list);
        auto now = strict->dump();
        const auto other = oracle->dump();
        require(now == other && digest(now) == digest(other) && strict->trace() == oracle->trace() &&
                strict->events() == oracle->events() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence(), "identical shot, trace, movement and dirty columns");
        return now;
    }
    static Entity& add(WorldDump& state, Vec3 origin, Vec3 velocity) {
        auto& arrow = state.level(level).entities.emplace_back(EntityKind::arrow);
        arrow.assign_spawn_id({state.next_entity_id++});
        arrow.uuid = {7, arrow.id.value};
        arrow.position = origin;
        arrow.velocity = velocity;
        arrow.arrow().shot = PlayerArrow{{17, 20}, false, true};
        return arrow;
    }
};

CIRCUIT_TEST("bow release refuses an exhausted entity sequence before spending the last arrow or breaking the bow") {
    constexpr PlayerKey archer{18, 24};
    const ItemStack bow{items::bow, 1, 383}, arrow{items::arrow, 1};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({PlayerPresence{archer, {1.5, 64, 1.5}}, PlayerMode{archer, 0},
                                 SetPlayerSlot{archer, hotbar_first, bow}, SetPlayerSlot{archer, offhand_slot, arrow}});
        const PlayerBow release{archer, hotbar_first, 20, 0, 0, 4198};
        const auto fired = range.step({release});
        require(fired.players.at(0).slots[hotbar_first].empty() && fired.players.at(0).slots[offhand_slot].empty() &&
                of_kind(range.strict->events(), TraceKind::arrow_shot_sound).size() == 1 &&
                of_kind(range.strict->events(), TraceKind::player_bow_broken).size() == 1,
                "the same release with an available id spends both stacks");
        state.next_entity_id = UINT64_MAX;
        range.open(state);
        state = range.step({release});
        const auto& slots = state.players.at(0).slots;
        const auto& events = range.strict->events();
        require(state.next_entity_id == UINT64_MAX && state.level(level).entities.empty() &&
                slots[hotbar_first] == bow && slots[offhand_slot] == arrow &&
                of_kind(events, TraceKind::command_rejected).size() == 1 &&
                of_kind(events, TraceKind::arrow_shot_sound).empty() && of_kind(events, TraceKind::player_bow_broken).empty(),
                "no identity, wear, ammunition cost or release feedback");
    }
}

CIRCUIT_TEST("a covered player arrow keeps piercing and releases with the measured version velocity") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const bool flying : {false, true}) {
        Range range(game);
        auto state = range.step({place({2, 64, 1}, blocks::stone())});
        constexpr Vec3 at{2.5, 64.5, 1.5};
        constexpr Vec3 velocity{1, .25, -.5};
        auto& e = Range::add(state, at, velocity);
        e.seeded = true;
        e.own_random = 72319;
        auto& shot = *e.arrow().shot;
        shot.weapon = {items::crossbow, 1, 52};
        shot.has_origin = true;
        shot.left_owner = shot.launched = flying;
        shot.pierce = 2;
        range.open(state);
        state = range.step();
        const auto& held = state.level(level).entities.at(0);
        const auto& a = held.arrow();
        const Vec3 speed = range.bundle.protocol == 769 ? velocity : Vec3{};
        require(held.position == at && held.velocity == speed && a.in_ground && a.life == 1 &&
                a.shot->last_impact == blocks::air() && a.shot->pierce == 2 && a.shot->critical &&
                a.shot->launched == flying && a.shot->left_owner == flying && a.shot->shake == (flying ? 6 : 0),
                "coverage differs from a direct hit before and after launch");
        auto rng = LevelRandom::from_state(held.own_random);
        const Vec3 released{speed.x * (rng.next_float() * .2f), speed.y * (rng.next_float() * .2f),
                            speed.z * (rng.next_float() * .2f)};
        range.open(state);
        state = range.step({place({2, 64, 1}, blocks::air())});
        const auto& loose = state.level(level).entities.at(0);
        require(!loose.arrow().in_ground && !loose.arrow().life && loose.position == at && loose.velocity == released &&
                loose.own_random == rng.state() && loose.arrow().shot->launched == flying && loose.arrow().shot->pierce == 2,
                "three independent scales and no travel on the release tick");
        range.open(state);
        state = range.step();
        const auto& next = state.level(level).entities.at(0);
        require(next.arrow().shot->launched && next.arrow().shot->left_owner &&
                next.position == Vec3{at.x + released.x, at.y + released.y, at.z + released.z},
                "first flight after release records departure");
    }
}

CIRCUIT_TEST("a crossbow remembers the first wall through replacement and records the next impact") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({place({3, 64, 1}, blocks::stone()), place({2, 63, 1}, blocks::glass())});
        auto& shot = *Range::add(state, {1.5, 64.5, 1.5}, {2, 0, 0}).arrow().shot;
        shot.weapon = {items::crossbow, 1, 7};
        shot.has_origin = true;
        shot.pierce = 2;
        range.open(state);
        state = range.step();
        const auto arrow = [&] { return state.level(level).entities.at(0).arrow(); };
        require(arrow().in_ground && !arrow().life && !arrow().shot->pierce && !arrow().shot->critical &&
                arrow().shot->last_impact == blocks::stone() &&
                of_kind(range.strict->events(), TraceKind::crossbow_hit_sound).size() == 1,
                "first block hit uses crossbow sound and records stone");
        range.open(state);
        state = range.step({place({3, 64, 1}, blocks::glass())});
        require(arrow().in_ground && arrow().life == 1 && arrow().shot->last_impact == blocks::stone(),
                "another solid block holds the shot without replacing its history");
        state = range.step({place({3, 64, 1}, blocks::air())});
        require(!arrow().in_ground && !arrow().life && arrow().shot->last_impact == blocks::stone(),
                "air releases the shot without erasing the last impact");
        range.open(state);
        for (int i = 0; i < 10 && !arrow().in_ground; ++i) state = range.step();
        require(arrow().in_ground && arrow().shot->last_impact == blocks::glass() && arrow().shot->shake == 7 &&
                of_kind(range.strict->events(), TraceKind::arrow_hit_sound).size() == 1,
                "later hit replaces the state and uses ordinary arrow sound");
    }
}

CIRCUIT_TEST("a player arrow takes the measured heading through impact and recovers with seven turns of shake") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({place({3, 64, 1}, blocks::stone())});
        Range::add(state, {1.5, 64.5, 1.5}, {1, 0.1, 0.15});
        range.open(state);
        state = range.step();
        const auto heading = *state.level(level).entities.at(0).arrow().shot;
        require(std::abs(heading.yaw - 16.293844f) < 0.00003f && std::abs(heading.pitch - 1.1295556f) < 0.00003f &&
                heading.left_owner && heading.critical && !heading.shake, "first flying turn");
        range.open(state);
        state = range.step();
        const auto hit = state.level(level).entities.at(0).arrow();
        require(hit.in_ground && hit.shot->shake == 7 && !hit.life && !hit.shot->critical &&
                std::abs(hit.shot->yaw - 29.328918f) < 0.00003f && std::abs(hit.shot->pitch - 1.4640558f) < 0.00003f,
                "the final heading precedes clipping");
        range.open(state);
        for (int tick = 1; tick <= 8; ++tick) {
            state = range.step();
            const auto& at = state.level(level).entities.at(0).arrow();
            require(at.life == tick && at.in_ground && at.shot->shake == std::max(0, 7 - tick) &&
                    at.shot->yaw == hit.shot->yaw && at.shot->pitch == hit.shot->pitch, "embedded recovery clock");
        }
    }
}

CIRCUIT_TEST("a legacy projectile stays unowned while the bow heading crosses the yaw boundary") {
    Range range("java-1.21.8");
    auto state = range.step();
    Range::add(state, {1.5, 64.5, 1.5}, {-0.01, 0, -1}).arrow().shot->yaw = 179;
    Range::add(state, {3.5, 64.5, 1.5}, {-0.01, 0, -1}).arrow().shot.reset();
    range.open(state);
    state = range.step();
    const auto& shots = state.level(level).entities;
    const auto& owned = shots.at(0).arrow().shot;
    require(owned && std::abs(owned->yaw) > 178 && !shots.at(1).arrow().shot, "turn along the shorter arc");
    require(shots.at(0).velocity == shots.at(1).velocity, "unchanged flight physics");
}
Entity& walking_target(WorldDump& state, EntityKind kind, Vec3 feet, bool young = false) {
    auto& e = state.level(level).entities.emplace_back(kind);
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {9, e.id.value};
    e.position = feet;
    auto& p = e.animal();
    p.no_gravity = p.timers.no_ai = false;
    if (kind == EntityKind::chicken) p.timers.egg_lay_time = 6400;
    if (young) {
        p.timers.age = -800;
        p.activity.origin = animal::BreedOrigin::born;
    } else {
        p.activity.origin = kind == EntityKind::cow ? animal::BreedOrigin::mobile : animal::BreedOrigin::walking_flock;
    }
    return e;
}

void plain_arrow(WorldDump& state, Vec3 start, double speed) {
    Range::add(state, start, {speed, 0, 0}).arrow().shot->critical = false;
}

CIRCUIT_TEST("a bow shot hits one active adult or calf and preserves the victim turn across restore") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::chicken, EntityKind::pig}) {
            for (bool young : {false, true}) {
                Range range(game);
                auto state = range.step({place({2, 63, 1}, blocks::stone())});
                walking_target(state, kind, {2.5, 64, 1.5}, young);
                plain_arrow(state, {1.45, 64.25, 1.5}, 1.25);
                range.open(state);
                state = range.step();
                const auto& animals = state.level(level).entities;
                require(animals.size() == 1 && animals.front().kind == kind, "a single spent arrow");
                const auto& target = animals.front();
                require(target.animal().injury == AnimalInjury{3, 10, 0, false, 3} && target.tick_count == 1 &&
                        target.last_tick == state.time && target.velocity.x == 0.4f, "independent push and injury");
                const auto events = range.strict->events();
                const auto hit = std::ranges::find(events, TraceKind::animal_arrow_hurt, &TraceRecord::kind);
                const auto hp = AnimalInjury::maximum(kind);
                require(hit != events.begin() && hit != events.end() && hit->a == 1 && hit->b == hp - 3 &&
                        hit->c == hp && hit->pos == BlockPos{2, 64, 1}, "health at the actual target");
                require(hit - events.begin() >= 2, "both location and owner");
                const auto location = *std::prev(hit, 2);
                const auto flags = static_cast<unsigned>(*animal_species(kind)) | (young ? 512U : 0U);
                require(location.kind == TraceKind::animal_arrow_sound && location.a == hit->a &&
                        location.b == ((20ULL << 32) | 12U) && location.c == ((512ULL << 32) | flags),
                        "exact position and age before later movement");
                const auto source = *std::prev(hit);
                require(source.kind == TraceKind::player_arrow_source && source.a == 17 && source.b == 20 &&
                        source.c == 2, "adjacent shooter and direct projectile");
                range.open(state);
                state = range.step();
                require(state.level(level).entities.at(0).animal().injury == AnimalInjury{3, 9, 0, false, 3},
                        "one recovery turn");
            }
        }
    }
}

CIRCUIT_TEST("the nearest animal wins in front of another body but a nearer wall stops the shot") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool wall : {false, true}) {
        Range range(game);
        auto state = range.step({place({2, 64, 1}, wall ? blocks::stone() : blocks::air())});
        walking_target(state, EntityKind::cow, {5.5, 64, 1.5});
        walking_target(state, EntityKind::cow, {3.5, 64, 1.5});
        plain_arrow(state, {1.5, 64.5, 1.5}, 4.25);
        range.open(state);
        state = range.step();
        const auto& all = state.level(level).entities;
        require(!all.at(0).animal().injury.active(), "farther target keeps full health even with a lower ID");
        if (wall)
            require(!all.at(1).animal().injury.active() && all.at(2).arrow().in_ground, "no shot through the wall");
        else
            require(all.size() == 2 && all.at(1).animal().injury.damage == 9, "nearest face only");
    }
}

CIRCUIT_TEST("crossbow penetration visits the nearest faces in flight order and stops after the extra target") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step();
        walking_target(state, EntityKind::cow, {5.5, 64, 1.5});
        walking_target(state, EntityKind::cow, {3.5, 64, 1.5});
        walking_target(state, EntityKind::cow, {4.5, 64, 1.5});
        plain_arrow(state, {1.5, 64.5, 1.5}, 4.25);
        auto& shot = *state.level(level).entities.back().arrow().shot;
        shot.weapon = {items::crossbow, 1, 9};
        shot.pierce = 1;
        range.open(state);
        state = range.step();
        const auto& all = state.level(level).entities;
        require(all.size() == 3 && !all.at(0).animal().injury.active() && all.at(1).animal().injury.damage == 9 &&
                all.at(2).animal().injury.damage == 9, "two hits on the same segment and no third hit");
        std::vector<std::uint64_t> order;
        unsigned sources = 0, impacts = 0;
        for (const auto& event : range.strict->events()) {
            if (event.kind == TraceKind::piercing_arrow_source && event.c == 4) ++sources;
            if (event.kind == TraceKind::animal_arrow_hurt) order.push_back(event.a);
            if (event.kind == TraceKind::crossbow_hit_sound && event.a == 4) ++impacts;
        }
        require(order == std::vector<std::uint64_t>{2, 3} && sources == 2 && impacts == 2, "source and sound per hit");
    }
}

CIRCUIT_TEST("crossbow penetration persists between flight ticks and clears on a wall in the same segment") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({place({7, 64, 1}, blocks::stone())});
        walking_target(state, EntityKind::cow, {3.5, 64, 1.5});
        walking_target(state, EntityKind::cow, {5.5, 64, 1.5});
        walking_target(state, EntityKind::cow, {8.5, 64, 1.5});
        plain_arrow(state, {1.5, 64.5, 1.5}, 3.);
        auto& shot = *state.level(level).entities.back().arrow().shot;
        shot.weapon = {items::crossbow, 1, 15};
        shot.pierce = 3;
        range.open(state);
        state = range.step();
        const auto& first = *state.level(level).entities.at(3).arrow().shot;
        require(first.pierce == 3 && first.pierced == std::vector<EntityId>{{1}}, "one persistent victim");
        range.open(state);
        state = range.step();
        const auto& all = state.level(level).entities;
        const auto& arrow = all.at(3).arrow();
        require(all.at(1).animal().injury.active() && !all.at(2).animal().injury.active() &&
                arrow.in_ground && arrow.shot && arrow.shot->shake == 7 && !arrow.shot->pierce &&
                arrow.shot->pierced.empty() && arrow.shot->weapon.damage == 15, "block clears piercing but keeps the weapon");
        range.open(state);
    }
}
CIRCUIT_TEST("equal arrow impacts rebound at the release-specific near face without a second hit") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (double offset : {0.0, 0.7}) {
        Range range(game);
        auto state = range.step();
        walking_target(state, EntityKind::cow, {3, 64, 1.5 + offset});
        for (int i = 0; i < 2; ++i) plain_arrow(state, {1.5, 64.75, 1.5}, 2);
        range.open(state);
        state = range.step();
        const auto& all = state.level(level).entities;
        const bool earlier = range.bundle.protocol == 769;
        if (offset && !earlier) {
            require(all.size() == 3 && !all.at(0).animal().injury.active(), "outside both new shots");
            continue;
        }
        require(all.size() == 2 && all.at(0).animal().injury == AnimalInjury{4, 10, 0, false, 4},
                "reject the second equal impact");
        const auto& shot = all.at(1);
        require(shot.position.x == (earlier ? 2.25 : 2.550000011920929) &&
                std::abs(shot.velocity.x + 0.19800000190734865) < 1e-12 && shot.velocity.y == -0.05 &&
                shot.arrow().shot->yaw > 187 && shot.arrow().shot->yaw < 209 && shot.seeded,
                "contact plane, reversal and the same turn of air drag");
        require(of_kind(range.strict->events(), TraceKind::animal_arrow_hurt).size() == 1,
                "no duplicate damage indication");
    }
}

CIRCUIT_TEST("a stronger arrow adds only the difference and keeps the previous recovery deadline") {
    Range range("java-1.21.8");
    auto state = range.step({place({2, 63, 1}, blocks::stone())});
    auto& target = walking_target(state, EntityKind::cow, {2.5, 64, 1.5});
    target.animal().injury = {2, 10, 0, false, 2};
    plain_arrow(state, {1.45, 64.25, 1.5}, 3);
    range.open(state);
    state = range.step();
    const auto& survivor = state.level(level).entities.at(0);
    const auto sound = of_kind(range.strict->events(), TraceKind::animal_arrow_sound);
    require(sound.size() == 1 && (sound[0].c & 1024), "the stronger shot does not restart the hurt sound");
    require(survivor.animal().injury == AnimalInjury{6, 9, 0, false, 6} && !survivor.velocity.x,
            "the new shot can add four points without a second launch");
}

CIRCUIT_TEST("a fatal shot rolls drops once at impact and leaves a recovering body for twenty turns") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool loot : {false, true}) {
        Range range(game);
        auto state = range.step({SetGameRule{"doMobLoot", loot ? 1 : 0}, place({2, 63, 1}, blocks::stone())});
        walking_target(state, EntityKind::chicken, {2.5, 64, 1.5});
        plain_arrow(state, {1.45, 64.25, 1.5}, 2);
        range.open(state);
        state = range.step();
        const auto& entities = state.level(level).entities;
        require(entities.at(0).animal().injury == AnimalInjury{4, 10, 0, false, 4}, "fatal state at impact");
        require((entities.size() > 1) == loot, "drops are immediate and honor the game rule");
        const auto next_id = state.next_entity_id;
        range.open(state);
        for (int i = 1; i <= 19; ++i) {
            state = range.step();
            const auto& life = state.level(level).entities.at(0).animal().injury;
            require(life.death_time == i && life.hurt_time == std::max(0, 10 - i) &&
                    state.next_entity_id == next_id, "no repeat of the loot roll");
        }
        range.open(state);
        state = range.step();
        const auto gone = of_kind(range.strict->trace(), TraceKind::entity_removed);
        require(gone.size() == 1 && gone[0].a == 1 && gone[0].b == static_cast<unsigned>(RemovalReason::hurt) &&
                gone[0].c == static_cast<unsigned>(EntityKind::chicken), "one removal after recovery");
    }
}

WorldDump burning_shot(Range& range, EntityKind kind, double speed, bool wet = false) {
    std::vector<CommandBody> floor;
    for (int x = 1; x <= 12; ++x) {
        floor.emplace_back(place({x, 63, 1}, blocks::stone()));
        if (wet) for (int z : {0, 2}) floor.emplace_back(place({x, 64, z}, blocks::stone()));
    }
    auto state = range.step(std::move(floor));
    walking_target(state, kind, {2.5, 64, 1.5});
    plain_arrow(state, {1.45, 64.25, 1.5}, speed);
    state.level(level).entities.back().arrow().fire = 100;
    range.open(state);
    return range.step();
}

CIRCUIT_TEST("precipitation extinguishes creatures, item drops and arrows with release-specific fire counters") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int i = 0; i < 4; ++i) {
        Range range(game);
        std::vector<CommandBody> commands{SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doWeatherCycle", 0},
                                          SetGameRule{"doMobSpawning", 0}};
        for (int x = 1; x <= 10; ++x) {
            commands.push_back(place({x, 63, 3}, blocks::stone()));
            if (i == 3) commands.push_back(place({x, 67, 3}, blocks::stone()));
        }
        commands.push_back(SpawnItem{{3.5, 64, 3.5}, {}, ItemStack{1, 1}, 32767, 0, true, true});
        auto state = range.step(std::move(commands));
        auto& world = state.level(level);
        const auto biome = i == 1 ? "minecraft:desert" : i == 2 ? "minecraft:snowy_plains" : "minecraft:plains";
        for (auto& chunk : world.chunks) chunk.biomes = ColumnBiomes::create(level, {biome}, {}).value();
        state.weather.raining = true;
        state.weather.rain_level = 1;
        state.weather.rain_time = state.weather.thunder_time = 500;
        // Health was explicit in the probe. A fresh 769 command item otherwise starts at zero.
        world.entities.at(0).item().health = 99;
        world.entities.at(0).item().fire = 100;
        walking_target(state, EntityKind::cow, {7.5, 64., 3.5}).animal().timers.arrow_fire = 100;
        plain_arrow(state, {2.5, 64.2, 3.5}, .05);
        world.entities.back().arrow().fire = 100;
        range.open(state);
        const auto after = range.step();
        const auto& actors = after.overworld().entities;
        require(actors.size() == 3, "rain preserves all three observed actors");
        const int fire = i ? 99 : range.bundle.protocol == 769 ? -1 : 0;
        require(actors[0].item().fire == fire, "item fire after rain");
        require(actors[1].animal().timers.arrow_fire == (i ? 99 : 0), "cow fire after rain");
        require(actors[2].arrow().fire == fire, "arrow fire after rain");
    }
}

CIRCUIT_TEST("a flaming shot and the four subsequent pulses cross cold boundaries without duplicated damage") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = burning_shot(range, EntityKind::cow, 1.25);
        for (int t = 1; t <= 102; ++t) {
            if (t > 1) state = range.step();
            const auto& calf = state.level(level).entities.at(0).animal();
            const auto events = of_kind(range.strict->events(), TraceKind::animal_arrow_burn);
            const bool pulse = t >= 22 && t <= 82 && (t - 2) % 20 == 0;
            const int damage = 3 + std::max(0, std::min(4, (t - 2) / 20));
            require(calf.timers.arrow_fire == std::max(0, 101 - t) && calf.injury.damage == damage &&
                    events.size() == unsigned(pulse), "burn duration and opening damage window");
            if (pulse) {
                const auto origin = of_kind(range.strict->events(), TraceKind::animal_arrow_sound);
                require(origin.size() == 1 && origin[0].a == events[0].a && !(origin[0].c & 1024),
                        "burn has an independent position and no protected direct hit");
                require(calf.injury.hurt_time == 9 && calf.injury.arrow_damage == 1 &&
                        events[0].a == 1 && events[0].b == 10U - damage && events[0].c == 11U - damage &&
                        of_kind(range.strict->events(), TraceKind::player_arrow_source).empty(), "standalone burn");
            }
            if (t == 1 || t == 21 || t == 42 || t == 100) range.open(state);
        }
    }
}

CIRCUIT_TEST("water touching the victim extinguishes a flaming shot before the next pulse") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = burning_shot(range, EntityKind::pig, 1.25, true);
        state = range.step();
        require(state.level(level).entities.front().animal().timers.arrow_fire == 99, "before water");
        state = range.step({place({2, 64, 1}, blocks::water_source()), place({3, 64, 1}, blocks::water_source())});
        require(!state.level(level).entities.front().animal().timers.arrow_fire, "water contact");
        range.open(state);
        for (int i = 4; i <= 23; ++i) state = range.step();
        require(state.level(level).entities.front().animal().injury.damage == 3, "no residual pulse");
    }
}

CIRCUIT_TEST("a fatal flaming hit or delayed burn cooks meat once and keeps the death phase") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig, EntityKind::chicken}) {
            Range range(game);
            const auto food = kind == EntityKind::cow ? items::cooked_beef :
                kind == EntityKind::pig ? items::cooked_porkchop :
                kind == EntityKind::sheep ? items::cooked_mutton : items::cooked_chicken;
            const bool delayed = kind == EntityKind::chicken;
            auto state = burning_shot(range, kind, delayed ? 1.25 : 5.0);
            if (delayed) {
                for (int i = 2; i <= 21; ++i) state = range.step();
                range.open(state);
                state = range.step();
            }
            const auto& all = state.level(level).entities;
            const auto& wound = all.at(0).animal().injury;
            require(wound.dead(kind) && wound.death_time == unsigned(delayed) && wound.hurt_time == 10 - delayed,
                    "immediate and delayed deaths have separate phases");
            require(std::ranges::count_if(all, [&](const auto& e) {
                return e.kind == EntityKind::item && e.item().stack.item == food;
            }) == 1, "one cooked stack");
            const auto next_id = state.next_entity_id;
            range.open(state);
            for (int i = delayed; i < 20; ++i) state = range.step();
            require(state.next_entity_id == next_id && of_kind(range.strict->trace(), TraceKind::entity_removed).size() == 1,
                    "recovery cannot repeat the drop");
        }
    }
}

CIRCUIT_TEST("Punch adds a horizontal and vertical impulse to the ordinary animal hit") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int strength : {0, 1, 2}) {
        Range range(game);
        auto state = range.step({place({2, 63, 1}, blocks::stone())});
        walking_target(state, EntityKind::cow, {2.5, 64, 1.5});
        plain_arrow(state, {1.45, 64.25, 1.5}, 2);
        state.level(level).entities.back().arrow().shot->punch = static_cast<std::uint8_t>(strength);
        range.open(state);
        state = range.step();
        const auto v = state.level(level).entities.at(0).velocity;
        require(v.x == 0.4f + 0.6 * strength && v.y == -0.08 * 0.98f + (strength ? 0.1 : 0.0) &&
                !v.z, "first grounded target update precedes impact");
    }
}

WorldDump fixed_shot(Range& range, EntityKind kind, bool ai, bool young, bool fire, unsigned punch, double speed=1.25,
                     ItemStack ammo = {}) {
    auto state = range.strict->dump();
    auto& body = walking_target(state, kind, {2.55, 64, 1.5}, young);
    auto& p = body.animal();
    p.activity = {};
    if (ai) p.activity.origin = animal::BreedOrigin::controlled;
    p.timers.no_ai = !ai;
    p.no_gravity = true;
    plain_arrow(state, {1.5, 64.25, 1.5}, speed);
    auto& shot = state.level(level).entities.back().arrow();
    shot.shot->projectile = std::move(ammo);
    shot.fire = fire ? 100 : 0;
    shot.shot->punch = static_cast<std::uint8_t>(punch);
    range.open(state);
    return range.step();
}

CIRCUIT_TEST("a fixed arrow victim retains its existing species, AI mode and measured motion across restart") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig, EntityKind::chicken}) {
            for (int mode = 0; mode < 3; ++mode) {
                const bool ai = mode == 1;
                const bool young = mode == 2;
                Range range(game);
                auto state = fixed_shot(range, kind, ai, young, false, 0);
                double x = 2.55;
                double v = 0.4f;
                for (int tick = 1; tick <= 60; ++tick) {
                    if (tick > 1) {
                        if (ai) {
                            if (v < 0.003) v = 0;
                            x += v;
                            v *= 0.91f;
                        } else if (range.bundle.protocol == 769) v *= 0.98;
                        state = range.step();
                    }
                    const auto& body = state.level(level).entities.at(0);
                    const auto& p = body.animal();
                    require(body.kind == kind && p.timers.no_ai == !ai && p.no_gravity && p.fixed_wound() &&
                            body.velocity == Vec3{v, 0, 0} && std::abs(body.position.x - x) < 1e-10 &&
                            body.position.y == 64 && body.position.z == 1.5, "one post-impact motion step");
                    require(p.injury.damage == 3 && p.injury.hurt_time == std::max(0, 11 - tick) &&
                            p.timers.age == (young ? -800 + tick : 0), "injury and age advance together");
                    if (kind == EntityKind::chicken) require(*p.timers.egg_lay_time == (young ? 6400 : 6400 - tick),
                                                           "egg timer remains species-specific");
                    if (tick == 24) range.open(state);
                }
            }
        }
    }
}

CIRCUIT_TEST("a stationary burning arrow victim keeps its clock and drops across a restart") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool ai : {false, true}) {
        Range range(game);
        auto state = fixed_shot(range, EntityKind::chicken, ai, false, true, 0);
        for (int tick = 2; tick <= 21; ++tick) state = range.step();
        require(state.level(level).entities.at(0).animal().timers.arrow_fire == 80, "pending pulse");
        range.open(state);
        state = range.step();
        require(of_kind(range.strict->events(), TraceKind::animal_arrow_burn).size() == 1 &&
                state.level(level).entities.at(0).animal().injury == AnimalInjury{4, 9, 1, false, 1},
                "fatal burn shares the ordinary loss and death clocks");
        require(std::ranges::count_if(state.level(level).entities, [](const auto& e) {
            return e.kind == EntityKind::item && e.item().stack.item == items::cooked_chicken;
        }) == 1, "one cooked chicken");
        const auto next = state.next_entity_id;
        range.open(state);
        for (int i = 1; i <= 19; ++i) state = range.step();
        require(state.next_entity_id == next && of_kind(range.strict->trace(), TraceKind::entity_removed).size() == 1,
                "no second death or loot");
    }
}

CIRCUIT_TEST("a fixed AI-enabled animal pushed by Punch clips against a wall without gravity") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        range.step({place({5, 64, 1}, blocks::stone()), place({5, 65, 1}, blocks::stone())});
        auto state = fixed_shot(range, EntityKind::cow, true, false, false, 2);
        const auto& first = state.level(level).entities.at(0);
        require(first.velocity == Vec3{0.4f + 1.2, 0.1, 0}, "initial impulse");
        state = range.step();
        range.open(state);
        state = range.step();
        const auto& body = state.level(level).entities.at(0);
        require(body.position.x == 5.0 - 0.9f / 2 && body.velocity.x == 0 &&
                body.velocity.y == 0.1 * 0.98f * 0.98f && !body.fall_distance, "no movement through the wall");
    }
}

CIRCUIT_TEST("a fixed juvenile shot does not roll adult meat or lay an egg") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = fixed_shot(range, EntityKind::chicken, false, true, true, 0, 2);
        require(state.level(level).entities.size() == 1 && state.level(level).entities.at(0).animal().injury.death_time == 0,
                "lethal arrow after the juvenile turn");
        range.open(state);
        for (int turn = 0; turn < 20; ++turn) state = range.step();
        require(state.level(level).entities.empty() && state.next_entity_id == 3, "no child drops");
    }
}

WorldDump medicated(Range& range, EntityKind kind, std::string_view effect,
                    int duration, int power = 0, bool fire = false, bool controlled = false) {
    const auto id = effects::id(effect).value();
    const auto ammo = effect == "glowing" ? items::spectral_arrow : items::tipped_arrow;
    auto data = std::make_shared<GameData>();
    data->arrow_effects_of = [=](const ItemStack& stack) -> std::optional<GameData::ArrowEffects> {
        if (stack.item == ammo) return GameData::ArrowEffects{{{id, {power, duration}}}};
        return {};
    };
    range.options.data = data;
    return fixed_shot(range, kind, controlled, false, fire, 0, 1, {ammo, 1});
}

CIRCUIT_TEST("a spectral arrow starts one clock at impact and retains the remaining duration across reload") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = medicated(range, EntityKind::cow, "glowing", 200);
        const auto& body = state.level(level).entities.front();
        require(body.animal_effects() == std::vector<effects::Effect>{{23, {{0, 200}}}}, "full clock on impact");
        range.open(state);
        const auto next = range.step();
        require(next.level(level).entities.front().animal_effects().front().levels.front().duration == 199 &&
                body.animal_effects().front().levels.front().duration == 200, "immutable opening image");
    }
}

CIRCUIT_TEST("healing arrows restore health without erasing impulse or protection on the next turn") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::chicken, EntityKind::pig}) {
            Range range(game);
            auto state = medicated(range, kind, "instant_health", 1);
            require(state.level(level).entities.front().animal().injury.damage == 2, "damage precedes healing");
            range.open(state);
            state = range.step();
            const auto& body = state.level(level).entities.front();
            require(body.animal_effects().empty() && body.animal().injury == AnimalInjury{0, 9, 0, false, 2, true} &&
                    body.velocity.x > 0, "healed without clearing the preceding hit");
            range.open(state);
            state = range.step();
            require(state.level(level).entities.front().animal().injury.hurt_time == 8, "continued clock");
        }
    }
}

CIRCUIT_TEST("a harming arrow applies only the stronger difference and advances the death clock once") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = medicated(range, EntityKind::cow, "instant_damage", 1);
        state = range.step();
        auto events = range.strict->events();
        const auto pulse = std::ranges::find(events, TraceKind::animal_magic_hurt, &TraceRecord::kind);
        require(pulse != events.end() && pulse != events.begin() &&
                std::prev(pulse)->kind == TraceKind::animal_arrow_sound && (std::prev(pulse)->c & 1024) &&
                pulse->b == 4 && pulse->c == 8 && state.level(level).entities.front().animal().injury.hurt_time == 9,
                "second pulse is protected, not another shot");
        Range lethal(game);
        state = medicated(lethal, EntityKind::chicken, "instant_damage", 1);
        state = lethal.step();
        const auto count = state.next_entity_id;
        require(state.level(level).entities.front().animal().injury == AnimalInjury{4, 9, 0, false, 4},
                "death at turn two");
        lethal.open(state);
        state = lethal.step();
        require(state.next_entity_id == count && state.level(level).entities.front().animal().injury.death_time == 1,
                "no duplicate loot on turn three");
    }
}

CIRCUIT_TEST("a walking animal that landed after a potion shot can heal during the ground cooldown") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({place({2, 63, 1}, blocks::stone())});
        auto& target = walking_target(state, EntityKind::cow, {2.5, 64, 1.5});
        target.animal().injury = {1, 6, 0, true};
        require(target.set_animal_effects({{9, {{0, 50}}}}), "effect remains after the ground impact");
        range.open(state);
        state = range.step();
        const auto& e = state.level(level).entities.front();
        require(e.animal().injury == AnimalInjury{0, 5, 0, true, 0, true} &&
                e.animal_effects().front().levels.front().duration == 49, "full health with five protected turns");
        range.open(state);
        state = range.step();
        require(state.level(level).entities.front().animal().injury == AnimalInjury{0, 4, 0, true, 0, true},
                "one countdown after restart");
    }
}

CIRCUIT_TEST("poison wither and instant damage publish distinct successful potion hits after reload") {
    using namespace circuit::contracts::animal_arrow_event;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto [name, duration, expected] : {
                 std::tuple{"poison", 112, 0U}, std::tuple{"wither", 92, wither},
                 std::tuple{"instant_damage", 1, instant_damage}}) {
            Range range(game);
            auto state = medicated(range, EntityKind::cow, name, duration);
            const auto first = of_kind(range.strict->events(), TraceKind::animal_arrow_sound);
            require(first.size() == 1 && !(first[0].c & (wither | instant_damage)), "ordinary direct shot");
            const int due = expected == instant_damage ? 2 : 14;
            for (int t = 2; t < due; ++t) state = range.step();
            range.open(state);
            range.step();
            const auto events = range.strict->events();
            const auto hit = std::ranges::find(events, TraceKind::animal_magic_hurt, &TraceRecord::kind);
            require(hit != events.end() && hit != events.begin() &&
                    std::prev(hit)->kind == TraceKind::animal_arrow_sound &&
                    (std::prev(hit)->c & (wither | instant_damage)) == expected &&
                    valid_source(hit->kind, std::prev(hit)->c), "source belongs to this pulse only");
        }
    }
}

CIRCUIT_TEST("poison regeneration and fire resistance use independent animal pulse clocks") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range poison(game), regen(game), immune(game);
        auto a = medicated(poison, EntityKind::chicken, "poison", 112);
        auto b = medicated(regen, EntityKind::cow, "regeneration", 112, 0, false, true);
        auto c = medicated(immune, EntityKind::cow, "fire_resistance", 450, 0, true);
        for (int t = 2; t <= 64; ++t) {
            a = poison.step();
            b = regen.step();
            c = immune.step();
            const auto& pa = a.level(level).entities.front().animal();
            const auto& pb = b.level(level).entities.front().animal();
            const auto& pc = c.level(level).entities.front().animal();
            require(pa.injury.damage == (t >= 14 ? 3 : 2), "poison cannot kill");
            require(pb.injury.damage == (t >= 64 ? 0 : t >= 14 ? 1 : 2), "regeneration on pre-decrement time");
            require(pc.timers.arrow_fire == 101 - t && pc.injury.damage == 2, "resistance does not stop the fire timer");
            if (t == 13) { poison.open(a); regen.open(b); immune.open(c); }
        }
    }
}

CIRCUIT_TEST("a long custom wither clock reaches death or expiry across the first resisted pulse") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        // The observed owner-tagged shot had a one-point loss. Recreate
        // the post-impact state directly. The custom duration supplied
        // by GameData differs between these two releases.
        auto state = range.step();
        auto& body = walking_target(state, EntityKind::cow, {4.5, 64, 5.5});
        auto& p = body.animal();
        p.activity = {};
        p.timers.no_ai = p.no_gravity = true;
        p.injury = {1, 10, 0, false, 1};
        const bool full = range.bundle.protocol == 769;
        require(body.set_animal_effects({{19, {{1, full ? 960 : 120}}}}), "withering after one point of damage");
        range.open(state);
        std::vector<int> hit_turns;
        for (int elapsed = 1; elapsed <= 181; ++elapsed) {
            state = range.step();
            const auto& animal = state.level(level).entities.front();
            const auto changes = of_kind(range.strict->events(), TraceKind::animal_magic_hurt);
            if (!changes.empty()) {
                const auto sounds = of_kind(range.strict->events(), TraceKind::animal_arrow_sound);
                require(changes.size() == 1 && sounds.size() == 1 &&
                        (sounds[0].c & circuit::contracts::animal_arrow_event::wither) &&
                        changes[0].b + 1 == changes[0].c, "only successful pulses publish their source");
                hit_turns.push_back(elapsed);
            }
            if (elapsed == 1)
                require(animal.animal().injury.damage == 1 && animal.animal().injury.hurt_time == 9,
                        "first pulse is protected");
            if (elapsed == 20 || elapsed == 100) range.open(state);
        }
        const std::vector<int> common{21, 41, 61, 81, 101};
        auto expected = common;
        if (full) expected.insert(expected.end(), {121, 141, 161, 181});
        const auto& end = state.level(level).entities.front();
        require(hit_turns == expected && end.animal().injury.damage == (full ? 10 : 6) &&
                !end.animal().injury.death_time && end.animal_effects().empty() == !full,
                "recorded relative hit times, retained four health or first fatal frame");
    }
}

CIRCUIT_TEST("fractional melee damage remains precise through arrows, fire, potion pulses and healing") {
    using circuit::contracts::read_animal_health;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (int source : {0, 1, 2, 3}) {
            Range range(game);
            auto state = range.step();
            auto& cow = walking_target(state, EntityKind::cow, {2.55, 64, 1.5});
            auto& p = cow.animal();
            p.activity = {};
            p.timers.no_ai = p.no_gravity = true;
            const float before = 8.79232f;
            const float previous = 1.20768f;
            require(cow.set_animal_health(before, previous), "noninteger initial wound");
            if (source == 0) {
                p.injury.hurt_time = 9;
                plain_arrow(state, {1.5, 64.25, 1.5}, 1.25);
            } else if (source == 1) {
                p.timers.arrow_fire = 80;
            } else {
                const auto effect = static_cast<std::uint8_t>(source == 2 ? 19 : 5);
                require(cow.set_animal_effects({{effect, {{0, source == 2 ? 40 : 1}}}}), "effect applies on first turn");
            }
            range.open(state);
            state = range.step();
            const auto& result = state.level(level).entities.front();
            const float hp = source == 0 ? before - (3 - previous) : source == 3 ? 10.f : before - 1;
            require(result.animal_health() == hp && result.animal_last_hit() ==
                    (source == 0 ? 3.f : source == 3 ? previous : 1.f), "mixed injury preserves exact values");
            if (source < 3) {
                const auto kind = source == 0 ? TraceKind::animal_arrow_hurt :
                                  source == 1 ? TraceKind::animal_arrow_burn : TraceKind::animal_magic_hurt;
                const auto reported = of_kind(range.strict->events(), kind);
                require(reported.size() == 1 && read_animal_health(reported[0].b) == hp &&
                        read_animal_health(reported[0].c) == before, "trace carries precise health");
            }
            range.open(state);
            require(range.step().level(level).entities.front().animal_health() == hp, "recovery keeps the outcome");
        }
    }
}

Entity& snow(WorldDump& state, Vec3 start = {1.5, 64.25, 1.5}, Vec3 v = {1.5, 0, 0}) {
    auto& e = state.level(level).entities.emplace_back(EntityKind::snowball);
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {8, e.id.value};
    e.position = start;
    e.velocity = v;
    e.snowball().thrown = SnowballThrow{{17, 20}};
    return e;
}

Entity& snow_target(WorldDump& state, EntityKind kind, bool ai = false) {
    auto& body = walking_target(state, kind, {2.55, 64, 1.5});
    auto& p = body.animal();
    p.activity = {};
    if (ai) p.activity.origin = animal::BreedOrigin::controlled;
    p.timers.no_ai = !ai;
    p.no_gravity = true;
    return body;
}

CIRCUIT_TEST("a thrown snowball follows the observed trajectory across reload and bursts against the wall") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({place({0, -59, 8}, blocks::stone())});
        auto& ball = snow(state, {0.5, -58.479999996721745, 0.5},
                          {-5.035960016262482e-4, -0.004445409558063553, 1.4999575206376792});
        ball.snowball().thrown->yaw = -0.01921454f;
        ball.snowball().thrown->pitch = -0.16986807f;
        range.open(state);
        state = range.step();
        const auto& first = state.level(level).entities.front();
        const auto angle = *first.snowball().thrown;
        require(angle.left_owner && std::abs(angle.pitch + 0.3990046f) < 0.00001f &&
                std::abs(first.position.z - 1.984957959736012) < 1e-12 &&
                std::abs(first.velocity.y + 0.03410095579097994) < 1e-12, "rotation samples the new motion");
        for (int tick = 2; tick <= 6; ++tick) {
            range.open(state);
            state = range.step();
            const auto hits = of_kind(range.strict->events(), TraceKind::snowball_hit);
            if (tick == 6) {
                require(state.level(level).entities.empty() && hits.size() == 1 && hits.front().a == 1 &&
                        (hits.front().b & 0xffffffffU) == 64 && !(hits.front().c & 0xffffffffU),
                        "one impact at the near face");
            } else require(hits.empty() && state.level(level).entities.size() == 1, "no early burst");
        }
    }
}

CIRCUIT_TEST("three simultaneous throws burst independently but cause only one animal impulse") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto species : {EntityKind::cow, EntityKind::sheep, EntityKind::chicken, EntityKind::pig}) {
            Range range(game);
            auto state = range.step();
            snow_target(state, species);
            for (int i = 0; i < 3; ++i) snow(state);
            range.open(state);
            state = range.step();
            const auto& after = state.level(level).entities.front();
            require(state.level(level).entities.size() == 1 && after.velocity.x == 0.4f &&
                    after.animal().snow_contact == 10 && !after.animal().injury.active(), "no loss");
            const auto events = range.strict->events();
            const auto hit = std::ranges::find(events, TraceKind::animal_snowball_hit, &TraceRecord::kind);
            require(hit != events.end() && hit - events.begin() >= 2 && events.end() - hit > 1 &&
                    hit->a == 1 && hit->b == AnimalInjury::maximum(species) && hit->b == hit->c &&
                    std::prev(hit, 2)->kind == TraceKind::animal_arrow_sound &&
                    std::prev(hit)->kind == TraceKind::player_arrow_source && std::prev(hit)->c == 2 &&
                    std::next(hit)->kind == TraceKind::snowball_hit && std::next(hit)->a == 2 &&
                    (std::next(hit)->c & 0xffffffffU) == 1, "sound, source, unchanged victim, burst");
            require(of_kind(events, TraceKind::animal_snowball_hit).size() == 1 &&
                    of_kind(events, TraceKind::snowball_hit).size() == 3, "only one unprotected");
            auto speed = static_cast<double>(0.4f);
            for (int tick = 1; tick <= 11; ++tick) {
                if (tick == 4 || tick == 10 || tick == 11) range.open(state);
                if (range.bundle.protocol == 769) speed *= 0.98;
                state = range.step();
                const auto& e = state.level(level).entities.front();
                require(e.position.x == 2.55 && e.velocity.x == speed &&
                        e.animal().snow_contact == std::max(0, 10 - tick), "residual fixed motion after recovery");
            }
            snow(state);
            range.open(state);
            state = range.step();
            require(state.level(level).entities.front().animal().snow_contact == 10 &&
                    of_kind(range.strict->events(), TraceKind::animal_snowball_hit).size() == 1, "fresh contact");
        }
    }
}

CIRCUIT_TEST("animal snowball protection yields to positive loss without replaying the knockback") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step();
        snow_target(state, EntityKind::cow);
        snow(state);
        range.open(state);
        state = range.step();
        plain_arrow(state, {1.5, 64.25, 1.5}, 1.25);
        snow(state);
        range.open(state);
        state = range.step();
        const auto& body = state.level(level).entities.front();
        const auto speed = static_cast<double>(0.4f) * (range.bundle.protocol == 769 ? 0.98 : 1);
        require(!body.animal().snow_contact && body.velocity.x == speed && body.animal_health() == 7 &&
                body.animal().injury.hurt_time == 9 && state.level(level).entities.size() == 1 &&
                of_kind(range.strict->events(), TraceKind::animal_snowball_hit).empty() &&
                of_kind(range.strict->events(), TraceKind::snowball_hit).size() == 1, "positive hit, then protected");
        for (int i = 0; i < 9; ++i) state = range.step();
        snow(state);
        range.open(state);
        state = range.step();
        const auto& again = state.level(level).entities.front();
        require(again.animal_health() == 7 && again.animal().snow_contact == 10, "old wound and fresh zero impact");
        range.open(state);
        for (int i = 0; i < 10; ++i) state = range.step();
        require(!state.level(level).entities.front().animal().snow_contact, "the wound retains the residual motion");
    }
}

CIRCUIT_TEST("a nearer wall wins over a snowball victim and a dispenser shot retains legacy motion") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool wall : {false, true}) {
        Range range(game);
        auto state = range.step({place({2, 64, 1}, wall ? blocks::stone() : blocks::air())});
        snow_target(state, EntityKind::cow).position.x = 3.3;
        snow(state, {1.5, 64.25, 1.5}, {2, 0, 0}).snowball().thrown.reset();
        snow(state, {1.5, 64.25, 1.5}, {2, 0, 0});
        range.open(state);
        state = range.step();
        const auto hits = of_kind(range.strict->events(), TraceKind::snowball_hit);
        require(hits.size() == 1 && hits.front().a == 3 && (hits.front().c & 0xffffffffU) == (wall ? 0U : 1U),
                "only a thrown ball produces the new presentation");
        require(state.level(level).entities.size() == (wall ? 1 : 2) &&
                state.level(level).entities.front().animal().snow_contact.has_value() == !wall, "solid occlusion");
    }
}

CIRCUIT_TEST("snowballs pass the owner and break against another player without inflicting damage") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        constexpr PlayerKey owner{17, 20}, target{18, 21};
        Range range(game);
        auto state = range.step();
        snow(state, {1.5, 64.5, 1.5}, {2, 0, 0});
        range.open(state);
        state = range.step({PlayerPresence{owner, {1.5, 64, 1.5}}, PlayerMode{owner, 0},
                            PlayerPresence{target, {3.25, 64, 1.5}}, PlayerMode{target, 0}});
        const auto hits = of_kind(range.strict->events(), TraceKind::snowball_hit);
        require(state.level(level).entities.empty() && hits.size() == 1 &&
                (hits.front().c & 0xffffffffU) == 2 && of_kind(range.strict->events(), TraceKind::player_hurt).empty(),
                "contact but no player damage");
    }
}

Entity& falling_egg(WorldDump& state, std::uint64_t stream, double height = 64.9) {
    auto& e = state.level(level).entities.emplace_back(EntityKind::egg);
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {88, e.id.value};
    e.position = {1.5, height, 1.5};
    e.velocity = {0, -1.5, 0};
    e.egg().thrown = SnowballThrow{{17, 20}, -31.125f, -90.f};
    e.seeded = true;
    e.own_random = stream;
    return e;
}

CIRCUIT_TEST("a thrown egg can miss, hatch one chick or hatch four before the shell breaks") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (unsigned count : {0U, 1U, 4U}) {
        Range range(game);
        auto state = range.step({place({1, 63, 1}, blocks::stone())});
        const auto stream = count == 4 ? 227058421316317ULL : count ? 47947975517022ULL : 0x12345678ULL;
        falling_egg(state, stream);
        range.open(state);
        state = range.step();
        const auto& chicks = state.level(level).entities;
        const auto events = range.strict->events();
        const auto hit = std::ranges::find(events, TraceKind::egg_hit, &TraceRecord::kind);
        require(hit != events.end() && hit->a == 1 && !(hit->c & 0xffffffffU) &&
                (hit->c >> 32) == 512 && std::next(hit) != events.end() &&
                hit[1].kind == TraceKind::entity_removed && hit[1].a == 1, "impact and retirement");
        require(chicks.size() == count && state.next_entity_id == 2 + count &&
                of_kind(events, TraceKind::egg_hatched).size() == (count != 0), "one trial per projectile");
        if (!count) continue;
        const auto start = std::ranges::find(events, TraceKind::egg_hatched, &TraceRecord::kind);
        require(hit - start == 1 + 3 * count && start->a == 1 && start->b == count && start->c == 0 &&
                start->pos == hit->pos, "spawn groups precede the shell");
        for (unsigned i = 0; i < count; ++i) {
            const auto& child = chicks.at(i);
            const auto& p = child.animal();
            require(child.id.value == 2 + i && child.tick_count == 0 && child.position == Vec3{1.5, 64, 1.5} &&
                    child.velocity == Vec3{} && p.hatched && p.activity.yaw == -31.125f && !p.no_gravity &&
                    p.activity.origin == animal::BreedOrigin::born && !p.timers.no_ai && p.timers.age == -24000 &&
                    p.timers.egg_lay_time && *p.timers.egg_lay_time >= 6000 && *p.timers.egg_lay_time < 12000 &&
                    start[1 + 3 * i].kind == TraceKind::entity_spawned && start[1 + 3 * i].a == child.id.value,
                    "independent newborn without an extra turn");
        }
        range.open(state);
        require(range.step().level(level).entities.front().animal().timers.age == -23999, "first turn after recovery");
    }
}

CIRCUIT_TEST("a later egg can hit a hatchling from the same tick without taking its health") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({place({1, 63, 1}, blocks::stone())});
        falling_egg(state, 47947975517022ULL);
        falling_egg(state, 47947975517022ULL);
        range.open(state);
        state = range.step();
        const auto hits = of_kind(range.strict->events(), TraceKind::egg_hit);
        const auto& chicks = state.level(level).entities;
        require(chicks.size() == 2 && hits.size() == 2 && !(hits.front().c & 0xffffffffU) &&
                (hits.back().c & 0xffffffffU) == 1 && chicks.front().animal().snow_contact == 10 &&
                !chicks.front().animal().injury.active(), "newborn can be struck by the next projectile");
        const auto margin = range.bundle.protocol == 769 ? 0.3f : 0.f;
        require(std::abs(chicks.back().position.y - (64. + margin + .175f)) < 1e-8,
                "center the second chick at the first contact");
    }
}

CIRCUIT_TEST("cold and warm hatches retain the flight stream and lay the matching egg") {
    for (auto item : {items::blue_egg, items::brown_egg}) {
        Range range("java-1.21.8");
        auto state = range.step({place({1, 63, 1}, blocks::stone())});
        const auto variant = item == items::blue_egg ? ChickenVariant::cold : ChickenVariant::warm;
        falling_egg(state, 47947975517022ULL, 66.25).egg().thrown->projectile = {item, 1};
        range.open(state);
        state = range.step();
        const auto& first = state.level(level).entities.front();
        require(first.kind == EntityKind::egg && first.egg().thrown->left_owner &&
                first.own_random == 47947975517022ULL, "flight leaves the draw for contact");
        range.open(state);
        state = range.step();
        const auto born = of_kind(range.strict->events(), TraceKind::egg_hatched);
        auto& p = state.level(level).entities.at(0).animal();
        require(born.size() == 1 && born[0].c == static_cast<unsigned>(variant) && p.hatched &&
                p.variant == variant, "the carried egg determines the chick");
        p.timers.age = 0;
        p.timers.egg_lay_time = 1;
        range.open(state);
        state = range.step();
        const auto& entities = state.level(level).entities;
        require(entities.size() == 2 && entities.back().kind == EntityKind::item &&
                entities.back().item().stack == ItemStack{item, 1}, "adult lays the same variant");
    }
}

CIRCUIT_TEST("four hatchling identities must be available before the first is allocated") {
    Range range("java-1.21.8");
    auto state = range.step({place({1, 63, 1}, blocks::stone())});
    falling_egg(state, 227058421316317ULL);
    state.next_entity_id = UINT64_MAX - 3;
    range.open(state);
    state = range.step();
    require(state.level(level).entities.empty() && state.next_entity_id == UINT64_MAX - 3 &&
            of_kind(range.strict->events(), TraceKind::egg_hatched).empty() &&
            of_kind(range.strict->events(), TraceKind::egg_hit).size() == 1, "shell breaks without a partial brood");
}

CIRCUIT_TEST("an egg hatches with the chick outside the struck block face") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        constexpr auto height = static_cast<double>(.35f);
        constexpr auto radius = static_cast<double>(.1f);
        struct Trial { BlockPos block; Vec3 velocity; Vec3 expected; };
        for (const auto& t : {
            Trial{{3, 64, 3}, {0, -1.47, 0}, {3.5, 65., 3.5}},
            Trial{{3, 66, 3}, {0, 1.53, 0}, {3.5, 66. - height, 3.5}},
            Trial{{2, 65, 3}, {-1.5, .03, 0}, {3. + radius, 65.5 - height / 2, 3.5}},
            Trial{{4, 65, 3}, {1.5, .03, 0}, {4. - radius, 65.5 - height / 2, 3.5}},
            Trial{{3, 65, 2}, {0, .03, -1.5}, {3.5, 65.5 - height / 2, 3. + radius}},
            Trial{{3, 65, 4}, {0, .03, 1.5}, {3.5, 65.5 - height / 2, 4. - radius}}}) {
            Range range(game);
            auto state = range.step({place(t.block, blocks::stone())});
            auto& egg = falling_egg(state, 47947975517022ULL);
            egg.position = {3.5, 65.5, 3.5};
            egg.velocity = t.velocity;
            range.open(state);
            state = range.step();
            const auto& born = state.level(level).entities;
            require(born.size() == 1 && born.front().kind == EntityKind::chicken &&
                    born.front().position == t.expected, "use the chick dimensions on the outward face");
            const auto hits = of_kind(range.strict->events(), TraceKind::egg_hit);
            const auto hatches = of_kind(range.strict->events(), TraceKind::egg_hatched);
            require(hits.size() == 1 && hatches.size() == 1 && hits[0].pos == hatches[0].pos, "event stays at impact");
        }
    }
}

Entity& bottle(WorldDump& state, Vec3 start, Vec3 speed, std::uint64_t stream = 8, DimensionId host = level) {
    auto& e = state.level(host).entities.emplace_back(EntityKind::experience_bottle);
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {88, e.id.value};
    e.position = start;
    e.velocity = speed;
    e.experience_bottle().thrown = SnowballThrow{{17, 20}, -31.125f, -90.f};
    e.seeded = true;
    e.own_random = stream;
    return e;
}

CIRCUIT_TEST("bottles award the local experience split before retirement and resume in all levels") {
    struct Trial { std::uint64_t stream; unsigned points; };
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto host : {level, DimensionId::the_nether, DimensionId::the_end})
            for (auto [stream, total] : {Trial{18, 3}, Trial{2, 6}, Trial{8, 7}, Trial{3, 9}, Trial{28, 11}}) {
                Range range(game);
                if (host != level) range.step({ticket(3, {}, 0)}, host);
                auto state = range.step({place({1, 63, 1}, blocks::stone()), SetGameRule{"doMobLoot", 0}}, host);
                bottle(state, {1.5, 64.9, 1.5}, {0, -1.5, 0}, stream, host);
                range.open(state);
                state = range.step();
                const auto events = range.strict->events();
                const auto hit = std::ranges::find(events, TraceKind::bottle_hit, &TraceRecord::kind);
                const auto& orbs = state.level(host).entities;
                require(hit != events.end() && hit->a == 1 && hit->b == total && !hit->c && hit->dimension == host &&
                        hit->pos == BlockPos{1, 64, 1} && !orbs.empty() && events.end() - hit >= 2 + 3 * int(orbs.size()) &&
                        hit[1 + 3 * orbs.size()].kind == TraceKind::entity_removed && hit[1 + 3 * orbs.size()].a == 1,
                        "contact, orbs and retirement share a level");
                unsigned ones{}, threes{}, sevens{};
                for (std::size_t i = 0; i < orbs.size(); ++i) {
                    const auto& orb = orbs[i];
                    const auto& spawn = hit[1 + 3 * i];
                    const auto& v = orb.velocity;
                    require(orb.kind == EntityKind::experience_orb && orb.position == Vec3{1.5,
                                range.bundle.protocol == 769 ? 64. : 64.25, 1.5} &&
                            !orb.tick_count && !orb.orb().age && orb.seeded && orb.orb().health == 5 &&
                            std::abs(v.x) <= .2f && v.y >= 0 && v.y <= .4 && std::abs(v.z) <= .2f &&
                            spawn.kind == TraceKind::entity_spawned && spawn.dimension == host && spawn.a == orb.id.value,
                            "first motion waits for the next turn");
                    if (orb.orb().experience == 7) sevens += orb.orb().orbs;
                    else if (orb.orb().experience == 3) threes += orb.orb().orbs;
                    else if (orb.orb().experience == 1) ones += orb.orb().orbs;
                    else require(false, "unexpected experience denomination");
                }
                require(sevens == total / 7 && threes == (total % 7) / 3 && ones == (total % 7) % 3,
                        "preserve total points across merges");
                if (host != level) require(state.level(level).entities.empty(), "no cross-level reward");
                range.open(state);
                require(range.step().level(host).entities.front().orb().age == 1, "first turn after recovery");
            }
}

CIRCUIT_TEST("bottle impact stays at the face as orb launch changes across releases") {
    struct Trial { BlockPos block; Vec3 velocity; Vec3 impact; Vec3 normal; };
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (const auto& t : {
            Trial{{3, 64, 3}, {0, -1.43, 0}, {3.5, 65, 3.5}, {0, 1, 0}},
            Trial{{3, 66, 3}, {0, 1.57, 0}, {3.5, 66, 3.5}, {0, -1, 0}},
            Trial{{2, 65, 3}, {-1.5, .07, 0}, {3, 65.5, 3.5}, {1, 0, 0}},
            Trial{{4, 65, 3}, {1.5, .07, 0}, {4, 65.5, 3.5}, {-1, 0, 0}},
            Trial{{3, 65, 2}, {0, .07, -1.5}, {3.5, 65.5, 3}, {0, 0, 1}},
            Trial{{3, 65, 4}, {0, .07, 1.5}, {3.5, 65.5, 4}, {0, 0, -1}}}) {
            Range range(game);
            auto state = range.step({place(t.block, blocks::stone())});
            bottle(state, {3.5, 65.5, 3.5}, t.velocity);
            range.open(state);
            state = range.step();
            const auto hits = of_kind(range.strict->events(), TraceKind::bottle_hit);
            const auto& orb = state.level(level).entities.at(0);
            const auto n = t.normal;
            const auto v = orb.velocity;
            const auto p = t.impact;
            const auto offset = range.bundle.protocol == 769 ? 0. : .25;
            require(hits.size() == 1 && hits[0].pos == block_of(p) && hits[0].b == 7 &&
                    orb.position == Vec3{p.x + n.x * offset, p.y + n.y * offset, p.z + n.z * offset} &&
                    (offset ? n.x * v.x + n.y * v.y + n.z * v.z >= 0 : v.y >= 0), "outward launch");
        }
}

CIRCUIT_TEST("an oblique bottle contact leaves the body at rest and backs up along the incoming ray") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step();
        snow_target(state, EntityKind::cow).position = {.5, 64, 2.1};
        bottle(state, {.5, 64.75, .5}, {.16, .12, 1.95});
        range.open(state);
        state = range.step();
        const auto hits = of_kind(range.strict->events(), TraceKind::bottle_hit);
        const auto& body = state.level(level).entities.at(0);
        const auto& orb = state.level(level).entities.at(1);
        const auto p = orb.position;
        const auto v = orb.velocity;
        const bool old = range.bundle.protocol == 769;
        const auto want = old ? Vec3{.5697435897435897, 64.77179487179487, 1.35} :
                                Vec3{.5739215309063179, 64.77310047840822, 1.4009186579207504};
        require(hits.size() == 1 && hits[0].a == 2 && hits[0].b == 7 && hits[0].c == 1 &&
                hits[0].pos == BlockPos{0, 64, 1} && body.velocity == Vec3{} &&
                !body.animal().snow_contact && !body.animal().injury.active() &&
                of_kind(range.strict->events(), TraceKind::animal_snowball_hit).empty() &&
                of_kind(range.strict->events(), TraceKind::snowball_hit).empty(), "no health or impulse");
        require(orb.kind == EntityKind::experience_orb &&
                std::hypot(p.x - want.x, p.y - want.y, p.z - want.z) < 1e-12 &&
                (old ? v.y >= 0 : .16 * v.x + .05 * v.y + 1.95 * v.z <= 0), "body contact");
    }
}

CIRCUIT_TEST("a bottle crosses its owner before awarding points on harmless player contact") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        constexpr PlayerKey owner{17, 20}, target{18, 21};
        Range range(game);
        auto state = range.step();
        bottle(state, {1.5, 64.5, 1.5}, {2, .07, 0});
        range.open(state);
        state = range.step({PlayerPresence{owner, {1.5, 64, 1.5}}, PlayerMode{owner, 0},
                            PlayerPresence{target, {3.25, 64, 1.5}}, PlayerMode{target, 0}});
        const auto hits = of_kind(range.strict->events(), TraceKind::bottle_hit);
        require(hits.size() == 1 && hits.front().c == 2 && hits.front().b == 7 &&
                of_kind(range.strict->events(), TraceKind::player_hurt).empty() &&
                of_kind(range.strict->events(), TraceKind::snowball_hit).empty(), "player hit");
    }
}

CIRCUIT_TEST("bottle drag uses immersion at the end of the preceding turn across reload") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({place({1, 64, 1}, blocks::water_source())});
        Vec3 v{.1, .21, .1};
        bottle(state, {1.5, 64.25, 1.5}, v);
        for (int i = 0; i < 3; ++i) {
            range.open(state);
            state = i == 1 ? range.step({place({1, 64, 1}, blocks::air())}) : range.step();
            const auto& e = state.level(level).entities.front();
            const auto drag = static_cast<double>(i == 1 ? .8f : .99f);
            v = {v.x * drag, (v.y - .07) * drag, v.z * drag};
            require(e.velocity == v && e.experience_bottle().in_water == (i == 0) &&
                    e.experience_bottle().thrown->left_owner && e.own_random == 8, "deferred immersion");
        }
    }
}

CIRCUIT_TEST("an exhausted identity range cannot issue a partial bottle reward") {
    Range range("java-1.21.8");
    auto state = range.step({place({1, 63, 1}, blocks::stone())});
    bottle(state, {1.5, 64.9, 1.5}, {0, -1.5, 0}, 28);
    state.next_entity_id = UINT64_MAX - 2;
    range.open(state);
    state = range.step();
    const auto hits = of_kind(range.strict->events(), TraceKind::bottle_hit);
    require(state.level(level).entities.empty() && state.next_entity_id == UINT64_MAX - 2 &&
            hits.size() == 1 && !hits[0].b, "no partial 7, 3, 1 split");
}

Entity& pearl(WorldDump& state, DimensionId host, Vec3 at, Vec3 motion) {
    auto& e = state.level(host).entities.emplace_back(EntityKind::ender_pearl);
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {99, e.id.value};
    e.position = at;
    e.velocity = motion;
    e.ender_pearl().thrown = SnowballThrow{{17, 20}, -90.f, 0.f};
    e.seeded = true;
    e.own_random = 6809;
    return e;
}

std::vector<Ticket> pearl_tickets(const WorldDump& state) {
    auto tickets = state.tickets;
    std::erase_if(tickets, [](const Ticket& t) { return t.type != TicketType::ender_pearl; });
    return tickets;
}

Entity& endermite(WorldDump& state, Vec3 at, PlayerKey focus = {}) {
    auto& body = state.level(level).entities.emplace_back(EntityKind::endermite);
    body.assign_spawn_id({state.next_entity_id++});
    body.uuid = {97, body.id.value};
    body.position = at;
    body.seeded = true;
    body.own_random = 0;
    body.endermite().activity.target = focus;
    return body;
}

std::shared_ptr<GameData> potion_data(std::uint8_t effect, int duration, int amplifier = 0, bool water = false) {
    auto data = std::make_shared<GameData>();
    data->splash_effects_of = [=](const ItemStack& stack) -> std::optional<GameData::SplashEffects> {
        require(stack == ItemStack{items::splash_potion, 1}, "the whole carried stack is decoded at impact");
        GameData::SplashEffects contents;
        contents.water = water;
        if (!water) contents.effects.emplace_back(effect, effects::Level{amplifier, duration});
        contents.instant = effect == 5 || effect == 6;
        contents.color = 0xff123456U;
        return contents;
    };
    return data;
}

void add_potion(WorldDump& state, Vec3 start = {4.5, 64.55, 7.5}, Vec3 speed = {0, -.9, 0}) {
    auto& body = Range::add(state, start, speed);
    body.set_kind(EntityKind::splash);
    body.seeded = true;
    body.own_random = 7751;
    body.splash().thrown = SnowballThrow{{17, 20}, 0, 90, true, {items::splash_potion, 1}};
}

Entity& splash_body(WorldDump& state, EntityKind kind, Vec3 feet) {
    if (kind == EntityKind::endermite) return endermite(state, feet);
    auto& body = walking_target(state, kind, feet);
    body.animal().activity = {};
    body.animal().timers.no_ai = true;
    body.animal().no_gravity = true;
    return body;
}

WorldDump splash_floor(Range& range) {
    std::vector<CommandBody> commands{SetDifficulty{2}, SetGameRule{"doMobLoot", 0}};
    for (int x = 3; x <= 10; ++x) commands.emplace_back(place({x, 63, 7}, blocks::stone()));
    return range.step(std::move(commands));
}

CIRCUIT_TEST("splash potion clocks use feet in 1.21.4 and box gaps in 1.21.8") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::chicken, EntityKind::endermite}) {
            Range range(game);
            const bool modern = range.bundle.protocol == 772;
            const bool small = kind == EntityKind::endermite || kind == EntityKind::chicken;
            const auto expected = modern ? (small ? 66500 : 71500) : 60000;
            auto seed = splash_floor(range);
            splash_body(seed, kind, {5.5, 64, 7.5});
            add_potion(seed);
            range.options.data = potion_data(0, 80000);
            range.open(seed);
            const auto hit = range.step();
            const auto& bodies = hit.level(level).entities;
            require(bodies.size() == 1 && bodies.front().animal_effects() ==
                    std::vector<effects::Effect>{{0, {{0, expected}}}}, "one block from the struck floor");
            const auto seen = range.strict->events();
            const auto applied = of_kind(seen, TraceKind::animal_splash_effect);
            const auto contact = of_kind(seen, TraceKind::splash_hit);
            require(applied.size() == 1 && applied.front().a == 1 && applied.front().b == 1 &&
                    splash_effect::level{applied.front().c}.duration() == expected &&
                    splash_effect::level{applied.front().c}.added() && contact.size() == 1 &&
                    contact.front().pos == BlockPos{4, 64, 7} && contact.front().a == 2 &&
                    contact.front().b == 2002 && contact.front().c == 0xff123456U,
                    "defer the public level when the creature has already taken its turn");
            const auto next = range.step();
            require(next.level(level).entities.front().animal_effects().front().levels.front().duration == expected - 1,
                    "one elapsed tick on a previously uninjured creature");
            range.open(hit);
            require(range.step() == next, "reload resumes exactly once");
        }
    }
}

CIRCUIT_TEST("a lingering projectile creates its cloud before the burst and delays indirect magic for ten turns") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto seed = splash_floor(range);
        splash_body(seed, EntityKind::cow, {5.5, 64, 7.5});
        add_potion(seed);
        auto& flask = seed.level(level).entities.back().splash();
        flask.lingering = true;
        const auto& codec = *circuit::protocol::ComponentCodec::for_protocol(range.bundle.protocol);
        auto& carried = flask.thrown->projectile;
        carried = {items::lingering_potion, 1, 0, codec.with_potion({}, 25, {}).value()};
        auto data = std::make_shared<GameData>();
        data->lingering_effects_of = [carried](const ItemStack& item) -> std::optional<GameData::SplashEffects> {
            require(carried == item, "the cloud keeps its bottle dose");
            GameData::SplashEffects dose;
            dose.cloud_item = item;
            dose.effects.emplace_back(6, effects::Level{0, 1});
            dose.instant = true;
            dose.color = 0xffa9656aU;
            return dose;
        };
        range.options.data = data;
        range.open(seed);
        const auto born = range.step();
        const auto& actors = born.level(level).entities;
        require(actors.size() == 2 && actors.front().animal_health() == 10.f &&
                actors.back().kind == EntityKind::area_effect_cloud && actors.back().area_cloud().age == 0 &&
                actors.back().area_cloud().radius == 3.f && actors.back().area_cloud().potion.read().owner == PlayerKey{17, 20},
                "no immediate splash at impact");
        const auto& events = range.strict->events();
        const auto spawn = std::ranges::find(events, TraceKind::entity_spawned, &TraceRecord::kind);
        require(spawn != events.end() && events.end() - spawn >= 4 &&
                spawn[3].kind == TraceKind::splash_hit && spawn[3].a == 2 && spawn[3].b == 2007 &&
                spawn[3].c == 0xffa9656aU, "birth precedes the instant damage burst");
        for (int i = 1; i < 10; ++i) {
            const auto now = range.step();
            require(now.level(level).entities.at(1).area_cloud().waiting() &&
                    now.level(level).entities.front().animal_health() == 10.f, "wait ten turns");
        }
        const auto pulse = range.step();
        const auto& cloud = pulse.level(level).entities.at(1).area_cloud();
        require(pulse.level(level).entities.front().animal_health() == 7.f && !cloud.waiting() &&
                cloud.radius == 2.495f && cloud.victims.size() == 1 && cloud.victims.front().until == 30,
                "half-strength damage and a per-body guard");
        const auto seen = range.strict->events();
        const auto origin = std::ranges::find(seen, TraceKind::player_splash_source, &TraceRecord::kind);
        require(origin != seen.end() && origin->a == 17 && origin->b == 20 && origin->c == 3,
                "the thrower and the cloud remain distinct");
        range.open(pulse);
        for (int i = 11; i < 30; ++i)
            require(range.step().level(level).entities.front().animal_health() == 7.f, "restored guard");
    }
}

CIRCUIT_TEST("splash potion damage is indirect magic and does not embed a projectile") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::endermite}) {
            Range range(game);
            auto seed = splash_floor(range);
            splash_body(seed, kind, {5.5, 64, 7.5});
            add_potion(seed);
            range.options.data = potion_data(6, 1);
            range.open(seed);
            const auto hit = range.step();
            const auto& enemy = hit.level(level).entities.front();
            const bool mite = kind == EntityKind::endermite;
            const auto health = mite ? enemy.endermite().health : enemy.animal_health();
            require(health == (mite ? 3.f : 5.f) && enemy.velocity.x == .4f && enemy.velocity.z == 0 &&
                    enemy.animal_effects().empty(), "rounded loss and a radial push");
            const auto seen = range.strict->events();
            const auto source = std::ranges::find(seen, TraceKind::player_splash_source, &TraceRecord::kind);
            require(source != seen.end() && seen.end() - source >= 3 && source->a == 17 && source->b == 20 &&
                    source->c == 2 && source[1].kind == TraceKind::animal_splash_hurt && source[1].a == 1 &&
                    source[1].b == encode_animal_health(health) && source[1].c == encode_animal_health(health + 5) &&
                    source[2].kind == TraceKind::splash_hit && source[2].b == 2007 &&
                    of_kind(seen, TraceKind::animal_arrow_hurt).empty() &&
                    of_kind(seen, TraceKind::player_arrow_source).empty(), "source, victim, burst");
        }
    }
}

CIRCUIT_TEST("splash potion direct effects retain the twenty tick cutoff and one advance per victim") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (int ticks : {20, 21, -1}) for (bool first : {false, true}) {
            Range range(game);
            auto seed = splash_floor(range);
            const auto throw_at_head = [&] { add_potion(seed, {4.5, 66.3, 7.5}, {0, -2.6, 0}); };
            if (first) throw_at_head();
            splash_body(seed, EntityKind::cow, {4.5, 64, 7.5});
            if (!first) throw_at_head();
            range.options.data = potion_data(0, ticks);
            range.open(seed);
            const auto state = range.step();
            const auto& list = state.level(level).entities.at(0).animal_effects();
            const auto changes = of_kind(range.strict->events(), TraceKind::animal_splash_effect);
            if (ticks == 20) {
                require(list.empty() && changes.empty(), "twenty ticks is below admission");
            } else {
                require(list.size() == 1 && list.at(0).levels.at(0).duration == (ticks < 0 || !first ? ticks : ticks - 1) &&
                        changes.size() == 1 && changes.at(0).b == !first, "the receiving slot advances once");
            }
        }
    }
}

CIRCUIT_TEST("splash potion pulses begin on the next eligible creature turn and survive restoration") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::endermite}) {
        Range range(game);
        auto seed = splash_floor(range);
        splash_body(seed, kind, {4.5, 64, 7.5});
        add_potion(seed, {4.5, 66.3, 7.5}, {0, -2.6, 0});
        range.options.data = potion_data(18, 50);
        range.open(seed);
        const auto hit = range.step();
        require(of_kind(range.strict->events(), TraceKind::animal_magic_hurt).empty(), "no instant poison");
        const auto pulse = range.step();
        const auto& body = pulse.level(level).entities.at(0);
        const auto amount = kind == EntityKind::cow ? body.animal_health() : body.endermite().health;
        require(amount == (kind == EntityKind::cow ? 9 : 7) &&
                body.animal_effects().at(0).levels.at(0).duration == 49 &&
                of_kind(range.strict->events(), TraceKind::animal_magic_hurt).size() == 1, "one pulse");
        range.open(hit);
        require(range.step() == pulse, "resume before the first pulse");
    }
}

CIRCUIT_TEST("splash potion water keeps the same strict four block reach in both releases") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (double distance : {3.999, 4., 4.125}) {
        Range range(game);
        auto seed = splash_floor(range);
        auto& mite = endermite(seed, {4.5 + distance, 64, 7.5});
        mite.endermite().activity.arrow_fire = 99;
        add_potion(seed);
        range.options.data = potion_data(0, 0, 0, true);
        range.open(seed);
        const auto hit = range.step();
        const auto& body = hit.level(level).entities.front();
        require(body.endermite().activity.arrow_fire == (distance < 4 ? 0 : 98) &&
                body.endermite().health == 8 && body.animal_effects().empty(), "feet decide whether water reaches fire");
    }
}

CIRCUIT_TEST("splash quenching measures burning players and animals at the feet and spends fire only once") {
    using splash_extinguish::Subject;
    constexpr PlayerKey who{27, 31};
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (double distance : {3.99999, 4., 4.00001}) {
        Range range(game);
        auto state = splash_floor(range);
        const Vec3 feet{4.5 + distance, 64, 7.5};
        auto& inv = state.players.emplace_back();
        inv.player = who;
        auto& actor = inv.avatar.emplace();
        actor.position = feet;
        actor.game_mode = 0;
        actor.living.fire_ticks = 97;
        auto& cow = splash_body(state, EntityKind::cow, {4.5, 64, 7.5 + distance});
        cow.animal().timers.arrow_fire = 97;
        add_potion(state);
        add_potion(state);
        range.options.data = potion_data(0, 0, 0, true);
        range.open(state);
        const auto hit = range.step({PlayerPresence{who, feet}});
        const auto& life = hit.players.at(0).avatar->living;
        const auto& animal = hit.level(level).entities.at(0).animal();
        const auto wet = distance < 4.;
        require((life.fire_ticks <= 0) == wet && (animal.timers.arrow_fire == 0) == wet &&
                life.health == 20 && life.effects.empty(), "same open boundary for both versions and both subjects");
        const auto quenched = of_kind(range.strict->events(), TraceKind::splash_extinguished);
        const auto splashes = of_kind(range.strict->events(), TraceKind::splash_hit);
        require(quenched.size() == (wet ? 2u : 0u) && splashes.size() == 2, "the second splash finds both fires out");
        if (wet) {
            require(splash_extinguish::subject(quenched[0]) == Subject::player && quenched[0].a == who.hi &&
                    quenched[0].b == who.lo && splash_extinguish::subject(quenched[1]) == Subject::neutral &&
                    quenched[1].key.root == splashes[0].key.root && quenched[1].key.seq < splashes[0].key.seq,
                    "the quench precedes the burst");
            range.open(hit);
            const auto next = range.step({PlayerPresence{who, feet}});
            require(next.players.at(0).avatar->living.fire_ticks <= 0 &&
                    of_kind(range.strict->events(), TraceKind::splash_extinguished).empty(),
                    "restoring an extinguished player cannot replay the sound");
        }
    }
}

CIRCUIT_TEST("splash potion water extinguishes the neighboring fire and lit blocks but skips diagonals") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        splash_floor(range);
        const auto fire = registry_block("fire");
        const auto lit = registry_block("candle", {{"lit", "true"}});
        const auto dark = registry_block("candle");
        const BlockPos west{3, 64, 7}, east{5, 64, 7}, diagonal{5, 64, 8};
        auto seed = range.step({place({5, 63, 8}, blocks::stone()), place(west, fire), place(east, lit), place(diagonal, lit)});
        require(range.strict->block(level, west) == fire && range.strict->block(level, east) == lit &&
                range.strict->block(level, diagonal) == lit, "distinct lit targets");
        add_potion(seed);
        range.options.data = potion_data(0, 0, 0, true);
        range.open(seed);
        range.step();
        require(range.strict->block(level, west) == blocks::air() && range.strict->block(level, east) == dark &&
                range.strict->block(level, diagonal) == lit, "only the orthogonal cells are reached");
    }
}

CIRCUIT_TEST("splash potion kills award experience at the feet once and respect the loot rule") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool loot : {true, false}) {
        for (auto kind : {EntityKind::cow, EntityKind::endermite}) {
            Range range(game);
            auto seed = range.step({SetDifficulty{2}, SetGameRule{"doMobLoot", loot ? 1 : 0},
                                    PlayerPresence{{17, 20}, {12.5, 64, 7.5}}, PlayerMode{{17, 20}, 1},
                                    place({4, 63, 7}, blocks::stone())});
            constexpr Vec3 feet{4.5, 64, 7.5};
            splash_body(seed, kind, feet);
            add_potion(seed, {4.5, 66.3, 7.5}, {0, -2.6, 0});
            range.options.data = potion_data(6, 1, 1);
            range.open(seed);
            const auto hit = range.step();
            const auto& entities = hit.level(level).entities;
            const bool mite = kind == EntityKind::endermite;
            require((mite ? entities.front().endermite().health : entities.front().animal_health()) == 0,
                    "one lethal direct hit");
            int sum{};
            for (const auto& e : entities) {
                if (e.kind != EntityKind::experience_orb) continue;
                require(e.position == feet && !e.tick_count, "reward at the feet before any motion");
                sum += e.orb().experience * e.orb().orbs;
            }
            require(loot ? sum >= (mite ? 3 : 1) && sum <= 3 : entities.size() == 1,
                    "cow gives one to three points and an endermite gives three");
            const auto seen = range.strict->events();
            const auto death = std::ranges::find(seen, TraceKind::animal_splash_hurt, &TraceRecord::kind);
            const auto burst = std::ranges::find(seen, TraceKind::splash_hit, &TraceRecord::kind);
            require(death < burst && burst != seen.end() && !death->b &&
                    (std::ranges::find(death, burst, TraceKind::entity_spawned, &TraceRecord::kind) != burst) == loot,
                    "death precedes the reward and the splash event");
            range.open(hit);
            require(range.step().next_entity_id == hit.next_entity_id, "no second roll after restore");
        }
    }
}

CIRCUIT_TEST("splash potion effects in the same tick preserve the protected hit and allow healing") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::endermite}) for (bool heal : {false, true}) {
            Range range(game);
            auto seed = splash_floor(range);
            auto& victim = splash_body(seed, kind, {5.5, 64, 7.5});
            const bool mite = kind == EntityKind::endermite;
            if (mite) victim.endermite().health = 7;
            else require(victim.set_animal_health(7, 3), "prior three-point hit with expired protection");
            add_potion(seed);
            add_potion(seed);
            auto data = potion_data(6, 1);
            // The effect belongs to the carried stack even when both bottles
            // arrive during the same turn.
            if (heal) {
                seed.level(level).entities.back().splash().thrown->projectile.components =
                    ComponentPatch::make(range.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
                data->splash_effects_of = [](const ItemStack& item) {
                    GameData::SplashEffects mix;
                    mix.effects.emplace_back(item.components.empty() ? 6 : 5, effects::Level{0, 1});
                    return mix;
                };
            }
            range.options.data = data;
            range.open(seed);
            const auto hit = range.step();
            const auto& body = hit.level(level).entities.front();
            const auto life = mite ? body.endermite().health : body.animal_health();
            require(life == (!heal ? 2 : !mite && range.bundle.protocol == 772 ? 6 : 5) &&
                    of_kind(range.strict->events(), TraceKind::animal_splash_hurt).size() == 1 &&
                    of_kind(range.strict->events(), TraceKind::splash_hit).size() == 2,
                    "the second damage is resisted but healing stacks with the first loss");
            auto restored = hit;
            add_potion(restored);
            range.open(restored);
            const auto next = range.step();
            const auto& again = next.level(level).entities.front();
            require((mite ? again.endermite().health : again.animal_health()) == life &&
                    of_kind(range.strict->events(), TraceKind::animal_splash_hurt).empty() &&
                    of_kind(range.strict->events(), TraceKind::splash_hit).size() == 1,
                    "restoring either result retains the original protection window");
            range.open(next);
        }
    }
}

WorldDump mite_range(Range& range, bool loot = true, bool player = false) {
    std::vector<CommandBody> commands{SetDifficulty{2}, SetGameRule{"doMobLoot", loot ? 1 : 0}};
    if (player) {
        commands.emplace_back(PlayerPresence{{17, 20}, {12.5, 64, 7.5}});
        commands.emplace_back(PlayerMode{{17, 20}, 1});
    }
    for (int x = 3; x <= 12; ++x) commands.emplace_back(place({x, 63, 7}, blocks::stone()));
    auto state = range.step(std::move(commands));
    auto& target = endermite(state, {4.5, 64, 7.5});
    target.on_ground = true;
    target.velocity.y = -.0784000015258789;
    return state;
}

CIRCUIT_TEST("endermite projectile contacts use one direct source and a separate bottle break") {
    constexpr Vec3 start{3.5, 64.15, 7.5}, speed{1.5, 0, 0};
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {EntityKind::arrow, EntityKind::snowball, EntityKind::egg, EntityKind::ender_pearl,
                          EntityKind::experience_bottle}) {
            Range range(game);
            auto state = mite_range(range);
            if (kind == EntityKind::arrow) plain_arrow(state, start, speed.x);
            else if (kind == EntityKind::snowball) snow(state, start, speed);
            else if (kind == EntityKind::egg) {
                auto& egg = falling_egg(state, 0x12345678ULL);
                egg.position = start;
                egg.velocity = speed;
            } else if (kind == EntityKind::ender_pearl) pearl(state, level, start, speed);
            else bottle(state, start, speed);
            range.open(state);
            state = range.step();
            const auto events = range.strict->events();
            const auto& body = state.level(level).entities.at(0);
            const auto& m = body.endermite();
            const auto hit = std::ranges::find(events, TraceKind::endermite_projectile_hurt, &TraceRecord::kind);
            require(of_kind(events, TraceKind::animal_arrow_hurt).empty() &&
                    of_kind(events, TraceKind::animal_snowball_hit).empty(), "never a livestock record");
            if (kind == EntityKind::experience_bottle) {
                const auto popped = of_kind(events, TraceKind::bottle_hit);
                require(hit == events.end() && popped.size() == 1 && popped.front().c == 1 &&
                        !m.hurt_time && m.health == 8 && body.velocity == Vec3{0, -.0784000015258789, 0},
                        "the bottle connects without a wound");
                continue;
            }
            const auto loss = kind == EntityKind::arrow ? 3U : 0U;
            require(hit != events.end() && hit - events.begin() >= 2 && hit->a == 1 && hit->b == 8 - loss && hit->c == 8 &&
                    hit->pos == BlockPos{4, 64, 7} && hit[-2].kind == TraceKind::animal_arrow_sound &&
                    hit[-2].a == 1 && hit[-2].c == (512ULL << 32) && hit[-1].kind == TraceKind::player_arrow_source &&
                    hit[-1].a == 17 && hit[-1].b == 20 && hit[-1].c == 2, "location, owner, victim");
            require(m.health == 8 - loss && m.hurt_time == 10 && m.activity.last_hit == loss &&
                    body.velocity == Vec3{.4f, .36080000519752503, 0} && body.on_ground,
                    "a grounded body receives the contact impulse");
            range.open(state);
            state = range.step();
            const auto& moved = state.level(level).entities.at(0);
            require(moved.endermite().hurt_time == 9 && !moved.on_ground &&
                    moved.velocity == Vec3{.2184000286221508, .2751840104494096, 0},
                    "ground friction then gravity on the next turn");
        }
}

CIRCUIT_TEST("a protected endermite absorbs only stronger projectiles and the rest still retire or bounce") {
    constexpr Vec3 start{3.5, 64.15, 7.5};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool first : {false, true}) {
        for (double speed : {0., 1.5, 2.}) {
            Range range(game);
            auto state = mite_range(range);
            if (first) plain_arrow(state, start, 1.5);
            else snow(state, start);
            if (speed) plain_arrow(state, start, speed);
            else snow(state, start);
            range.open(state);
            state = range.step();
            const auto& list = state.level(level).entities;
            const auto& m = list.at(0).endermite();
            const auto hits = of_kind(range.strict->events(), TraceKind::endermite_projectile_hurt);
            const bool accepted = speed > (first ? 1.5 : 0.);
            const bool bounce = first && speed == 1.5;
            const auto loss = static_cast<unsigned>(std::max(first ? 3. : 0., 2 * speed));
            require(m.health == 8 - loss && m.activity.last_hit == loss && m.hurt_time == 10 &&
                    list.at(0).velocity == Vec3{.4f, .36080000519752503, 0} && hits.size() == 1U + accepted,
                    "one impulse and only the damage difference");
            require(list.size() == 1U + bounce && (!bounce || (list.at(1).kind == EntityKind::arrow &&
                    list.at(1).velocity.x < 0)), "equal arrow bounces, weak throws break");
            if (accepted) {
                const auto sounds = of_kind(range.strict->events(), TraceKind::animal_arrow_sound);
                require(sounds.size() == 2 && (sounds.back().c & 1024U) && hits.back().b == 8 - loss &&
                        hits.back().c == (first ? 5U : 8U), "stronger arrow has a guarded contact");
            }
        }
    }
}

CIRCUIT_TEST("a fatal arrow awards one three-point orb at the endermite before removal") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool loot : {true, false}) {
        Range range(game);
        auto state = mite_range(range, loot, true);
        plain_arrow(state, {3.5, 64.15, 7.5}, 4.1);
        range.open(state);
        state = range.step();
        const auto& actors = state.level(level).entities;
        const auto events = range.strict->events();
        const auto hit = std::ranges::find(events, TraceKind::endermite_projectile_hurt, &TraceRecord::kind);
        require(hit != events.end() && !hit->b && hit->c == 8 && hit - events.begin() >= 2 && (hit[-2].c & 256U) &&
                !actors.at(0).endermite().health && !actors.at(0).endermite().death_time &&
                actors.size() == 1U + loot, "mortal wound on an already advanced target");
        if (loot) {
            const auto& orb = actors.at(1);
            require(orb.kind == EntityKind::experience_orb && orb.orb().experience == 3 && orb.orb().orbs == 1 &&
                    orb.position == Vec3{4.5, 64, 7.5} && !orb.tick_count &&
                    events.end() - hit > 1 && hit[1].kind == TraceKind::entity_spawned && hit[1].a == orb.id.value,
                    "one immediate orb after the hit");
        }
        range.open(state);
        for (int i = 1; i <= 20; ++i) {
            state = range.step();
            require(of_kind(range.strict->events(), TraceKind::entity_spawned).empty(), "the corpse gives no extra reward");
        }
        require(state.level(level).entities.size() == static_cast<std::size_t>(loot), "remove only the corpse");
    }
}

CIRCUIT_TEST("endermite arrow fire keeps the guarded opening pulse and a later wet turn puts it out") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = mite_range(range);
        plain_arrow(state, {3.5, 64.15, 7.5}, 1.5);
        state.level(level).entities.back().arrow().fire = 80;
        range.open(state);
        state = range.step();
        require(state.level(level).entities.at(0).endermite().activity.arrow_fire == 100, "new five-second burn");
        for (int i = 1; i <= 21; ++i) {
            if (i == 1 || i == 21) range.open(state);
            state = range.step();
            const auto& m = state.level(level).entities.at(0).endermite();
            const auto burns = of_kind(range.strict->events(), TraceKind::animal_arrow_burn);
            require(m.activity.arrow_fire == 100 - i && m.health == (i < 21 ? 5 : 4) &&
                    m.hurt_time == (i < 21 ? std::max(0, 10 - i) : 9) &&
                    burns.size() == static_cast<std::size_t>(i == 21), "one pulse after protection");
        }
        const auto pos = block_of(state.level(level).entities.at(0).position);
        state = range.step({place(pos, blocks::water_source())});
        require(!state.level(level).entities.at(0).endermite().activity.arrow_fire, "water clears the clock");
    }
}

CIRCUIT_TEST("the two measured endermite approaches retain their distinct ground acceleration across reload") {
    constexpr PlayerKey target{17, 20};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        const bool old = range.bundle.protocol == 769;
        std::vector<CommandBody> floor{SetDifficulty{2}, PlayerPresence{target, {1.5, 64, 7.5}}, PlayerMode{target, 0}};
        for (int x = 0; x <= 11; ++x) floor.emplace_back(place({x, 63, 7}, blocks::stone()));
        auto state = range.step(std::move(floor));
        auto& body = endermite(state, {10.5, 64, 7.5}, target);
        body.endermite().yaw = 90;
        body.on_ground = true;
        body.velocity.y = -.0784000015258789;
        for (int turn = 1; turn <= 30; ++turn) {
            if (turn == 1 || turn == 2 || turn == 6 || turn == 16) range.open(state);
            state = range.step();
            const auto& e = state.level(level).entities.at(0);
            require(e.endermite().activity.target == target && e.on_ground && e.position.y == 64 &&
                    e.velocity.y == -.0784000015258789 && of_kind(range.strict->events(), TraceKind::endermite_attack).empty(),
                    "approach on the same floor");
            if (turn == 1) {
                const auto x = old ? 10.438749998807907 : 10.4375;
                const auto z = old ? 7.500005872270481 : 7.500005992112619;
                require(e.position == Vec3{x, 64, z} && e.velocity.x == (old ? -.0334425045353175 : -.03412500396370888) &&
                        std::abs(e.endermite().pitch + 9.400386f) < .0001f, "first measured step and eye angle");
            } else if (turn == 2) {
                require(e.position.x == (old ? 10.344057493080497 : 10.340874996036291), "saved steering");
            } else if (turn == 30) {
                require(e.position.x == (old ? 6.614893461315654 : 6.5356056499290585) &&
                        e.velocity.x == (old ? -.07366191359099505 : -.0751652164870738), "thirty consecutive moves");
            }
        }
    }
}

CIRCUIT_TEST("an endermite bite rechecks guard, difficulty and the direction of the attacking body") {
    constexpr PlayerKey victim{17, 20};
    constexpr Vec3 feet{5.5, 64, 2.5}, enemy{5.5, 64, 3.3};
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto [difficulty, raised, away, stale] :
             {std::tuple{1, false, false, false}, {2, false, false, false}, {3, false, false, false},
              {2, true, false, false}, {3, true, false, false}, {2, true, true, false}, {2, true, false, true}}) {
            Range range(game);
            auto state = range.step({SetDifficulty{static_cast<std::uint8_t>(difficulty)},
                                     place({5, 63, 2}, blocks::stone()), place({5, 63, 3}, blocks::stone()),
                                     PlayerPresence{victim, feet}, PlayerMode{victim, 0},
                                     SetPlayerSlot{victim, 45, {items::shield, 1}}});
            endermite(state, enemy, victim);
            range.open(state);
            std::vector<CommandBody> actions{PlayerMove{victim, feet, away ? 180.f : 0.f, 0, true}};
            if (raised) actions.emplace_back(PlayerShield{victim, 45});
            if (stale) actions.emplace_back(SetPlayerSlot{victim, 45, {items::stick, 1}});
            state = range.step(std::move(actions));
            const bool blocked = raised && !away && !stale;
            const auto events = range.strict->events();
            const auto at = std::ranges::find(events, TraceKind::endermite_attack, &TraceRecord::kind);
            require(at != events.end() && events.end() - at >= 3 && at->pos == block_of(enemy) &&
                    at->a == 1 && at->b == victim.hi && at->c == victim.lo &&
                    at[1].kind == TraceKind::player_hurt && at[1].a == victim.hi && at[1].b == victim.lo &&
                    (at[1].c & 255) == static_cast<unsigned>(Harm::mob_attack) &&
                    bool(at[1].c & hurt_event::blocked) == blocked && bool(at[1].c & hurt_event::fresh) != blocked &&
                    (at[1].c & hurt_event::impulse) && at[2].kind == TraceKind::player_impulse,
                    "one hostile source and one adjacent player reaction");
            const auto inv = range.strict->player(victim).value();
            require(inv.avatar->living.health == (blocked ? 20 : difficulty == 3 ? 17 : 18) &&
                    inv.slots[45].damage == (blocked && difficulty == 3 ? 4 : 0) &&
                    state.level(level).entities.at(0).endermite().activity.attack_delay == 20,
                    "normal and easy bites cost two, hard costs three");
            const auto v = Vec3{bits_double(at[2].a), bits_double(at[2].b), bits_double(at[2].c)};
            require(v.x == 0 && static_cast<int>(v.y * 8000) == (blocked ? 2508 : 2201) &&
                    static_cast<int>(v.z * 8000) == (blocked ? -655 : -1747),
                    "the first visible movement includes the player's own step");
            if (!blocked) require(v.y == .2751840104494096 && v.z == -.2184000286221508, "bare contact motion");
            range.open(state);
            range.step();
            require(of_kind(range.strict->events(), TraceKind::endermite_attack).empty(), "restored attack cooldown");
        }
}

CIRCUIT_TEST("endermite bites need a reachable living target and retain a twenty-turn interval") {
    constexpr PlayerKey victim{17, 20};
    constexpr Vec3 feet{5.5, 64, 2.5}, enemy{5.5, 64, 3.3};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({SetDifficulty{2}, SetGameRule{"naturalRegeneration", 0},
                                 PlayerPresence{victim, feet}, PlayerMode{victim, 2, true},
                                 place({5, 63, 2}, blocks::stone()), place({5, 63, 3}, blocks::stone())});
        endermite(state, enemy);
        for (int i = 0; i <= 20; ++i) {
            auto& body = state.level(level).entities.at(0);
            body.position = enemy;
            body.velocity = {};
            range.open(state);
            state = range.step();
            const auto found = of_kind(range.strict->events(), TraceKind::endermite_attack);
            require(found.size() == unsigned(i == 0 || i == 20), "deterministic acquisition and attack interval");
        }
        require(range.strict->player(victim)->avatar->living.health == 16, "two adventure hits");
        state = range.step({PlayerMode{victim, 1}});
        require(state.level(level).entities.at(0).endermite().activity.target == PlayerKey{}, "creative releases the target");
        state = range.step({PlayerMode{victim, 0}, place({5, 64, 3}, blocks::glass())});
        auto& body = state.level(level).entities.at(0);
        body.position = {5.5, 64, 4.3};
        body.endermite().activity = {};
        body.own_random = 0;
        range.open(state);
        state = range.step();
        require(state.level(level).entities.at(0).endermite().activity.target == PlayerKey{},
                "a glass obstacle prevents acquisition");
    }
}

CIRCUIT_TEST("endermite melee compares the expanded horizontal faces and requires vertical overlap and sight") {
    constexpr PlayerKey target{17, 20};
    constexpr Vec3 feet{1.5, 64, 7.5};
    struct Sample { Vec3 position; bool connects; bool wall{}; };
    constexpr Sample samples[]{
        {{2.828125, 64, 7.5}, true}, {{2.83, 64, 7.5}, false},
        {{2.8282, 64, 7.5}, true}, {{2.8283300000000002, 64, 7.5}, false},
        {{2.8282856634137614, 64, 7.5}, true}, {{2.828285663413762, 64, 7.5}, false},
        {{2.825, 64, 8.825}, true}, {{1.5, 64, 8.825}, true}, {{1.5, 64, 8.85}, false},
        {{2.4, 65.78, 7.5}, true}, {{2.4, 65.8, 7.5}, false},
        {{2.8, 64, 7.5}, true}, {{2.8, 64, 7.5}, false, true},
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const auto& sample : samples) {
        Range range(game);
        auto state = range.step({SetDifficulty{2}, PlayerPresence{target, feet}, PlayerMode{target, 0}});
        endermite(state, sample.position, target);
        range.open(state);
        std::vector<CommandBody> actions;
        if (sample.wall) actions.emplace_back(place({2, 65, 7}, blocks::glass()));
        range.step(std::move(actions));
        const auto attacks = of_kind(range.strict->events(), TraceKind::endermite_attack);
        require(attacks.size() == static_cast<std::size_t>(sample.connects) &&
                range.strict->player(target)->avatar->living.health == (sample.connects ? 18.f : 20.f),
                "the box and the eye ray must both reach the live player");
    }
}

CIRCUIT_TEST("arrow fire can finish a wounded endermite after a reload but immersion prevents the pulse") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool wet : {false, true}) {
        Range range(game);
        auto state = mite_range(range, true, true);
        state.level(level).entities.at(0).endermite().health = 4;
        plain_arrow(state, {3.5, 64.15, 7.5}, 1.5);
        state.level(level).entities.back().arrow().fire = 80;
        range.open(state);
        state = range.step();
        require(state.level(level).entities.at(0).endermite().health == 1, "contact leaves one point");
        for (int turn = 0; turn < 20; ++turn) {
            std::vector<CommandBody> inputs;
            if (!turn && wet) inputs.emplace_back(place({4, 64, 7}, blocks::water_source()));
            state = range.step(std::move(inputs));
        }
        const auto& target = state.level(level).entities.at(0);
        const auto at = target.position;
        require(target.endermite().health == 1 && target.endermite().activity.arrow_fire == (wet ? 0 : 80),
                "only the dry target keeps its pending pulse");
        range.open(state);
        state = range.step();
        const auto& actors = state.level(level).entities;
        const auto events = range.strict->events();
        const auto hit = std::ranges::find(events, TraceKind::animal_arrow_burn, &TraceRecord::kind);
        if (wet) {
            require(hit == events.end() && actors.size() == 1 && actors.at(0).endermite().health == 1,
                    "there is no delayed damage after water");
        } else {
            require(hit != events.end() && hit != events.begin() && hit[-1].kind == TraceKind::animal_arrow_sound &&
                    (hit[-1].c & 256U) && hit->a == 1 && !hit->b && hit->c == 1 &&
                    events.end() - hit > 1 && hit[1].kind == TraceKind::entity_spawned && actors.size() == 2 &&
                    !actors.at(0).endermite().health && actors.at(1).kind == EntityKind::experience_orb &&
                    actors.at(1).orb().experience == 3 && actors.at(1).position == at,
                    "award the orb once at the position of the lethal pulse");
        }
    }
}

CIRCUIT_TEST("a force-loaded endermite despawns strictly beyond the nearest player's 128-block radius") {
    constexpr PlayerKey observer{17, 20};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        range.step({ticket(3, {8, 0}, 0)});
        auto state = range.step({SetDifficulty{2}, PlayerPresence{observer, {129.5, 64, 2.5}}, PlayerMode{observer, 1}});
        endermite(state, {1.5, 64, 2.5});
        range.open(state);
        state = range.step();
        require(state.level(level).entities.size() == 1, "128 is inclusive");
        range.open(state);
        state = range.step({PlayerPresence{observer, {129.6, 64, 2.5}}});
        require(state.level(level).entities.empty() && of_kind(range.strict->events(), TraceKind::entity_removed).size() == 1,
                "a force ticket alone does not prevent despawn");
    }
}

CIRCUIT_TEST("an endermite falls from rest and expires on its 2400th active turn") {
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto host : {level, DimensionId::the_nether, DimensionId::the_end}) {
            Range range(game);
            if (host != level) range.step({ticket(3, {}, 1)}, host);
            auto state = range.step({SetDifficulty{2}, place({5, 63, 2}, blocks::stone())}, host);
            auto& fresh = state.level(host).entities.emplace_back(EntityKind::endermite);
            fresh.assign_spawn_id({state.next_entity_id++});
            fresh.uuid = {99, fresh.id.value};
            fresh.position = {5.5, 64.5, 2.5};
            fresh.seeded = true;
            fresh.own_random = 412;
            fresh.endermite().yaw = -127;
            fresh.endermite().pitch = 29;
            fresh.endermite().lifetime = 2392;
            range.open(state);
            constexpr double speed[] = {-.0784000015258789, -.1552320045166016, -.230527368912964,
                                        -.30431682745754424, -.0784000015258789, -.0784000015258789, -.0784000015258789};
            constexpr double falls[] = {0, .0784f, .233632f, .46415937f, 0, 0, 0};
            double y = 64.5;
            for (unsigned i = 0; i != 7; ++i) {
                if (i) y = std::max(64., y + speed[i - 1]);
                state = range.step();
                const auto& e = state.level(host).entities.at(0);
                require(e.kind == EntityKind::endermite && e.position == Vec3{5.5, y, 2.5} &&
                        e.velocity == Vec3{0, speed[i], 0} && e.on_ground == (i >= 4) &&
                        e.fall_distance == falls[i] && e.last_tick == state.time && e.tick_count == i + 1 &&
                        e.endermite().lifetime == 2393 + i && e.endermite().pitch == 0 &&
                        e.endermite().yaw == -127 && e.own_random == 412, "observed free fall and grounded clock");
                if (i == 2 || i == 6) range.open(state);
            }
            const auto before = state;
            state = range.step();
            require(state.level(host).entities.empty() && of_kind(range.strict->events(), TraceKind::entity_removed).size() == 1,
                    "expires after the last saved turn");
            state = before;
            state.level(host).entities.front().endermite().lifetime = 0;
            range.open(state);
            state = range.step({SetDifficulty{0}});
            require(state.level(host).entities.empty(), "peaceful removes a newborn on its first turn");
        }
}

CIRCUIT_TEST("a pearl spawns an endermite at the old coordinates in the arrival level") {
    constexpr PlayerKey owner{17, 20};
    constexpr Vec3 to{8.75, 64.5, 4.25}, from{9.25, -60, 9.75};
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto host : {level, DimensionId::the_nether, DimensionId::the_end})
            for (auto [enabled, chance, spawn] : {std::tuple{true, 0ULL, true}, {false, 0ULL, false},
                                                 {true, 1ULL << 47, false}}) {
                Range range(game);
                range.step({SetDifficulty{2}, PlayerPresence{owner, from}, PlayerMode{owner, 1},
                            SetGameRule{"doMobSpawning", enabled ? 1 : 0}});
                if (host != level) range.step({ticket(3, {}, 0)}, host);
                auto state = range.step({place({10, 64, 4}, blocks::stone())}, host);
                auto& a = *state.players.at(0).avatar;
                a.yaw = -127;
                a.pitch = 29;
                pearl(state, host, to, {1.5, 0, 0}).own_random = chance;
                range.open(state);
                state = range.step();
                const auto& events = range.strict->events();
                const auto& dest = state.level(host);
                require(dest.entities.size() == unsigned(spawn) && dest.presences.at(0).position == to &&
                        of_kind(events, TraceKind::pearl_arrival).size() == 1 &&
                        of_kind(events, TraceKind::entity_spawned).size() == unsigned(spawn) &&
                        (host == level || state.level(level).entities.empty()), "only an eligible landing may spawn");
                if (!spawn) continue;
                const auto hit = std::ranges::find(events, TraceKind::pearl_hit, &TraceRecord::kind);
                require(hit != events.end() && events.end() - hit >= 5 &&
                        hit[1].kind == TraceKind::entity_spawned && hit[1].dimension == host &&
                        hit[1].pos == block_of(from) && hit[1].a == 2 &&
                        hit[2].kind == TraceKind::entity_spawn_position && hit[3].kind == TraceKind::entity_spawn_velocity &&
                        hit[4].kind == TraceKind::pearl_arrival, "the complete birth precedes arrival");
                const auto& born = dest.entities.at(0);
                require(born.kind == EntityKind::endermite && born.position == from && born.velocity == Vec3{} &&
                        !born.tick_count && !born.endermite().lifetime && born.endermite().yaw == -127 &&
                        born.endermite().pitch == 29 && born.endermite().health == 8 &&
                        range.strict->appearance(host, born.id) == born, "birth has no movement turn");
                range.open(state);
                state = range.step();
                const auto& next = state.level(host).entities.at(0);
                require(next.endermite().lifetime == 1 && next.velocity.y == -.0784000015258789 &&
                        of_kind(range.strict->events(), TraceKind::entity_spawned).empty(), "a single child survives restore");
            }
}

CIRCUIT_TEST("a flying pearl holds new columns in its own level and lets old tickets expire") {
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto host : {level, DimensionId::the_nether, DimensionId::the_end}) {
            Range range(game);
            constexpr PlayerKey owner{17, 20};
            range.step({PlayerPresence{owner, {1.5, 64, 1.5}}});
            auto state = range.step({ticket(3, {100, 0}, 0)}, host);
            Vec3 pos{1613.5, 200.25, .5};
            Vec3 v{1.5, .03, 0};
            const auto saved = pearl(state, host, pos, v).uuid;
            const auto start = state.time;
            for (int i = 1; i <= 43; ++i) {
                if (i == 1 || i == 3 || i == 20 || i == 42) range.open(state);
                state = i == 2 ? range.step({RemoveTicket{3}}, host) : range.step();
                constexpr double drag = .99f;
                v = {v.x * drag, (v.y - .03) * drag, v.z * drag};
                pos = {pos.x + v.x, pos.y + v.y, pos.z + v.z};
                const auto& shot = state.level(host).entities.at(0);
                const auto live = pearl_tickets(state);
                require(shot.kind == EntityKind::ender_pearl && shot.uuid == saved && shot.id.value == 1 &&
                        shot.tick_count == static_cast<unsigned>(i) && shot.position == pos && shot.velocity == v &&
                        shot.own_random == 6809 && shot.ender_pearl().thrown->left_owner && !live.empty(),
                        "a remote pearl advances exactly once per active turn");
                const auto current = chunk_of(block_of(pos));
                const auto count = [&](int x) {
                    return std::ranges::count_if(live, [&](const Ticket& t) {
                        return t.dimension == host && t.center == ChunkPos{x, 0} && !t.radius && t.level == 31;
                    });
                };
                require(count(current.x) == 1 && count(100) == (i < 42) && count(101) == (i >= 2 && i < 43),
                        "hold the destination while the source expires");
                if (i == 1) require(live[0].expires == start + 42, "first column deadline");
                if (i == 2) require(shot.ender_pearl().ticket_delay == 40 && live.size() == 2,
                                    "renew immediately on a boundary");
            }
        }
}

CIRCUIT_TEST("a stationary pearl renews on its fortieth turn even after checkpoint recovery") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({PlayerPresence{{17, 20}, {1.5, 64, 1.5}}});
        pearl(state, level, {8.5, 200.25, .5}, {});
        const auto start = state.time;
        for (int i = 1; i <= 41; ++i) {
            if (i == 1 || i == 39 || i == 40) range.open(state);
            state = range.step();
            const auto& live = state.level(level).entities.at(0);
            const auto tickets = pearl_tickets(state);
            require(tickets.size() == 1 && tickets[0].expires == start + (i < 40 ? 42 : 81) &&
                    live.ender_pearl().ticket_delay == 39 - (i - 1) % 39, "one owner renewal deadline");
        }
    }
}

CIRCUIT_TEST("a pearl that entered another column renews there a turn later than one at rest") {
    // Both official servers (recording pearlA): the hold of a column a pearl
    // flew into lasted 81 ticks after the first renewal, 120 after the second.
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({PlayerPresence{{17, 20}, {1.5, 64, 1.5}}});
        pearl(state, level, {15.8, 200.25, .5}, {.3, 0, 0});
        const auto start = state.time;
        for (int i = 1; i <= 41; ++i) {
            if (i == 1 || i == 2 || i == 41) range.open(state);
            state = range.step();
            const auto& live = state.level(level).entities.at(0);
            require(chunk_of(block_of(live.position)) == ChunkPos{1, 0}, "it stays in the second column");
            const auto tickets = pearl_tickets(state);
            const auto held = std::ranges::find(tickets, ChunkPos{1, 0}, &Ticket::center);
            require(held != tickets.end() && held->expires == start + (i < 41 ? 42 : 82) &&
                    live.ender_pearl().ticket_delay == (i < 41 ? 41 - i : 39), "the first renewal after 40 turns");
        }
    }
}

CIRCUIT_TEST("a pearl checks owner death at the next turn even in another dimension") {
    constexpr PlayerKey owner{17, 20};
    constexpr auto host = DimensionId::the_nether;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const bool vanish : {true, false}) {
        Range range(game);
        range.step({PlayerPresence{owner, {1.5, 64, 1.5}}, PlayerMode{owner, 0},
                    SetGameRule{"enderPearlsVanishOnDeath", vanish ? 1 : 0}});
        auto state = range.step({ticket(3, {}, 0)}, host);
        const auto saved = pearl(state, host, {8.5, 130.25, 1.5}, {0, 0, 1.5}).uuid;
        range.open(state);
        state = range.step();
        require(state.level(host).entities.at(0).tick_count == 1, "first turn");
        range.open(state);
        state = range.step({PlayerHurt{owner, 1000, static_cast<std::uint8_t>(Harm::kill)}});
        require(range.strict->player(owner)->avatar->living.dead && state.level(host).entities.empty() == vanish &&
                of_kind(range.strict->events(), TraceKind::pearl_hit).empty(), "death alone causes no impact");
        range.open(state);
        state = range.step({PlayerRespawn{owner, {1.5, 64, 1.5}}});
        require(!range.strict->player(owner)->avatar->living.dead && state.level(host).entities.empty() == vanish,
                "respawn cannot create a replacement");
        if (!vanish) require(state.level(host).entities.at(0).uuid == saved &&
                             state.level(host).entities.at(0).tick_count == 3, "continued after respawn");
    }
}

CIRCUIT_TEST("animal contact precedes a pearl landing while an absent owner receives no ticket") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step();
        snow_target(state, EntityKind::cow).position.x = 4.25;
        pearl(state, level, {1.5, 64.5, 1.5}, {1.5, 0, 0});
        range.open(state);
        state = range.step();
        require(pearl_tickets(state).empty() && state.level(level).entities.size() == 2,
                "a missing owner supplies no loading ticket");
        range.open(state);
        state = range.step();
        const auto events = range.strict->events();
        const auto hit = std::ranges::find(events, TraceKind::pearl_hit, &TraceRecord::kind);
        const auto& body = state.level(level).entities.front();
        require(hit != events.end() && hit - events.begin() >= 3 && hit->a == 2 && hit->b == 17 && hit->c == 20 &&
                std::prev(hit)->kind == TraceKind::animal_snowball_hit && std::prev(hit)->b == std::prev(hit)->c &&
                std::prev(hit, 2)->kind == TraceKind::player_arrow_source && std::prev(hit, 2)->c == 2 &&
                body.animal().snow_contact == 10 && body.velocity.x == .4f && !body.animal().injury.active() &&
                state.level(level).entities.size() == 1 && of_kind(events, TraceKind::snowball_hit).empty(),
                "impulse, landing and retirement");
    }
}



CIRCUIT_TEST("a pearl moves the owner to the last free position before resolving damage in the destination") {
    constexpr PlayerKey owner{17, 20};
    constexpr Vec3 to{8.75, 64.5, 4.25};
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto host : {level, DimensionId::the_nether, DimensionId::the_end})
            for (const auto& [mode, damage, hp] :
                 {std::tuple{0, 1, 15.f}, {2, 1, 15.f}, {1, 1, 20.f}, {0, 0, 20.f}}) {
                Range range(game);
                range.step({PlayerPresence{owner, {1.5, 64, 1.5}, false, true, 2},
                            PlayerMode{owner, static_cast<std::uint8_t>(mode), mode == 2}, SetGameRule{"fallDamage", damage}});
                if (host != level) range.step({ticket(3, {}, 0)}, host);
                auto state = range.step({place({10, 64, 4}, blocks::stone())}, host);
                pearl(state, host, to, {1.5, 0, 0});
                range.open(state);
                state = range.step();
                const auto a = *range.strict->player(owner)->avatar;
                const auto& dest = state.level(host);
                require(a.game_mode == mode && a.dimension == host && a.position == to && !a.on_ground && a.fall_distance == 0. &&
                        a.living.health == hp && dest.entities.empty() && dest.presences.size() == 1 &&
                        dest.presences.front() == Presence{owner, to, false, 2} &&
                        (host == level || state.level(level).presences.empty()), "relocate once, preserve hotbar slot");
                const auto& events = range.strict->events();
                const auto hits = of_kind(events, TraceKind::pearl_hit);
                const auto moved = of_kind(events, TraceKind::pearl_arrival);
                const auto hurt = of_kind(events, TraceKind::player_hurt);
                require(hits.size() == 1 && hits[0].pos.x == 10 && moved.size() == 1 && moved[0].dimension == host &&
                        moved[0].pos == block_of(to) && moved[0].a == double_bits(to.x) && moved[0].b == double_bits(to.y) &&
                        moved[0].c == double_bits(to.z) && hurt.size() == static_cast<unsigned>(hp < 20.f) &&
                        (hurt.empty() || (hurt[0].dimension == host && hurt[0].pos == block_of(to) &&
                         (hurt[0].c & 255) == static_cast<unsigned>(Harm::ender_pearl))), "impact, arrival and injury");
                range.open(state);
                range.step();
                require(of_kind(range.strict->events(), TraceKind::pearl_arrival).empty(), "no second landing");
            }
}

CIRCUIT_TEST("a lethal pearl records the destination and retires both presences across recovery") {
    constexpr PlayerKey owner{17, 20};
    constexpr Vec3 to{8.75, 64.5, 4.25};
    constexpr auto host = DimensionId::the_nether;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        range.step({PlayerPresence{owner, {1.5, 64, 1.5}}, PlayerMode{owner, 0}, SetGameRule{"keepInventory", 1},
                    SetGameRule{"naturalRegeneration", 0}, PlayerHurt{owner, 16, static_cast<std::uint8_t>(Harm::magic)}});
        range.step({ticket(3, {}, 0)}, host);
        for (int i = 0; i < 10; ++i) range.step();
        auto state = range.step({place({10, 64, 4}, blocks::stone())}, host);
        require(range.strict->player(owner)->avatar->living.health == 4 &&
                of_kind(range.strict->events(), TraceKind::command_rejected).empty(), "low health and loaded wall");
        pearl(state, host, to, {1.5, 0, 0});
        range.open(state);
        state = range.step();
        const auto a = *range.strict->player(owner)->avatar;
        require(a.living.dead && a.dimension == host && a.last_death == DeathLocation{host, block_of(to)} &&
                state.level(host).presences.empty() && state.level(level).presences.empty() &&
                state.level(host).entities.empty(), "death follows arrival");
        range.open(state);
        require(range.strict->player(owner)->avatar == a, "death survives restore");
    }
}
CIRCUIT_TEST("a disconnected pearl moves into player data and rejoins in its original level with a new ID") {
    constexpr PlayerKey owner{17, 20};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto host : {level, DimensionId::the_nether, DimensionId::the_end}) {
        Range range(game);
        range.step({PlayerPresence{owner, {1.5, 64, 1.5}}, PlayerPresence{{23, 37}, {2.5, 64, 1.5}}});
        auto state = range.step({ticket(3, {70, 0}, 0)}, host);
        auto& flying = pearl(state, host, {1121.5, 200, 1.5}, {.375, .125, .25});
        flying.ender_pearl().thrown->projectile = named(items::ender_pearl, 1, "mine", 0, range.bundle.protocol);
        const auto uuid = flying.uuid;
        range.open(state);
        state = range.step();
        const auto prior = state.level(host).entities.at(0);
        const auto saved = SavedPearl::save(prior, host);
        const auto first = range.admit({PlayerPresence{owner, {}, false, false}});
        (void)range.strict->apply_command_prefix(first);
        (void)range.oracle->apply_command_prefix(first);
        require(range.strict->entity_occupied(uuid) && range.oracle->entity_occupied(uuid), "held across command groups");
        state = range.step({RemoveTicket{3}}, host);
        const auto gone = of_kind(range.strict->events(), TraceKind::entity_removed);
        require(state.level(host).entities.empty() && gone.size() == 1 && gone.front().a == prior.id.value &&
                gone.front().dimension == host && gone.front().b == static_cast<std::uint64_t>(RemovalReason::unloaded) &&
                range.strict->player(owner)->pearls == std::vector{saved}, "only the player retains this flight");
        range.open(state);
        state = range.step({PlayerPresence{{uuid.high, uuid.low}, {1.5, 64, 1.5}}});
        require(of_kind(range.strict->events(), TraceKind::command_rejected).size() == 1 &&
                range.strict->entity_occupied(uuid) && range.oracle->entity_occupied(uuid), "a player may not claim this UUID");
        for (int n = 0; n < 43; ++n) state = range.step();
        require(pearl_tickets(state).empty() && state.level(host).entities.empty() &&
                range.strict->player(owner)->pearls == std::vector{saved}, "original ticket expires while offline");
        range.open(state);
        const auto next = state.next_entity_id;
        state = range.step({PlayerResume{owner, 0}});
        const auto resumed = state.level(host).entities.at(0);
        const auto spawned = of_kind(range.strict->events(), TraceKind::entity_spawned);
        require(resumed.id.value == next && next != prior.id.value && resumed.uuid == uuid &&
                resumed.own_random == saved.own_random && resumed.ender_pearl().thrown->owner == owner &&
                resumed.ender_pearl().thrown->projectile == saved.projectile && range.strict->player(owner)->pearls.empty() &&
                !state.has_saved_pearls() && pearl_tickets(state).size() == 1 && spawned.size() == 1 &&
                spawned[0].a == next && spawned[0].dimension == host, "new appearance in the original level");
        range.open(state);
        for (int i = 0; i < 4 && !state.level(host).entities.at(0).tick_count; ++i) state = range.step();
        const auto& active = state.level(host).entities.at(0);
        const Vec3 expected{saved.velocity.x * .99f, (saved.velocity.y - .03) * .99f, saved.velocity.z * .99f};
        require(active.tick_count == 1 && active.id.value == next && active.velocity == expected &&
                active.position == Vec3{saved.position.x + expected.x, saved.position.y + expected.y, saved.position.z + expected.z},
                "continued from the same position and motion");
    }
}

CIRCUIT_TEST("pearl returns preserve flight order across levels and wait for the last connection command") {
    constexpr PlayerKey owner{17, 20};
    constexpr PlayerPresence leave{owner, {}, false, false};
    constexpr auto end = DimensionId::the_end;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        range.step({PlayerPresence{owner, {2, 66, 1}}});
        auto state = range.step({ticket(3, {}, 0)}, end);
        const auto first = pearl(state, end, {8, 127, 1}, {}).uuid;
        const auto second = pearl(state, level, {9, 116, 1}, {}).uuid;
        const auto peer = pearl(state, end, {11, 145, 1}, {}).uuid;
        state.level(end).entities.back().ender_pearl().thrown->owner = {9, 71};
        range.open(state);
        state = range.step({leave, PlayerResume{owner, 0}, leave});
        const auto offline = range.strict->player(owner)->pearls;
        require(offline.size() == 2 && offline.front().uuid == first && offline.back().uuid == second &&
                state.next_entity_id == 4 && state.level(level).entities.empty() &&
                state.level(end).entities.size() == 1 && state.level(end).entities.front().uuid == peer &&
                of_kind(range.strict->events(), TraceKind::entity_spawned).empty(), "no transition for the other owner");
        range.open(state);
        state = range.step({PlayerPresence{owner, {2, 66, 1}}, PlayerResume{owner, 0}});
        require(!state.has_saved_pearls() && state.next_entity_id == 6 &&
                state.level(end).entities.at(1).id.value == 4 && state.level(end).entities.at(1).uuid == first &&
                state.level(level).entities.at(0).id.value == 5 && state.level(level).entities.at(0).uuid == second,
                "reactivate once in the player's original list order");
        state = range.step({PlayerPresence{owner, {3, 64, 2}}}, end);
        require(!state.has_saved_pearls() && state.next_entity_id == 6 &&
                of_kind(range.strict->events(), TraceKind::entity_removed).empty(), "ordinary level transfer keeps both flights");
    }
}

CIRCUIT_TEST("a pearl held by a remote owner continues beyond the level idle window") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        constexpr auto nether = DimensionId::the_nether;
        range.step({PlayerPresence{{17, 20}, {1.5, 64, 1.5}}});
        auto state = range.step({ticket(3, {50, 0}, 0)}, nether);
        pearl(state, nether, {800.5, 1700, .5}, {.001, 0, 0});
        range.open(state);
        double x = 800.5, dx = .001;
        for (int turn = 1; turn <= 450; ++turn) {
            if (turn == 300) range.open(state);
            state = turn == 2 ? range.step({RemoveTicket{3}}, nether) : range.step();
            dx *= .99f;
            x += dx;
            const auto& e = state.level(nether).entities.at(0);
            require(e.tick_count == static_cast<unsigned>(turn) && e.position.x == x && e.velocity.x == dx,
                    "another dimension's owner keeps the projectile moving");
        }
    }
}

int reward_at(const WorldDump& state, Vec3 feet) {
    int points{};
    for (const auto& body : state.level(level).entities) {
        if (body.kind != EntityKind::experience_orb) continue;
        require(body.position == feet && !body.tick_count, "the reward starts at the victim before its first turn");
        points += body.orb().experience * body.orb().orbs;
    }
    return points;
}

CIRCUIT_TEST("player kill credit for a fatal arrow requires a present shooter and an adult with drops enabled") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::chicken}) {
            for (int trial = 0; trial != 5; ++trial) {
                Range range(game);
                if (trial) range.step({PlayerPresence{{17, 20}, {12.5, 64, 7.5}},
                                       PlayerMode{{17, 20}, static_cast<std::uint8_t>(trial == 2 ? 3 : 1)}});
                if (trial == 4) range.step({SetGameRule{"doMobLoot", 0}});
                const auto hit = fixed_shot(range, kind, false, trial == 3, false, 0, 5.2);
                const auto& victim = hit.level(level).entities.front();
                require(!victim.animal_health() && !victim.animal().player_credit, "the body retains no award");
                const auto points = reward_at(hit, victim.position);
                require(trial == 1 || trial == 2 ? points >= 1 && points <= 3 : !points,
                        "the spectator is still a known source but an absent owner gives no new credit");
                range.open(hit);
                require(range.step().next_entity_id == hit.next_entity_id, "no second award after restore");
            }
        }
    }
}

CIRCUIT_TEST("player kill credit refreshes on zero loss contact and counts only the victim's turns") {
    constexpr Vec3 start{3.5, 64.15, 7.5}, velocity{1.5, 0, 0};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::endermite}) for (bool present : {false, true}) {
            Range range(game);
            auto state = splash_floor(range);
            if (present) state = range.step({PlayerPresence{{17, 20}, {12.5, 64, 7.5}}, PlayerMode{{17, 20}, 1}});
            auto& victim = splash_body(state, kind, {4.5, 64, 7.5});
            const bool mite = kind == EntityKind::endermite;
            (mite ? victim.endermite().player_credit : victim.animal().player_credit) = 15;
            snow(state, start, velocity);
            range.open(state);
            state = range.step();
            const auto remaining = [&]() {
                const auto& body = state.level(level).entities.front();
                return mite ? body.endermite().player_credit : body.animal().player_credit;
            };
            const int count = present ? 100 : 14;
            require(remaining() == count, "a missing owner does not refresh or discard earlier credit");
            const auto source = state.level(level).entities.front().animal_attacker();
            require(source.player == present && source.mob == present &&
                    source.live_769 == (range.bundle.protocol == 769 && present) &&
                    source.owner == (present ? PlayerKey{17, 20} : PlayerKey{}), "versioned player source");
            range.open(state);
            for (int tick = 1; tick <= count + 1; ++tick) {
                state = range.step();
                require(remaining() == std::max(0, count - tick), "one countdown, no underflow after expiry");
                const auto& actor = state.level(level).entities.front();
                const auto saved = actor.animal_attacker();
                require(saved.player == (present && tick <= count) && saved.mob == saved.player &&
                        saved.live_769 == (range.bundle.protocol == 769 && saved.player) &&
                        (!present || saved.remaining(actor.tick_count) == remaining()),
                        "a zero timer precedes expiry of the actual reference");
                if (tick == count - 1) range.open(state);
            }
        }
    }
}

CIRCUIT_TEST("animal attacker references outlive logout and expire on separate clocks after cold loading") {
    for (const auto& [age, credit] : {std::pair{9, 91}, {-9, 91}, {-7, 87}, {100, 0}}) {
        Range range("java-1.21.8");
        auto state = splash_floor(range);
        auto& target = splash_body(state, EntityKind::cow, {4.5, 64, 7.5});
        require(target.set_animal_health(9, 1), "a previous hit");
        target.animal().player_credit = static_cast<std::uint8_t>(credit);
        target.animal().restored_hurt = 1;
        const AnimalAttacker previous{{17, 20}, credit - 100, age, 17, true, true, true};
        require(target.set_animal_attacker(previous), "the original player can be absent");
        range.open(state);
        const int expire = 101 + age;
        for (int t = 1; t <= expire + 1; ++t) {
            state = range.step();
            const auto& actor = state.level(level).entities.front();
            const auto source = actor.animal_attacker();
            require(!source.loading && !source.previous_stamp && !actor.animal().restored_hurt &&
                    actor.animal().player_credit == std::max(credit - t, 0), "only the reward clock counts down");
            require(source.player == (t <= credit) && source.mob == (t < expire) &&
                    source.owner == (t <= credit || t < expire ? PlayerKey{17, 20} : PlayerKey{}),
                    "retain each reference through its own last turn");
            require(source.mob_stamp == (t < expire ? age : expire) &&
                    (!source.mob || source.elapsed(actor.tick_count) == t - age), "signed elapsed clock and expiry stamp");
            if (t == 1 || t == credit || t == expire - 1) range.open(state);
        }
    }
}

CIRCUIT_TEST("animal attacker records keep the established offline credit for a later fatal pulse") {
    for (bool credited : {false, true}) {
        Range range("java-1.21.8");
        auto state = splash_floor(range);
        state = range.step({SetGameRule{"doMobLoot", 1}});
        auto& target = splash_body(state, EntityKind::cow, {4.5, 64, 7.5});
        require(target.set_animal_health(1, 9), "one health left");
        target.animal().player_credit = credited ? 2 : 1;
        require(target.set_animal_attacker({{17, 20}, credited ? -98 : -99, 9, 0, true, true, true}),
                "saved reference without a connected player");
        require(target.set_animal_effects({{19, {{0, 40}}}}), "wither acts after credit advances");
        range.open(state);
        state = range.step();
        const auto& entities = state.level(level).entities;
        const auto& dead = entities.front();
        require(!dead.animal_health() && !dead.animal().player_credit &&
                dead.animal_attacker().remaining(dead.tick_count) == (credited ? 1 : 0), "ready to save the corpse");
        const auto has_xp = std::ranges::any_of(entities, [](const auto& e) { return e.kind == EntityKind::experience_orb; });
        require(has_xp == credited, "a disconnected player still qualifies until expiry");
        range.open(state);
        state = range.step();
        require(!state.level(level).entities.front().animal_attacker().remaining(2), "no second award after reopening");
    }
}

CIRCUIT_TEST("player kill credit expires between opening fire and wither on the hundredth turn") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::endermite}) for (bool fire : {false, true}) {
            for (std::uint8_t credit = 0; credit <= 2; ++credit) {
                Range range(game);
                auto state = range.step({SetDifficulty{2}, SetGameRule{"doMobLoot", 1}, place({4, 63, 7}, blocks::stone())});
                constexpr Vec3 feet{4.5, 64, 7.5};
                auto& body = splash_body(state, kind, feet);
                const bool mite = kind == EntityKind::endermite;
                if (mite) {
                    body.endermite().health = 1;
                    body.endermite().player_credit = credit;
                    if (fire) body.endermite().activity.arrow_fire = 100;
                } else {
                    require(body.set_animal_health(1, 1), "one point left with expired protection");
                    body.animal().player_credit = credit;
                    if (fire) body.animal().timers.arrow_fire = 100;
                }
                if (!fire) require(body.set_splash_effects({{19, {{0, 40}}}}), "a wither pulse is due");
                range.open(state);
                const auto death = range.step();
                const auto& corpse = death.level(level).entities.front();
                require(!(mite ? corpse.endermite().health : corpse.animal_health()) &&
                        !(mite ? corpse.endermite().player_credit : corpse.animal().player_credit), "credit clears on death");
                const auto points = reward_at(death, feet);
                const bool credited = credit > (fire ? 0 : 1);
                require(credited ? points >= (mite ? 3 : 1) && points <= 3 : points == 0,
                        "only the fire pulse keeps the final turn");
                range.open(death);
                require(range.step().next_entity_id == death.next_entity_id, "the recovered corpse has no further reward");
            }
        }
    }
}


CIRCUIT_TEST("creature fire survives a weaker burning arrow, pulses while healthy and clears in water") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::endermite}) {
        const bool mite = kind == EntityKind::endermite;
        for (std::uint16_t fire : std::array<std::uint16_t, 4>{79, 154, 421, 32767}) {
            Range range(game);
            auto state = splash_floor(range);
            auto& body = splash_body(state, kind, {4.5, 64, 7.5});
            const auto clock = [mite](auto& e) -> auto& {
                return mite ? e.endermite().activity.arrow_fire : e.animal().timers.arrow_fire;
            };
            clock(body) = fire;
            plain_arrow(state, {3.5, 64.15, 7.5}, 1.5);
            state.level(level).entities.back().arrow().fire = 80;
            range.open(state);
            state = range.step();
            auto& hit = state.level(level).entities.front();
            require(clock(hit) == std::max(100, fire - 1) &&
                    (mite ? hit.endermite().health == 5 : hit.animal_health() == 7),
                    "a burning arrow can extend the remaining clock, never shorten it");
            range.open(state);
            state = range.step({place({4, 64, 7}, blocks::water_source())});
            require(!clock(state.level(level).entities.front()), "immersion removes either clock");
        }
        Range range(game);
        auto state = splash_floor(range);
        auto& body = splash_body(state, kind, {4.5, 64, 7.5});
        (mite ? body.endermite().activity.arrow_fire : body.animal().timers.arrow_fire) = 1200;
        range.open(state);
        for (int t = 1; t <= 21; ++t) {
            state = range.step();
            const auto& target = state.level(level).entities.front();
            const auto life = mite ? target.endermite().health : target.animal_health();
            const auto remaining = mite ? target.endermite().activity.arrow_fire : target.animal().timers.arrow_fire;
            require(life == (mite ? 8 : 10) - (t <= 20 ? 1 : 2) && remaining == 1200 - t,
                    "the first pulse creates a wound and the next pulse follows twenty turns later");
            if (t == 20) range.open(state);
        }
    }
}

BlockState animal_pot(const Range& range, std::string_view name, int fill = 0) {
    const auto block = registry::find_block(range.bundle.schema.content_release, name).value();
    const std::array props{registry::Property{"level", std::to_string(fill)}};
    return BlockState::registered(fill ? registry::state_of(block, props).value() : registry::block(block).default_state);
}

constexpr std::array pot_animals{EntityKind::cow, EntityKind::pig, EntityKind::sheep,
                                 EntityKind::chicken, EntityKind::endermite};
constexpr BlockPos pot_cell{4, 64, 7};
constexpr Vec3 pot_feet{4.5, 64.5, 7.5};
auto& pot_fire(auto& body) {
    return body.kind == EntityKind::endermite ? body.endermite().activity.arrow_fire : body.animal().timers.arrow_fire;
}

CIRCUIT_TEST("creature cauldron contacts apply four points every ten turns including after recovery") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : pot_animals) {
        Range range(game);
        const auto lava = animal_pot(range, "lava_cauldron");
        auto state = splash_floor(range);
        splash_body(state, kind, pot_feet);
        range.open(state);
        const bool mite = kind == EntityKind::endermite;
        const int life = mite || kind == EntityKind::sheep ? 8 : kind == EntityKind::chicken ? 4 : 10;
        const int lethal = 1 + 10 * ((life - 1) / 4);
        for (int tick = 1; tick <= lethal + 20; ++tick) {
            state = tick == 1 ? range.step({place(pot_cell, lava)}) : range.step();
            const auto events = range.strict->events();
            const bool hit = tick <= lethal && tick % 10 == 1;
            const auto lit = of_kind(events, TraceKind::cauldron_contact);
            require(tick == 1 ? lit.size() == 1 && lit[0].a == 1 && lit[0].b == 0 &&
                        cauldron_event::action(lit[0]) == cauldron_event::Action::creature_ignited : lit.empty(),
                    "one ignition across contact, reload and removal");
            require(of_kind(events, TraceKind::animal_lava_hurt).size() == (hit ? 1 : 0) &&
                    of_kind(events, TraceKind::animal_arrow_burn).empty(), "only the contact hits are audible");
            const auto& list = state.level(level).entities;
            if (tick == lethal + 20) {
                require(list.empty(), "death completes exactly once after twenty turns");
                continue;
            }
            const auto& target = list.front();
            const auto hp = mite ? target.endermite().health : target.animal_health();
            require(hp == std::max(0, life - 4 * ((tick + 9) / 10)) && pot_fire(target) == 300,
                    "no additional opening burn while in lava");
            require(state_at(state, pot_cell) == lava, "lava never loses a layer");
            if (tick == 1 || tick == 10 || tick == lethal) range.open(state);
        }
    }
}

CIRCUIT_TEST("creature cauldron extinguishing consumes a single water or powder layer despite mobGriefing") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : pot_animals) {
        for (auto name : {"water_cauldron", "powder_snow_cauldron"}) for (int layers : {1, 2, 3}) {
            Range range(game);
            auto state = splash_floor(range);
            pot_fire(splash_body(state, kind, pot_feet)) = 53;
            range.open(state);
            const auto initial = animal_pot(range, name, layers);
            const auto expected = layers == 1 ? animal_pot(range, "cauldron") : animal_pot(range, "water_cauldron", layers-1);
            state = range.step({SetGameRule{"mobGriefing", 0}, place(pot_cell, initial)});
            require(!pot_fire(state.level(level).entities.front()) && state_at(state, pot_cell) == expected,
                    "powder becomes water and the last layer empties the vessel");
            const auto event = of_kind(range.strict->events(), TraceKind::cauldron_contact);
            require(event.size() == 1 && event[0].a == 1 && event[0].b == 0, "only the contact which put out the fire");
            range.open(state);
            const auto next = range.step();
            require(state_at(next, pot_cell) == expected &&
                    of_kind(range.strict->events(), TraceKind::cauldron_contact).empty(), "unlit animals consume nothing");
        }
    }
}

CIRCUIT_TEST("creature cauldron contact distinguishes a resistant body, a protected hit and a long initial fire") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::endermite}) {
        for (int mode : {0, 1, 2, 3}) {
            Range range(game);
            const bool mite = kind == EntityKind::endermite;
            auto state = splash_floor(range);
            auto& victim = splash_body(state, kind, pot_feet);
            const auto full = mite ? 8.f : 10.f;
            if (!mode) require(victim.set_splash_effects({{effects::id("fire_resistance").value(), {{0, 100}}}}),
                               "a healthy resistant animal");
            if (mode == 1) pot_fire(victim) = 421;
            if (mode == 2) pot_fire(victim) = 60;
            if (mode == 3) {
                if (mite) {
                    auto& m = victim.endermite();
                    m.health -= 2;
                    m.hurt_time = 10;
                    m.activity.last_hit = 2;
                } else {
                    require(victim.set_animal_health(full - 2, 2), "partially protected animal");
                    victim.animal().injury.hurt_time = 10;
                }
            }
            range.open(state);
            state = range.step({place(pot_cell, animal_pot(range, "lava_cauldron"))});
            const auto& target = state.level(level).entities.front();
            const auto contact = of_kind(range.strict->events(), TraceKind::cauldron_contact);
            require(contact.size() == (!mode || mode == 3 ? 1 : 0), "resistance prevents injury but still lights the body");
            require(pot_fire(target) == (mode == 1 ? 420 : 300), "a contact extends but cannot shorten the fire");
            require((mite ? target.endermite().health : target.animal_health()) == full - (mode ? 4 : 0) &&
                    (mite ? target.endermite().hurt_time : target.animal().injury.hurt_time) ==
                        (!mode ? 0 : mode == 1 ? 10 : 9), "a protected hit adds only the difference");
            const auto sounds = of_kind(range.strict->events(), TraceKind::animal_arrow_sound);
            require(sounds.size() == (!mode ? 0 : mode == 2 ? 2 : 1) &&
                    (!mode || bool(sounds.back().c & 1024) == (mode > 1)), "only the opening impact starts a fresh wound");
            range.open(state);
        }
    }
}

CIRCUIT_TEST("creature cauldron deaths keep cooked drops and an existing player reward on the contact step") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::chicken, EntityKind::endermite}) {
        Range range(game);
        const bool mite = kind == EntityKind::endermite;
        auto state = range.step({SetDifficulty{2}, SetGameRule{"doMobLoot", 1}, place({4, 63, 7}, blocks::stone())});
        auto& victim = splash_body(state, kind, pot_feet);
        if (mite) {
            victim.endermite().health = 4;
            victim.endermite().player_credit = 2;
        } else victim.animal().player_credit = 2;
        range.open(state);
        state = range.step({place(pot_cell, animal_pot(range, "lava_cauldron"))});
        const auto points = reward_at(state, pot_feet);
        const auto& list = state.level(level).entities;
        require(points <= 3 && points >= (mite ? 3 : 1), "active credit follows the death at the feet");
        require(mite || std::ranges::any_of(list, [](const auto& e) {
            return e.kind == EntityKind::item && e.item().stack.item == items::cooked_chicken;
        }), "the fatal hit is already burning when the table rolls");
        range.open(state);
        require(range.step().next_entity_id == state.next_entity_id, "no second drop on recovery");
    }
}

CIRCUIT_TEST("endermite landings use the active jump boost and award one fatal reward across recovery") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int height : {4, 5, 8}) {
        for (int boost : {0, 1, 3}) for (bool wounded : {false, true}) {
            Range range(game);
            auto state = range.step({SetDifficulty{2}, SetGameRule{"doMobLoot", 1}, place({4, 63, 7}, blocks::stone())});
            auto& actor = endermite(state, {4.5, 64. + height, 7.5});
            const auto start = wounded ? 2.f : 8.f;
            actor.endermite().health = start;
            actor.endermite().player_credit = 60;
            if (boost) require(actor.set_splash_effects({{7, {{boost - 1, 80}}}}), "airborne jump boost");
            range.open(state);
            for (int turn = 1; turn <= 20; ++turn) {
                state = range.step();
                if (turn == 7) range.open(state);
                if (state.level(level).entities.front().on_ground) break;
            }
            const auto& body = state.level(level).entities.front();
            const auto hp = std::max(0.f, start - std::max(0, height - 3 - boost));
            require(body.position == Vec3{4.5, 64, 7.5} && body.on_ground && body.fall_distance == 0 &&
                    body.endermite().health == hp && !body.endermite().death_time, "observed landing loss");
            require(of_kind(range.strict->events(), TraceKind::animal_fall_hurt).size() == (hp < start ? 1 : 0),
                    "only a successful impact emits damage");
            require(reward_at(state, body.position) == (hp ? 0 : 3), "a fatal landing rewards at the feet");
            range.open(state);
            require(range.step().next_entity_id == state.next_entity_id, "recovery cannot repeat the landing");
        }
    }
}

CIRCUIT_TEST("endermite landings keep the release distance on both sides of eight blocks") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto height : {7.99999, 8., 8.00001}) {
        Range range(game);
        const bool modern = range.bundle.protocol == 772;
        auto state = splash_floor(range);
        endermite(state, {4.5, 64. + height, 7.5});
        range.open(state);
        for (int step = 1; step <= 15; ++step) state = range.step();
        const auto& before = state.level(level).entities.front();
        require(!before.on_ground &&
                before.fall_distance == (modern ? 7.559544861316681 : 7.559544563293457),
                "float displacements accumulate in the version's stored precision");
        range.open(state);
        state = range.step();
        const auto& after = state.level(level).entities.front();
        const bool short_fall = modern && height < 8.;
        require(after.on_ground && !after.fall_distance && after.endermite().health == (short_fall ? 4.f : 3.f),
                "only the shorter modern fall costs four points");
    }
}

CIRCUIT_TEST("animal effect profile expires zero poison once and binds only a changed visible modifier") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto seed = splash_floor(range);
        auto& body = splash_body(seed, EntityKind::cow, {4.5, 64, 7.5});
        require(body.set_splash_effects({{0, {{1, 1200}}}, {1, {{1, 1200}}}, {7, {{1, 1200}}}}) &&
                body.set_animal_effect_profile({.detached = 7, .expired_poison = effects::Level{1, 0}}),
                "raw levels supplied before any movement modifier");
        range.open(seed);
        auto state = range.step();
        const auto& first = state.level(level).entities.front();
        const auto profile = first.animal_effect_profile();
        require(first.animal_health() == 10.f && !first.animal().injury.active() && profile.detached == 7 &&
                profile.speed_base && !profile.expired_poison &&
                first.animal_effects().at(0).levels.front().duration == 1199,
                "the first turn materializes only the base and discards the expired level without damage");
        const auto apply = [&](std::uint8_t id, int amp, int duration) {
            add_potion(state, {4.5, 66.3, 7.5}, {0, -2.6, 0});
            range.options.data = potion_data(id, duration, amp);
            range.open(state);
            state = range.step();
            return state.level(level).entities.front();
        };
        const auto hidden = apply(1, 0, 2400);
        require(hidden.animal_effect_profile() == profile &&
                hidden.animal_effects().at(1).levels.size() == 2, "a weaker fallback has no visible modifier");
        const auto bound = apply(0, 1, 2400);
        require(bound.animal_effect_profile().detached == 6 && !bound.animal_effect_profile().speed_base &&
                bound.animal_effects().at(0).levels.front().duration == 2400, "extending the top level binds speed");
        const auto raised = apply(7, 2, 1200);
        require(raised.animal_effect_profile().detached == 2 && raised.animal_effects().at(2).levels.front().amplifier == 2,
                "a stronger jump level leaves slowness alone");
        range.open(state);
    }
}

CIRCUIT_TEST("animal effect profile compares instantaneous damage before resistance and keeps a raw hit through recovery") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : pot_animals) {
        for (const int amp : {3, 4, 255}) {
            Range range(game);
            auto state = splash_floor(range);
            auto& target = splash_body(state, kind, {4.5, 64, 7.5});
            const bool mite = kind == EntityKind::endermite;
            if (!mite) target.animal().restored_hurt = 8;
            const float before = mite ? 8.f : target.animal_health();
            require(target.set_splash_effects({{10, {{amp, 1200}}}}), "a visible resistance level");
            add_potion(state, {4.5, 66.3, 7.5}, {0, -2.6, 0});
            range.options.data = potion_data(6, 1, 1);
            range.open(state);
            state = range.step();
            const auto& victim = state.level(level).entities.front();
            const auto hp = mite ? victim.endermite().health : victim.animal_health();
            require(hp == before - (amp == 3 ? 2.4f : 0.f) && victim.animal_effect_profile().high_hit == 12.f &&
                    (mite ? victim.endermite().hurt_time == 10 :
                            victim.animal().injury.hurt_time == 10 && !victim.animal().restored_hurt) &&
                    of_kind(range.strict->events(), TraceKind::animal_splash_hurt).size() == 1,
                    "even complete immunity records a fresh hit and replaces the restored display");
            require(state.level(level).entities.front().set_splash_effects({}), "remove resistance before the second hit");
            if (!mite) add_potion(state, {4.5, 66.3, 7.5}, {0, -2.6, 0});
            range.open(state);
            for (int tick = 1; tick <= 10; ++tick) {
                state = range.step();
                const auto& after = state.level(level).entities.front();
                require((mite ? after.endermite().health : after.animal_health()) == hp &&
                        (mite ? after.endermite().hurt_time : after.animal().injury.hurt_time) == 10 - tick &&
                        after.animal_effect_profile().high_hit == (tick < 10 ? 12.f : 0.f) &&
                        of_kind(range.strict->events(), TraceKind::animal_splash_hurt).empty(),
                        "an equal raw hit cannot gain damage after the potion wears off or restart the timer");
                if (tick == 1 || tick == 9) range.open(state);
            }
        }
    }
}

CIRCUIT_TEST("animal effect profile reduces only the additional damage inside a live protection window") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = splash_floor(range);
        auto& body = splash_body(state, EntityKind::cow, {4.5, 64, 7.5});
        require(body.set_animal_health(10.f, 10.f), "a prior hit with no health loss");
        body.animal().injury.hurt_time = 9;
        AnimalEffectProfile prior;
        prior.high_hit = 20.f;
        require(body.set_animal_effect_profile(prior) && body.set_splash_effects({{10, {{1, 600}}}}),
                "a retained twenty point hit under a different resistance level");
        add_potion(state, {4.5, 66.3, 7.5}, {0, -2.6, 0});
        range.options.data = potion_data(6, 1, 2);
        range.open(state);
        const auto hit = range.step();
        const auto& victim = hit.level(level).entities.front();
        require(victim.animal_health() == 7.6f && victim.animal_effect_profile().high_hit == 24.f &&
                victim.animal().injury.hurt_time == 8 && victim.velocity == Vec3{},
                "Resistance II reduces the extra four points without a second push");
        range.open(hit);
    }
}

CIRCUIT_TEST("animal effect profile applies resistance to fire and magic while the void bypasses it") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : pot_animals) {
        const bool mite = kind == EntityKind::endermite;
        for (int source : {0, 1, 2, 3, 4}) {
            if (source == 4 && kind != EntityKind::cow) continue;
            Range range(game);
            auto state = splash_floor(range);
            // Only a mobile animal can fall beyond the lower world boundary.
            auto& target = source == 4 ? walking_target(state, kind, {4.5, -129., 7.5}) :
                                       splash_body(state, kind, source == 3 ? pot_feet : Vec3{4.5, 64., 7.5});
            const auto before = mite ? 8.f : target.animal_health();
            if (source == 0) pot_fire(target) = 100;
            std::vector<effects::Effect> active{{10, {{1, 1200}}}};
            if (source == 1 || source == 2)
                active.push_back({static_cast<std::uint8_t>(source == 1 ? 18 : 19), {{0, 1200}}});
            require(target.set_splash_effects(std::move(active)), "a protected creature");
            range.open(state);
            state = source == 3 ? range.step({place(pot_cell, animal_pot(range, "lava_cauldron"))}) : range.step();
            const auto& body = state.level(level).entities.front();
            const auto hp = mite ? body.endermite().health : body.animal_health();
            require(hp == before - (source == 4 ? 4.f : source == 3 ? 2.4f : .6f),
                    "separate void, lava, flame, poison and wither paths");
            range.open(state);
        }
    }
}

CIRCUIT_TEST("animal effect profile combines strength and weakness before scaling an endermite bite") {
    constexpr PlayerKey victim{17, 20};
    constexpr Vec3 feet{5.5, 64, 2.5}, enemy{5.5, 64, 3.3};
    struct Attack {
        int strength, weakness;
        std::array<float, 3> damage;
    };
    constexpr std::array samples{
        Attack{-1, -1, {2, 2, 3}}, Attack{-1, 0, {0, 0, 0}}, Attack{0, -1, {3.5f, 5, 7.5f}},
        Attack{1, -1, {5, 8, 12}}, Attack{0, 0, {1, 1, 1.5f}}, Attack{1, 0, {3, 4, 6}}, Attack{0, 1, {0, 0, 0}}
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int difficulty : {1, 2, 3}) {
        for (const auto& sample : samples) {
            Range range(game);
            auto state = range.step({SetDifficulty{static_cast<std::uint8_t>(difficulty)},
                                     place({5, 63, 2}, blocks::stone()), place({5, 63, 3}, blocks::stone()),
                                     PlayerPresence{victim, feet}, PlayerMode{victim, 0}});
            auto& attacker = endermite(state, enemy, victim);
            std::vector<effects::Effect> active;
            if (sample.strength >= 0) active.push_back({4, {{sample.strength, 120}}});
            if (sample.weakness >= 0) active.push_back({17, {{sample.weakness, 240}}});
            require(attacker.set_splash_effects(std::move(active)), "visible attack modifiers");
            range.open(state);
            state = range.step({PlayerMove{victim, feet, 0, 0, true}});
            const auto damage = sample.damage[difficulty - 1];
            const auto events = range.strict->events();
            const auto swings = of_kind(events, TraceKind::endermite_attack);
            const auto& source = state.level(level).entities.front();
            const auto target = range.strict->player(victim).value();
            require(swings.size() == 1 && swings[0].a == source.id.value &&
                    swings[0].b == (damage ? victim.hi : 0) && swings[0].c == (damage ? victim.lo : 0) &&
                    source.endermite().activity.attack_delay == 20, "one visible swing starts a full attack cooldown");
            require(target.avatar->living.health == 20.f - damage &&
                    of_kind(events, TraceKind::player_hurt).size() == (damage > 0 ? 1u : 0u) &&
                    of_kind(events, TraceKind::player_impulse).size() == (damage > 0 ? 1u : 0u),
                    "zero attack damage causes no injury or movement");
            range.open(state);
            range.step();
            require(of_kind(range.strict->events(), TraceKind::endermite_attack).empty(), "a reload cannot repeat the swing");
        }
    }
}

CIRCUIT_TEST("animal effect profile scales shield wear after difficulty and skips zero strength contact") {
    constexpr PlayerKey victim{17, 20};
    constexpr Vec3 feet{5.5, 64, 2.5}, enemy{5.5, 64, 3.3};
    struct Guard {
        int strength, weakness;
        std::array<int, 3> wear;
    };
    constexpr std::array samples{
        Guard{-1, -1, {0, 0, 4}}, Guard{-1, 0, {0, 0, 0}}, Guard{0, -1, {4, 6, 8}},
        Guard{0, 0, {0, 0, 0}}, Guard{1, 0, {4, 5, 7}}
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int difficulty : {1, 2, 3}) {
        for (const auto& sample : samples) {
            Range range(game);
            auto state = range.step({SetDifficulty{static_cast<std::uint8_t>(difficulty)},
                                     place({5, 63, 2}, blocks::stone()), place({5, 63, 3}, blocks::stone()),
                                     PlayerPresence{victim, feet}, PlayerMode{victim, 0},
                                     SetPlayerSlot{victim, 45, {items::shield, 1}}});
            auto& attacker = endermite(state, enemy, victim);
            std::vector<effects::Effect> active;
            if (sample.strength >= 0) active.push_back({4, {{sample.strength, 120}}});
            if (sample.weakness >= 0) active.push_back({17, {{sample.weakness, 240}}});
            require(attacker.set_splash_effects(std::move(active)), "shield trial");
            range.open(state);
            state = range.step({PlayerMove{victim, feet, 0, 0, true}, PlayerShield{victim, 45}});
            const auto events = range.strict->events();
            const bool contact = sample.strength >= 0 || sample.weakness < 0;
            const auto reactions = of_kind(events, TraceKind::player_hurt);
            const auto target = range.strict->player(victim).value();
            require(of_kind(events, TraceKind::endermite_attack).size() == 1 &&
                    reactions.size() == (contact ? 1u : 0u) &&
                    (!contact || (reactions.front().c & hurt_event::blocked)), "only positive attacks reach the shield");
            require(target.avatar->living.health == 20 && target.slots[45].damage == sample.wear[difficulty - 1],
                    "positive amounts under three do not damage the shield");
            range.open(state);
        }
    }
}

CIRCUIT_TEST("animal effect profile keeps NoAI motion at fixed feet and applies drag independently of gravity") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Range range(version);
        auto state = range.strict->dump();
        int row{};
        for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::chicken}) {
            for (int flags = 0; flags != 4; ++flags) {
                const bool fixed = flags & 1;
                const bool floating = flags & 2;
                const Vec3 feet{2.5 + flags * 3, 68., 2.5 + row * 3};
                auto& e = fixed ? splash_body(state, kind, feet) : walking_target(state, kind, feet);
                e.velocity = {.125, -.25, .0625};
                e.animal().no_gravity = floating;
                if (!fixed) e.animal().activity.yaw = 91.5f;
                require(e.set_animal_traits({.mobile = !fixed, .persistent = false, .held_motion = fixed,
                    .floating = !fixed && floating, .yaw = 91.5f, .pitch = -12.25f}), "loaded airborne pose");
            }
            ++row;
        }
        range.open(state);
        for (int tick = 1; tick <= 4; ++tick) {
            const auto next = range.step();
            const auto& animals = next.level(level).entities;
            require(animals.size() == 16, "the entire starting group survives");
            for (std::size_t i = 0; i < animals.size(); ++i) {
                const auto& before = state.level(level).entities.at(i);
                const auto& after = animals[i];
                const auto fixed = before.animal().timers.no_ai;
                const auto floating = before.animal().no_gravity;
                auto position = before.position;
                auto speed = before.velocity;
                if (!fixed) {
                    position = {position.x + speed.x, position.y + speed.y, position.z + speed.z};
                    speed = {speed.x * .91f, (speed.y - (floating ? 0. : .08)) * .98f, speed.z * .91f};
                } else if (range.bundle.protocol == 769) {
                    speed = {speed.x * .98, speed.y * .98, speed.z * .98};
                }
                if (before.kind == EntityKind::chicken) speed.y *= .6;
                require(after.uuid == before.uuid && after.position == position && after.velocity == speed &&
                        !after.on_ground && after.animal_traits().yaw == 91.5f &&
                        after.animal_traits().pitch == (fixed ? -12.25f : 0.f),
                        "four airborne turns preserve the loaded direction and the observed velocity bits");
                if (before.kind == EntityKind::chicken)
                    require(after.animal().timers.egg_lay_time == 6400 - tick, "both clocks count down");
            }
            state = next;
            if (tick == 2) range.open(state);
        }
    }
}


CIRCUIT_TEST("endermite traits keep signed age, gravity and disabled motion through a reload") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool no_ai : {false, true}) {
        for (bool no_gravity : {false, true}) {
            Range range(game);
            auto state = range.step({SetDifficulty{2}});
            Vec3 feet{4.5, 80, 7.5}, motion{.125, -.25, .0625};
            auto& e = endermite(state, feet);
            e.velocity = motion;
            auto& m = e.endermite();
            m.yaw = 91.5f;
            m.pitch = -12.25f;
            m.activity.arrow_fire = 119;
            require(e.set_endermite_traits({no_ai, no_gravity, false, true, 8, -2}), "cold traits");
            range.open(state);
            for (int tick = 1; tick <= 4; ++tick) {
                state = range.step();
                if (!no_ai) {
                    feet = {feet.x + motion.x, feet.y + motion.y, feet.z + motion.z};
                    motion = {motion.x * .91f, (motion.y - (no_gravity ? 0. : .08)) * .98f, motion.z * .91f};
                } else if (range.bundle.protocol == 769) {
                    motion = {motion.x * .98, motion.y * .98, motion.z * .98};
                }
                const auto& live = state.level(level).entities.at(0);
                const auto& body = live.endermite();
                require(live.position == feet && live.velocity == motion && !live.on_ground &&
                        body.yaw == 91.5f && body.pitch == (no_ai ? -12.25f : 0.f),
                        "the release-specific NoAI drift never moves the feet");
                require(body.saved_lifetime() == tick - 2 && body.traits.extended_lifetime.has_value() == (tick < 2) &&
                        body.traits.restored_hurt == 8 - tick && !body.hurt_time && body.activity.arrow_fire == 119 - tick,
                        "signed age passes through zero while visual clocks keep ticking");
                if (tick == 2) range.open(state);
            }
        }
    }
}

CIRCUIT_TEST("endermite traits apply unnamed persistence before distance removal but never restore an expired life") {
    constexpr PlayerKey observer{17, 20};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        range.step({ticket(3, {8, 0}, 0)});
        auto state = range.step({SetDifficulty{2}, PlayerPresence{observer, {129.6, 64, 2.5}}, PlayerMode{observer, 1}});
        for (bool keep : {false, true}) for (int age : {-2, 2399, 2400, INT32_MAX}) {
            for (bool no_ai : {false, true}) {
                auto& m = endermite(state, {1.5, 64, 2.5}).endermite();
                m.set_lifetime(age);
                m.traits.no_ai = no_ai;
                m.traits.persistent = keep;
            }
        }
        range.open(state);
        for (int tick = 0; tick < 2; ++tick) {
            state = range.step();
            const auto& list = state.level(level).entities;
            require(list.size() == 4, "the remote observer keeps only persistent creatures of valid age");
            for (unsigned i = 0; i < list.size(); ++i) {
                const auto& m = list[i].endermite();
                require(m.traits.persistent && m.traits.no_ai == static_cast<bool>(i & 1) &&
                        m.saved_lifetime() == (i < 2 ? -2 : 2399), "age does not advance while persistent");
            }
            range.open(state);
        }
        state = range.step({SetDifficulty{0}});
        require(state.level(level).entities.empty(), "peaceful removes persistent creatures too");
    }
}

CIRCUIT_TEST("endermite traits restore a visible wound without protecting a subsequent arrow") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = mite_range(range);
        auto& e = state.level(level).entities.at(0);
        require(e.set_endermite_traits({true, false, false, false, 8}), "cold wound");
        plain_arrow(state, {3.5, 64.15, 7.5}, 1.5);
        range.open(state);
        state = range.step();
        const auto& m = state.level(level).entities.at(0).endermite();
        require(m.health == 5 && m.activity.last_hit == 3 && m.hurt_time == 10 && !m.traits.restored_hurt &&
                m.activity.target == PlayerKey{}, "a full hit replaces the display and cannot recruit disabled AI");
        range.open(state);
        state = range.step();
        require(state.level(level).entities.at(0).endermite().hurt_time == 9, "native immunity survives reopening");
    }
}
Entity& still_creature(WorldDump& state, EntityKind kind, Vec3 at) {
    auto& actor = splash_body(state, kind, at);
    if (kind == EntityKind::endermite) {
        actor.endermite().traits.no_ai = true;
        actor.endermite().traits.no_gravity = true;
    }
    return actor;
}

CIRCUIT_TEST("lightning creature contact ignites before damage and a second flash respects protection") {
    using namespace animal_arrow_event;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = splash_floor(range);
        const bool old = range.bundle.protocol == 769;
        for (int n = 0; n != 6; ++n) {
            const auto kind = n == 2 || n == 3 ? EntityKind::chicken :
                n == 4 ? EntityKind::endermite : EntityKind::cow;
            auto& victim = still_creature(state, kind, {n + 4.5, 64., 7.5});
            if (n == 0 || n == 1 || n == 3) {
                const auto id = effects::id(n == 0 ? "fire_resistance" : "resistance").value();
                require(victim.set_splash_effects({{id, {{n == 3 ? 4 : 0, 100}}}}), "prepared effect");
            }
            if (n == 5) victim.animal().timers.arrow_fire = 37;
        }
        range.open(state);
        const auto first = range.step({SetGameRule{"doFireTick", 0}, SummonEntity{"minecraft:lightning_bolt", {7., 64., 7.5}, {}}});
        const auto visible = range.strict->events();
        const auto sounds = of_kind(visible, TraceKind::animal_arrow_sound);
        const auto wounds = of_kind(visible, TraceKind::animal_environment_hurt);
        const auto flags = of_kind(visible, TraceKind::cauldron_contact);
        require(sounds.size() == 6 && wounds.size() == 6 && flags.size() == 5, "one cause and one hit per target");
        constexpr std::array health{5.f, 6.f, 0.f, 4.f, 3.f, 5.f};
        for (unsigned n = 0; n != health.size(); ++n) {
            const auto& victim = first.overworld().entities.at(n);
            const bool mite = victim.kind == EntityKind::endermite;
            const auto hp = mite ? victim.endermite().health : victim.animal_health();
            const auto burn = mite ? victim.endermite().activity.arrow_fire : victim.animal().timers.arrow_fire;
            require(hp == health[n] && victim.velocity == Vec3{} && burn == (n == 5 ? 37 : old ? 160 : 1),
                    "fire resistance, armor-independent effects, no impulse and the release fire clock");
            require(environment(sounds[n].c) == Environment::lightning_bolt && sounds[n].a == n + 1 &&
                    bool(sounds[n].c & resisted) == (n == 3) && wounds[n].a == n + 1,
                    "explicit source including a completely resisted hit");
            if (n < flags.size()) require(cauldron_event::action(flags[n]) == cauldron_event::Action::creature_struck &&
                flags[n].a == n + 1 && flags[n].b == 7 && flags[n].key.root == 7, "bolt and body identity");
        }
        require(first.overworld().entities.at(3).animal_effect_profile().high_hit == 5,
                "the raw strike can exceed a surviving chicken's maximum");
        const auto twice = range.step();
        require(of_kind(range.strict->events(), TraceKind::animal_environment_hurt).empty() &&
                twice.overworld().entities.at(0).animal().injury.hurt_time == 9 &&
                twice.overworld().entities.at(0).animal().timers.arrow_fire == (old ? 160 : 1) &&
                twice.overworld().entities.at(5).animal().timers.arrow_fire == 37,
                "repeated contact extends positive fire without a second wound");
        range.open(first);
        require(range.step() == twice, "cold restore resumes the active discharge and the prior wounds");
    }
}

CIRCUIT_TEST("lightning creature armor and an earlier wound reduce the same five point strike") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = splash_floor(range);
        constexpr std::array kinds{EntityKind::zombie, EntityKind::skeleton, EntityKind::drowned, EntityKind::bogged};
        for (unsigned n = 0; n != 8; ++n) {
            auto& actor = state.level(level).entities.emplace_back(kinds[n / 2]);
            actor.assign_spawn_id({state.next_entity_id++});
            actor.uuid = {63, actor.id.value};
            actor.position = {5.5 + (n % 4), 64., n < 4 ? 6.5 : 8.5};
            auto& body = actor.undead();
            body.no_ai = body.no_gravity = true;
            if (n % 2) {
                UndeadProfile gear;
                gear.equipment[4] = {items::diamond_chestplate, 1};
                require(body.loadout.set(std::move(gear)), "equipment before the first discharge");
            }
        }
        for (unsigned n = 0; n != 2; ++n) {
            auto& cow = still_creature(state, EntityKind::cow, {6.5 + n, 64., 7.5});
            const float prior = n ? 6.f : 3.f;
            require(cow.set_animal_health(10.f - prior, prior), "existing wound");
            cow.animal().injury.hurt_time = 10;
        }
        range.open(state);
        const auto hit = range.step({SetDayTime{18000}, SetGameRule{"doFireTick", 0},
                                     SummonEntity{"minecraft:lightning_bolt", {7., 64., 7.5}, {}}});
        const auto& actors = hit.overworld().entities;
        constexpr std::array hp{15.08f, 16.6f, 15.f, 16.2f, 15.08f, 16.6f, 11.f, 12.2f};
        for (unsigned n = 0; n != hp.size(); ++n) {
            const auto& mob = actors.at(n).undead();
            require(mob.health == hp[n] && mob.activity.last_hit == 5 && mob.hurt_time == 10,
                    "natural armor, diamond and the full raw cooldown");
        }
        require(actors.at(8).animal_health() == 5 && actors.at(9).animal_health() == 4 &&
                actors.at(8).animal().injury.hurt_time == 9 && actors.at(9).animal().injury.hurt_time == 9 &&
                of_kind(range.strict->events(), TraceKind::animal_environment_hurt).size() == 9,
                "weaker prior loss admits only the difference and stronger loss blocks all of it");
        const auto next = range.step();
        range.open(hit);
        require(range.step() == next, "protection survives cold reopening");
    }
}

CIRCUIT_TEST("creature air uses the measured eye height and the single precision surface on both releases") {
    constexpr std::array adult{1.3f, .765f, 1.235f, .644f, .13f};
    constexpr std::array young{.665f, .3825f, .6175f, .2975f, .13f};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool baby : {false, true}) {
        Range range(game);
        auto state = splash_floor(range);
        std::vector<CommandBody> water;
        const double top = 66.f + 8.f / 9.f;
        for (int n = 0; n < 10; ++n) {
            const auto i = n / 2;
            const auto kind = pot_animals.at(i);
            const auto y = top - (baby ? young : adult).at(i) - (n % 2 ? 0. : 1e-9);
            auto& target = still_creature(state, kind, {n + 1.5, y, 7.5});
            if (baby && kind != EntityKind::endermite) target.animal().timers.age = -14000;
            target.air = 280;
            water.emplace_back(place({n + 1, 66, 7}, blocks::water_source()));
        }
        range.open(state);
        state = range.step(std::move(water));
        const auto& list = state.level(level).entities;
        require(list.size() == 10, "one pair per species");
        for (int n = 0; n < 10; ++n) {
            require(list.at(n).air == (n % 2 ? 284 : 279), "equality is dry at the rounded surface");
        }
        range.open(state);
        state = range.step();
        for (int n = 0; n < 10; ++n) {
            require(state.level(level).entities.at(n).air == (n % 2 ? 288 : 278), "resume after a cold read");
        }
    }
}

CIRCUIT_TEST("creature air respects both breathing effects and emits a pulse independently of protection") {
    using namespace animal_arrow_event;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : pot_animals) {
        Range range(game);
        auto state = splash_floor(range);
        std::vector<CommandBody> water;
        const bool mite = kind == EntityKind::endermite;
        const float full = mite || kind == EntityKind::sheep ? 8.f : kind == EntityKind::chicken ? 4.f : 10.f;
        for (int n = 0; n < 7; ++n) {
            auto& actor = still_creature(state, kind, {n + 3.5, 64, 7.5});
            actor.air = n == 5 ? -20 : n == 6 ? -32768 : -19;
            if (n == 0) pot_fire(actor) = 119;
            if (n == 1 || n == 2 || n == 3) {
                const auto name = n == 1 ? "water_breathing" : n == 2 ? "conduit_power" : "resistance";
                require(actor.set_splash_effects({{effects::id(name).value(), {{n == 3 ? 4 : 0, 20}}}}),
                        "a live effect at the opening of the turn");
            }
            if (n == 4) {
                if (mite) {
                    actor.endermite().health -= 2;
                    actor.endermite().hurt_time = 8;
                    actor.endermite().activity.last_hit = 2;
                } else {
                    require(actor.set_animal_health(full - 2, 2), "a prior two point hit");
                    actor.animal().injury.hurt_time = 8;
                }
            }
            for (int y : {64, 65}) water.emplace_back(place({n + 3, y, 7}, blocks::water_source()));
        }
        range.open(state);
        state = range.step(std::move(water));
        const auto& list = state.level(level).entities;
        const auto events = range.strict->events();
        const auto pulses = of_kind(events, TraceKind::creature_drown);
        const auto wounds = of_kind(events, TraceKind::animal_environment_hurt);
        const auto sounds = of_kind(events, TraceKind::animal_arrow_sound);
        require(pulses.size() == 3 && pulses[0].a == 1 && pulses[1].a == 4 && pulses[2].a == 5 &&
                wounds.size() == 2 && sounds.size() == 2 && sounds[0].a == 1 && sounds[1].a == 4 &&
                environment(sounds[0].c) == Environment::drown && !(sounds[0].c & resisted) &&
                environment(sounds[1].c) == Environment::drown && (sounds[1].c & resisted),
                "resistance and equal protected hits have distinct feedback");
        constexpr std::array air{0, -15, -15, 0, 0, -21, -32769};
        for (std::size_t n = 0; n < air.size(); ++n) {
            const auto& target = list.at(n);
            const auto hp = mite ? target.endermite().health : target.animal_health();
            const auto hurt = mite ? target.endermite().hurt_time : target.animal().injury.hurt_time;
            require(target.air == air[n] && !pot_fire(target) && hp == (n == 0 || n == 4 ? full - 2 : full) &&
                    hurt == (n == 0 || n == 3 ? 9 : n == 4 ? 7 : 0), "one decrement before all status clocks");
        }
        range.open(state);
        state = range.step();
        require(state.level(level).entities.front().air == -1 &&
                of_kind(range.strict->events(), TraceKind::creature_drown).empty(), "no pulse repeated on reopen");
    }
}

CIRCUIT_TEST("creature air consumes the final credit once and honors the release order of water and death") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::chicken, EntityKind::endermite}) {
        Range range(game);
        constexpr Vec3 feet{4.5, 64, 7.5};
        const bool mite = kind == EntityKind::endermite;
        auto state = range.step({SetDifficulty{2}, SetGameRule{"doMobLoot", 1}, place({4, 63, 7}, blocks::stone())});
        auto& actor = still_creature(state, kind, feet);
        actor.air = -19;
        pot_fire(actor) = 119;
        if (mite) {
            actor.endermite().health = 1.5f;
            actor.endermite().player_credit = 1;
        } else {
            require(actor.set_animal_health(1.5f, 1), "low health");
            actor.animal().player_credit = 1;
        }
        range.open(state);
        state = range.step({place(pot_cell, blocks::water_source())});
        const auto points = reward_at(state, feet);
        const auto& list = state.level(level).entities;
        const auto& corpse = list.front();
        const bool hot = range.bundle.protocol == 772;
        require(points >= (mite ? 3 : 1) && points <= 3 && !corpse.air && pot_fire(corpse) == (hot ? 118 : 0) &&
                (mite ? corpse.endermite().death_time : corpse.animal().injury.death_time) == 1,
                "opening death consumes its first turn");
        require(mite || std::ranges::any_of(list, [hot](const auto& e) {
            return e.kind == EntityKind::item && e.item().stack.item == (hot ? items::cooked_chicken : items::chicken);
        }), "only the earlier release extinguishes a drowning creature before loot");
        const auto next = state.next_entity_id;
        range.open(state);
        state = range.step();
        require(state.next_entity_id == next && !state.level(level).entities.front().air,
                "no further breath or reward on a dead body");
    }
}

CIRCUIT_TEST("creature air samples a narrow band around the eyes at wall faces") {
    constexpr std::array eyes{1.3f, .765f, 1.235f, .644f, .13f};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = splash_floor(range);
        std::vector<CommandBody> walls;
        for (int i = 0; i < 5; ++i) {
            const auto kind = pot_animals.at(i);
            const float width = i < 3 ? .9f : .4f;
            for (int j = 0; j < 4; ++j) {
                const int x = 1 + 3 * j;
                const double center = x + (j < 2 ? 1. + width * .8f * .5 - (j == 0 ? 1.01e-7 : .99e-7) : .5);
                const double eye = j < 2 ? 66.5 : 66. - (j == 2 ? .399e-6 : .401e-6);
                still_creature(state, kind, {center, eye - eyes.at(i), i + 1.5});
                walls.emplace_back(place({x, 66, i + 1}, blocks::stone()));
            }
        }
        range.open(state);
        state = range.step(std::move(walls));
        const auto& list = state.level(level).entities;
        for (std::size_t i = 0; i < 20; ++i) {
            const auto& target = list.at(i);
            const auto hurt = target.kind == EntityKind::endermite ? target.endermite().hurt_time :
                              target.animal().injury.hurt_time;
            require(hurt == (i % 2 ? 0 : 9), "both horizontal and vertical thresholds exclude the outer point");
        }
        const auto sounds = of_kind(range.strict->events(), TraceKind::animal_arrow_sound);
        require(sounds.size() == 10 && std::ranges::all_of(sounds, [](const auto& hit) {
            return animal_arrow_event::environment(hit.c) == animal_arrow_event::Environment::in_wall;
        }), "all opening hits carry the wall source");
    }
}

CIRCUIT_TEST("creature air distinguishes breathing through full glass from partial soil occupancy") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = splash_floor(range);
        std::vector<CommandBody> walls;
        constexpr std::array names{"glass", "red_stained_glass", "oak_leaves", "mangrove_roots", "redstone_block",
                                   "soul_sand", "dirt_path", "mud", "honey_block", "snow_block"};
        for (int i = 0; i < 10; ++i) {
            auto block = animal_pot(range, names.at(i));
            if (!i) block = blocks::glass();
            if (i == 4) block = blocks::redstone_block();
            if (i == 8) block = blocks::honey();
            for (int row = 0; row < 2; ++row) {
                const auto y = 66. + (row ? .97 : .8) - 1.3f;
                still_creature(state, EntityKind::cow, {i + 1.5, y, 2.5 + row * 3});
                walls.emplace_back(place({i + 1, 66, 2 + row * 3}, block));
            }
        }
        range.open(state);
        state = range.step(std::move(walls));
        const auto& list = state.level(level).entities;
        for (int i = 0; i < 10; ++i) for (int row = 0; row < 2; ++row) {
            const bool wall = i == 4 || i == 9 || (!row && i >= 5 && i <= 7);
            require(list.at(2 * i + row).animal_health() == (wall ? 9 : 10),
                    "check the occupied part of a suffocating state");
        }
    }
}

CIRCUIT_TEST("creature air applies the wall first and only the additional drowning point under protection") {
    using namespace animal_arrow_event;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::endermite}) {
        const bool mite = kind == EntityKind::endermite;
        Range range(game);
        auto state = splash_floor(range);
        auto& e = still_creature(state, kind, {5.1, 66.5 - (mite ? .13f : 1.3f), 7.5});
        e.air = -19;
        require(e.set_splash_effects({{effects::id("resistance").value(), {{1, 40}}}}), "resistance two");
        range.open(state);
        state = range.step({place({4, 66, 7}, blocks::stone()), place({5, 66, 7}, blocks::water_source())});
        const auto events = range.strict->events();
        const auto start = std::ranges::find(events, TraceKind::animal_arrow_sound, &TraceRecord::kind);
        require(start != events.end() && events.end() - start >= 5 &&
                environment(start->c) == Environment::in_wall && !(start->c & 1024U) &&
                start[1].kind == TraceKind::animal_environment_hurt && start[2].kind == TraceKind::creature_drown &&
                start[3].kind == TraceKind::animal_arrow_sound && environment(start[3].c) == Environment::drown &&
                (start[3].c & 1024U) && start[4].kind == TraceKind::animal_environment_hurt &&
                start[4].c == start[1].b, "two losses, one damage notification and a separate air pulse");
        const auto& target = state.level(level).entities.front();
        const float after = (mite ? 8.f : 10.f) - .6f - .6f;
        require(!target.air && (mite ? target.endermite().health : target.animal_health()) == after,
                "round each half of the resisted hit independently");
        range.open(state);
        require(!range.step().level(level).entities.empty() &&
                of_kind(range.strict->events(), TraceKind::animal_environment_hurt).empty(),
                "the opening protection survives restoration");
    }
}

CIRCUIT_TEST("creature air distinguishes cell contacts and hot ground after movement") {
    using namespace animal_arrow_event;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : pot_animals) {
        Range range(game);
        auto state = splash_floor(range);
        std::vector<CommandBody> ground;
        const double radius = kind == EntityKind::chicken || kind == EntityKind::endermite ? .4f * .5 : .9f * .5;
        for (int n = 0; n < 9; ++n) {
            const int x = 2 + 4 * (n % 3), z = 2 + 4 * (n / 3);
            const auto dx = n == 1 || n == 2 ? 1. + radius - (n == 1 ? 1.01e-5 : .99e-5) : n == 8 ? 1.01 : .5;
            const auto y = n == 6 ? 64.20001 : n == 7 ? 64.2 : 64.;
            auto& e = still_creature(state, kind, {x + dx, y, z + .5});
            e.on_ground = n >= 3 && n != 4;
            if (n < 3) {
                ground.emplace_back(place({x, 62, z}, blocks::stone()));
                ground.emplace_back(place({x, 63, z}, animal_pot(range, "sand")));
                ground.emplace_back(place({x, 64, z}, animal_pot(range, "cactus")));
            } else ground.emplace_back(place({x, 63, z}, animal_pot(range, "magma_block")));
            if (n == 1 || n == 5)
                require(e.set_splash_effects({{effects::id("fire_resistance").value(), {{0, 100}}}}),
                        "fire resistance leaves cactus damage unchanged");
        }
        range.open(state);
        for (int tick = 1; tick <= 11; ++tick) {
            state = tick == 1 ? range.step(std::move(ground)) : range.step();
            const auto sounds = of_kind(range.strict->events(), TraceKind::animal_arrow_sound);
            require(sounds.size() == (tick % 10 == 1 ? 4 : 0), "exact ten-turn cadence across reopens");
            for (const auto& hit : sounds) {
                require(environment(hit.c) == (hit.a <= 3 ? Environment::cactus : Environment::hot_floor),
                        "wall and floor feedback are independent");
            }
            const auto& list = state.level(level).entities;
            for (int n = 0; n < 9; ++n) {
                const auto& e = list.at(n);
                const bool hit = n == 0 || n == 1 || n == 3 || n == 7;
                const auto hurt = kind == EntityKind::endermite ? e.endermite().hurt_time : e.animal().injury.hurt_time;
                require(hurt == (hit ? 10 - (tick - 1) % 10 : 0) && !pot_fire(e),
                        "the initial wound retains all ten ticks without ignition");
            }
            if (tick == 1 || tick == 10) range.open(state);
        }
    }
}

CIRCUIT_TEST("creature air awards only live player credit after a lethal floor contact") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool mite : {false, true}) {
        for (int credit : {1, 2}) {
            Range range(game);
            constexpr Vec3 feet{4.5, 64, 7.5};
            auto state = range.step({SetDifficulty{2}, SetGameRule{"doMobLoot", 1}});
            auto& e = still_creature(state, mite ? EntityKind::endermite : EntityKind::chicken, feet);
            e.on_ground = true;
            if (mite) {
                e.endermite().health = 1;
                e.endermite().player_credit = credit;
            } else {
                require(e.set_animal_health(1, 1), "a wounded adult");
                e.animal().player_credit = credit;
            }
            range.open(state);
            state = range.step({place({4, 63, 7}, animal_pot(range, "magma_block"))});
            const auto xp = reward_at(state, feet);
            const auto& body = state.level(level).entities.front();
            require((mite ? !body.endermite().health : !body.animal_health()) &&
                    !(mite ? body.endermite().death_time : body.animal().injury.death_time),
                    "the death clock starts after the ordinary turn");
            require(credit == 1 ? !xp : xp >= (mite ? 3 : 1) && xp <= 3, "credit expires before contact");
            range.open(state);
            require(range.step().next_entity_id == state.next_entity_id, "no duplicate drops or reward");
        }
    }
}

CIRCUIT_TEST("creature air applies the due burn before wall and breath checks except in early water contact") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::endermite}) {
        Range range(game);
        auto state = splash_floor(range);
        const bool mite = kind == EntityKind::endermite;
        const bool early = range.bundle.protocol == 769;
        std::vector<CommandBody> cells{SetGameRule{"doMobLoot", 0}};
        for (int i = 0; i < 4; ++i) {
            auto& actor = still_creature(state, kind, {2.5 + 3 * i, 64, 7.5});
            actor.air = i < 2 ? -19 : 250;
            pot_fire(actor) = 20;
            if (i % 2) {
                if (mite) actor.endermite().health = 1;
                else require(actor.set_animal_health(1, 1), "single remaining health point");
            }
            for (int y : {64, 65})
                cells.emplace_back(place({2 + 3 * i, y, 7}, i < 2 ? blocks::water_source() : blocks::stone()));
        }
        range.open(state);
        state = range.step(std::move(cells));
        const auto events = range.strict->events();
        const auto burns = of_kind(events, TraceKind::animal_arrow_burn);
        const auto pulses = of_kind(events, TraceKind::creature_drown);
        require(burns.size() == (early ? 2 : 4) && pulses.size() == (early ? 2 : 1) &&
                pulses.front().a == 1 && burns.front().a == (early ? 3 : 1),
                "a fatal burn prevents a pending oxygen update");
        for (int i = 0; i < 4; ++i) {
            const auto& body = state.level(level).entities.at(i);
            const auto hp = mite ? body.endermite().health : body.animal_health();
            const auto hurt = mite ? body.endermite().hurt_time : body.animal().injury.hurt_time;
            const auto air = i == 0 || (early && i == 1) ? 0 : i == 1 ? -19 : i == 2 ? 254 : 250;
            require(hp == (i % 2 ? 0 : (mite ? 8 : 10) - (i == 0 ? 2 : 1)) && hurt == 9 &&
                    body.air == air && pot_fire(body) == (i == 0 || (early && i == 1) ? 0 : 19),
                    "one protection window and the observed survivor or corpse fire timer");
        }
        range.open(state);
        state = range.step();
        require(pot_fire(state.level(level).entities.at(1)) == (early ? 0 : 18) &&
                of_kind(range.strict->events(), TraceKind::animal_arrow_burn).empty(),
                "a recovered burning corpse counts down without receiving another hit");
    }
}


CIRCUIT_TEST("creature air distinguishes normal and soul fires from lit and unlit campfires") {
    using namespace animal_arrow_event;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : pot_animals) {
        Range range(game);
        auto state = splash_floor(range);
        const bool late = range.bundle.protocol == 772;
        constexpr std::array names{"fire", "soul_fire", "campfire", "soul_campfire", "campfire", "fire", "soul_fire"};
        std::vector<CommandBody> terrain;
        for (std::size_t i = 0; i < names.size(); ++i) {
            const int x = 2 + 3 * static_cast<int>(i % 4), z = 2 + 4 * static_cast<int>(i / 4);
            const bool soul = i == 1 || i == 6;
            terrain.emplace_back(place({x, 63, z}, animal_pot(range, soul ? "soul_soil" : "netherrack")));
            auto cell = animal_pot(range, names.at(i));
            if (i == 4) {
                const auto key = registry::find_block(range.bundle.schema.content_release, "campfire").value();
                const std::array props{registry::Property{"lit", "false"}};
                cell = BlockState::registered(registry::state_of(key, props).value());
            }
            terrain.emplace_back(place({x, 64, z}, cell));
            auto& e = still_creature(state, kind, {x + .5, 64, z + .5});
            e.frozen_ticks = 138;
            if (i == 5) pot_fire(e) = 199;
            if (i == 6) require(e.set_splash_effects({{effects::id("fire_resistance").value(), {{0, 100}}}}),
                                "fire resistance precondition");
        }
        range.open(state);
        for (int tick = 1; tick <= 2; ++tick) {
            state = tick == 1 ? range.step(std::move(terrain)) : range.step();
            const auto sounds = of_kind(range.strict->events(), TraceKind::animal_arrow_sound);
            require(sounds.size() == (tick == 1 ? 5 : 0), "only fresh and unprotected contacts hurt");
            if (tick == 1)
                require(environment(sounds[0].c) == Environment::in_fire &&
                        environment(sounds[1].c) == Environment::in_fire &&
                        environment(sounds[2].c) == Environment::campfire &&
                        environment(sounds[3].c) == Environment::campfire, "distinct release damage identities");
            for (std::size_t i = 0; i < names.size(); ++i) {
                const auto& e = state.level(level).entities.at(i);
                const bool flame = i <= 1 || i >= 5;
                const bool mite = kind == EntityKind::endermite;
                const float full = mite || kind == EntityKind::sheep ? 8.f : kind == EntityKind::chicken ? 4.f : 10.f;
                const auto loss = i == 4 || i == 6 ? 0 : i == 1 || i == 3 ? 2 : 1;
                require((mite ? e.endermite().health : e.animal_health()) == full - loss &&
                        pot_fire(e) == (i == 5 ? 199 - tick : flame ? 160 : 0), "heat and ignition differ");
                const bool melted = flame && (late || tick > 1 || i == 5);
                require(e.frozen_ticks == (melted ? 0 : 138 - 2 * tick), "release specific melting order");
            }
            range.open(state);
        }
    }
}

CIRCUIT_TEST("creature air distinguishes opening lava from a late source and the measured surface") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::endermite}) {
        Range range(game);
        auto state = splash_floor(range);
        const bool late = range.bundle.protocol == 772;
        std::vector<CommandBody> cells;
        constexpr double top = 64.f + 8.f / 9.f;
        constexpr std::array heights{64., top - .0011, top - .0009, top - 1e-7, top + 1e-7, 64.};
        for (std::size_t i = 0; i < heights.size(); ++i) {
            const int x = 2 + 4 * static_cast<int>(i % 3), z = 2 + 5 * static_cast<int>(i / 3);
            auto& e = still_creature(state, kind, {x + .5, heights[i], z + .5});
            if (i == 5) e.tick_count = 1;
            cells.emplace_back(place({x, 64, z}, lava_source()));
        }
        range.open(state);
        for (int t = 1; t <= 2; ++t) {
            state = t == 1 ? range.step(std::move(cells)) : range.step();
            const auto hits = of_kind(range.strict->events(), TraceKind::animal_lava_hurt);
            require(hits.size() == static_cast<std::size_t>(late ? (t == 1 ? 5 : 0) : t), "opening exception applies to newborns only");
            for (std::size_t i = 0; i < heights.size(); ++i) {
                const auto& e = state.level(level).entities.at(i);
                const auto hurt = kind == EntityKind::endermite ? e.endermite().hurt_time : e.animal().injury.hurt_time;
                const bool hit = i == 5 || (late ? i < 4 : i < 2 && t == 2);
                const int clock = late ? 11 - t : i == 5 ? 10 - t : 9;
                require(pot_fire(e) == (hit ? 300 : 0) && hurt == (hit ? clock : 0),
                        "separate fluid thresholds and protection phases");
            }
            range.open(state);
        }
    }
}

CIRCUIT_TEST("creature air advances frost and thaws by two with separate damage and quench receipts") {
    using namespace animal_arrow_event;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : pot_animals) {
        Range range(game);
        auto state = splash_floor(range);
        const bool late = range.bundle.protocol == 772;
        std::vector<CommandBody> cells;
        constexpr std::array counts{139, 240, 1, -20, INT32_MAX, 139, 139, 239};
        for (std::size_t i = 0; i < counts.size(); ++i) {
            const int x = 2 + 3 * static_cast<int>(i % 4), z = 2 + 4 * static_cast<int>(i / 4);
            auto& e = still_creature(state, kind, {x + .5, 64, z + .5});
            e.frozen_ticks = counts[i];
            e.tick_count = 39;
            if (i == 5 || i == 6) pot_fire(e) = 119;
            if (i != 1 && i != 2 && i != 7)
                cells.emplace_back(place({x, 64, z}, i == 6 ? blocks::water_source() : animal_pot(range, "powder_snow")));
            if (i == 7) require(e.set_splash_effects({{effects::id("resistance").value(), {{4, 100}}}}),
                                "full resistance still records the attack");
        }
        range.open(state);
        state = range.step(std::move(cells));
        const auto hits = of_kind(range.strict->events(), TraceKind::animal_arrow_sound);
        require(hits.size() == (late ? 4 : 3) && environment(hits.front().c) == Environment::freeze &&
                (hits.back().c & resisted), "the creature clock owns the pulse even after leaving the snow");
        const auto quenches = of_kind(range.strict->events(), TraceKind::cauldron_contact);
        if (late) {
            using enum cauldron_event::Action;
            const auto tag = kind == EntityKind::endermite ? hostile_immersed : neutral_immersed;
            require(quenches.size() == 2 && cauldron_event::action(quenches[0]) == tag &&
                    cauldron_event::action(quenches[1]) == tag, "water and snow extinguish at contact");
        } else require(quenches.empty(), "the early release has no late extinguish event");
        const std::array expected{140, 238, 0, -19, INT32_MIN, late ? 140 : 1, 137, 237};
        for (std::size_t i = 0; i < counts.size(); ++i) {
            const auto& e = state.level(level).entities.at(i);
            require(e.frozen_ticks == expected[i] && !pot_fire(e), "post-contact counters match the observed release");
        }
        range.open(state);
        state = range.step();
        require(state.level(level).entities.at(4).frozen_ticks == INT32_MIN + 1 &&
                of_kind(range.strict->events(), TraceKind::animal_environment_hurt).empty(),
                "reloading never repeats an earlier pulse");
    }
}

CIRCUIT_TEST("creature air and frost survive a column return while the prior contact is discarded") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = splash_floor(range);
        auto& body = still_creature(state, EntityKind::endermite, {5.5, 64, 7.5});
        body.contact = {CreatureDrag::sweet_berry_bush, true};
        body.frozen_ticks = 137;
        body.air = -19;
        const auto uuid = body.uuid;
        const auto prior = body.id;
        range.open(state);
        state = range.step({RemoveTicket{2}});
        require(!range.strict->entity(level, prior), "the column is no longer resident");
        state = range.step({ticket(3, {}, 1)});
        require(state.overworld().entities.front().returns == state.time + 1, "pending identity change");
        range.open(state);
        state = range.step();
        const auto& back = state.overworld().entities.front();
        require(back.uuid == uuid && back.id != prior && back.tick_count == 0 && !back.contact.present() &&
                back.air == -19 && back.frozen_ticks == 137 && of_kind(range.strict->trace(), TraceKind::entity_loaded).size() == 1,
                "a new runtime ID and no pending drag or movement modifier");
    }
}

CIRCUIT_TEST("creature air distinguishes supported frost from a raw count at the fifth of a block boundary") {
    constexpr std::array offsets{.19999, .2, .200000001, .200000003, .25};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : pot_animals) {
        Range range(game);
        auto state = splash_floor(range);
        for (std::size_t i = 0; i < offsets.size(); ++i)
            still_creature(state, kind, {3.5 + i, 64 + offsets[i], 7.5}).frozen_ticks = 139;
        range.open(state);
        state = range.step();
        for (std::size_t i = 0; i < offsets.size(); ++i) {
            const auto& e = state.overworld().entities.at(i);
            require(e.frozen_ticks == 137 && e.contact.frost_modifier == (i < 3),
                    "only bodies with a non-air sample get the movement change");
        }
        range.open(state);
        state = range.step({place({3, 63, 7}, blocks::air())});
        require(state.overworld().entities.front().frozen_ticks == 135 &&
                !state.overworld().entities.front().contact.frost_modifier, "a removed support clears the modifier");
    }
}

CIRCUIT_TEST("creature air applies one pending berry snow or web step even after block removal") {
    using circuit::gameplay::CreatureDrag;
    constexpr std::array names{"sweet_berry_bush", "powder_snow", "cobweb"};
    constexpr std::array horizontal{.8f, .9f, .25f};
    constexpr std::array vertical{.75f, 1.5f, .05f};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : pot_animals) {
        Range range(game);
        auto state = splash_floor(range);
        std::vector<CommandBody> enter, leave;
        for (std::size_t i = 0; i < names.size(); ++i) {
            const int x = 4 + 2 * static_cast<int>(i);
            const Vec3 feet{x + .5, 64, 7.5};
            if (kind == EntityKind::endermite) {
                auto& body = endermite(state, feet);
                body.endermite().traits.no_gravity = true;
                body.endermite().traits.persistent = true;
            } else {
                auto& body = walking_target(state, kind, feet);
                body.animal().no_gravity = true;
                require(body.set_animal_traits({.mobile = true, .floating = true}), "floating adult");
            }
            state.level(level).entities.back().velocity = {.25, .125, 0};
            enter.emplace_back(place({x, 64, 7}, animal_pot(range, names[i])));
            leave.emplace_back(place({x, 64, 7}, blocks::air()));
        }
        range.open(state);
        state = range.step(std::move(enter));
        for (std::size_t i = 0; i < names.size(); ++i) {
            const auto& e = state.overworld().entities.at(i);
            require(e.position == Vec3{4.75 + i * 2, 64.125, 7.5} && e.velocity == Vec3{.25 * .91f, .125 * .98f, 0} &&
                    e.contact.drag == static_cast<CreatureDrag>(i + 1) && e.contact.frost_modifier == (i == 1),
                    "ordinary first step followed by a pending restriction");
        }
        range.open(state);
        state = range.step(std::move(leave));
        for (std::size_t i = 0; i < names.size(); ++i) {
            const auto& e = state.overworld().entities.at(i);
            const Vec3 expected{4.75 + i * 2 + .25 * .91f * horizontal[i], 64.125 + .125 * .98f * vertical[i], 7.5};
            require(e.position == expected && e.velocity == Vec3{} && !e.contact.present() && !e.frozen_ticks,
                    "stored velocity is scaled for displacement then consumed");
        }
        range.open(state);
        const auto next = range.step();
        for (std::size_t i = 0; i < names.size(); ++i)
            require(next.overworld().entities.at(i).position == state.overworld().entities.at(i).position,
                    "one contact cannot move the creature twice");
    }
}

CIRCUIT_TEST("creature air samples the inset corner on entry and separates a vertical leg only in 772") {
    using circuit::gameplay::CreatureDrag;
    struct Trial { double from, to, lift; bool old, modern; };
    constexpr Trial trials[]{
        {-.6, 1.65, 0, true, true},
        {.2f - .00002, 1.65, 0, true, true},
        {.2f + .00002, 1.65, 0, false, false},
        {.5, 1.65, .15, false, true},
        {.5, -.65, 0, true, true},
        {.05, -.65, 0, false, false},
        {.5, -.65, .15, true, true}
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = splash_floor(range);
        std::vector<CommandBody> blocks;
        int z{};
        for (const auto& trial : trials) {
            z += 2;
            auto& e = endermite(state, {5 + trial.from, 64., z + .5});
            e.endermite().traits.persistent = e.endermite().traits.no_gravity = true;
            e.velocity = {trial.to - trial.from, trial.lift, 0};
            blocks.emplace_back(place({5, 64, z}, animal_pot(range, "cobweb")));
        }
        range.open(state);
        state = range.step(std::move(blocks));
        for (std::size_t i = 0; i < std::size(trials); ++i) {
            const auto& e = state.overworld().entities.at(i);
            const bool caught = range.bundle.protocol == 772 ? trials[i].modern : trials[i].old;
            require(e.contact.drag == (caught ? CreatureDrag::cobweb : CreatureDrag::none) &&
                    std::abs(e.position.x - 5 - trials[i].to) < 1e-12,
                    "the traversed cell can restrict a later step without clipping this one");
        }
        range.open(state);
    }
}

CIRCUIT_TEST("creature air separates a water exit from a full crossing and keeps the older initial lava exception") {
    struct Trial { double from, to, lift; bool old, modern; };
    constexpr Trial trials[]{
        {-.7, .1, 0, true, true},
        {-.7, 1.58, 0, false, true},
        {.5, 1.65, 0, true, false},
        {.5, 1.65, .15, true, true},
        {1.5, -.5, 0, false, true}
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool lava : {false, true}) {
        Range range(game);
        auto state = splash_floor(range);
        std::vector<CommandBody> cells;
        int z{};
        for (const auto& trial : trials) {
            z += 2;
            auto& e = endermite(state, {5 + trial.from, 64., z + .5});
            e.endermite().traits.persistent = e.endermite().traits.no_gravity = true;
            e.velocity = {trial.to - trial.from, trial.lift, 0};
            if (!lava) pot_fire(e) = 119;
            cells.emplace_back(place({5, 64, z}, lava ? animal_pot(range, "lava") : blocks::water_source()));
        }
        range.open(state);
        state = range.step(std::move(cells));
        for (std::size_t i = 0; i < std::size(trials); ++i) {
            const auto& e = state.overworld().entities.at(i);
            const bool contact = range.bundle.protocol == 772 ? trials[i].modern : !lava && trials[i].old;
            const auto expected = lava ? (contact ? 300 : 0) : (contact ? 0 : 118);
            require(pot_fire(e) == expected && e.endermite().health == (lava && contact ? 4.f : 8.f),
                    "only the measured release and movement phases apply");
        }
        range.open(state);
    }
}
Entity& test_zombie(WorldDump& state, Vec3 feet, PlayerKey target = {}) {
    auto& actor = state.level(level).entities.emplace_back(EntityKind::zombie);
    actor.assign_spawn_id({state.next_entity_id++});
    actor.uuid = {8, actor.id.value};
    actor.position = feet;
    actor.zombie().activity.target = target;
    actor.zombie().persistent = true;
    return actor;
}

CIRCUIT_TEST("zombified piglin lightning conversion changes identity before the next discharge") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto difficulty : {0, 2}) {
        Range range(game);
        auto state = splash_floor(range);
        auto& pig = still_creature(state, EntityKind::pig, {5.5, 64., 7.5});
        const auto old = pig.uuid;
        pig.animal().timers.age = -420;
        pig.animal().timers.arrow_fire = 41;
        require(pig.set_animal_name({}, true), "visible without a name");
        const auto resistance = effects::id("resistance").value();
        require(pig.set_splash_effects({{resistance, {{0, 70}}}}), "the pig has Resistance I");
        range.open(state);
        const auto first = range.step({SetDifficulty{static_cast<std::uint8_t>(difficulty)},
            SetGameRule{"doFireTick", 0}, SummonEntity{"minecraft:lightning_bolt", {5., 64., 7.5}, {}}});
        const auto events = range.strict->events();
        const auto conversion = std::ranges::find(events, TraceKind::piglin_conversion, &TraceRecord::kind);
        const auto& bodies = first.overworld().entities;
        if (!difficulty) {
            require(conversion == events.end() && bodies.front().kind == EntityKind::pig &&
                    bodies.front().uuid == old && bodies.front().animal_health() == 6.f,
                    "peaceful keeps and injures the pig");
            continue;
        }
        require(conversion != events.end() && conversion - events.begin() >= 4 &&
                conversion->key.root == 2 && conversion->a == 1 && conversion->b == 3 && conversion->c == 1 &&
                conversion[-4].kind == TraceKind::entity_spawned && conversion[-4].a == conversion->b &&
                conversion[-3].kind == TraceKind::entity_spawn_position &&
                conversion[-2].kind == TraceKind::entity_spawn_velocity &&
                conversion[-1].kind == TraceKind::entity_removed && conversion[-1].a == conversion->a,
                "spawn the replacement and retire the pig under the bolt");
        require(bodies.size() == 2 && bodies.front().kind == EntityKind::lightning_bolt &&
                bodies.back().kind == EntityKind::zombified_piglin && bodies.back().uuid != old,
                "new identity is outside the original strike list");
        const auto& e = bodies.back();
        const auto& z = e.zombie();
        require(z.health == 20 && z.no_ai && z.no_gravity && z.persistent && z.baby &&
                !z.activity.arrow_fire && !z.hurt_time && z.loadout.get().equipment[0] == ItemStack{items::golden_sword, 1} &&
                e.animal_name_visible() == (range.bundle.protocol == 772) && e.animal_effects().size() == 1,
                "age, flags, release-specific visibility and surviving potion");
        const auto second = range.step();
        const auto& hit = second.overworld().entities.back();
        require(hit.kind == EntityKind::zombified_piglin && hit.zombie().health == 16.064f &&
                hit.zombie().hurt_time == 9 && !hit.zombie().activity.arrow_fire, "armor before inherited Resistance");
        const auto wounds = of_kind(range.strict->events(), TraceKind::animal_arrow_sound);
        require(wounds.size() == 1 && (wounds.front().c & animal_arrow_event::zombified_piglin) &&
                animal_arrow_event::environment(wounds.front().c) == animal_arrow_event::Environment::lightning_bolt,
                "the second strike refers to the replacement");
        range.open(first);
        require(range.step() == second, "reopen between the replacement and the second hit");
    }
}

CIRCUIT_TEST("zombified piglin summons distinguish explicit and prepared gear in all dimensions") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto host : level_order) {
        Range range(game);
        if (host != level) range.step({ticket(3, {}, 1)}, host);
        SpawnZombie fixed;
        fixed.zombified_piglin = true;
        fixed.position = {4.5, 64, 2.5};
        fixed.baby = fixed.persistent = fixed.no_ai = fixed.no_gravity = true;
        SpawnZombie spawned;
        spawned.zombified_piglin = spawned.natural = true;
        spawned.position = {7.5, 64, 2.5};
        const auto cold = range.step({SetDifficulty{2}, SetDayTime{6000}, fixed, spawned}, host);
        const auto& bodies = cold.level(host).entities;
        require(bodies.size() == 2 && bodies.front().kind == EntityKind::zombified_piglin &&
                bodies.front().zombie().baby && !bodies.front().zombie().loadout.present(), "explicit bare hand");
        const auto& profile = bodies.back().zombie().loadout.get();
        require(bodies.back().kind == EntityKind::zombified_piglin && profile.follow_bonus && profile.knockback_bonus &&
                profile.reinforcements == 0. && profile.equipment[0] == ItemStack{items::golden_sword, 1},
                "prepared gold sword and no reinforcement chance");
        range.open(cold);
        require(range.step({SetDifficulty{0}}, host).level(host).entities.empty(), "peaceful clears prepared and persistent");
    }
}

Entity& test_piglin(WorldDump& state, Vec3 at) {
    auto& actor = test_zombie(state, at);
    actor.set_kind(EntityKind::zombified_piglin);
    actor.zombie().persistent = actor.zombie().no_gravity = true;
    return actor;
}

CIRCUIT_TEST("zombified piglin initial strikes differ from later retaliation and nearby alerts") {
    constexpr PlayerKey player{17, 20};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool mature : {false, true}) {
        Range range(game);
        auto state = range.step({SetDifficulty{2}, SetDayTime{18000}, PlayerPresence{player, {3.5, 64, 7.5}},
                                 PlayerMode{player, 0}, place({3, 63, 7}, blocks::stone())});
        auto& actor = test_piglin(state, {5.5, 64, 7.5});
        actor.tick_count = mature ? 4 : 0;
        test_piglin(state, {8.5, 74, 7.5});
        test_piglin(state, {10.5, 75, 7.5});
        test_piglin(state, {11.5, 64, 7.5}).zombie().no_ai = true;
        range.open(state);
        const auto first = range.step({PlayerAttackAnimal{player, {1}, 30}});
        const auto strikes = of_kind(range.strict->events(), TraceKind::hostile_hurt);
        require(strikes.size() == 1 && (strikes.front().c & strike::zombified_piglin), "species in the melee result");
        const auto& bodies = first.overworld().entities;
        require(bodies[0].zombie().health == 19.06f && !bodies[0].piglin().angry_speed,
                "wound precedes the attack speed modifier");
        for (unsigned i = 0; i < 4; ++i) {
            const auto& mood = bodies[i].piglin();
            if (mature && i < 2) {
                require(mood.angry_at == player && mood.anger_time >= 400 && mood.anger_time <= 800,
                        "the direct target and the ally within ten blocks remember the attacker");
            } else require(mood == PiglinAnger{}, "first turn, higher ally and disabled AI remain neutral");
        }
        const auto second = range.step();
        require(second.overworld().entities.front().piglin().angry_speed == mature, "adult speed on the following turn");
        range.open(first);
        require(range.step() == second, "reopen before enabling the speed modifier");
    }
}

CIRCUIT_TEST("zombified piglin hostility counts down when the owner is absent and persists across reload") {
    constexpr PlayerKey target{17, 20};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool sword : {false, true}) {
        Range range(game);
        auto state = range.step({SetDifficulty{2}, PlayerPresence{target, {4.5, 64, 7.5}}, PlayerMode{target, 0},
                                 place({4, 63, 7}, blocks::stone()), SetDayTime{6000}});
        auto& actor = test_piglin(state, {5.5, 64, 7.5});
        actor.tick_count = 5;
        actor.piglin() = {target, 602, 1, 100};
        actor.zombie().activity.target = target;
        if (sword) {
            UndeadProfile gear;
            gear.equipment[0] = {items::golden_sword, 1};
            require(actor.zombie().loadout.set(gear), "ordinary sword");
        }
        range.open(state);
        const auto awake = range.step();
        const auto sounds = of_kind(range.strict->events(), TraceKind::piglin_angry_sound);
        require(sounds.size() == 1 && sounds.front().a == 1 &&
                range.strict->player(target)->avatar->living.health == (sword ? 12 : 15) &&
                awake.overworld().entities.front().piglin().anger_time == 602, "attack, sound and held clock");
        range.open(awake);
        const auto away = range.step({PlayerMode{target, 3}});
        require(away.overworld().entities.front().piglin().anger_time == 601 &&
                away.overworld().entities.front().zombie().activity.target == PlayerKey{} &&
                of_kind(range.strict->events(), TraceKind::piglin_angry_sound).empty(), "spectator releases the target");
        auto ending = away;
        ending.level(level).entities.front().piglin().anger_time = 1;
        range.open(ending);
        const auto quiet = range.step();
        require(quiet.overworld().entities.front().piglin() == PiglinAnger{}, "final tick clears every grievance field");
    }
}

CIRCUIT_TEST("zombie summons distinguish absent tags and explicit gear across reload and dimensions") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto host : {level, DimensionId::the_nether, DimensionId::the_end}) {
        Range range(game);
        // Ticket 2 already belongs to the overworld in this fixture.
        if (host != level) range.step({ticket(3, {}, 1)}, host);
        SpawnZombie cmd;
        cmd.position = {3.5, 64, 2.5};
        cmd.velocity.x = .25;
        cmd.health = 17.25f;
        cmd.pitch = -26;
        cmd.yaw = 95;
        cmd.baby = cmd.no_ai = cmd.no_gravity = cmd.persistent = cmd.left_handed = true;
        cmd.slots = 33;
        cmd.equipment = {{items::iron_sword, 1, 8}, {items::iron_helmet, 1, 6}};
        auto other = SpawnZombie{};
        other.position = {7.5, 64, 2.5};
        other.natural = true;
        auto state = range.step({SetDifficulty{2}, SetDayTime{18000}, cmd, other}, host);
        const auto& entries = state.level(host).entities;
        require(entries.size() == 2 && entries[0].seeded && entries[1].seeded, "two distinct prepared streams");
        const auto& z = entries[0].zombie();
        const auto& p = z.loadout.get();
        require(z.baby && z.no_ai && z.no_gravity && z.persistent && z.left_handed && z.pitch == -26 && z.yaw == 95 &&
                z.health == 17.25f && !p.knockback_bonus && p.equipment[0] == cmd.equipment[0] &&
                p.equipment[5] == cmd.equipment[1] && p.drop_chances[5] == (range.bundle.protocol == 769 ? 0.f : .085f),
                "the explicit profile retains each occupied slot");
        const auto& natural = entries[1].zombie().loadout.get();
        require(natural.knockback_bonus && natural.reinforcements && natural.follow_bonus &&
                *natural.knockback_bonus < .05 && *natural.reinforcements < .1, "prepared spawn modifiers");
        range.open(state);
        const auto next = range.step({}, host);
        const auto& copy = next.level(host).entities.front();
        require(copy.position == cmd.position && copy.zombie().loadout == z.loadout &&
                copy.velocity.x == entries[0].velocity.x * (range.bundle.protocol == 769 ? .98 : 1.), "saved NoAI motion");
        const auto peaceful = range.step({SetDifficulty{0}}, host);
        require(peaceful.level(host).entities.empty(), "peaceful also removes persistent bodies");
    }
}

CIRCUIT_TEST("zombie sunlight needs an open sky and a bare head and a saved burn pulse lasts one turn") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({SetDifficulty{2}, SetDayTime{6000}, place({6, 70, 4}, blocks::stone())});
        for (int i = 0; i < 3; ++i) {
            auto& actor = test_zombie(state, {2.5 + i * 2, 64, 4.5});
            actor.own_random = 0;
            actor.zombie().no_ai = actor.zombie().no_gravity = true;
            if (i == 1) {
                ZombieProfile profile;
                profile.equipment[5] = {items::iron_helmet, 1};
                require(actor.zombie().loadout.set(profile), "head slot");
            }
        }
        range.open(state);
        state = range.step();
        const auto& actors = state.level(level).entities;
        require(actors.at(0).zombie().activity.arrow_fire == 160 && actors[0].zombie().health == 20 &&
                !actors.at(1).zombie().activity.arrow_fire && !actors.at(2).zombie().activity.arrow_fire,
                "first exposed trial, helmet and opaque roof");
        require(!actors[0].zombie().cooled && actors[1].zombie().cooled == (range.bundle.protocol == 769) &&
                actors[2].zombie().cooled == (range.bundle.protocol == 769), "ignition replaces the idle Fire value");
        range.open(state);
        state = range.step({SetDayTime{18000}});
        const auto& z = state.level(level).entities.at(0).zombie();
        require(z.health == 19 && z.hurt_time == 9 && z.activity.arrow_fire == 159 &&
                of_kind(range.strict->events(), TraceKind::animal_arrow_burn).size() == 1, "one opening pulse");
        state.weather.raining = true;
        state.weather.rain_level = .3f;
        state.weather.rain_time = 600;
        range.open(state);
        const auto wet = range.step();
        require(!wet.level(level).entities.at(0).zombie().activity.arrow_fire, "visible rain extinguishes fire at night");
    }
}

CIRCUIT_TEST("zombie pursuits use release ground acceleration and the ten-block route survives reload") {
    constexpr PlayerKey player{17, 20};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        std::vector<CommandBody> commands{SetDifficulty{2}, SetDayTime{18000},
                                          PlayerPresence{player, {1.5, 64, 7.5}}, PlayerMode{player, 0}};
        for (int x = 0; x < 13; ++x) commands.emplace_back(place({x, 63, 7}, blocks::stone()));
        auto state = range.step(std::move(commands));
        auto& actor = test_zombie(state, {11.5, 64, 7.5}, player);
        actor.zombie().yaw = 90;
        actor.on_ground = true;
        actor.velocity.y = -.0784000015258789;
        for (int i = 0; i < 5; ++i) {
            range.open(state);
            state = range.step();
            const auto& z = state.level(level).entities.at(0);
            require(z.zombie().activity.target == player && z.on_ground && z.position.x < 11.5 && z.velocity.x < 0,
                    "route towards the visible player");
            if (i == 0) {
                const auto expected = range.bundle.protocol == 769 ? -.028305737774353114 : -.028883404402804506;
                require(z.velocity.x == expected, "measured thrust and friction");
            }
        }
        const auto released = range.step({PlayerMode{player, 1}});
        require(released.level(level).entities.at(0).zombie().activity.target == PlayerKey{}, "creative target released");
    }
}

CIRCUIT_TEST("zombie melee scales sword and shovel damage by difficulty before the player defense") {
    constexpr PlayerKey victim{17, 20};
    constexpr Vec3 feet{5.5, 64, 2.5}, enemy{5.5, 64, 3.5};
    constexpr std::array<float, 9> loss{2.5f, 5, 4.25f, 3, 8, 6.5f, 4.5f, 12, 9.75f};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (unsigned i = 0; i < loss.size(); ++i) {
        Range range(game);
        auto state = range.step({SetDifficulty{static_cast<std::uint8_t>(1 + i / 3)}, SetDayTime{18000},
                                 PlayerPresence{victim, feet}, PlayerMode{victim, 0},
                                 place({5, 63, 2}, blocks::stone()), place({5, 63, 3}, blocks::stone())});
        auto& body = test_zombie(state, enemy, victim);
        body.tick_count = 1;
        if (i % 3) {
            ZombieProfile profile;
            profile.equipment[0] = {i % 3 == 1 ? items::iron_sword : items::iron_shovel, 1};
            require(body.zombie().loadout.set(profile), "hostile weapon");
        }
        range.open(state);
        state = range.step();
        const auto events = range.strict->events();
        const auto attack = std::ranges::find(events, TraceKind::hostile_attack, &TraceRecord::kind);
        require(attack != events.end() && attack->a == 1 && attack->b == victim.hi && attack->c == victim.lo &&
                range.strict->player(victim)->avatar->living.health == 20 - loss[i] &&
                state.level(level).entities.at(0).zombie().activity.attack_delay == 20, "attributed hostile attack");
        range.open(state);
        state = range.step();
        require(of_kind(range.strict->events(), TraceKind::hostile_attack).empty() &&
                state.level(level).entities.at(0).zombie().activity.attack_delay == 19, "cooldown survives reload");
    }
}

CIRCUIT_TEST("the attack knockback attribute of a zombie pushes along its heading") {
    // survival/creature_attributes: half a point of speed for each point,
    // after the usual push away from the zombie.
    constexpr PlayerKey victim{17, 20};
    constexpr Vec3 feet{5.5, 64, 2.5}, enemy{5.5, 64, 3.5};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const double force : {0., .5, 1.}) {
        Range range(game);
        auto state = range.step({SetDifficulty{2}, SetDayTime{18000}, PlayerPresence{victim, feet}, PlayerMode{victim, 0},
                                 PlayerMove{victim, feet, 0, 0, true}, place({5, 63, 2}, blocks::stone()), place({5, 63, 3}, blocks::stone())});
        auto& body = test_zombie(state, enemy, victim);
        body.tick_count = 1;
        require(body.set_saved_attributes(SavedAttributes::make({{AttributeKey::attack_knockback, force, {}}}).value()), "a base");
        range.open(state);
        state = range.step();
        const auto events = range.strict->events();
        const auto push = std::ranges::find(events, TraceKind::player_impulse, &TraceRecord::kind);
        require(push != events.end(), "a fresh wound");
        const auto yaw = state.level(level).entities.at(0).zombie().yaw * std::numbers::pi / 180.;
        const double z = force ? -.2 + .5 * force * std::cos(yaw) : -.4;
        require(std::abs(std::bit_cast<double>(push->c) - z * .546) < 1e-4, "the way back");
        require(std::abs(std::bit_cast<double>(push->b) - (force ? .313600 : .275184)) < 1e-4, "a second push lifts to the limit");
    }
}

CIRCUIT_TEST("zombie arrows use twenty point health and credit a lethal hit before corpse removal") {
    constexpr PlayerKey owner{17, 20};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool baby : {false, true}) for (bool loot : {false, true}) {
        Range range(game);
        auto state = range.step({SetDifficulty{2}, SetDayTime{18000}, SetGameRule{"doMobLoot", loot ? 1 : 0},
                                 PlayerPresence{owner, {11.5, 64, 7.5}}, PlayerMode{owner, 1}});
        auto& target = test_zombie(state, {4.5, 64, 7.5});
        target.zombie().no_ai = target.zombie().no_gravity = true;
        target.zombie().baby = baby;
        plain_arrow(state, {3.5, 64.25, 7.5}, 1.25);
        range.open(state);
        state = range.step();
        const auto events = range.strict->events();
        const auto hit = std::ranges::find(events, TraceKind::hostile_projectile_hurt, &TraceRecord::kind);
        require(hit != events.end() && hit - events.begin() >= 2 && hit[-1].kind == TraceKind::player_arrow_source &&
                hit[-2].kind == TraceKind::animal_arrow_sound && (hit[-2].c & animal_arrow_event::zombie) &&
                bool(hit[-2].c & 512) == baby && hit->c == 20 && read_hostile_health(hit->b) == 17.06f,
                "first unenchanted hit and owner");
        auto& wounded = state.level(level).entities.at(0).zombie();
        require(wounded.hurt_time == 10 && wounded.player_credit == 100, "target already advanced");
        wounded.health = 1;
        plain_arrow(state, {3.5, 64.25, 7.5}, 2.5);
        range.open(state);
        state = range.step();
        int experience{};
        const auto& bodies = state.level(level).entities;
        require(!bodies.at(0).zombie().health && !bodies.at(0).zombie().death_time, "stronger fatal shot");
        for (const auto& e : bodies) if (e.kind == EntityKind::experience_orb)
            experience += e.orb().experience * e.orb().orbs;
        require(experience == (loot ? baby ? 12 : 5 : 0), "age-specific XP and loot rule");
        range.open(state);
        for (int turn = 0; turn < 20; ++turn) {
            state = range.step();
            require(of_kind(range.strict->events(), TraceKind::entity_spawned).empty(), "no second reward");
        }
        require(std::ranges::none_of(state.level(level).entities, [](const auto& e) {
            return e.kind == EntityKind::zombie;
        }), "remove the corpse at twenty");
    }
}

CIRCUIT_TEST("zombie punches share one protection window and report each attack") {
    constexpr PlayerKey player{17, 20};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({SetDifficulty{2}, SetDayTime{18000}, PlayerPresence{player, {3.5, 64, 7.5}},
                                 PlayerMode{player, 0}, place({3, 63, 7}, blocks::stone())});
        auto& body = test_zombie(state, {4.5, 64, 7.5});
        body.zombie().no_ai = true;
        range.open(state);
        const auto strike = PlayerAttackAnimal{player, {1}, 30};
        state = range.step({strike, strike});
        const auto records = of_kind(range.strict->events(), TraceKind::hostile_hurt);
        require(records.size() == 2 && records.front().a == 1 &&
                state.level(level).entities.at(0).zombie().health == 19.06f, "only the first hit changes health");
        range.open(state);
        state = range.step({strike});
        require(state.level(level).entities.at(0).zombie().health == 19.06f, "recovery still protects the target");
    }
}


Entity& rocket_at(Range& range, WorldDump& state, Vec3 position, Vec3 velocity, bool angled, bool star) {
    auto& body = state.level(level).entities.emplace_back(EntityKind::firework_rocket);
    body.assign_spawn_id({state.next_entity_id++});
    body.uuid = {7, body.id.value};
    body.position = position;
    body.velocity = velocity;
    body.seeded = true;
    body.own_random = 1742;
    auto& rocket = body.rocket();
    rocket.angled = angled;
    rocket.left_owner = true;
    rocket.projectile = {items::firework_rocket, 1};
    rocket.lifetime = 24;
    if (star) {
        // Flight one, a small ball, two empty color lists, no trail or flicker.
        const std::uint16_t type = range.bundle.protocol == 769 ? 56 : 60;
        auto data = std::vector<std::byte>(7);
        data.at(0) = data.at(1) = std::byte{1};
        rocket.projectile.components = ComponentPatch::make(range.bundle.protocol, {{type, std::move(data)}}, {}, {});
        rocket.explosions = 1;
    }
    return body;
}

CIRCUIT_TEST("firework free flight accelerates before movement while angled flight preserves motion") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step();
        auto& first = rocket_at(range, state, {3, 64, 4}, {.002, .05, -.001}, false, false);
        first.rocket().owner = {17, 20};
        first.rocket().left_owner = false;
        auto& second = rocket_at(range, state, {7, 64, 7}, {0, .25, .5}, true, false);
        second.rocket().life = 23;
        range.open(state);
        state = range.step();
        const auto& shots = state.level(level).entities;
        require(shots.size() == 2 && shots[0].position == Vec3{3 + .002 * 1.15, 64 + .09, 4 - .001 * 1.15} &&
                shots[0].velocity == Vec3{.002 * 1.15, .05 + .04, -.001 * 1.15} &&
                shots[0].rocket().left_owner && shots[0].rocket().life == 1, "first lift and absent owner");
        require(shots[1].position == Vec3{7, 64.25, 7.5} && shots[1].velocity == Vec3{0, .25, .5} &&
                shots[1].rocket().life == 24, "expiry is strict");
        require(of_kind(range.strict->events(), TraceKind::firework_launch).size() == 1 &&
                of_kind(range.strict->events(), TraceKind::firework_burst).empty(), "one initial launch");
        range.open(state);
        state = range.step();
        const auto& survivor = state.level(level).entities;
        require(survivor.size() == 1 && survivor[0].id.value == 1 &&
                survivor[0].rocket().life == 2 && survivor[0].own_random == 1742,
                "no second roll or shake on a restored turn");
        const auto bursts = of_kind(range.strict->events(), TraceKind::firework_burst);
        require(bursts.size() == 1 && bursts[0].a == 2 &&
                of_kind(range.strict->events(), TraceKind::firework_launch).empty(), "one expired rocket");
    }
}

CIRCUIT_TEST("firework collision stops the box and only a star turns the wall into an immediate burst") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto star : {false, true}) {
            Range range(game);
            auto state = range.step({place({3, 64, 5}, blocks::stone())});
            rocket_at(range, state, {3.5, 64.5, 4}, {0, 0, 1.6}, true, star);
            range.open(state);
            state = range.step();
            const auto& shots = state.level(level).entities;
            const auto events = range.strict->events();
            const auto launch = std::ranges::find(events, TraceKind::firework_launch, &TraceRecord::kind);
            const auto burst = std::ranges::find(events, TraceKind::firework_burst, &TraceRecord::kind);
            require(launch != events.end(), "launch is not suppressed by first-turn contact");
            if (star) {
                require(shots.empty() && burst < launch && burst->a == 1 && burst->pos == BlockPos{3, 64, 4},
                        "the status precedes the launch sound");
            } else {
                require(burst == events.end() && shots.size() == 1 && shots[0].position == Vec3{3.5, 64.5, 4.875} &&
                        shots[0].velocity == Vec3{0, 0, 1.6}, "wall leaves the angled velocity intact");
                range.open(state);
                state = range.step();
                const auto& still = state.level(level).entities.at(0);
                require(still.position.z == 4.875 && still.velocity.z == 1.6 && still.rocket().life == 2,
                        "repeated clipping does not consume the fuse twice");
            }
        }
    }
}

CIRCUIT_TEST("firework burst compares feet distance and two visibility rays including contact at radius five") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto distance : {3., 5., 5.001}) {
            for (const auto covered : {false, true}) {
                Range range(game);
                std::vector<CommandBody> setup{place({static_cast<int>(2.5 + distance), 63, 3}, blocks::stone())};
                if (covered) {
                    setup.emplace_back(place({4, 64, 3}, blocks::stone()));
                    setup.emplace_back(place({4, 65, 3}, blocks::stone()));
                }
                auto state = range.step(std::move(setup));
                walking_target(state, EntityKind::cow, {2.5 + distance, 64, 3.5});
                auto& fuse = rocket_at(range, state, {2.5, 64, 3.5}, {}, true, true).rocket();
                fuse.life = fuse.lifetime;
                range.open(state);
                state = range.step();
                const auto& animals = state.level(level).entities;
                const auto& cow = animals.at(0);
                const bool touch = !covered && distance <= 5.;
                const auto sources = of_kind(range.strict->events(), TraceKind::firework_damage_source);
                require(animals.size() == 1 && cow.kind == EntityKind::cow &&
                        of_kind(range.strict->events(), TraceKind::firework_burst).size() == 1, "spent rocket");
                require((cow.velocity.x > 0.) == touch && sources.size() == std::size_t(touch),
                        "the edge is a zero-damage contact, a solid wall blocks both rays");
                require((cow.animal().injury.damage > 0) == (touch && distance < 5.), "positive damage only inside");
            }
        }
    }
}

CIRCUIT_TEST("firework height check accounts for already elapsed lift across a cold restore") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step();
        auto& flying = rocket_at(range, state, {3, 6000, 4}, {0, 22, 0}, false, false);
        const std::uint16_t type = range.bundle.protocol == 769 ? 56 : 60;
        flying.rocket().projectile.components = ComponentPatch::make(range.bundle.protocol,
            {{type, {std::byte{255}, std::byte{1}, std::byte{0}}}}, {}, {});
        flying.rocket().life = 550;
        flying.rocket().lifetime = 2567;
        range.open(state);
        state = range.step();
        const auto& live = state.level(level).entities.at(0);
        require(live.position.y == 6000 + 22.04 && live.rocket().life == 551, "above normal entity ceiling");
        range.open(state);
    }
}

CIRCUIT_TEST("firework dispenser launches one charge outside each face before the directional smoke") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto facing : {Direction::down, Direction::up, Direction::north,
                            Direction::south, Direction::west, Direction::east}) {
            Range range(game);
            constexpr BlockPos machine{4, 64, 4};
            const auto dir = offset(facing);
            const auto power = machine.relative(dir.dy ? Direction::west : Direction::down);
            range.step({place(machine, blocks::dispenser(facing)), insert(machine, 0, items::firework_rocket, 3)});
            const auto armed = range.step({place(power, blocks::redstone_block())});
            range.open(armed);
            WorldDump after;
            for (int i = 0; i < 6; ++i) {
                after = range.step();
                if (!after.level(level).entities.empty()) break;
            }
            const auto& objects = after.level(level).entities;
            const auto& slots = after.level(level).block_entities;
            require(objects.size() == 1 && objects[0].kind == EntityKind::firework_rocket &&
                    slots.size() == 1 && slots[0].second.slots.at(0) == ItemStack{items::firework_rocket, 2},
                    "one stack consumed only after a successful launch");
            const auto& body = objects[0];
            const auto& r = body.rocket();
            require(r.projectile == ItemStack{items::firework_rocket, 1} && r.owner == PlayerKey{} && r.angled &&
                    r.left_owner && r.lifetime >= 20 && r.lifetime <= 31, "one short unowned projectile");
            const auto velocity = body.velocity;
            require(std::abs(velocity.x - dir.dx * .5) < .008614 && std::abs(velocity.y - dir.dy * .5) < .008614 &&
                    std::abs(velocity.z - dir.dz * .5) < .008614, "dispenser speed and spread");
            const auto events = range.strict->trace();
            const auto start = std::ranges::find(events, TraceKind::entity_spawn_position, &TraceRecord::kind);
            const auto effect = std::ranges::find(events, TraceKind::level_event, &TraceRecord::kind);
            constexpr double delta = .5000099999997474;
            require(start < effect && std::bit_cast<double>(start->a) == 4.5 + delta * dir.dx &&
                    std::bit_cast<double>(start->b) == 64.5 + delta * dir.dy &&
                    std::bit_cast<double>(start->c) == 4.5 + delta * dir.dz, "exact face offset at spawn");
            require(events.end() - effect >= 2 && effect->pos == machine && effect->a == 1004 && !effect->b &&
                    effect[1].kind == TraceKind::level_event && effect[1].pos == machine && effect[1].a == 2000 &&
                    effect[1].b == std::to_underlying(facing), "local launch effect then directional smoke");
            range.open(after);
            const auto next = range.step();
            require(next.level(level).entities.at(0).rocket().life == r.life + 1 &&
                    of_kind(range.strict->events(), TraceKind::level_event).empty(), "no repeated dispenser events");
        }
    }
}

CIRCUIT_TEST("drowned summons keep their species and equipment through dimension recovery") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto host : {level, DimensionId::the_nether, DimensionId::the_end}) {
        Range range(game);
        if (host != level) range.step({ticket(3, {}, 1)}, host);
        SpawnZombie explicit_body;
        explicit_body.position = {3.5, 64, 2.5};
        explicit_body.drowned = explicit_body.baby = explicit_body.persistent = explicit_body.no_ai = true;
        explicit_body.slots = 3;
        explicit_body.equipment = {{items::trident, 1, 6}, {items::nautilus_shell, 1}};
        SpawnZombie prepared;
        prepared.position = {8.5, 64, 2.5};
        prepared.natural = prepared.drowned = true;
        auto state = range.step({SetDifficulty{2}, SetDayTime{18000}, explicit_body, prepared}, host);
        const auto& list = state.level(host).entities;
        require(list.size() == 2 && list[0].kind == EntityKind::drowned && list[1].kind == EntityKind::drowned &&
                list[0].uuid != list[1].uuid && list[0].seeded && list[1].seeded, "two identities");
        const auto& gear = list[0].drowned().loadout.get();
        require(list[0].drowned().baby && gear.equipment[0] == explicit_body.equipment[0] &&
                gear.equipment[1] == explicit_body.equipment[1] && gear.drop_chances[1] ==
                (range.bundle.protocol == 769 ? 0.f : .085f), "no natural shell bonus for explicit gear");
        const auto& normal = list[1].drowned().loadout.get();
        require(normal.follow_bonus && normal.knockback_bonus && normal.reinforcements &&
                (normal.equipment[0].empty() || normal.equipment[0].item == items::trident ||
                 normal.equipment[0].item == items::fishing_rod) &&
                (normal.equipment[1].empty() || (normal.equipment[1].item == items::nautilus_shell &&
                                                normal.drop_chances[1] == 2)), "prepared drowned loadout");
        range.open(state);
        const auto next = range.step({}, host);
        const auto& saved = next.level(host).entities.at(0);
        require(saved.uuid == list[0].uuid && saved.drowned().loadout == list[0].drowned().loadout &&
                saved.drowned().conversion_time == -1, "no second conversion");
        require(range.step({SetDifficulty{0}}, host).level(host).entities.empty(), "peaceful removal");
    }
}

CIRCUIT_TEST("drowned conversion restores one new identity and keeps visible hurt separate from damage immunity") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool burning : {false, true}) {
        Range range(game);
        auto state = range.step({SetDifficulty{2}, SetDayTime{18000}});
        auto& e = test_zombie(state, {4.5, 64., 6.5});
        e.air = 99;
        e.velocity = {.025, .04, -.015};
        auto& before = e.zombie();
        before.in_water_time = 600;
        before.conversion_time = 0;
        before.health = 8.25f;
        before.baby = before.left_handed = before.no_gravity = before.can_break_doors = before.can_pick_up_loot = true;
        before.yaw = before.head_yaw = -55;
        before.pitch = 31;
        before.hurt_time = 5;
        before.activity.last_hit = 2;
        before.activity.arrow_fire = burning ? 125 : 0;
        before.player_credit = 40;
        ZombieProfile profile;
        profile.equipment[0] = {items::iron_sword, 1, 7};
        profile.equipment[5] = {items::iron_helmet, 1, 10};
        profile.drop_chances = {2.f, .6f, 0, 0, 0, .33f};
        profile.follow_bonus = .1;
        require(before.loadout.set(profile), "initial gear");
        range.open(state);
        const auto converted = range.step();
        const auto& list = converted.level(level).entities;
        require(list.size() == 1 && list[0].kind == EntityKind::drowned, "single replacement");
        const auto& body = list.front();
        const auto& z = body.drowned();
        require(body.id.value == state.next_entity_id && body.uuid != e.uuid && body.position == e.position &&
                body.velocity == e.velocity && body.last_tick == converted.time && !body.tick_count && body.seeded,
                "no movement on the replacement turn");
        require(z.yaw == -55 && z.head_yaw == -55 && z.pitch == 31 && z.persistent && z.baby &&
                z.left_handed && z.no_gravity && z.can_pick_up_loot && z.can_break_doors, "inherited pose and flags");
        require(body.air == 300 && z.health == 20 && z.restored_hurt == 5 && !z.hurt_time && !z.activity.last_hit &&
                !z.player_credit && !z.activity.arrow_fire && z.in_water_time == -1 && z.conversion_time == -1,
                "new living state");
        const auto& gear = z.loadout.get();
        require(gear.equipment == profile.equipment && gear.drop_chances[0] == 2 && gear.drop_chances[5] == .33f &&
                gear.drop_chances[1] == (range.bundle.protocol == 769 ? .085f : 0.f) &&
                !gear.follow_bonus && gear.knockback_bonus && gear.reinforcements, "only occupied gear is transferred");
        const auto& trace = range.strict->trace();
        const auto link = std::ranges::find(trace, TraceKind::drowned_conversion, &TraceRecord::kind);
        require(link != trace.end() && link - trace.begin() >= 4 && link->a == e.id.value && link->b == body.id.value &&
                link->c == burning && link->key.phase == Phase::entities && link->key.root == e.id.value &&
                link[-4].kind == TraceKind::entity_spawned && link[-4].a == body.id.value &&
                link[-3].kind == TraceKind::entity_spawn_position && link[-2].kind == TraceKind::entity_spawn_velocity &&
                link[-1].kind == TraceKind::entity_removed && link[-1].a == e.id.value &&
                link[-1].b == static_cast<unsigned>(RemovalReason::despawned), "ordered identity handoff");
        auto key = link->key;
        for (int i = 1; i <= 4; ++i) {
            --key.seq;
            require(link[-i].key == key && link[-i].pos == link->pos && link[-i].dimension == link->dimension,
                    "same operation and cell");
        }
        range.open(converted);
        const auto next = range.step();
        const auto& active = next.level(level).entities.at(0);
        require(active.id == body.id && active.drowned().restored_hurt == 4 && active.drowned().pitch == 0 &&
                active.position.y == 64. + .032 && active.velocity.y == .032 * .98f &&
                of_kind(range.strict->trace(), TraceKind::drowned_conversion).empty(), "first independent step in air");
    }
}

CIRCUIT_TEST("drowned conversion counts submerged eyes then finishes after leaving the water and reopening") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        std::vector<CommandBody> cells{SetDifficulty{2}, SetDayTime{18000}};
        for (const int x : {3, 6, 9}) {
            cells.emplace_back(place({x, 63, 7}, blocks::stone()));
            for (int y = 64; y <= (x == 9 ? 64 : 66); ++y)
                cells.emplace_back(place({x, y, 7}, blocks::water_source()));
        }
        auto state = range.step(std::move(cells));
        for (const int x : {3, 6, 9}) {
            auto& e = test_zombie(state, {x + .5, 64., 7.5});
            e.air = 99;
            e.zombie().no_gravity = true;
            e.zombie().no_ai = x == 6;
        }
        range.open(state);
        state = range.step();
        require(state.level(level).entities.at(0).zombie().in_water_time == -1 &&
                state.level(level).entities.at(0).air == 103, "the first eye sample belongs to the next turn");
        state = range.step();
        require(state.level(level).entities.at(0).zombie().in_water_time == 0 &&
                state.level(level).entities.at(1).zombie().in_water_time == -1 &&
                state.level(level).entities.at(2).zombie().in_water_time == -1, "AI and immersion gates");
        state.level(level).entities.at(0).zombie().in_water_time = 599;
        range.open(state);
        state = range.step();
        require(state.level(level).entities.at(0).zombie().in_water_time == 600 &&
                state.level(level).entities.at(0).zombie().conversion_time == 300, "the 602nd wet turn");
        auto& dry = state.level(level).entities.at(0);
        dry.position.x = 12.5;
        dry.zombie().conversion_time = 1;
        state.level(level).entities.at(1).zombie().conversion_time = 0;
        range.open(state);
        state = range.step();
        require(state.level(level).entities.at(0).zombie().conversion_time == 0 &&
                state.level(level).entities.at(1).zombie().conversion_time == 0, "zero still belongs to the zombie");
        range.open(state);
        state = range.step();
        const auto& entries = state.level(level).entities;
        require(entries.size() == 3 && entries.back().kind == EntityKind::drowned &&
                entries.front().kind == EntityKind::zombie && entries.front().zombie().no_ai &&
                entries.back().position.x == 12.5 && state.next_entity_id == 5, "one replacement after reopening");
    }
}

CIRCUIT_TEST("drowned passive motion applies sinking before clipping and liquid drag after clipping") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        std::vector<CommandBody> cells{SetDifficulty{2}, SetDayTime{18000}};
        for (const int x : {3, 6, 9}) {
            cells.emplace_back(place({x, 63, 7}, blocks::stone()));
            for (int y = 64; y <= 67; ++y) {
                cells.emplace_back(place({x, y, 7}, blocks::water_source()));
                for (const int dx : {-1, 1}) {
                    cells.emplace_back(place({x + dx, y, 7}, blocks::stone()));
                    cells.emplace_back(place({x, y, 7 + dx}, blocks::stone()));
                }
            }
        }
        auto state = range.step(std::move(cells));
        for (const int x : {3, 6, 9}) {
            auto& e = test_zombie(state, {x + .5, 64., 7.5});
            e.set_kind(EntityKind::drowned);
            e.drowned().persistent = true;
            e.drowned().no_gravity = x == 6;
            e.air = 99;
            if (x != 9) e.velocity = {.025, .04, -.015};
        }
        range.open(state);
        state = range.step();
        const auto& actors = state.level(level).entities;
        for (int i = 0; i < 2; ++i) {
            const auto& e = actors.at(i);
            require(e.air == 103 && e.position.y == 64. + .032 && e.velocity.x == .025 * .8f &&
                    e.velocity.z == -.015 * .8f && e.velocity.y == .032 * .8f - (i ? 0. : .005) &&
                    !e.on_ground && e.drowned().conversion_time == -1, "passive submerged movement");
        }
        require(actors.at(2).on_ground && actors.at(2).velocity.y == -.005, "floor clips before gravity");
        range.open(state);
    }
}

CIRCUIT_TEST("drowned melee checks player water contact by day and releases ineligible targets under cover") {
    constexpr PlayerKey victim{17, 20};
    struct Trial { int time; bool rain, thunder, player, attacker, attacks; };
    constexpr Trial trials[]{
        {6000, false, false, false, false, false}, {6000, false, false, true, false, true},
        {6000, false, false, false, true, false}, {6000, false, false, true, true, true},
        {18000, false, false, false, false, true}, {18000, false, false, true, false, true},
        {18000, false, false, false, true, true}, {18000, false, false, true, true, true},
        {6000, true, false, false, false, false}, {6000, true, true, false, false, true},
        {12000, false, false, false, false, false}, {13000, false, false, false, false, true},
        {23000, false, false, false, false, true}, {23900, false, false, false, false, false}
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const auto& row : trials) {
        Range range(game);
        const Vec3 feet{5.5, row.player ? 64. : 65., 2.5}, enemy{5.5, row.attacker ? 64. : 65., 3.5};
        const auto floor = [](bool wet) { return wet ? blocks::water_source() : blocks::stone(); };
        auto state = range.step({SetDifficulty{2}, SetDayTime{row.time}, PlayerPresence{victim, feet}, PlayerMode{victim, 0},
                                 place({5, 63, 2}, blocks::stone()), place({5, 63, 3}, blocks::stone()),
                                 place({5, 64, 2}, floor(row.player)), place({5, 64, 3}, floor(row.attacker)),
                                 place({5, 69, 2}, blocks::stone()), place({5, 69, 3}, blocks::stone())});
        if (row.rain) {
            state.weather.raining = true;
            state.weather.rain_time = 600;
            state.weather.rain_level = 1.f;
            state.weather.thundering = row.thunder;
            state.weather.thunder_time = 600;
            state.weather.thunder_level = row.thunder ? 1.f : 0.f;
        }
        auto& actor = test_zombie(state, enemy);
        actor.set_kind(EntityKind::drowned);
        actor.drowned().persistent = true;
        actor.drowned().activity.target = victim;
        actor.tick_count = 1;
        range.open(state);
        state = range.step();
        const auto& z = state.level(level).entities.at(0).drowned();
        require(of_kind(range.strict->events(), TraceKind::hostile_attack).size() == unsigned(row.attacks) &&
                z.activity.target == (row.attacks ? victim : PlayerKey{}) &&
                z.activity.attack_delay == (row.attacks ? 20 : 0) &&
                range.strict->player(victim)->avatar->living.health == (row.attacks ? 17 : 20),
                "the player, sky and weather decide whether a saved target can be attacked");
    }
}
CIRCUIT_TEST("drowned trident aim survives reopening and keeps the held weapon through a linked launch") {
    constexpr PlayerKey target{17, 20};
    constexpr Vec3 feet{5.5, 64, 2.5}, at{5.5, 64, 8.5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const bool baby : {false, true}) {
        Range range(version);
        auto state = range.step({SetDifficulty{2}, SetDayTime{18000}, PlayerPresence{target, feet}, PlayerMode{target, 0},
                                 place({5, 63, 2}, blocks::stone()), place({5, 63, 8}, blocks::stone())});
        auto& actor = test_zombie(state, at);
        actor.set_kind(EntityKind::drowned);
        auto& z = actor.drowned();
        z.baby = baby;
        z.persistent = true;
        z.activity.target = target;
        z.throw_delay = 2;
        z.sight_ticks = 4;
        ZombieProfile gear;
        gear.equipment[0] = {items::trident, 1, 41};
        require(z.loadout.set(gear), "prepared hand");
        const auto stream = actor.own_random;
        range.open(state);
        state = range.step();
        const auto& waiting = state.level(level).entities.at(0).drowned();
        require(waiting.throw_delay == 1 && waiting.sight_ticks == 5 && waiting.aggressive &&
                of_kind(range.strict->events(), TraceKind::trident_throw_sound).empty(), "waiting for final tick");
        range.open(state);
        state = range.step();
        const auto& actors = state.level(level).entities;
        const auto& owner = actors.at(0);
        const auto& body = actors.at(1);
        require(actors.size() == 2 && owner.kind == EntityKind::drowned && body.kind == EntityKind::trident &&
                owner.position == at && owner.drowned().throw_delay == 40 && owner.own_random != stream &&
                owner.drowned().loadout.get() == gear && body.seeded && !body.tick_count, "one child after the opening list");
        const auto& spear = body.trident();
        require(spear.owner == PlayerKey{} && spear.mob_owner == owner.uuid && !spear.pickup && !spear.launched &&
                !spear.left_owner && spear.projectile == gear.equipment[0] && spear.fire == (range.bundle.protocol == 769 ? -1 : 0),
                "owner, hand and release-specific fire");
        const Vec3 origin{at.x, at.y + owner.drowned().eyes() - .1f, at.z};
        const auto rise = feet.y + .6 - origin.y + 1.2;
        const auto norm = std::hypot(6., rise);
        const auto spread = 1.6f * .0172275 * 6;
        require(origin == body.position && std::abs(body.velocity.x) < spread &&
                std::abs(body.velocity.y - rise / norm * 1.6f) < spread &&
                std::abs(body.velocity.z + 6. / norm * 1.6f) < spread, "measured launch envelope");
        const auto events = range.strict->trace();
        const auto sound = std::ranges::find(events, TraceKind::trident_throw_sound, &TraceRecord::kind);
        require(sound != events.end() && sound - events.begin() >= 3 && sound->a == body.id.value &&
                sound->pos == block_of(at) && sound[-3].kind == TraceKind::entity_spawned &&
                sound[-2].kind == TraceKind::entity_spawn_position && sound[-1].kind == TraceKind::entity_spawn_velocity,
                "three birth records followed by sound at the owner's feet");
        range.open(state);
        state = range.step();
        const auto& launched = state.level(level).entities.at(1);
        require(launched.trident().launched && !launched.trident().dealt_damage && launched.trident().left_owner &&
                state.level(level).entities.front().drowned().throw_delay == 39, "separate from its owner after reopening");
    }
}

Entity& impact_spear(WorldDump& state, Vec3 from, PlayerKey key, circuit::entity::Uuid mob = {}) {
    auto& body = Range::add(state, from, {0, .07, -2});
    body.set_kind(EntityKind::trident);
    body.seeded = true;
    body.own_random = 19;
    auto& spear = body.trident();
    spear.owner = key;
    spear.mob_owner = mob;
    spear.projectile = {items::trident, 1, 41};
    spear.launched = spear.left_owner = true;
    spear.pickup = key == PlayerKey{} ? 0 : 1;
    return body;
}

Entity& add_fish(WorldDump& state, EntityKind kind, Vec3 feet) {
    auto& e = state.level(level).entities.emplace_back(kind);
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {103, e.id.value};
    e.position = feet;
    return e;
}

CIRCUIT_TEST("fish summons distinguish explicit and prepared forms on every level across a cold start") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto host : {level, DimensionId::the_nether, DimensionId::the_end}) {
        Range range(game);
        if (host != level) range.step({ticket(3, {}, 1)}, host);
        SpawnFish fixed;
        fixed.position = {3.5, 64., 2.5};
        fixed.species = FishSpecies::salmon;
        fixed.variant = 2;
        fixed.velocity = {.25, .0625, -.125};
        fixed.no_ai = fixed.no_gravity = fixed.silent = fixed.from_bucket = fixed.invulnerable = true;
        fixed.tags = {"pond", "sample"};
        fixed.health = 1.75f;
        SpawnFish random;
        random.position = {8.5, 64., 2.5};
        random.species = FishSpecies::tropical_fish;
        random.natural = true;
        const auto state = range.step({fixed, random}, host);
        const auto& list = state.level(host).entities;
        require(list.size() == 2 && list[0].seeded && list[1].seeded, "two independent fish");
        const auto& f = list[0].fish();
        require(f.variant == 2 && !f.follow_bonus && f.no_ai && f.no_gravity && f.silent && f.invulnerable &&
                f.from_bucket && f.health == 1.75f && f.tags.values().size() == 2, "the explicit data survives");
        const auto& wild = list[1].fish();
        require(wild.follow_bonus && normalized_tropical_variant(wild.variant) == wild.variant &&
                wild.zero_chances == (range.bundle.protocol == 769), "prepared tropical fish");
        range.open(state);
        const auto next = range.step({}, host);
        const auto& after = next.level(host).entities.at(0);
        require(after.position == fixed.position && after.air == list[0].air - 1 &&
                after.velocity.x == list[0].velocity.x * (range.bundle.protocol == 769 ? .98 : 1.),
                "NoAI preserves feet with release-specific motion");
    }
}

CIRCUIT_TEST("fish respiration has a single dry threshold and water restores all air even for NoAI") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto initial = splash_floor(range);
        constexpr std::int32_t counts[]{-19, -20, 314, INT32_MIN, -19};
        for (unsigned i = 0; i < 5; ++i) {
            auto& body = add_fish(initial, EntityKind::cod, {4.5 + i, 64., 7.5});
            body.air = counts[i];
            body.fish().no_ai = true;
            body.fish().invulnerable = i == 4;
        }
        range.open(initial);
        const auto start = range.step();
        const auto& a = start.level(level).entities;
        require(a.at(0).air == 0 && a[0].fish().health == 1 && a[0].fish().hurt_time == 10 &&
                a.at(1).air == -21 && a.at(2).air == 313 && a.at(3).air == INT32_MIN &&
                a.at(4).air == 0 && a[4].fish().health == 3, "only the exact crossing wounds a vulnerable body");
        const auto wounds = of_kind(range.strict->events(), TraceKind::animal_environment_hurt);
        require(wounds.size() == 1 && wounds.front().a == a.front().id.value, "one dry wound");
        range.open(start);
        const auto wet = range.step({place({4, 64, 7}, blocks::water_source())});
        const auto& restored = wet.level(level).entities.at(0);
        require(restored.air == 300 && restored.fish().health == 1 && restored.fish().hurt_time == 9 &&
                restored.fish().fire == (range.bundle.protocol == 769 ? -1 : 0), "wet body and retained hurt timer");
    }
}

CIRCUIT_TEST("fish movement retains the observed submerged drift and adds the flop to the landing speed") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto seed = splash_floor(range);
        add_fish(seed, EntityKind::salmon, {4.5, 64., 7.5});
        add_fish(seed, EntityKind::cod, {8.5, 64., 7.5}).fish().no_gravity = true;
        range.open(seed);
        const auto first = range.step({place({8, 64, 7}, blocks::water_source())});
        const auto& pool = first.level(level).entities.at(1);
        require(pool.air == 300 && pool.position.y == 64.005 && pool.velocity.y == .005 * .9 - .005,
                "small upward step before water drag");
        const auto landing = range.step();
        const auto& dry = landing.level(level).entities.at(0);
        require(dry.on_ground && dry.velocity.y == -.08 * .98f, "a dry landing keeps the following gravity step");
        range.open(landing);
        const auto third = range.step();
        const auto& leap = third.level(level).entities.at(0);
        const auto delta = dry.velocity.y + .4f;
        require(!leap.on_ground && leap.position.y == 64. + delta && leap.velocity.y == (delta - .08) * .98f &&
                of_kind(range.strict->events(), TraceKind::fish_flop).size() == 1, "one recorded dry leap");
    }
}

CIRCUIT_TEST("fish take the Impaling bonus even on land and retain lethal attribution after restart") {
    constexpr PlayerKey shooter{17, 20};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const int bonus : {0, 1, 5}) {
        Range range(game);
        auto state = range.step({SetGameRule{"doMobLoot", 0}, PlayerPresence{shooter, {11.5, 64, 7.5}}, PlayerMode{shooter, 0}});
        auto& target = add_fish(state, EntityKind::salmon, {5.5, 64, 2.5});
        target.fish().no_ai = true;
        auto& shot = impact_spear(state, {5.5, 64.1, 4.2}, shooter);
        shot.trident().projectile = named(items::trident, 1, "tine", 12, range.bundle.protocol);
        auto data = std::make_shared<GameData>();
        data->trident.impaling = 79;
        data->enchantments_of = [bonus](const ComponentPatch&, bool) {
            return std::vector<std::pair<std::uint32_t, std::int32_t>>{{79, bonus}};
        };
        range.options.data = data;
        range.open(state);
        state = range.step();
        const auto& fish = state.level(level).entities.at(0);
        require(!fish.fish().health && fish.fish().last_hit == 8.f + 2.5f * bonus &&
                fish.fish().hurt_time == 10 && !fish.fish().player_credit &&
                fish.animal_attacker().owner == shooter && fish.animal_attacker().mob &&
                fish.animal_attacker().live_769 == (range.bundle.protocol == 769), "full impact and saved attacker");
        const auto events = range.strict->events();
        const auto hit = std::ranges::find(events, TraceKind::fish_projectile_hurt, &TraceRecord::kind);
        require(hit != events.end() && hit - events.begin() >= 2 && hit[-2].kind == TraceKind::animal_arrow_sound &&
                animal_arrow_event::fish_species(hit[-2].c) == FishSpecies::salmon &&
                hit[-1].kind == TraceKind::trident_damage_source && hit[-1].a == shooter.hi && hit[-1].c == 2,
                "one source linked to the exact fish species");
        range.open(state);
        const auto next = range.step();
        const auto& dead = next.level(level).entities.at(0);
        require(dead.fish().death_time == 1 && dead.fish().hurt_time == 9 &&
                dead.animal_attacker() == fish.animal_attacker(), "death and attribution advance independently");
    }
}

std::shared_ptr<GameData> fish_bucket_data() {
    auto data = std::make_shared<GameData>();
    data->fill_fish_bucket = [](EntityKind kind, const FishPayload& f, const ComponentPatch& name)
        -> std::optional<ItemStack> {
        if (kind != EntityKind::cod || !name.empty() || f.health != 1.75f || !f.no_ai) return {};
        return ItemStack{items::cod_bucket, 1};
    };
    data->load_fish_bucket = [](const ItemStack& held, EntityKind& kind, FishPayload& fish,
                                ComponentPatch&, std::uint32_t& mask) {
        if (held.item != items::cod_bucket) return false;
        kind = EntityKind::cod;
        fish.health = 1.75f;
        fish.no_ai = fish.from_bucket = true;
        mask = 0;
        return true;
    };
    return data;
}

CIRCUIT_TEST("fish buckets exchange the actual hand and keep a dedicated live release in every dimension") {
    constexpr PlayerKey who{17, 20};
    constexpr Vec3 feet{4.5, 64., 7.5};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto host : {level, DimensionId::the_nether, DimensionId::the_end}) {
        Range range(game);
        range.options.data = fish_bucket_data();
        range.open(range.strict->dump());
        if (host != level) range.step({ticket(3, {}, 1)}, host);
        SpawnFish fish;
        fish.species = FishSpecies::cod;
        fish.position = {5.5, 64., 7.5};
        fish.no_ai = fish.invulnerable = true;
        fish.health = 1.75f;
        const auto player = PlayerPresence{who, feet};
        const auto setup = range.step({player, PlayerMode{who, 0}, place({4, 63, 7}, blocks::stone()),
                                      SetPlayerSlot{who, 45, {items::water_bucket, 1}}, fish}, host);
        require(setup.level(host).entities.size() == 1, "one fish before capture");
        const auto original = setup.level(host).entities[0].uuid;
        const auto taken = range.step({PlayerUseAnimal{who, {1}, 1, true}}, host);
        const auto seen = range.strict->events();
        require(taken.players.at(0).slots[45].item == items::cod_bucket && taken.level(host).entities.empty() &&
                of_kind(seen, TraceKind::fish_captured).size() == 1 &&
                of_kind(seen, TraceKind::entity_removed).size() == 1, "capture can net an invulnerable fish");
        range.open(taken);
        PlayerUseItem use{who, 45, {}, 0, 90, 4.5, true, {}, true};
        const auto old = range.step({use}, host);
        require(old.players.at(0).slots[45].item == items::cod_bucket && old.level(host).entities.empty() &&
                of_kind(range.strict->events(), TraceKind::command_rejected).size() == 1,
                "a historical use cannot release a fish");
        use.fish_bucket = true;
        const auto result = range.step({use}, host);
        const auto events = range.strict->events();
        const auto released = std::ranges::find(events, TraceKind::fish_released, &TraceRecord::kind);
        require(released != events.end() && released - events.begin() >= 3 &&
                released[-3].kind == TraceKind::entity_spawned && released[-3].a == released->c &&
                released->a == who.hi && released->b == who.lo && released->pos == BlockPos{4, 64, 7},
                "release linked to its own birth");
        const auto& fresh = result.level(host).entities.at(0);
        require(result.players.at(0).slots[45].item == items::bucket && fresh.uuid != original &&
                fresh.fish().health == 1.75f && fresh.fish().no_ai && fresh.fish().from_bucket &&
                (host == DimensionId::the_nether ? fresh.air < 300 : fresh.air == 300),
                "evaporation still releases the captured fish");
        const auto stale = range.step({use}, host);
        require(stale.players.at(0).slots[45].item == items::bucket &&
                of_kind(range.strict->events(), TraceKind::command_rejected).size() == 1,
                "a stale release cannot take water");
    }
}

CIRCUIT_TEST("fish melee reports one protected wound and retains the correct species even when silent") {
    constexpr PlayerKey player{17, 20};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool immune : {false, true}) {
        Range range(game);
        auto state = range.step({PlayerPresence{player, {3.5, 64, 7.5}}, PlayerMode{player, 0},
                                 place({3, 63, 7}, blocks::stone())});
        auto& f = add_fish(state, EntityKind::tropical_fish, {4.5, 64, 7.5}).fish();
        f.no_ai = f.silent = true;
        f.invulnerable = immune;
        range.open(state);
        const auto hit = PlayerAttackAnimal{player, {1}, 30};
        state = range.step({hit, hit});
        const auto wounds = of_kind(range.strict->events(), TraceKind::fish_hurt);
        require(wounds.size() == 2 && strike::fish_species(wounds[0].c) == FishSpecies::tropical_fish &&
                (wounds[0].c & strike::fish_silent) && bool(wounds[0].c & strike::hit) == !immune &&
                !(wounds[1].c & strike::hit), "same-tick immunity and species");
        require(state.level(level).entities.front().fish().health == (immune ? 3.f : 2.f), "one point or immune");
        range.open(state);
        state = range.step({hit});
        require(state.level(level).entities.front().fish().health == (immune ? 3.f : 2.f), "reload retains protection");
    }
}

CIRCUIT_TEST("pufferfish inflate on the second and forty-second turns and poison nearby livestock") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = splash_floor(range);
        auto& fish = add_fish(state, EntityKind::pufferfish, {4.5, 64., 7.5});
        fish.fish().no_gravity = true;
        still_creature(state, EntityKind::cow, {5.4, 64., 7.5});
        range.open(state);
        state = range.step();
        require(!state.overworld().entities.at(0).fish().puff && state.overworld().entities[0].fish().inflate_ticks == 1,
                "a threatening body starts the timer");
        range.open(state);
        state = range.step();
        const auto& initial = state.overworld().entities;
        require(initial.at(0).fish().puff == 1 && initial.at(1).animal_health() == 8 &&
                initial[1].animal_effects() == std::vector<effects::Effect>{{18, {{0, 59}}}},
                "one contact before the cow's own effect tick");
        const auto events = range.strict->events();
        const auto source = std::ranges::find(events, TraceKind::pufferfish_mob_source, &TraceRecord::kind);
        const auto sounds = of_kind(events, TraceKind::pufferfish_puff);
        require(sounds.size() == 1 && !sounds[0].b && pufferfish_sound::valid(0, sounds[0].c) &&
                source != events.end() && source != events.begin() && events.end() - source >= 2 &&
                source[-1].kind == TraceKind::animal_arrow_sound && source->a == source->key.root && source->a == 1 &&
                !source->b && !source->c && source[1].kind == TraceKind::animal_arrow_hurt && source[1].a == 2,
                "one pufferfish source distinct from any player");
        state.level(level).entities[0].fish().inflate_ticks = 40;
        range.open(state);
        state = range.step();
        require(state.overworld().entities[0].fish().puff == 1, "the forty-first turn is still half inflated");
        range.open(state);
        state = range.step();
        require(state.overworld().entities[0].fish().puff == 2 &&
                of_kind(range.strict->events(), TraceKind::pufferfish_puff).size() == 1,
                "full inflation is a distinct state after recovery");
    }
}

CIRCUIT_TEST("pufferfish deflation resumes on the same retained counter and NoAI keeps the chosen size") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = splash_floor(range);
        for (int i = 0; i < 3; ++i) {
            auto& f = add_fish(state, EntityKind::pufferfish, {4.5 + 2 * i, 64., 7.5}).fish();
            f.no_gravity = true;
            f.no_ai = i == 2;
            f.puff = i == 1 ? 1 : 2;
            f.deflate_ticks = i == 0 ? 60 : i == 1 ? 100 : 0;
        }
        range.open(state);
        state = range.step();
        require(state.overworld().entities[0].fish().deflate_ticks == 61 &&
                state.overworld().entities[1].fish().deflate_ticks == 101 &&
                of_kind(range.strict->events(), TraceKind::pufferfish_puff).empty(), "one last intact turn");
        range.open(state);
        state = range.step();
        const auto& entries = state.overworld().entities;
        require(entries[0].fish().puff == 1 && entries[0].fish().deflate_ticks == 62 &&
                !entries[1].fish().puff && !entries[1].fish().deflate_ticks && entries[2].fish().puff == 2 &&
                of_kind(range.strict->events(), TraceKind::pufferfish_puff).size() == 2,
                "the remaining reduction keeps the same clock");
    }
}

CIRCUIT_TEST("pufferfish touch follows the player clock, difficulty, immunity and the exact expanded box") {
    constexpr PlayerKey player{17, 20};
    constexpr Vec3 feet{5.5, 64, 2.5};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto& [puff, difficulty, gap, guard, loss] : {
                std::tuple{1, 2, 1.545, false, 2.f}, {1, 2, 1.54501, false, 0.f},
                {2, 2, 1.65, false, 3.f}, {2, 2, 1.65001, false, 0.f},
                {0, 2, .6, false, 0.f}, {2, 0, .6, false, 0.f}, {2, 1, .6, false, 2.5f},
                {2, 3, .6, false, 4.5f}, {2, 2, .6, true, 0.f}}) {
            Range range(game);
            auto seed = range.step({SetDifficulty{static_cast<std::uint8_t>(difficulty)}, place({5, 63, 2}, blocks::stone()),
                                    PlayerPresence{player, feet}, PlayerMode{player, 0}, SetPlayerSlot{player, 45, {items::shield, 1}}});
            auto& f = add_fish(seed, EntityKind::pufferfish, {feet.x, feet.y, feet.z + gap}).fish();
            f.puff = static_cast<std::uint8_t>(puff);
            f.no_ai = true;
            f.silent = difficulty == 1;
            range.open(seed);
            std::vector<CommandBody> commands{PlayerMove{player, feet, 0, 0, true}};
            if (guard) commands.emplace_back(PlayerShield{player, 45});
            const auto state = range.step(std::move(commands));
            const auto& inventory = state.players.at(0);
            const auto& life = inventory.avatar->living;
            const auto events = range.strict->events();
            const auto sources = of_kind(events, TraceKind::pufferfish_sting);
            const auto poison = of_kind(events, TraceKind::pufferfish_poison);
            require(life.health == 20 - loss && sources.size() == unsigned(guard || loss > 0) &&
                    inventory.slots[45].damage == (guard ? 4 : 0), "the body, shield direction and difficulty decide the loss");
            if (loss == 0) {
                require(poison.empty() && life.effects.empty(), "no toxic effect without an accepted hit");
                continue;
            }
            const auto injuries = of_kind(events, TraceKind::player_hurt);
            require(injuries.size() == 1 && (injuries[0].c & 255) == static_cast<unsigned>(Harm::mob_attack) &&
                    sources[0].key.phase == Phase::entities && !sources[0].key.root &&
                    sources[0].a == 1 && sources[0].b == player.hi && sources[0].c == player.lo &&
                    poison.size() == 1 && bool(poison[0].c & pufferfish_poison::silent) == (difficulty == 1),
                    "the actor is the fish and the root is the avatar turn");
            const splash_effect::level effect{poison[0].c};
            require(effect.id() == 18 && effect.added() && effect.duration() == puff * 60 &&
                    life.effects == std::vector<effects::Effect>{{18, {{0, puff * 60}}}},
                    "a new poison keeps the full duration until the next player tick");
            range.open(state);
            const auto repeated = range.step();
            require(repeated.players[0].avatar->living.effects[0].levels[0].duration == puff * 60 - 1 &&
                    of_kind(range.strict->events(), TraceKind::pufferfish_sting).empty(),
                    "a protected wound cannot refresh poison");
        }
    }
}

CIRCUIT_TEST("drowned trident damage checks a live owner, stale UUID, raised shield and repeated impact") {
    constexpr PlayerKey player{17, 20}, shooter{21, 34};
    constexpr Vec3 feet{5.5, 64, 2.5};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const int mode : {0, 1, 2, 3, 4, 5}) {
        Range range(game);
        const auto difficulty = static_cast<std::uint8_t>(mode == 0 ? 1 : 3);
        const bool pvp = mode == 3, absent = mode == 2, guarded = mode == 4;
        auto state = range.step({SetDifficulty{difficulty}, SetDayTime{18000}, PlayerPresence{player, feet},
                                 PlayerPresence{shooter, {11.5, 64, 7.5}}, PlayerMode{player, 0}, PlayerMode{shooter, 0},
                                 SetPlayerSlot{player, 45, {items::shield, 1}}, place({5, 63, 2}, blocks::stone())});
        auto& actor = test_zombie(state, {8.5, 64, 7.5});
        actor.set_kind(EntityKind::drowned);
        actor.drowned().no_ai = actor.drowned().no_gravity = actor.drowned().persistent = true;
        const auto uuid = absent ? circuit::entity::Uuid{2, 31} : pvp ? circuit::entity::Uuid{} : actor.uuid;
        for (int i = 0; i < 2; ++i) impact_spear(state, {5.5, 64.2, 4.2}, pvp ? shooter : PlayerKey{}, uuid);
        range.open(state);
        std::vector<CommandBody> actions{PlayerMove{player, feet, mode == 5 ? 180.f : 0.f, 0, true}};
        if (mode >= 4) actions.emplace_back(PlayerShield{player, 45});
        state = range.step(std::move(actions));
        const auto events = range.strict->events();
        const auto source = pvp ? TraceKind::trident_damage_source : TraceKind::drowned_trident_source;
        const auto first = std::ranges::find(events, source, &TraceRecord::kind);
        require(first != events.end() && events.end() - first >= 2 && first->a == (pvp ? shooter.hi : absent ? 0U : 1U) &&
                first->b == (pvp ? shooter.lo : 0) && first->c == 2 && first[1].kind == TraceKind::player_hurt &&
                (first[1].c & 255) == static_cast<unsigned>(Harm::trident) &&
                bool(first[1].c & hurt_event::blocked) == guarded, "persistent shooter and direct projectile");
        const auto inv = range.strict->player(player).value();
        require(inv.avatar->living.health == (guarded ? 20 : mode == 0 ? 15 : pvp || absent ? 12 : 8) &&
                inv.slots[45].damage == (guarded ? 26 : 0) && of_kind(events, source).size() == (guarded ? 2u : 1u),
                "one injury or two shield contacts");
        require(of_kind(events, TraceKind::trident_hit_sound).size() == 2, "both strikes rebound");
        for (std::size_t i : {1, 2}) {
            const auto& shot = state.level(level).entities.at(i);
            require(shot.trident().dealt_damage && shot.velocity.z > 0 && shot.velocity.y < 0,
                    "one spent projectile per contact");
        }
        range.open(state);
    }
}

CIRCUIT_TEST("trident creature hits leave a burning spear outside the body and preserve shooter credit") {
    constexpr PlayerKey shooter{17, 20};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const bool player : {false, true}) {
        Range range(game);
        auto state = range.step({SetDifficulty{2}, SetDayTime{18000},
                                 PlayerPresence{shooter, {11.5, 64, 7.5}}, PlayerMode{shooter, 0}});
        auto& actor = test_zombie(state, {8.5, 64, 7.5});
        actor.set_kind(EntityKind::drowned);
        actor.drowned().no_ai = actor.drowned().no_gravity = actor.drowned().persistent = true;
        const auto uuid = player ? circuit::entity::Uuid{} : actor.uuid;
        still_creature(state, EntityKind::cow, {5.5, 64, 2.5});
        for (int i = 0; i < 2; ++i)
            impact_spear(state, {5.5, 64.2, 4.2}, player ? shooter : PlayerKey{}, uuid).trident().fire = 100;
        range.open(state);
        state = range.step();
        const auto& cow = state.level(level).entities.at(1);
        const auto source = player ? TraceKind::trident_damage_source : TraceKind::drowned_trident_source;
        const auto events = range.strict->events();
        const auto hit = std::ranges::find(events, TraceKind::animal_arrow_hurt, &TraceRecord::kind);
        require(hit != events.end() && hit - events.begin() >= 2 && hit[-2].kind == TraceKind::animal_arrow_sound &&
                hit[-1].kind == source && hit[-1].a == (player ? shooter.hi : 1U) && hit[-1].c == 3 &&
                of_kind(events, source).size() == 1 && of_kind(events, TraceKind::trident_hit_sound).size() == 2,
                "the second hit rebounds without a second injury");
        require(cow.animal_health() == 2.f && !cow.animal().timers.arrow_fire && cow.velocity.z == -.4f &&
                cow.animal().player_credit == (player ? player_credit_ticks : 0), "eight damage and a single push");
        range.open(state);
    }
}


namespace trident_probe {
constexpr PlayerKey owner{17, 20};
constexpr Vec3 feet{.5, -60., .5};

rt::CommandPrefix prefix(Range& range, std::vector<CommandBody> commands) {
    const auto list = range.admit(std::move(commands));
    auto result = range.strict->apply_command_prefix(list);
    require(result == range.oracle->apply_command_prefix(list), "same trident prefix");
    return result;
}

std::shared_ptr<GameData> powers(bool spin = false) {
    auto data = std::make_shared<GameData>();
    data->trident.loyalty = 71;
    data->trident.riptide = 72;
    data->enchantments_of = [spin](const ComponentPatch& c, bool stored) {
        std::vector<std::pair<std::uint32_t, std::int32_t>> result;
        if (!stored && !c.empty()) result.emplace_back(spin ? 72 : 71, spin ? 2 : 3);
        return result;
    };
    return data;
}

Entity& grounded(WorldDump& state, Vec3 point, ItemStack weapon, bool modern) {
    auto& e = state.level(level).entities.emplace_back(EntityKind::trident);
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {7, e.id.value};
    e.seeded = true;
    e.own_random = 871;
    e.position = point;
    auto& t = e.trident();
    t.pickup = 1;
    t.owner = owner;
    t.projectile = weapon;
    t.launched = t.left_owner = t.in_ground = true;
    t.last_impact = blocks::stone();
    t.fire = modern ? 0 : -1;
    t.shake = 7;
    return e;
}

WorldDump prepared(Range& range, ItemStack held, bool creative = false) {
    auto state = range.step({place({0, -61, 0}, blocks::stone()), PlayerPresence{owner, feet},
                             PlayerMode{owner, static_cast<std::uint8_t>(creative)}});
    state.players.at(0).slots[hotbar_first] = held;
    range.open(state);
    return state;
}

CIRCUIT_TEST("Riptide inherits the server fall between position packets and clips it against support") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto height : {.4, 2., 7.}) {
            Range range(game);
            range.options.data = powers(true);
            const auto weapon = named(items::trident, 1, "spin", 12, range.bundle.protocol);
            auto state = prepared(range, weapon);
            state.weather.raining = true;
            state.weather.rain_time = 600;
            state.weather.rain_level = 1.f;
            auto& a = *state.players.at(0).avatar;
            a.clear_motion();
            a.on_ground = false;
            a.position.y = -60 + height;
            state.level(level).presences.at(0).position = a.position;
            range.open(state);
            for (int i = 1; i <= 26; ++i) {
                const auto current = range.step();
                const auto& p = *current.players.at(0).avatar;
                require(p.position == a.position && p.recent_motion == Vec3{}, "the server does not invent a position packet");
                if (i == 6 && height == .4) require(p.vertical_motion < -.4, "next turn reaches the floor");
                if (i == 7 && height == .4) require(p.vertical_motion == -.0784000015258789, "fall restarts on contact");
                if (i == 25 && height != .4)
                    require(p.vertical_motion == -1.554418620911162, "recorded server motion before release");
                if (i == 12) range.open(current);
            }
            const auto launch = prefix(range, {PlayerTrident{owner, hotbar_first, 12, 0, 0, 205}});
            const auto motions = of_kind(launch.events, TraceKind::player_impulse);
            require(motions.size() == 1, "airborne boost in the rain");
            const auto y = std::bit_cast<double>(motions.front().b);
            require(static_cast<int>(y * 8000) == (height == .4 ? -1241 : -12813),
                    "vertical component on the observer's velocity packet");
            require(std::bit_cast<double>(motions.front().c) == 2.25, "forward component remains independent");
        }
    }
}

CIRCUIT_TEST("Riptide inherits the submerged server drift and a landing clears accumulated motion") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        range.options.data = powers(true);
        auto state = prepared(range, named(items::trident, 1, "spin", 12, range.bundle.protocol));
        auto& a = *state.players.at(0).avatar;
        a.clear_motion();
        a.on_ground = false;
        a.position.y = -59.6;
        state.level(level).presences.at(0).position = a.position;
        range.open(state);
        auto current = range.step({place({0, -60, 0}, blocks::water_source())});
        for (int i = 1; i < 25; ++i) current = range.step();
        constexpr double drift = -.024905554119644936;
        require(current.players.at(0).avatar->vertical_motion == drift, "recorded water drag at tick 25");
        const auto launch = prefix(range, {PlayerTrident{owner, hotbar_first, 12, 0, 0, 205}});
        require(std::bit_cast<double>(of_kind(launch.events, TraceKind::player_impulse).at(0).b) == drift,
                "release from the water preserves prior ticks");
        range.open(current);
        auto landed = range.step({PlayerMove{owner, feet, 0, 0, true}});
        require(landed.players.at(0).avatar->vertical_motion == 0, "grounded state drops the stored fall");
    }
}

BlockState rod_for(const Range& range, std::string_view facing, bool powered, bool water = false) {
    const auto key = registry::find_block(range.bundle.schema.content_release, "lightning_rod").value();
    const std::array props{registry::Property{"facing", std::string(facing)},
                           registry::Property{"powered", powered ? "true" : "false"},
                           registry::Property{"waterlogged", water ? "true" : "false"}};
    return BlockState::registered(registry::state_of(key, props).value());
}

BlockState metal_for(const Range& range, std::string_view name) {
    const auto key = registry::find_block(range.bundle.schema.content_release, name).value();
    return BlockState::registered(registry::block(key).default_state);
}

CIRCUIT_TEST("lightning pulses a rod for eight ticks and preserves direction and water across reload") {
    constexpr BlockPos rod{4, 64, 4}, wire{5, 64, 4}, below{4, 63, 4};
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto face : {"up", "west", "north"}) {
        Range range(game);
        const bool upright = std::string_view(face) == "up";
        const auto cold = rod_for(range, face, false, !upright);
        const auto hot = rod_for(range, face, true, !upright);
        const auto base = metal_for(range, "oxidized_copper");
        range.step({SetGameRule{"doFireTick", 0}, SetGameRule{"randomTickSpeed", 0},
                    place(below, base), place({5, 63, 4}, blocks::stone()), place(rod, cold),
                    place(wire, blocks::wire())});
        auto snapshot = range.step({SummonEntity{"minecraft:lightning_bolt", {4.5, 65., 4.5}, {}}});
        for (int tick = 1; tick <= 9; ++tick) {
            if (tick > 1) snapshot = range.step();
            require(range.strict->block(level, rod).value() == (tick <= 8 ? hot : cold), "rod power and properties");
            require(range.strict->block(level, wire)->level() == (tick <= 8 ? 15 : 0), "rod signal propagates");
            require(range.strict->block(level, below).value() == (upright ? metal_for(range, "copper_block") : base),
                    "only the rod's supporting face receives the direct cleaning");
            if (tick == 4) range.open(snapshot);
        }
        for (int i = 0; i < 40 && !snapshot.level(level).entities.empty(); ++i) snapshot = range.step();
        require(snapshot.level(level).entities.empty(), "a finished discharge leaves no persistent actor");
    }
}

CIRCUIT_TEST("lightning damage ignores fire resistance and fireDamage but respects armor and open hitbox faces") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (int scenario = 0; scenario < 5; ++scenario) {
        Range range(game);
        auto state = prepared(range, {});
        auto& inv = state.players.at(0);
        if (scenario == 1) inv.slots[6] = ItemStack{items::diamond_chestplate, 1};
        if (scenario == 2) living::give(inv.avatar->living, effects::id("fire_resistance").value(), {0, 200, false, false, true});
        range.open(state);
        const double x = scenario == 3 ? 3.81 : scenario == 4 ? 3.79 : .5;
        const auto after = range.step({SetGameRule{"doFireTick", 0}, SetGameRule{"fireDamage", 0},
                                       SummonEntity{"minecraft:lightning_bolt", {x, -60., .5}, {}}});
        const float hp = scenario == 1 ? 16.2f : scenario == 3 ? 20.f : 15.f;
        require(std::abs(after.players.at(0).avatar->living.health - hp) < .0001f, "observed direct strike health");
        const auto next = range.step();
        require(std::abs(next.players.at(0).avatar->living.health - hp) < .0001f, "same flash respects the damage window");
    }
}

CIRCUIT_TEST("Channeling on a lightning rod requires thunder and exposure and discharges after the impact") {
    constexpr BlockPos rod{4, 64, 4};
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (int scenario = 0; scenario < 5; ++scenario) {
        Range range(game);
        auto data = std::make_shared<GameData>();
        data->trident.channeling = 71;
        data->enchantments_of = [](const ComponentPatch& c, bool stored) {
            std::vector<std::pair<std::uint32_t, std::int32_t>> result;
            if (!stored && !c.empty()) result.emplace_back(71, 1);
            return result;
        };
        range.options.data = data;
        auto state = range.step({SetGameRule{"doFireTick", 0}, SetGameRule{"doWeatherCycle", 0},
                                 place(rod, rod_for(range, "up", false)),
                                 place({4, 68, 4}, scenario == 2 ? blocks::stone() : blocks::air())});
        state.weather.raining = true;
        state.weather.rain_time = state.weather.thunder_time = 600;
        state.weather.thundering = scenario != 1;
        state.weather.rain_level = state.weather.thunder_level = scenario == 4 ? .31f : scenario == 1 ? 0.f : 1.f;
        auto& spear = state.level(level).entities.emplace_back(EntityKind::trident);
        spear.assign_spawn_id({state.next_entity_id++});
        spear.uuid = {9, spear.id.value};
        spear.seeded = true;
        spear.own_random = 371;
        spear.position = {4.5, 64.7, 3.5};
        spear.velocity = {0, 0, 2.5};
        auto& t = spear.trident();
        t.owner = owner;
        t.projectile = scenario == 3 ? ItemStack{items::trident, 1} :
                       named(items::trident, 1, "storm", 4, range.bundle.protocol);
        t.pickup = 1;
        t.launched = t.left_owner = true;
        t.fire = range.bundle.protocol == 769 ? -1 : 0;
        range.open(state);
        const auto impact = range.step();
        const auto& bodies = impact.level(level).entities;
        require(bodies.size() == (scenario == 0 ? 2U : 1U) && bodies.front().trident().in_ground,
                "one bolt from an enchanted direct hit under a thunderstorm");
        if (!scenario) require(bodies.back().kind == EntityKind::lightning_bolt && bodies.back().tick_count == 0 &&
                               bodies.back().position == Vec3{4.5, 64.7, 4.375}, "strike at the rod surface");
        require(range.strict->block(level, rod) == rod_for(range, "up", false), "no early pulse");
        range.open(impact);
        range.step();
        require(range.strict->block(level, rod) == rod_for(range, "up", !scenario), "pulse on the next entity turn");
    }
}

CIRCUIT_TEST("lightning fire follows difficulty and fire tick settings independently of direct hits") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t mode = 0; mode < 4; ++mode) {
        for (auto fire : {false, true}) {
            Range range(game);
            range.step({SetDifficulty{mode}, SetGameRule{"doFireTick", fire ? 1 : 0},
                        place({4, 63, 4}, blocks::stone()), SummonEntity{"minecraft:lightning_bolt", {4.5, 64., 4.5}, {}}});
            require(range.strict->block(level, {4, 64, 4})->is_air() == (!fire || mode < 2), "central flame");
        }
    }
}

CIRCUIT_TEST("natural lightning reaches exposed rods with random block ticks disabled and skips dry or snowy targets") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (int scenario = 0; scenario < 9; ++scenario) {
        Range range(game);
        const bool high = scenario == 3;
        const bool rain = scenario != 6;
        const bool strike = scenario < 4;
        const BlockPos rod{5, high ? 200 : -60, 6};
        const auto cold = rod_for(range, "west", false);
        auto state = range.step({SetGameRule{"doMobSpawning", 0}, SetGameRule{"randomTickSpeed", 0},
                                 SetGameRule{"doWeatherCycle", 0}, SetGameRule{"doFireTick", 0},
                                 PlayerPresence{owner, {.5, -60., .5}}, place(rod, cold)});
        if (scenario == 1) state = range.step({place({5, -57, 6}, blocks::stone())});
        if (scenario == 2) state = range.step({place(rod, blocks::air())});
        auto& world = state.level(level);
        for (auto& chunk : world.chunks) {
            const auto biome = scenario == 4 ? "minecraft:desert" : scenario == 5 ? "minecraft:snowy_plains" :
                               "minecraft:plains";
            chunk.biomes = ColumnBiomes::create(level, {biome}, {}).value();
        }
        // The first nextInt(100000) from saved state zero returns zero.
        // The independent position stream starts at local (7, 12).
        world.random = scenario == 8 ? LevelRandom(41).state() : 0;
        world.random_tick = 0;
        state.weather.raining = true;
        state.weather.rain_time = state.weather.thunder_time = 600;
        state.weather.thundering = rain;
        state.weather.rain_level = 1;
        state.weather.thunder_level = scenario == 7 ? .5f : rain ? 1.f : 0.f;
        range.open(state);
        const auto after = range.step();
        const auto& here = after.level(level);
        const bool attempted = scenario < 6;
        require(here.random_tick == (attempted ? 1013904223U : 0U), "one weather position only on a successful roll");
        const auto& bolts = here.entities;
        require(bolts.size() == static_cast<unsigned>(strike), "natural strike count at the chosen climate");
        if (!strike) continue;
        const auto& bolt = bolts.front();
        require(bolt.kind == EntityKind::lightning_bolt && bolt.lightning().yaw == 0,
                "weather spawns a zero-yaw lightning bolt");
        if (scenario == 0) {
            require(bolt.position == Vec3{5.5, -59., 6.5}, "strike is above the horizontal rod");
            require(range.strict->block(level, rod).value() == rod_for(range, "west", true),
                    "natural lightning discharges on the entity turn");
        } else {
            const auto at = block_of(bolt.position);
            require((at.x & 15) == 7 && (at.z & 15) == 12 && at.y == -62,
                    "covered, removed and distant rods leave the sampled empty column in place");
        }
    }
}

CIRCUIT_TEST("trident release checks charge and durability before splitting the hand") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const bool creative : {false, true}) {
        Range range(game);
        range.options.data = powers();
        auto weapon = named(items::trident, 1, "throw", 12, range.bundle.protocol);
        auto state = prepared(range, weapon, creative);
        PlayerTrident shot{owner, hotbar_first, 9, 0.f, 0.f, 20};
        const auto early = prefix(range, {shot});
        require(early.thrown_tridents.empty() && early.slots.empty() &&
                of_kind(early.events, TraceKind::command_rejected).size() == 1, "insufficient draw time");
        shot.ticks = 10;
        const auto started = prefix(range, {shot});
        const auto& spear = started.thrown_tridents.at(0);
        const auto& t = spear.trident();
        const Vec3 start{feet.x, (feet.y + 1.62f) - .1f, feet.z};
        auto thrown = weapon;
        if (!creative) ++thrown.damage;
        require(started.thrown_tridents.size() == 1 && spear.position == start && t.owner == owner &&
                !t.launched && !t.left_owner && !t.in_ground && t.projectile == thrown &&
                t.pickup == (creative ? 2 : 1) && t.fire == (range.bundle.protocol == 769 ? -1 : 0) &&
                of_kind(started.events, TraceKind::trident_throw_sound).size() == 1,
                "launch snapshot precedes the first flight turn");
        auto flying = range.step();
        require(flying.players.at(0).slots[hotbar_first] == (creative ? weapon : ItemStack{}),
                "charge exactly one survival stack");
        range.open(flying);
        require(range.step().level(level).entities.at(0).trident().projectile == thrown, "retain the actual item");
        state.players.at(0).slots[hotbar_first].damage = 249;
        range.open(state);
        require(prefix(range, {shot}).thrown_tridents.empty(), "last durability cannot start a throw");
        range.step();
    }
}

CIRCUIT_TEST("trident launch inherits only the latest accepted displacement and excludes grounded vertical speed") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = prepared(range, {items::trident, 1});
        const PlayerTrident shot{owner, hotbar_first, 12, 0.f, 0.f, 82};
        const auto base = prefix(range, {shot}).thrown_tridents.at(0);
        range.step();
        for (const bool on_ground : {false, true}) {
            range.open(state);
            const PlayerMove one{owner, {.67, -59.83, .38}};
            const PlayerMove two{owner, {.99, -59.97, .21}, 0, 0, on_ground};
            auto stepped = range.step({one, two});
            range.open(stepped);
            auto result = prefix(range, {shot}).thrown_tridents.at(0);
            const auto v = base.velocity;
            require(result.velocity == Vec3{v.x + (.99 - .67), v.y + (on_ground ? 0. : -59.97 + 59.83), v.z + (.21 - .38)} &&
                    result.trident().yaw == base.trident().yaw && result.trident().pitch == base.trident().pitch,
                    "last step survives the boundary, orientation precedes inheritance");
            range.step();
            range.open(stepped);
            require(prefix(range, {two, shot}).thrown_tridents.at(0).velocity == v, "stationary report clears inheritance");
            range.step();
        }
    }
}

CIRCUIT_TEST("trident stacks separate by version and can be recovered only once by the owner") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        ComponentPatch::Typed typed{};
        typed.max_stack_size = 5;
        const auto patch = ComponentPatch::make(range.bundle.protocol, {{1, {std::byte{5}}}}, {2, 3}, typed);
        ItemStack stack{items::trident, 3, 0, patch};
        range.options.data = powers();
        auto state = prepared(range, stack);
        const bool modern = range.bundle.protocol == 772;
        const auto thrown = prefix(range, {PlayerTrident{owner, hotbar_first, 10, 0, 0, 89}}).thrown_tridents.at(0);
        auto expected = stack;
        if (modern) expected.count = 1;
        require(thrown.trident().projectile == expected, "retained stack with component overrides");
        state = range.step();
        auto remainder = stack;
        if (modern) remainder.count = 2;
        else remainder = {};
        require(state.players.at(0).slots[hotbar_first] == remainder, "debit only launched items");
        auto& lodged = state.level(level).entities.at(0);
        lodged.position = {.5, -59.95, .5};
        lodged.velocity = {};
        lodged.trident().in_ground = true;
        lodged.trident().last_impact = blocks::stone();
        lodged.trident().shake = 1;
        const auto id = lodged.id;
        range.open(state);
        const PickUp collect{owner, id, hotbar_first, false};
        constexpr PlayerKey visitor{27, 28};
        state = range.step({PlayerPresence{visitor, feet}, collect});
        require(state.level(level).entities.size() == 1, "cannot pick up until shaking stops");
        range.open(state);
        state = range.step({PickUp{visitor, id, hotbar_first, true}, collect, collect});
        require(state.level(level).entities.empty() && state.players.at(0).slots[hotbar_first] == stack &&
                state.players.at(1).slots[hotbar_first].empty() &&
                of_kind(range.strict->events(), TraceKind::entity_removed).size() == 1, "owner only, inventory conserved");
    }
}

CIRCUIT_TEST("trident loyalty returns through a wall with the measured two-version trajectory") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        const bool modern = range.bundle.protocol == 772;
        range.options.data = powers();
        prepared(range, {});
        auto state = range.step({place({0, -59, 8}, blocks::stone()), place({0, -59, 6}, blocks::stone())});
        const auto point = modern ? Vec3{.5309742515363377, -58.567901162491175, 7.949999999254942}
                                  : Vec3{.5256919051637359, -58.61598045591049, 7.949999999254942};
        const auto weapon = named(items::trident, 1, "loyal", 6, range.bundle.protocol);
        auto& start = grounded(state, point, weapon, modern);
        start.trident().shake = 4;
        range.open(state);
        for (unsigned i = 1; i <= 5; ++i) {
            state = range.step();
            const auto& t = state.level(level).entities.at(0).trident();
            require(t.embedded_ticks == i && !t.life && !t.dealt_damage && !t.returning,
                    "five stationary turns independent of shake and life");
            if (i == 3) range.open(state);
        }
        const auto first = modern ? 3 : 2;
        for (int i = 1; i <= first + 4; ++i) {
            state = range.step();
            const auto& current = state.level(level).entities.at(0);
            const auto& t = current.trident();
            require(t.dealt_damage && t.returning && t.in_ground && !t.life && !t.shake && t.projectile == weapon &&
                    of_kind(range.strict->events(), TraceKind::trident_return_sound).size() == (i == 1 ? 1u : 0u),
                    "return ignores further collisions and starts audio once");
            if (i == first) {
                const auto pos = modern ? Vec3{.5273797197311814, -58.523191663454234, 7.0854347356094305}
                                        : Vec3{.5241715719426356, -58.58168759312145, 7.509141977092741};
                const auto v = modern ? Vec3{-.001743678739283738, .010073218772018794, -.4193937209790175}
                                      : Vec3{-.0009932758385711904, .008907333636832467, -.28802476692387496};
                require(current.position == pos && current.velocity == v, "first recovered vector");
                range.open(state);
            }
        }
        const auto& final = state.level(level).entities.at(0);
        const auto pos = modern ? Vec3{.5154470152416887, -58.4389989432517, 4.215352521240559}
                                : Vec3{.5158485406034276, -58.482274028871394, 5.09567426904511};
        const auto v = modern ? Vec3{-.003621638290103006, .018576287372650734, -.8710849793066294}
                              : Vec3{-.002649260107183834, .02128927222490639, -.768218147730225};
        require(final.position == pos && final.velocity == v, "through the wall four turns later");
    }
}
} // namespace trident_probe

namespace trident_probe {
CIRCUIT_TEST("trident loyalty distinguishes offline coasting, reconnection and death") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        const bool modern = range.bundle.protocol == 772;
        range.options.data = powers();
        auto state = prepared(range, {});
        const auto weapon = named(items::trident, 1, "return", 17, range.bundle.protocol);
        const Vec3 point{.5, -58.7, 7.75};
        const Vec3 v{.005, .011, -.14};
        auto& spear = grounded(state, point, weapon, modern);
        spear.velocity = v;
        auto& t = spear.trident();
        t.shake = 0;
        t.embedded_ticks = 5;
        t.returning = t.dealt_damage = true;
        range.open(state);
        auto next = range.step({PlayerPresence{owner, {}, false, false}});
        const auto& coasting = next.level(level).entities.at(0);
        require(coasting.position == Vec3{point.x + v.x, point.y + v.y, point.z + v.z} &&
                coasting.velocity == Vec3{v.x * .99f, v.y * .99f, v.z * .99f} && coasting.trident().returning,
                "no owner acceleration and no gravity after leaving");
        range.open(next);
        auto back = range.step({PlayerPresence{owner, feet}});
        require(back.level(level).entities.at(0).velocity.z < v.z &&
                of_kind(range.strict->events(), TraceKind::trident_return_sound).empty(), "resume the same trip");
        range.open(state);
        auto died = range.step({PlayerHurt{owner, 1000, static_cast<std::uint8_t>(Harm::kill)}});
        const auto& dropped = died.level(level).entities.at(0);
        require(died.level(level).entities.size() == 1 && dropped.kind == EntityKind::item &&
                dropped.item().stack == weapon && dropped.item().pickup_delay == 10 &&
                dropped.position == Vec3{point.x, point.y + .1f, point.z} &&
                std::abs(dropped.velocity.x) <= .1 && dropped.velocity.y == .2 && std::abs(dropped.velocity.z) <= .1,
                "death during the return drops the worn item");
    }
}

CIRCUIT_TEST("trident releases from a removed support and an ordinary embedded projectile ages out") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        prepared(range, {});
        auto state = range.step({place({0, -59, 8}, blocks::stone())});
        auto& t = grounded(state, {.5, -58.65, 7.95}, {items::trident, 1}, range.bundle.protocol == 772).trident();
        t.life = 1199;
        t.embedded_ticks = 4;
        range.open(state);
        const auto replaced = range.step({place({0, -59, 8}, blocks::air())});
        const auto& shot = replaced.level(level).entities.at(0).trident();
        require(!shot.in_ground && !shot.life && !shot.embedded_ticks && !shot.dealt_damage &&
                shot.last_impact == blocks::stone(), "release clears the loaded timer first");
        range.open(state);
        require(range.step().level(level).entities.empty() &&
                of_kind(range.strict->events(), TraceKind::entity_removed).size() == 1, "1200 resting turns");
    }
}

CIRCUIT_TEST("Riptide consumes a wet release without a projectile and uses twenty independent player ticks") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        range.options.data = powers(true);
        auto weapon = named(items::trident, 1, "spin", 12, range.bundle.protocol);
        auto state = prepared(range, weapon);
        const PlayerTrident shot{owner, hotbar_first, 15, 0, 0, 24};
        auto dry = prefix(range, {shot});
        require(dry.thrown_tridents.empty() && dry.active_spins.empty() && dry.slots.empty() &&
                of_kind(dry.events, TraceKind::command_rejected).size() == 1, "no launch while dry");
        range.step();
        range.open(state);
        const auto before = range.strict->time();
        auto wet = prefix(range, {place({0, -60, 0}, blocks::water_source()), PlayerMove{owner, feet, 0, 0, true}, shot});
        require(wet.thrown_tridents.empty() && wet.active_spins.at(owner) == 20 &&
                of_kind(wet.events, TraceKind::trident_spin_sound).size() == 1 &&
                of_kind(wet.events, TraceKind::player_impulse).size() == 1, "boost on a wet release");
        for (int i = 19; i >= 0; --i) {
            const auto next = prefix(range, {PlayerSpinTick{owner}});
            require((i ? next.active_spins.at(owner) == i : next.active_spins.empty()) &&
                    range.strict->time() == before && range.oracle->time() == before, "independent frozen clock");
        }
        const auto post = range.step();
        const auto& inv = post.players.at(0);
        ++weapon.damage;
        require(!inv.avatar->spin_ticks && inv.avatar->spin_weapon.empty() && inv.slots[hotbar_first] == weapon &&
                inv.avatar->position.y == feet.y + 1.1999999284744263 && post.level(level).entities.empty(),
                "rise once, wear once, finish without spawning a trident");
    }
}

CIRCUIT_TEST("Riptide survives native recovery and a ceiling limits its initial rise") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        range.options.data = powers(true);
        auto weapon = named(items::trident, 1, "spin", 12, range.bundle.protocol);
        prepared(range, weapon);
        const PlayerTrident shot{owner, hotbar_first, 15, 0, 0, 17};
        auto state = range.step({place({0, -60, 0}, blocks::water_source()), place({0, -58, 0}, blocks::stone()),
                                 PlayerMove{owner, feet, 0, 0, true}, shot});
        const auto& inv = state.players.at(0);
        ++weapon.damage;
        require(inv.avatar->spin_ticks == 19 && inv.avatar->spin_weapon == weapon && inv.slots[hotbar_first] == weapon &&
                std::abs(inv.avatar->position.y - (feet.y + .2)) < 1e-6, "obstructed upward sweep");
        auto other = state;
        other.players.at(0).avatar->spin_ticks = 18;
        require(digest(other) != digest(state), "active duration contributes to replay state");
        range.open(state);
        state = range.step();
        require(state.players.at(0).avatar->spin_ticks == 18, "count down after restore");
        state = range.step({PlayerPresence{owner, {}, false, false}});
        require(!state.players.at(0).avatar->has_motion_data(), "no self-propulsion survives a logout");
    }
}
} // namespace trident_probe

namespace trident_probe {
CIRCUIT_TEST("Riptide contact consumes the initiating hand twice and never switches damage to the selected tool") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool offhand : {false, true}) {
        Range range(game);
        range.options.data = powers(true);
        auto weapon = named(items::trident, 1, "spin", 12, range.bundle.protocol);
        const auto hand = offhand ? offhand_slot : hotbar_first;
        const ItemStack other{items::diamond_axe, 1, 22};
        auto state = prepared(range, offhand ? other : weapon);
        if (offhand) state.players.at(0).slots[offhand_slot] = weapon;
        walking_target(state, EntityKind::cow, {.5, -60., .98});
        range.open(state);
        const PlayerTrident action{owner, hand, 12, 0, 0, 205};
        const auto launch = prefix(range, {place({0, -60, 0}, blocks::water_source()), action});
        require(launch.active_spins.at(owner) == 20 && launch.thrown_tridents.empty(), "enter self propulsion");
        const auto impact = prefix(range, {PlayerSpinTick{owner}});
        require(impact.active_spins.empty(), "stop after first contact");
        state = range.step();
        const auto& inv = state.players.at(0);
        weapon.damage += 2;
        require(inv.slots[hand] == weapon && (!offhand || inv.slots[hotbar_first] == other) &&
                !inv.avatar->spin_ticks && !inv.avatar->spin_slot && inv.avatar->spin_weapon.empty(),
                "wear the actual trident after a successful hit");
        require(state.level(level).entities.at(0).animal_health() == 2, "ordinary Riptide deals eight");
        range.open(state);
    }
}

CIRCUIT_TEST("trident owner distance uses the floating-point adult and baby widths") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool baby : {false, true}) {
        Range range(game);
        range.options.data = powers();
        prepared(range, {});
        auto state = range.step({SetDifficulty{2}, SetDayTime{18000}});
        auto& mob = state.level(level).entities.emplace_back(EntityKind::drowned);
        mob.assign_spawn_id({state.next_entity_id++});
        mob.uuid = {8, mob.id.value};
        mob.position = {2.5, -60., 2.5};
        mob.seeded = true;
        mob.own_random = 41;
        mob.zombie().baby = baby;
        mob.zombie().no_ai = mob.zombie().no_gravity = true;
        const auto uuid = mob.uuid;
        const auto eye = mob.position.y + mob.zombie().eyes();
        const auto width = baby ? .3f : .6f;
        const double edge = mob.position.x + 1. + width;
        auto& t = grounded(state, {edge, eye, 2.5}, named(items::trident, 1, "return", 5, range.bundle.protocol),
                           range.bundle.protocol == 772).trident();
        t.owner = {};
        t.mob_owner = uuid;
        t.pickup = 0;
        t.dealt_damage = true;
        t.shake = 0;
        range.open(state);
        const auto kept = range.step();
        require(kept.level(level).entities.size() == 2, "exact boundary is still in flight");
        state.level(level).entities.back().position.x -= 1e-8;
        range.open(state);
        const auto done = range.step();
        require(done.level(level).entities.size() == 1 && done.level(level).entities.at(0).uuid == uuid,
                "inside the limit removes the projectile without dropping an item");
    }
}
} // namespace trident_probe

namespace trident_probe {
CIRCUIT_TEST("trident records with no owner age normally and cannot be collected or assigned to a player") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        range.options.data = powers();
        prepared(range, {}, true);
        auto state = range.step();
        auto& e = grounded(state, {.5, -59.95, .5}, named(items::trident, 1, "loyal", 5, range.bundle.protocol),
                           range.bundle.protocol == 772);
        auto& t = e.trident();
        t.owner = {};
        t.ownerless = true;
        t.pickup = 0;
        t.dealt_damage = true;
        t.shake = 0;
        t.life = 7;
        t.embedded_ticks = 5;
        const auto id = e.id;
        range.open(state);
        const auto after = range.step({PickUp{owner, id, hotbar_first, true}});
        const auto& shot = after.level(level).entities.at(0).trident();
        require(shot.ownerless && shot.owner == PlayerKey{} && !shot.returning && shot.life == 8 &&
                after.players.at(0).slots[hotbar_first].empty(), "no implicit player or mob ownership");
    }
}
} // namespace trident_probe

namespace trident_probe {
CIRCUIT_TEST("trident ownerless pickup modes distinguish collecting, removing and leaving the item") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool creative : {false, true}) {
        Range range(game);
        auto state = prepared(range, {}, creative);
        const ItemStack item{items::trident, 1, 3};
        auto& e = grounded(state, {.5, -59.95, .5}, item, range.bundle.protocol == 772);
        auto& t = e.trident();
        t.owner = {};
        t.ownerless = true;
        t.dealt_damage = true;
        t.shake = 0;
        const auto id = e.id;
        for (std::uint8_t mode : {0, 1, 2}) {
            t.pickup = mode;
            range.open(state);
            auto after = range.step({PickUp{owner, id, hotbar_first, creative}});
            const bool removed = mode == 1 || (mode == 2 && creative);
            require(after.level(level).entities.empty() == removed &&
                    after.players.at(0).slots[hotbar_first] == (mode == 1 ? item : ItemStack{}) &&
                    of_kind(range.strict->events(), TraceKind::entity_removed).size() == static_cast<unsigned>(removed),
                    "permission is independent of the presence of a thrower");
        }
    }
}
} // namespace trident_probe

namespace trident_probe {
Entity& loose_arrow(WorldDump& state, Vec3 from, Vec3 velocity) {
    auto& e = Range::add(state, from, velocity);
    e.seeded = true;
    e.own_random = 72319;
    auto& shot = *e.arrow().shot;
    shot.owner = {};
    shot.has_origin = shot.ownerless = shot.launched = shot.recorded_air = true;
    shot.critical = false;
    return e;
}

CIRCUIT_TEST("ownerless arrow pickup respects all three permissions independently of the weapon") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool creative : {false, true}) {
        Range range(game);
        auto state = prepared(range, {}, creative);
        auto& e = loose_arrow(state, {.5, -60.01, .5}, {});
        e.arrow().in_ground = true;
        auto& t = *e.arrow().shot;
        t.left_owner = true;
        t.projectile = {items::spectral_arrow, 1};
        const auto id = e.id;
        for (std::uint8_t mode : {0, 1, 2}) {
            t.pickup_disabled = mode == 0;
            t.creative_only = mode == 2;
            range.open(state);
            const auto after = range.step({PickUp{owner, id, hotbar_first, creative}});
            const bool removed = mode == 1 || (mode == 2 && creative);
            require(after.level(level).entities.empty() == removed &&
                    after.players.at(0).slots[hotbar_first] == (mode == 1 ? t.projectile : ItemStack{}) &&
                    of_kind(range.strict->events(), TraceKind::entity_removed).size() == static_cast<unsigned>(removed),
                    "denial, actual stack or creative removal");
        }
    }
}

CIRCUIT_TEST("ownerless arrow overwrites explicit air on block impact and keeps the new state across restore") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({place({3, 64, 1}, blocks::stone())});
        auto& e = loose_arrow(state, {1.5, 64.5, 1.5}, {1, 0, 0});
        e.arrow().shot->pickup_disabled = true;
        range.open(state);
        state = range.step();
        const auto& flying = *state.level(level).entities.front().arrow().shot;
        require(flying.left_owner && flying.recorded_air && flying.last_impact.is_air(), "in flight");
        range.open(state);
        state = range.step();
        const auto& a = state.level(level).entities.front().arrow();
        require(a.in_ground && !a.shot->recorded_air && a.shot->last_impact == blocks::stone() &&
                a.shot->ownerless && a.shot->pickup_disabled && a.shot->shake == 7, "impact replaces air");
        range.open(state);
        require(range.step().level(level).entities.front().arrow().shot->shake == 6, "restored embedded turn");
    }
}

CIRCUIT_TEST("ownerless spectral arrow uses its own duration on player and animal impacts") {
    const auto glow = effects::id("glowing").value();
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool player_target : {false, true}) {
        for (auto duration : {-1, 0, 1, 173, 200, 20000000, 2147483647}) {
            Range range(game);
            auto state = player_target ? prepared(range, {}) : range.strict->dump();
            if (!player_target) {
                auto& cow = walking_target(state, EntityKind::cow, {2.55, 64., 1.5}, false);
                cow.animal().activity = {};
                cow.animal().timers.no_ai = true;
                cow.animal().no_gravity = true;
            }
            auto& e = loose_arrow(state, player_target ? Vec3{1.6, -59.4, .5} : Vec3{1.5, 64.25, 1.5},
                                  {player_target ? -1. : 1., 0., 0.});
            e.arrow().shot->projectile = {items::spectral_arrow, 1};
            e.arrow().spectral_duration = duration;
            range.open(state);
            const auto list = [&](const WorldDump& s) -> const auto& {
                return player_target ? s.players.at(0).avatar->living.effects : s.level(level).entities.at(0).animal_effects();
            };
            state = range.step();
            require(state.level(level).entities.size() == (player_target ? 0U : 1U) &&
                    list(state) == std::vector<effects::Effect>{{glow, {{0, duration}}}}, "initial duration");
            if (!player_target) require(!state.level(level).entities.front().animal_attacker().present(), "no player credit");
            range.open(state);
            state = range.step();
            if (duration == 0 || duration == 1) require(list(state).empty(), "one visible impact frame");
            else require(list(state) == std::vector<effects::Effect>{{glow, {{0, duration < 0 ? -1 : duration - 1}}}},
                         "infinite or one step shorter");
        }
    }
}

CIRCUIT_TEST("a zero duration spectral arrow leaves a longer glow alone and permits no other expired top level") {
    const auto glow = effects::id("glowing").value();
    LivingState life;
    require(living::give(life, glow, {0, 173}) && !living::give(life, glow, {0, 0}) &&
            life.effects.front().levels.front().duration == 173, "no shorter replacement");
    require(living::valid_effects({{glow, {{0, 0}}}}) &&
            !living::valid_effects({{effects::id("poison").value(), {{0, 0}}}}) &&
            !living::valid_effects({{glow, {{1, 0}}}}) && !living::valid_effects({{glow, {{0, 0, true}}}}) &&
            !living::valid_effects({{glow, {{0, 0, false, false}}}}) &&
            !living::valid_effects({{glow, {{0, 0, false, true, false}}}}), "only default spectral glow");
}
} // namespace trident_probe

namespace trident_probe {
CIRCUIT_TEST("Riptide selects a swept target and pushes from the clipped endpoint exactly once") {
    struct Sample { double x, z; bool wall, hit; };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto probe : {Sample{.5, 1.15, false, true}, Sample{1.15, .5, false, true},
                                 Sample{.5, 2.5, false, true}, Sample{.5, 3.4999, false, true},
                                 Sample{.5, 3.5, false, false}, Sample{1.15, .5, true, true},
                                 Sample{.5, 3.3, true, false}}) {
            Range range(game);
            range.options.data = powers(true);
            const auto weapon = named(items::trident, 1, "spin", 12, range.bundle.protocol);
            auto state = prepared(range, weapon);
            auto& cow = walking_target(state, EntityKind::cow, {probe.x, -60., probe.z});
            cow.animal().activity = {};
            cow.animal().no_gravity = cow.animal().timers.no_ai = true;
            range.open(state);
            std::vector<CommandBody> begin{place({0, -60, 0}, blocks::water_source())};
            if (probe.wall) for (int y = -60; y <= -58; ++y) begin.emplace_back(place({0, y, 2}, blocks::stone()));
            begin.emplace_back(PlayerTrident{owner, hotbar_first, 12, 0, 0, 205});
            const auto launch = prefix(range, std::move(begin));
            require(launch.active_spins.at(owner) == 20, "launch");
            const auto turn = prefix(range, {PlayerSpinTick{owner}});
            const auto motions = of_kind(turn.events, TraceKind::animal_strike_motion);
            require(motions.size() == static_cast<unsigned>(probe.hit), "open hitbox boundary");
            require(turn.active_spins.empty() == (probe.wall || probe.hit), "wall or contact ends a spin");
            if (probe.hit) {
                const double dx = probe.x - .5;
                const double dz = probe.z - (probe.wall ? 2. - .3f : 2.75);
                const auto scale = .4f / std::hypot(dx, dz);
                require(std::abs(std::bit_cast<double>(motions.front().a) - dx * scale) < 1e-12 &&
                        std::abs(std::bit_cast<double>(motions.front().c) - dz * scale) < 1e-12,
                        probe.wall ? "clipped attack origin at a wall" : "full attack origin in free flight");
            } else if (!probe.wall) {
                require(prefix(range, {PlayerSpinTick{owner}}).active_spins.at(owner) == 18,
                        "the first impulse does not repeat on later spin turns");
            }
            const auto after = range.step();
            const auto& a = *after.players.at(0).avatar;
            require(a.position.x == .5 && a.position.z == .5 && a.spin_motion == Vec3{},
                    "predicted movement does not relocate the client or survive a tick");
            range.open(after);
        }
    }
}
} // namespace trident_probe

namespace trident_probe {
CIRCUIT_TEST("Riptide criticals require a fall and no landing along the launch segment") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool falling : {false, true}) {
        for (bool lands : {false, true}) {
            Range range(game);
            const auto weapon = named(items::trident, 1, "spin", 12, range.bundle.protocol);
            range.options.data = powers(true);
            auto state = range.step({place({0, -61, 0}, blocks::stone()), PlayerPresence{owner, {.5, -59.6, .5}}});
            auto& inv = state.players.at(0);
            auto& a = *inv.avatar;
            a.on_ground = false;
            a.fall_distance = falling ? .6f : 0;
            a.spin_ticks = 20;
            a.spin_slot = hotbar_first;
            a.spin_weapon = inv.slots[hotbar_first] = weapon;
            a.spin_motion = {0, (lands ? -3579. : -1241.) / 8000., 2.25};
            auto& cow = walking_target(state, EntityKind::cow, {.5, -60., 1.15});
            cow.animal().activity = {};
            cow.animal().no_gravity = cow.animal().timers.no_ai = true;
            range.open(state);
            const auto tick = prefix(range, {PlayerSpinTick{owner}});
            require(tick.active_spins.empty(), "single contact");
            state = range.step();
            const auto& target = state.level(level).entities.at(0);
            require(target.animal_health() == (falling && !lands ? 0 : 2), "only an uninterrupted fall is critical");
            require(state.players.at(0).avatar->spin_motion == Vec3{}, "consume initial impulse");
        }
    }
}
} // namespace trident_probe

namespace archer_probe {
constexpr PlayerKey player{17, 20};
constexpr Vec3 feet{5.5, 64, 2.5};

Entity& body(WorldDump& state, EntityKind kind, Vec3 at = {5.5, 64, 11.5}) {
    auto& e = test_zombie(state, at);
    e.set_kind(kind);
    e.skeleton().persistent = true;
    e.skeleton().no_gravity = true;
    return e;
}

CIRCUIT_TEST("husk and wither skeleton summons prepare the equipped and bare cases independently") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        SpawnSkeleton prepared;
        prepared.species = SkeletonSpecies::wither_skeleton;
        prepared.natural = true;
        prepared.position = {3.5, 64, 2.5};
        auto bare = prepared;
        bare.natural = false;
        bare.no_ai = bare.no_gravity = true;
        bare.position.x = 7.5;
        SpawnZombie husk;
        husk.husk = husk.baby = husk.left_handed = husk.no_ai = husk.no_gravity = true;
        husk.position = {11.5, 64, 2.5};
        const auto state = range.step({SetDifficulty{2}, SetDayTime{6000}, prepared, bare, husk});
        const auto& list = state.level(level).entities;
        require(list.size() == 3 && list[0].kind == EntityKind::wither_skeleton &&
                list[1].kind == EntityKind::wither_skeleton && list[2].kind == EntityKind::husk, "exact kinds");
        const auto& gear = list[0].skeleton().loadout.get();
        require(gear.follow_bonus && gear.equipment[0] == ItemStack{items::stone_sword, 1} &&
                !list[1].skeleton().loadout.present(), "only a prepared archer receives the sword");
        range.open(state);
        const auto cold = range.step();
        const auto& child = cold.level(level).entities.at(2).zombie();
        require(child.baby && child.left_handed && child.no_ai && !child.activity.arrow_fire,
                "a small husk survives daylight and retains its pose");
    }
}

CIRCUIT_TEST("husk turns into a healthy baby zombie before it can become a drowned") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({SetDifficulty{2}, SetDayTime{18000}, place({5, 63, 2}, blocks::stone())});
        auto& actor = test_zombie(state, feet);
        actor.set_kind(EntityKind::husk);
        auto& husk = actor.zombie();
        husk.baby = husk.persistent = husk.left_handed = husk.no_gravity = true;
        husk.health = 7;
        husk.in_water_time = 600;
        husk.conversion_time = 1;
        UndeadProfile gear;
        gear.equipment[0] = {items::stone_sword, 1, 11};
        require(husk.loadout.set(gear), "carried sword");
        const auto old = actor.uuid;
        range.open(state);
        const auto zero = range.step();
        require(zero.level(level).entities.at(0).kind == EntityKind::husk &&
                !zero.level(level).entities.at(0).zombie().conversion_time, "zero still belongs to the husk");
        range.open(zero);
        const auto next = range.step();
        const auto& fresh = next.level(level).entities.at(0);
        const auto cues = of_kind(range.strict->events(), TraceKind::husk_conversion);
        require(cues.size() == 1 && cues[0].a == 1 && cues[0].b == fresh.id.value && !cues[0].c &&
                fresh.kind == EntityKind::zombie && fresh.uuid != old, "one identity change at the start of the next turn");
        const auto& child = fresh.zombie();
        require(child.health == 20 && child.baby && child.persistent && child.left_handed &&
                child.loadout.get().equipment[0] == gear.equipment[0] &&
                child.in_water_time == -1 && child.conversion_time == -1, "health resets, carried gear survives");
        range.open(next);
        range.step();
        require(of_kind(range.strict->events(), TraceKind::husk_conversion).empty(), "no repeated conversion");
    }
}

CIRCUIT_TEST("husk hunger and wither skeleton affliction follow the weapon and local difficulty") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const auto species : {EntityKind::husk, EntityKind::wither_skeleton})
        for (bool tool : {false, true}) for (std::uint8_t difficulty : {1, 2, 3}) {
            Range range(game);
            auto state = range.step({SetDifficulty{difficulty}, SetDayTime{18000}, PlayerPresence{player, feet},
                                     PlayerMode{player, 0}, place({5, 63, 2}, blocks::stone()),
                                     place({5, 63, 3}, blocks::stone())});
            auto& actor = test_zombie(state, {5.5, 64, 3.5});
            actor.set_kind(species);
            actor.tick_count = 1;
            auto& mob = actor.undead();
            mob.activity.target = player;
            mob.persistent = true;
            if (tool) {
                UndeadProfile gear;
                gear.equipment[0] = {items::stick, 1};
                require(mob.loadout.set(gear), "occupied main hand");
            }
            range.open(state);
            const auto hit = range.step();
            const auto trace = range.strict->events();
            const auto delivered = of_kind(trace, TraceKind::undead_affliction);
            const bool hungry = species == EntityKind::husk;
            const auto expected = hungry && tool ? 0u : 1u;
            require(of_kind(trace, TraceKind::hostile_attack).size() == 1 && delivered.size() == expected,
                    "an occupied hand suppresses hunger only");
            if (expected) {
                const splash_effect::level effect{delivered[0].c};
                const int ticks = hungry ? 140 * (difficulty - 1) : 200;
                require(effect.id() == (hungry ? 16 : 19) && effect.added() && !effect.amplifier() &&
                        effect.duration() == ticks, "use raw duration on the receiving turn");
                require(bool(living::amplifier(hit.players.at(0).avatar->living, effect.id())) == bool(ticks),
                        "zero duration is announced but never saved");
            }
            range.open(hit);
            range.step();
            require(of_kind(range.strict->events(), TraceKind::undead_affliction).empty(),
                    "the preserved attack delay prevents a second application");
        }
}

CIRCUIT_TEST("skeleton summons separate natural preparation and explicit equipment in all dimensions") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto host : {level, DimensionId::the_nether, DimensionId::the_end}) {
        Range range(game);
        if (host != level) range.step({ticket(3, {}, 1)}, host);
        SpawnSkeleton prepared;
        prepared.natural = true;
        prepared.position = {3.5, 64, 2.5};
        SpawnSkeleton stray;
        stray.species = SkeletonSpecies::stray;
        stray.position = {7.5, 64, 2.5};
        stray.left_handed = stray.no_ai = stray.no_gravity = true;
        auto bogged = stray;
        bogged.species = SkeletonSpecies::bogged;
        bogged.position = {11.5, 64, 2.5};
        bogged.health = 16;
        bogged.sheared = true;
        bogged.slots = 34;
        bogged.equipment = {{items::bow, 1, 7}, {items::iron_helmet, 1, 10}};
        const auto state = range.step({SetDifficulty{2}, SetDayTime{18000}, prepared, stray, bogged}, host);
        const auto& list = state.level(host).entities;
        require(list.size() == 3 && list[0].kind == EntityKind::skeleton && list[1].kind == EntityKind::stray &&
                list[2].kind == EntityKind::bogged, "three distinct records");
        const auto& gear = list[0].skeleton().loadout.get();
        require(gear.equipment[0] == ItemStack{items::bow, 1} && gear.follow_bonus && !gear.reinforcements &&
                gear.drop_chances[0] == (range.bundle.protocol == 769 ? 0.f : .085f), "prepared main hand and follow range");
        require(!list[1].skeleton().loadout.present() && list[1].skeleton().left_handed, "empty hands stay empty");
        const auto& mob = list[2].skeleton();
        require(mob.sheared && mob.health == 16 && mob.loadout.get().equipment[1] == bogged.equipment[0] &&
                mob.loadout.get().equipment[5] == bogged.equipment[1], "two nonadjacent pieces");
        range.open(state);
        const auto next = range.step({}, host);
        require(next.level(host).entities.at(2).skeleton().sheared, "shearing survives restoration");
    }
}

CIRCUIT_TEST("skeleton bows finish a saved draw in either hand and keep the launcher on the shot") {
    for (auto game : {"java-1.21.4", "java-1.21.8"})
    for (const auto species : {EntityKind::skeleton, EntityKind::wither_skeleton}) for (unsigned hand : {0, 1}) {
        const bool burning = species == EntityKind::wither_skeleton;
        Range range(game);
        auto state = range.step({SetDifficulty{2}, SetDayTime{18000}, PlayerPresence{player, feet}, PlayerMode{player, 0},
                                 place({5, 63, 2}, blocks::stone())});
        auto& actor = body(state, species);
        const auto owner = actor.uuid;
        auto& s = actor.skeleton();
        UndeadProfile gear;
        gear.equipment[hand] = {items::bow, 1, 7};
        require(s.loadout.set(gear), "equipped archer");
        s.activity.target = player;
        s.draw = 19;
        s.sight_ticks = 19;
        range.open(state);
        state = range.step();
        require(state.level(level).entities.size() == 1 && state.level(level).entities.at(0).skeleton().draw == 20,
                "twentieth draw still held");
        range.open(state);
        const auto fired = range.step();
        const auto& list = fired.level(level).entities;
        require(list.size() == 2 && list[1].kind == EntityKind::arrow && list[0].skeleton().shot_delay == 40 &&
                !list[0].skeleton().draw, "one arrow and a separate cooldown");
        const auto& arrow = list[1];
        const auto& q = *arrow.arrow().shot;
        require(q.has_origin && q.mob && q.mob_owner() == owner && q.player_owner() == PlayerKey{} &&
                q.pickup_disabled && !q.creative_only && !q.critical && !q.launched && q.weapon == gear.equipment[hand] &&
                arrow.arrow().fire == (burning ? 2000 : 0) &&
                arrow.position == Vec3{5.5, 64. + (burning ? 2.1f : 1.74f) - .1f, 11.5} && arrow.velocity.z < -1.3 &&
                arrow.arrow_damage() > 1.6 && arrow.arrow_damage() < 2.8, "release geometry, ownership and base damage");
        const auto& trace = range.strict->trace();
        const auto sound = std::ranges::find(trace, TraceKind::skeleton_shoot, &TraceRecord::kind);
        require(sound != trace.end() && sound - trace.begin() >= 3 && sound[-3].kind == TraceKind::entity_spawned &&
                sound->key.phase == Phase::entities && sound->key.root == 1 && sound->a == arrow.id.value,
                "ordered sound for the real projectile");
        range.open(state);
        require(range.step() == fired, "cold replay keeps the saved draw");
        range.open(fired);
        const auto flight = range.step();
        const auto& next = flight.level(level).entities.at(1);
        require(next.arrow().shot->launched && next.arrow().shot->left_owner && next.position.z < 11 &&
                flight.level(level).entities.at(0).skeleton().health == 20, "first flight clears the launcher");
    }
}

CIRCUIT_TEST("skeleton arrow damage distinguishes live and stale UUIDs, difficulty and a raised shield") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (unsigned mode : {0, 1, 2, 3, 4}) {
        const auto difficulty = static_cast<std::uint8_t>(std::min(3u, mode + 1));
        const bool stale = mode == 3, guard = mode == 4;
        Range range(game);
        auto state = range.step({SetDifficulty{difficulty}, SetDayTime{18000}, PlayerPresence{player, feet},
                                 PlayerMode{player, 0}, SetPlayerSlot{player, 45, {items::shield, 1}},
                                 place({5, 63, 2}, blocks::stone())});
        auto& actor = body(state, EntityKind::stray);
        actor.skeleton().no_ai = true;
        const auto uuid = stale ? circuit::entity::Uuid{20, 31} : actor.uuid;
        auto& arrow = Range::add(state, {5.5, 64.2, 4.2}, {0, 0, -2});
        auto& shot = *arrow.arrow().shot;
        shot.critical = false;
        shot.set_mob_owner(uuid);
        shot.weapon = {items::bow, 1};
        shot.pickup_disabled = shot.has_origin = true;
        require(arrow.set_arrow_damage(2.25), "five points before scaling");
        range.open(state);
        std::vector<CommandBody> actions{PlayerMove{player, feet, 0.f, 0.f, true}};
        if (guard) actions.emplace_back(PlayerShield{player, 45});
        state = range.step(std::move(actions));
        const auto& events = range.strict->events();
        const auto hit = std::ranges::find(events, TraceKind::skeleton_arrow_source, &TraceRecord::kind);
        require(hit != events.end() && events.end() - hit >= 2 && hit->a == (stale ? 0u : 1u) &&
                hit->b == 0 && hit->c == 2 && hit[1].kind == TraceKind::player_hurt &&
                (hit[1].c & 255) == static_cast<unsigned>(Harm::arrow) && bool(hit[1].c & hurt_event::blocked) == guard,
                "the direct arrow survives a missing launcher");
        const auto inv = range.strict->player(player).value();
        constexpr float health[]{16.5f, 15.f, 12.5f, 15.f, 20.f};
        require(inv.avatar->living.health == health[mode] && inv.slots[45].damage == (guard ? 8 : 0),
                "only the live mob applies difficulty");
        range.open(state);
    }
}

CIRCUIT_TEST("skeleton powder clock restores 141 and 442 and converts to a fresh stray on 443") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({SetDayTime{18000}, SetDifficulty{2}, place({5, 63, 11}, blocks::stone()),
                                 place({5, 64, 11}, animal_pot(range, "powder_snow"))});
        auto& actor = body(state, EntityKind::skeleton);
        actor.on_ground = true;
        actor.tick_count = 140;
        auto& s = actor.skeleton();
        s.health = 7;
        s.left_handed = true;
        s.in_snow_time = 139;
        UndeadProfile gear;
        gear.equipment[0] = {items::bow, 1};
        gear.equipment[5] = {items::iron_helmet, 1};
        require(s.loadout.set(gear), "warm equipment still converts");
        range.open(state);
        state = range.step();
        require(state.level(level).entities.front().skeleton().conversion_time == -1, "turn 141");
        range.open(state);
        state = range.step();
        auto& middle = state.level(level).entities.front();
        require(middle.skeleton().conversion_time == 300 && !middle.frozen_ticks, "turn 142 starts conversion");
        middle.tick_count = 441;
        middle.skeleton().conversion_time = 1;
        range.open(state);
        state = range.step();
        const auto& old = state.level(level).entities.front();
        require(old.skeleton().conversion_time == 0 && old.skeleton().health == 7, "turn 442 keeps the old ID");
        range.open(state);
        const auto result = range.step();
        const auto& next = result.level(level).entities.at(0);
        require(result.level(level).entities.size() == 1 && next.kind == EntityKind::stray && next.id != old.id &&
                next.uuid != old.uuid && next.skeleton().health == 20 && next.skeleton().left_handed &&
                next.skeleton().loadout.get().equipment == gear.equipment, "new identity, full health, same gear");
        const auto& trace = range.strict->trace();
        const auto link = std::ranges::find(trace, TraceKind::skeleton_conversion, &TraceRecord::kind);
        require(link != trace.end() && link - trace.begin() >= 4 && link[-4].kind == TraceKind::entity_spawned &&
                link[-1].kind == TraceKind::entity_removed && link->a == old.id.value && link->b == next.id.value,
                "one ordered replacement");
        range.open(result);
    }
}
} // namespace archer_probe

namespace unowned_flight {
constexpr auto kinds = {EntityKind::snowball, EntityKind::egg, EntityKind::experience_bottle, EntityKind::ender_pearl};
template<class Body>
auto& thrown(Body& e) {
    if (e.kind == EntityKind::egg) return e.egg().thrown;
    if (e.kind == EntityKind::experience_bottle) return e.experience_bottle().thrown;
    if (e.kind == EntityKind::ender_pearl) return e.ender_pearl().thrown;
    return e.snowball().thrown;
}

Entity& launch(WorldDump& state, EntityKind kind, Vec3 at, Vec3 speed) {
    auto& e = state.level(level).entities.emplace_back(kind);
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {99, e.id.value};
    e.position = at;
    e.velocity = speed;
    e.seeded = true;
    e.own_random = 0x12345678ULL;
    thrown(e).emplace().ownerless = true;
    return e;
}

TraceKind impact(EntityKind kind) {
    if (kind == EntityKind::egg) return TraceKind::egg_hit;
    if (kind == EntityKind::experience_bottle) return TraceKind::bottle_hit;
    if (kind == EntityKind::ender_pearl) return TraceKind::pearl_hit;
    return TraceKind::snowball_hit;
}

CIRCUIT_TEST("ownerless thrown items launch without a player or ticket and persist across a midair restart") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : kinds) {
        Range range(game);
        auto state = range.step();
        snow_target(state, EntityKind::cow).position.x = 4.25;
        launch(state, kind, {1.5, 64.5, 1.5}, {1.5, 0, 0});
        range.open(state);
        state = range.step();
        const auto& e = state.level(level).entities.at(1);
        const auto& shot = *thrown(e);
        require(shot.ownerless && shot.launched && shot.left_owner && shot.owner == PlayerKey{} &&
                e.position.x > 2.9 && pearl_tickets(state).empty() && state.players.empty(), "no implicit shooter");
        range.open(state);
        state = range.step();
        const auto& target = state.level(level).entities.at(0);
        const auto events = range.strict->events();
        const auto impacts = of_kind(events, impact(kind));
        require(impacts.size() == 1 && impacts.front().a == 2 && pearl_tickets(state).empty() &&
                of_kind(events, TraceKind::pearl_arrival).empty() && state.players.empty(), "single unowned impact");
        if (kind == EntityKind::ender_pearl) require(!impacts.front().b && !impacts.front().c, "absent pearl owner");
        if (kind == EntityKind::experience_bottle) {
            require(!target.animal().snow_contact && target.velocity == Vec3{} &&
                    state.level(level).entities.size() > 1, "harmless burst with an orb");
        } else {
            require(target.animal().snow_contact == 10 && target.velocity.x == .4f &&
                    !target.animal_attacker().present() && !target.animal().player_credit, "impulse without kill credit");
        }
        range.open(state);
    }
}

CIRCUIT_TEST("ownerless thrown items can hit a player on their first segment without teleporting or injuring them") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : kinds) {
        Range range(game);
        auto state = trident_probe::prepared(range, {});
        launch(state, kind, {1.6, -59.3, .5}, {-1., 0, 0});
        range.open(state);
        state = range.step();
        const auto& a = *state.players.at(0).avatar;
        const auto events = range.strict->events();
        require(of_kind(events, impact(kind)).size() == 1 && of_kind(events, TraceKind::pearl_arrival).empty() &&
                of_kind(events, TraceKind::player_hurt).empty() && a.position == trident_probe::feet &&
                a.living.health == 20 && !a.living.hurt_cooldown && pearl_tickets(state).empty(), "no landing or injury");
        range.open(state);
    }
}

CIRCUIT_TEST("an ownerless pearl crosses a column underwater without acquiring any remote ticket") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = range.step({place({16, 64, 1}, blocks::water_source()), place({17, 64, 1}, blocks::water_source())});
        launch(state, EntityKind::ender_pearl, {15.5, 64.5, 1.5}, {1., 0, 0});
        range.open(state);
        state = range.step();
        const auto& first = state.level(level).entities.at(0);
        require(first.ender_pearl().in_water && !first.ender_pearl().ticket_delay &&
                first.position.x > 16 && pearl_tickets(state).empty(), "water entry at the boundary");
        const auto vx = first.velocity.x;
        range.open(state);
        state = range.step();
        const auto& next = state.level(level).entities.at(0);
        require(next.velocity.x == vx * .8f && !next.ender_pearl().ticket_delay &&
                pearl_tickets(state).empty(), "restored water drag and no renewal");
    }
}
} // namespace unowned_flight

CIRCUIT_TEST("frozen player turns spend air, effects and hurt immunity without advancing another actor") {
    constexpr PlayerKey one{17, 20}, two{24, 26};
    const auto speed = effects::id("speed").value();
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto start = range.step({place({1, 63, 1}, blocks::stone()), place({1, 64, 1}, blocks::water_source()),
                                 place({1, 65, 1}, blocks::water_source()), place({4, 63, 4}, blocks::stone()),
                                 PlayerPresence{one, {1.5, 64, 1.5}}, PlayerMode{one, 0},
                                 PlayerPresence{two, {4.5, 64, 4.5}}, PlayerMode{two, 0},
                                 SetGameRule{"naturalRegeneration", 0}});
        for (auto& player : start.players) {
            auto& state = player.avatar->living;
            state.air = 100;
            state.hurt_cooldown = 18;
            state.last_hurt = 2;
            state.effects = {{speed, {{0, 400}}}};
        }
        range.open(start);
        const auto admissions = range.admit;
        std::vector<CommandBody> tail;
        for (int i = 1; i <= 21; ++i) {
            tail.emplace_back(PlayerFrozenTick{one});
            const auto receipt = trident_probe::prefix(range, {tail.back()});
            require(receipt.target == start.time + 1 && receipt.first_root == static_cast<std::uint64_t>(i - 1) &&
                    receipt.frozen_players.size() == 1 && receipt.events.back().kind == TraceKind::command_applied &&
                    receipt.events.back().key.phase == Phase::commands && range.strict->time() == start.time,
                    "one authoritative player snapshot per frozen turn");
            const auto& living = receipt.frozen_players.at(one).avatar->living;
            require(living.air == 100 - i && living.hurt_cooldown == std::max(0, 18 - i) &&
                    living.effects.at(0).levels.at(0).duration == 400 - i, "one breath and effect step per player turn");
        }
        const auto resumed = range.step();
        const auto& other = resumed.players.at(1).avatar->living;
        require(resumed.time == start.time + 1 && resumed.players.at(0).avatar->living.air == 78 &&
                other.air == 104 && other.hurt_cooldown == 17 && other.effects.at(0).levels.at(0).duration == 399,
                "the next world step visits both actors once");
        Range whole(game);
        whole.open(start);
        // Admission IDs belong to the caller, outside the world dump.
        whole.admit = admissions;
        require(whole.step(std::move(tail)) == resumed, "incremental and contiguous player state");
        require(whole.strict->trace() == range.strict->trace() && whole.strict->events() == range.strict->events(),
                "incremental and contiguous player turns have the same admissions and trace");
    }
}

CIRCUIT_TEST("frozen player turns run in the player's level and reject absent actors") {
    constexpr PlayerKey one{1, 2};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto host : {DimensionId::the_nether, DimensionId::the_end}) {
        Range range(game);
        range.step({ticket(3, {}, 1)}, host);
        auto state = range.step({place({1, 63, 1}, blocks::stone()), PlayerPresence{one, {1.5, 64, 1.5}},
                                 PlayerMode{one, 0}}, host);
        require(state.players.at(0).avatar->dimension == host, "non-primary player");
        const auto wrong = trident_probe::prefix(range, {PlayerFrozenTick{one}});
        require(wrong.frozen_players.empty() && wrong.events.size() == 1 &&
                wrong.events.front().kind == TraceKind::command_rejected, "no turn in a foreign level");
        const auto valid = range.admit({PlayerFrozenTick{one}}, [host](std::size_t) { return host; });
        const auto receipt = range.strict->apply_command_prefix(valid);
        require(receipt == range.oracle->apply_command_prefix(valid) && receipt.frozen_players.size() == 1 &&
                receipt.frozen_players.at(one).avatar->dimension == host && receipt.events.back().dimension == host,
                "level-scoped clock");
        range.step();
    }
}

namespace wing {
constexpr PlayerKey pilot{351, 404};
constexpr Vec3 feet{2.5, 68, 4.5};

WorldDump equipped(Range& range, int mode = 0) {
    auto start = range.step({PlayerPresence{pilot, feet}, PlayerMode{pilot, static_cast<std::uint8_t>(mode)}});
    auto& inv = start.players.at(0);
    inv.slots[6] = {items::elytra, 1};
    inv.slots[36] = {items::firework_rocket, 5};
    inv.slots[45] = {items::firework_rocket, 3};
    inv.avatar->on_ground = false;
    inv.avatar->clear_motion();
    inv.avatar->vertical_motion = -.37663049823865513;
    return start;
}

CIRCUIT_TEST("glide controls require equipped working wings and the actual hand in both releases") {
    using circuit::gameplay::equipment::Slot;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = equipped(range);
        const auto protocol = range.bundle.protocol;
        const auto& inv = state.players.front();
        require(usable_glider(inv.slots[6], Slot::chest, protocol) && !usable_glider(inv.slots[6], Slot::head, protocol),
                "standard chest slot");
        require(usable_glider({items::elytra, 1, 430}, Slot::chest, protocol) &&
                !usable_glider({items::elytra, 1, 431}, Slot::chest, protocol), "one durability remains unusable");
        const auto no = ComponentPatch::make(protocol, {}, {30}, {});
        const auto yes = ComponentPatch::make(protocol, {{30, {}}}, {}, {});
        require(!usable_glider({items::elytra, 1, 0, no}, Slot::chest, protocol) &&
                usable_glider({items::iron_chestplate, 1, 0, yes}, Slot::chest, protocol) &&
                !usable_glider({items::stone, 1, 0, yes}, Slot::mainhand, protocol), "equippable and glider required");
        for (int fail = 0; fail < 4; ++fail) {
            auto bad = state;
            auto& p = bad.players.front();
            if (!fail) p.avatar->on_ground = true;
            if (fail == 1) p.slots[6].damage = 431;
            if (fail == 2) p.slots[6] = {};
            if (fail == 3) living::give(p.avatar->living, effects::id("levitation").value(), {0, 20});
            range.open(bad);
            const auto result = range.step({PlayerGlide{pilot}, PlayerBoost{pilot, 36, 41}});
            require(!result.players.front().avatar->glide && result.players.front().slots[36].count == 5 &&
                    result.level(level).entities.empty(), "failed request cannot launch or debit a rocket");
            const auto receipts = of_kind(range.strict->events(), TraceKind::player_glide);
            require(receipts.size() == 1 && receipts[0].c == 0, "one negative feedback event");
        }
        range.open(state);
        const auto wet = range.step({place({2, 68, 4}, blocks::water_source()), PlayerGlide{pilot}});
        require(!wet.players.front().avatar->glide, "water blocks launch");
        range.open(state);
        const auto started = range.step({PlayerGlide{pilot}, PlayerBoost{pilot, 37, 43}});
        require(started.players.front().avatar->glide && started.level(level).entities.empty(), "wrong hand denied");
        const auto cancelled = range.step({PlayerGlide{pilot}});
        require(!cancelled.players.front().avatar->glide, "a second request clears flight");
    }
}

CIRCUIT_TEST("glide controls count player turns while the manual firework waits for level time") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto state = equipped(range);
        range.open(state);
        const auto first = trident_probe::prefix(range, {PlayerGlide{pilot}});
        require(first.events.back().kind == TraceKind::command_applied, "glide accepted in the prefix");
        for (unsigned i = 1; i <= 31; ++i) {
            const auto turn = trident_probe::prefix(range, {PlayerFrozenTick{pilot}});
            const auto& p = turn.frozen_players.at(pilot);
            require(p.avatar->glide && p.avatar->glide->wear_ticks == i % 20 && p.slots[6].damage == i / 20,
                    "one point per twenty player turns");
            if (i == 31) {
                const auto v = p.avatar->glide->motion;
                require(v.x == 0 && std::abs(v.y + .15412407763749608) < 1e-12 &&
                        std::abs(v.z - .537671677700962) < 1e-12, "measured level glide");
            }
        }
        const auto boost = trident_probe::prefix(range, {PlayerBoost{pilot, 36, 172}});
        require(boost.hand_fireworks.size() == 1 && boost.hand_fireworks.front().rocket().attached &&
                boost.hand_fireworks.front().rocket().life == 0 &&
                boost.hand_fireworks.front().rocket().projectile.count == 5 && range.strict->time() == state.time,
                "entire pre-debit stack, no flight while frozen");
        const auto next = range.step();
        const auto& live = next.level(level).entities.at(0);
        const auto& p = next.players.front();
        require(p.slots[36].count == 4 && p.avatar->glide && p.avatar->glide->motion == live.velocity &&
                live.velocity.z > 1 && live.rocket().life == 1 && live.position.x == feet.x - .4923992455005646 &&
                live.position.y == feet.y && live.position.z == feet.z + .08680310845375061,
                "right hand, first boost and matching player motion");
        require(of_kind(range.strict->events(), TraceKind::firework_launch).size() == 1, "one launch sound on thaw");
        auto left = next;
        left.players.front().slots[36] = {};
        range.open(left);
        const auto switched = range.step();
        const auto& changed = switched.level(level).entities.at(0);
        require(changed.position.x == feet.x + .4923992455005646 && changed.position.z == feet.z + .08685031533241272 &&
                changed.rocket().life == 2 && of_kind(range.strict->events(), TraceKind::firework_launch).empty(),
                "the active hand is re-evaluated after reload");
        const auto end = range.step({PlayerMove{pilot, feet, 0, 0, true}});
        require(!end.players.front().avatar->glide && end.level(level).entities.at(0).position == feet,
                "landing ends glide but a live rocket still follows");
    }
}

CIRCUIT_TEST("glide controls retain durability in creative and stop on removal, exhaustion or logout recovery") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        for (bool creative : {false, true}) {
            auto state = equipped(range, creative ? 1 : 0);
            state.players.front().slots[6].damage = 430;
            range.open(state);
            auto live = range.step({PlayerGlide{pilot}, PlayerBoost{pilot, 45, 22}});
            require(live.players.front().slots[45].count == (creative ? 3 : 2), "offhand cost by mode");
            for (int i = 1; i < 21; ++i) live = range.step();
            require(live.players.front().avatar->glide.has_value() == creative &&
                    live.players.front().slots[6].damage == (creative ? 430 : 431), "last usable point");
        }
        range.open(equipped(range));
        range.step({PlayerGlide{pilot}});
        auto offline = range.step({PlayerPresence{pilot, {}, false, false}});
        require(offline.players.front().avatar->glide.has_value(), "offline fall flight is retained");
        range.open(offline);
        auto back = range.step({PlayerPresence{pilot, feet}});
        require(back.players.front().avatar->glide.has_value(), "airborne owner returns");
        back.players.front().slots[6] = {};
        range.open(back);
        require(!range.step().players.front().avatar->glide, "equipment is checked on every player turn");
    }
}

CIRCUIT_TEST("glide controls measure the lost horizontal speed and keep the armor intact on impact") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range range(game);
        auto start = equipped(range);
        auto& pilot_inventory = start.players.front();
        pilot_inventory.slots[5] = {items::iron_helmet, 1, 5};
        pilot_inventory.slots[7] = {items::iron_leggings, 1, 11};
        pilot_inventory.slots[8] = {items::iron_boots, 1, 12};
        pilot_inventory.avatar->yaw = pilot_inventory.avatar->pitch = 0;
        pilot_inventory.avatar->glide.emplace().motion = {0, 0, .8767263175279241};
        for (int trial = 0; trial < 5; ++trial) {
            auto state = start;
            auto& a = *state.players.front().avatar;
            if (trial == 1) living::give(a.living, effects::id("resistance").value(), {0, 100});
            if (trial == 2) a.living.health = 4;
            if (trial == 3) a.glide->motion.z = .29;
            range.open(state);
            std::vector<CommandBody> commands{SetGameRule{"fallDamage", 0}};
            if (trial != 4) commands.push_back(place({2, 68, 5}, blocks::stone()));
            const auto result = range.step(std::move(commands));
            const auto& inventory = result.players.front();
            const auto& wearer = *inventory.avatar;
            const auto hits = of_kind(range.strict->events(), TraceKind::player_hurt);
            constexpr float health[]{14.232737f, 15.386189f, 0.f, 20.f, 20.f};
            require(std::abs(wearer.living.health - health[trial]) < .00001f &&
                    wearer.living.dead == (trial == 2), "wall and control health");
            require(hits.size() == (trial < 3) && (hits.empty() ||
                    (hits.front().c & 0xff) == std::to_underlying(Harm::fly_into_wall)), "wall damage identity");
            if (trial != 2) {
                require(inventory.slots == pilot_inventory.slots, "the impact bypasses iron defenses");
                require(wearer.glide && wearer.position == feet &&
                        (wearer.glide->motion.z == 0) == (trial != 4), "test the swept body without moving the camera");
            }
        }
    }
}
} // namespace wing

namespace angling {
constexpr PlayerKey owner{94, 21};
constexpr Vec3 feet{5.5, 64, 2.5};
constexpr PlayerFishing cast{owner, 36, 0, 0, 15};
constexpr PlayerFishing offhand{owner, 45, 0, 0, 19};

WorldDump prepare(Range& r, DimensionId host = level) {
    if (host != level) r.step({ticket(3, {}, 1)}, host);
    return r.step({place({5, 63, 2}, blocks::stone()), PlayerPresence{owner, feet}, PlayerMode{owner, 0},
                   SetPlayerSlot{owner, 36, {items::fishing_rod, 1}},
                   SetPlayerSlot{owner, 45, {items::fishing_rod, 1}}}, host);
}

Entity& line_in(WorldDump& state, DimensionId host = level) {
    auto& bodies = state.level(host).entities;
    auto it = std::ranges::find(bodies, EntityKind::fishing_bobber, &Entity::kind);
    require(it != bodies.end(), "owner has an active line");
    return *it;
}

CIRCUIT_TEST("fishing hands share one cast per owner and respect level, ground and age") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const auto host : level_order) {
        Range r(game);
        auto ready = prepare(r, host);
        auto data = std::make_shared<GameData>();
        data->fishing.lure = 47;
        data->fishing.luck = 49;
        data->enchantments_of = [](const ComponentPatch&, bool) {
            return std::vector<std::pair<std::uint32_t, std::int32_t>>{{47, 6}, {49, 3}};
        };
        r.options.data = data;
        r.open(ready);
        auto state = r.step({PlayerFishing{owner, 37, 0, 0, 42}, cast}, host);
        const auto& body = line_in(state, host);
        require(of_kind(r.strict->events(), TraceKind::command_rejected).size() == 1 &&
                of_kind(r.strict->events(), TraceKind::fishing_cast).size() == 1 &&
                body.fishing().owner == owner && body.fishing().lure == 6 && body.fishing().luck == 3 &&
                body.tick_count == 1 && body.velocity.y == -.03 * .92 &&
                body.position.z > 3.88 && body.position.z < 3.92, "one forward flight, one disallowed slot");
        const auto start = r.strict->appearance(host, body.id);
        require(start && start->velocity.y == 0 && start->position.y == feet.y + 1.62f &&
                start->position.z == feet.z + .3 && start->velocity.z > 1.08 && start->velocity.z < 1.12,
                "standing rods launch at eye height");
        if (host != level) {
            auto wrong = r.step({offhand});
            require(!wrong.level(host).entities.empty() &&
                    of_kind(r.strict->events(), TraceKind::command_rejected).size() == 1, "wrong dimension");
        }
        r.open(state);
        auto& old = line_in(state, host);
        old.position = feet;
        old.velocity = {};
        old.on_ground = true;
        old.fishing().ground_ticks = 1199;
        r.open(state);
        auto expired = r.step();
        require(expired.level(host).entities.empty() &&
                of_kind(r.strict->events(), TraceKind::fishing_reel).empty(), "grounded lifetime ends without a pull");
        old.fishing().ground_ticks = 1;
        r.open(state);
        auto held = r.step();
        require(line_in(held, host).on_ground == (r.bundle.protocol == 769), "version-specific resting turn");
        r.open(state);
        auto done = r.step({offhand}, host);
        require(done.level(host).entities.empty() && done.players.front().slots[45].damage == 2 &&
                !done.players.front().slots[36].damage && of_kind(r.strict->events(), TraceKind::fishing_reel).size() == 1,
                "reeling hand takes both points");
    }
}

CIRCUIT_TEST("fishing trajectories keep the target player separate from moving items and fixed livestock") {
    constexpr PlayerKey second{94, 24};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range r(game);
        const auto ready = prepare(r);
        for (int trial : {0, 1, 2}) {
            r.open(ready);
            std::vector<CommandBody> commands;
            if (trial == 0) {
                commands.emplace_back(PlayerPresence{second, {5.5, 64, 6.5}});
                commands.emplace_back(PlayerMode{second, 0});
            } else if (trial == 1) {
                commands.emplace_back(SpawnItem{{5.5, 65.4, 6.5}, {}, {items::stick, 1}, 100, 0, true, true});
            } else commands.emplace_back(SpawnAnimal{AnimalSpecies::cow, {5.5, 64.25, 6.5}});
            commands.emplace_back(cast);
            auto state = r.step(std::move(commands));
            for (int i = 0; i < 5 && !line_in(state).fishing().attached(); ++i) state = r.step();
            const auto line = line_in(state).fishing();
            require(line.attached() && line.state == FishingState::flying &&
                    (trial == 0 ? line.target_player == second : line.target.value == 1), "ray stops on an eligible body");
            state = r.step();
            require(line_in(state).fishing().state == FishingState::hooked && line_in(state).velocity == Vec3{},
                    "one braking turn after contact");
            state = r.step();
            require(line_in(state).position.z == 6.5, "the tether follows the body");
            r.open(state);
            if (trial == 0) {
                auto lost = r.step({PlayerPresence{second, {}, false, false}});
                require(!line_in(lost).fishing().attached(), "disconnect unhooks the former target");
                r.open(state);
            } else {
                auto lost = state;
                std::erase_if(lost.level(level).entities, [](const auto& e) { return e.id.value == 1; });
                r.open(lost);
                auto missed = r.step({cast});
                require(missed.level(level).entities.empty() && !missed.players.front().slots[36].damage &&
                        of_kind(r.strict->events(), TraceKind::fishing_pull).empty(), "missing target costs no wear");
                r.open(state);
            }
            const auto prior = line_in(state).position;
            const auto before = state.level(level).entities.front().velocity;
            auto done = r.step({cast});
            const auto pulls = of_kind(r.strict->events(), TraceKind::fishing_pull);
            const auto pushes = of_kind(r.strict->events(), TraceKind::fishing_impulse);
            require(pulls.size() == 1 && pushes.size() == (trial == 0 ? 0 : 1) &&
                    done.players.front().slots[36].damage == (trial == 1 ? 3 : 5), "retract status and rod cost");
            if (trial) {
                require(bits_double(pushes.front().c) == before.z + .1 * (feet.z - prior.z) &&
                        of_kind(r.strict->events(), TraceKind::fishing_pull_entity).at(0).b == 1,
                        "the non-player impulse starts at the exact previous velocity");
            } else require(PlayerKey{pulls[0].b, pulls[0].c} == second, "the player handles status 31 directly");
        }
    }
}

CIRCUIT_TEST("fishing wet entry, bobbing and one bite survive reload before a catch") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range r(game);
        prepare(r);
        auto state = r.step({place({5, 63, 6}, blocks::stone()), place({5, 64, 6}, blocks::water_source()), cast});
        auto& body = line_in(state);
        constexpr Vec3 surface{5.5, 64.25, 6.5};
        body.position = surface;
        body.velocity = {0., -.2, 0.};
        r.open(state);
        auto wet = r.step();
        require(line_in(wet).fishing().submerged && line_in(wet).fishing().state == FishingState::bobbing &&
                line_in(wet).position == surface && of_kind(r.strict->events(), TraceKind::fishing_splash).size() == 1,
                "entry slows the line with one splash");
        line_in(wet).fishing().approach = 1;
        r.open(wet);
        auto biting = r.step();
        const auto line = line_in(biting).fishing();
        auto point = of_kind(r.strict->events(), TraceKind::fishing_particles);
        require(!line.open_water && line.nibble >= 20 && line.nibble <= 40 && !line.approach &&
                of_kind(r.strict->events(), TraceKind::fishing_splash).empty() &&
                of_kind(r.strict->events(), TraceKind::fishing_bite).size() == 1 && point.size() == 1 &&
                bits_double(point.front().b) == surface.y, "one bite over a shallow pool without replaying the splash");
        r.open(biting);
        auto pending = r.step({cast});
        require(line_in(pending).fishing().nibble == line.nibble - 1 && !pending.players.front().slots[36].damage &&
                of_kind(r.strict->events(), TraceKind::command_rejected).size() == 1 &&
                of_kind(r.strict->events(), TraceKind::fishing_bite).empty(), "unavailable loot data preserves the catch");
        auto data = std::make_shared<GameData>();
        auto& pool = data->fishing.pools.emplace_back();
        auto& rare = pool.items.emplace_back();
        rare.stack = {items::wheat, 1};
        rare.open_water = true;
        pool.items.emplace_back().stack = {items::stick, 1};
        r.options.data = data;
        auto full = biting;
        full.next_entity_id = UINT64_MAX - 1;
        r.open(full);
        auto refused = r.step({cast});
        require(line_in(refused).fishing().nibble && !refused.players.front().slots[36].damage &&
                refused.next_entity_id == full.next_entity_id && of_kind(r.strict->events(), TraceKind::entity_spawned).empty(),
                "reserve both identities before using either");
        r.open(biting);
        auto now = r.step({cast});
        const auto births = of_kind(r.strict->events(), TraceKind::entity_spawned);
        const auto drops = of_kind(r.strict->events(), TraceKind::entity_spawn_velocity);
        require(now.players.front().slots[36].damage == 1 && births.size() == 2 && drops.size() == 2 &&
                births.front().c == std::to_underlying(EntityKind::item) &&
                births.back().c == std::to_underlying(EntityKind::experience_orb) &&
                r.strict->appearance(level, {births.front().a})->item().stack == ItemStack{items::stick, 1} &&
                births.back().b >> 32 == 1 && static_cast<std::uint32_t>(births.back().b) >= 1 &&
                static_cast<std::uint32_t>(births.back().b) <= 6 && bits_double(drops.front().c) == -.4 &&
                of_kind(r.strict->events(), TraceKind::fishing_reel).size() == 1,
                "an eligible pool entry and one unsplit experience orb");
    }
}

CIRCUIT_TEST("fishing cleanup visits suspended lines without ticking unrelated columns") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Range r(game);
        WorldDump cold;
        cold.entity_namespace = circuit::entity::Uuid{11, 79};
        cold.time = 6;
        cold.next_entity_id = 1;
        for (auto dimension : level_order) {
            auto& world = cold.level(dimension);
            world.chunks.push_back({{}, 1, ChunkLevel::unloaded, unloaded_level, unloaded_level});
            auto& e = world.entities.emplace_back(EntityKind::fishing_bobber);
            e.assign_spawn_id({cold.next_entity_id++});
            e.uuid = {219, e.id.value};
            e.position = feet;
            e.last_tick = 5;
            e.seeded = true;
            e.own_random = 7;
            e.fishing().owner = {3, e.id.value};
        }
        r.open(cold);
        const auto after = r.step();
        const auto retired = of_kind(r.strict->events(), TraceKind::entity_removed);
        require(retired.size() == level_order.size(), "one retired line per dormant level");
        for (const auto& cut : retired)
            require(cut.key.phase == Phase::chunks && cut.key.root == 6 && after.level(cut.dimension).entities.empty() &&
                    after.level(cut.dimension).chunks == cold.level(cut.dimension).chunks,
                    "the owner index removes only the inactive attachment");
        r.open(after);
        r.step();
        require(of_kind(r.strict->events(), TraceKind::entity_removed).empty(), "retirement is not replayed on reopen");
    }
}
} // namespace angling
} // namespace

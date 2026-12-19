// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/contracts/animal_health.hpp>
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
                p.chicken_variant == variant, "the carried egg determines the chick");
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
                if (i == 2) require(shot.ender_pearl().ticket_delay == 39 && live.size() == 2,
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
} // namespace

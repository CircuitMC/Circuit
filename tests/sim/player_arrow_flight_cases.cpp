// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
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
            const bool tracked = range.bundle.protocol == 772 && present;
            const auto source = state.level(level).entities.front().animal_attacker();
            require(source.player == tracked && source.mob == tracked &&
                    source.owner == (tracked ? PlayerKey{17, 20} : PlayerKey{}), "versioned player source");
            range.open(state);
            for (int tick = 1; tick <= count + 1; ++tick) {
                state = range.step();
                require(remaining() == std::max(0, count - tick), "one countdown, no underflow after expiry");
                const auto& actor = state.level(level).entities.front();
                const auto saved = actor.animal_attacker();
                require(saved.player == (tracked && tick <= count) && saved.mob == saved.player &&
                        (!tracked || saved.remaining(actor.tick_count) == remaining()),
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

} // namespace

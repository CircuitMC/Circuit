// SPDX-License-Identifier: AGPL-3.0-only
// What farm animals do on their own as on the official servers (probes
// creatures/idlers, creatures/pasture and creatures/strolls).
#include "../support/placement_scenes.hpp"
#include "species_scene.hpp"
#include "../../src/gameplay/animal_environment.hpp"
#include "../../src/gameplay/farm_leisure.hpp"
#include <circuit/gameplay/player.hpp>
#include <map>
#include <set>

namespace circuit::test::species {
namespace {
using gameplay::animal::BreedOrigin;
constexpr double ground = 64.;

double across(Vec3 a, Vec3 b) { return std::hypot(a.x - b.x, a.z - b.z); }

struct Herd : Scene {
    explicit Herd(std::string_view game) : Scene(game, 7, [] { rt::EngineOptions o; o.overworld_floor_y = 63; return o; }()) {}
    static Entity& add(WorldDump& state, EntityKind kind, Vec3 at, std::int32_t age = 0) {
        auto& e = put(state, kind, at, 4411 + static_cast<std::int64_t>(state.next_entity_id));
        auto& a = e.animal();
        a.no_gravity = false;
        a.timers.age = age;
        a.activity.origin = age < 0 ? BreedOrigin::born : kind == EntityKind::cow ? BreedOrigin::mobile : BreedOrigin::walking_flock;
        if (kind == EntityKind::chicken) a.timers.egg_lay_time = 200000;
        e.on_ground = true;
        return e;
    }
    void watch(Vec3 at) { step({PlayerPresence{visitor, at}, PlayerMode{visitor, 1}}); }
};

struct Strolls {
    int count{}, standing{}, walking{}, later{};
    double length{}, pace{};
    double chance() const { return double(standing) / std::max(count, 1); }
};

// Twelve animals far from each other. Only the engine under test runs: the
// oracle takes the same turns in the cases below.
Strolls watch_herd(std::string_view game, EntityKind kind, int turns, std::optional<Vec3> player) {
    Herd herd(game);
    if (player) herd.watch(*player);
    auto state = herd.strict->dump();
    for (int z : {-21, -7, 7, 21}) for (int x : {40, 56, 72}) Herd::add(state, kind, {x + .5, ground, z + .5});
    herd.open(state);
    struct Body { Vec3 last; int steps{}; double way{}; bool moving{}; };
    std::map<std::uint64_t, Body> bodies;
    for (const auto& e : state.level(level).entities) bodies[e.id.value].last = e.position;
    Strolls out;
    std::vector<double> lengths, paces;
    for (int t = 1; t <= turns; ++t) {
        herd.strict->advance(herd.admit({}));
        for (auto& [id, b] : bodies) {
            const auto e = herd.strict->entity(level, {id});
            require(e.has_value(), "every animal stays");
            const auto d = across(e->position, b.last);
            b.last = e->position;
            const bool moving = d > .004;
            if (moving && !b.moving) { b.way = 0; b.steps = 0; ++out.count; if (t > 101) ++out.later; }
            if (moving) { b.way += d; ++b.steps; ++out.walking; if (b.steps > 15 && d > .05) paces.push_back(d); }
            else { if (e->animal().leisure.company) ++out.standing; if (b.moving) lengths.push_back(b.way); }
            b.moving = moving;
        }
    }
    const auto median = [](std::vector<double>& v) { if (v.empty()) return 0.; std::ranges::nth_element(v, v.begin() + v.size() / 2); return v[v.size() / 2]; };
    out.length = median(lengths);
    out.pace = median(paces);
    return out;
}

CIRCUIT_TEST("farm animals near a player stroll as often, as far and as fast as recorded") {
    // Twelve of a kind for 2400 turns: one walk in about 126 turns of standing,
    // about 7.3 blocks long. The commonest steps in creatures/strolls.
    const std::map<EntityKind, std::array<double, 2>> paces{{EntityKind::cow, {.086, .088}}, {EntityKind::sheep, {.114, .1165}},
                                                            {EntityKind::pig, {.135, .1375}}, {EntityKind::chicken, {.135, .1375}}};
    for (const auto game : games)
        for (const auto& [kind, both] : paces) {
            const double pace = both[game == std::string_view("java-1.21.8")];
            const auto seen = watch_herd(game, kind, 2400, Vec3{56.5, ground, .5});
            const auto told = std::format("{} kind {}: one walk in {:.0f} turns, {:.2f} blocks, {:.3f} a turn", game, int(kind), seen.chance(), seen.length, seen.pace);
            require(seen.chance() > 95 && seen.chance() < 165, told);
            require(seen.length > 5.5 && seen.length < 9., told);
            require(std::abs(seen.pace - pace) < .001, told);
        }
}

CIRCUIT_TEST("no farm animal takes a step in its first two turns") {
    // The first of 864 recorded ones moved in the third (creatures/strolls).
    for (const auto game : games) {
        Herd herd(game);
        auto state = herd.strict->dump();
        for (int z = -24; z <= 24; z += 2) for (int x = 36; x <= 76; x += 2) Herd::add(state, EntityKind::pig, {x + .5, ground, z + .5});
        herd.open(state);
        const auto placed = herd.strict->dump().level(level).entities;
        std::array<int, 6> moved{};
        for (auto& count : moved) {
            herd.strict->advance(herd.admit({}));
            for (const auto& e : placed) count += across(herd.strict->entity(level, e.id)->position, e.position) > .002;
        }
        require(!moved[0] && !moved[1] && moved[2] > 0 && moved[5] > 8,
                std::format("{}, {}, {} and after six turns {} of {} have moved", moved[0], moved[1], moved[2], moved[5], placed.size()));
    }
}

CIRCUIT_TEST("farm animals without a player near stand still after a hundred turns") {
    for (const auto game : games) {
        const auto seen = watch_herd(game, EntityKind::pig, 1200, {});
        require(seen.count > 2 && seen.later == 0, std::format("{} walks, {} of them later", seen.count, seen.later));
    }
}

CIRCUIT_TEST("a farm animal finishes its walk after a save in the middle of it") {
    for (const auto game : games) {
        Herd plain(game), saved(game);
        for (auto* herd : {&plain, &saved}) {
            herd->watch({56.5, ground, .5});
            auto state = herd->strict->dump();
            for (int i = 0; i < 4; ++i) Herd::add(state, i & 1 ? EntityKind::cow : EntityKind::sheep, {48.5 + 5 * i, ground, 8.5});
            Herd::add(state, EntityKind::cow, {50.5, ground, 1.5}, -2000);
            herd->open(state);
        }
        int midway{};
        for (int t = 1; t <= 400; ++t) {
            const auto a = plain.step(), b = saved.step();
            require(a == b, std::format("{} turn {}: the same with restarts", game, t));
            const auto walks = std::ranges::count_if(b.level(level).entities, [](const Entity& e) { return e.animal().leisure.way != AnimalLeisure::Way::none; });
            if (walks && t % 7 == 0) { ++midway; saved.save(b); }
        }
        require(midway > 5, "saved on the way");
    }
}

CIRCUIT_TEST("the young walk to an adult that is three blocks away, and no farther than beside it") {
    for (const auto game : games)
        for (const auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::chicken}) {
            Herd herd(game);
            auto state = herd.strict->dump();
            const auto adult = Herd::add(state, kind, {47.5, ground, 8.5}).id;
            state.level(level).entities.back().animal().activity = {};
            state.level(level).entities.back().animal().timers.no_ai = true;
            state.level(level).entities.back().animal().no_gravity = true;
            const auto young = Herd::add(state, kind, {40.5, ground, 8.5}, -24000).id;
            for (auto& e : state.level(level).entities) e.tick_count = 200;
            herd.open(state);
            std::vector<double> pace;
            Vec3 last{40.5, ground, 8.5};
            for (int t = 1; t <= 120; ++t) {
                herd.step();
                const auto now = herd.strict->entity(level, young)->position;
                if (const auto d = across(now, last); d > .05) pace.push_back(d);
                last = now;
            }
            const auto gap = across(last, herd.strict->entity(level, adult)->position);
            require(gap > .8 && gap < 1.5, std::format("{} kind {} stops {:.2f} beside it", game, int(kind), gap));
            std::ranges::sort(pace);
            const auto usual = pace.empty() ? 0. : pace[pace.size() / 2];
            // The commonest steps in creatures/alarms.
            const double recorded = game == std::string_view("java-1.21.8") ? kind == EntityKind::cow ? .137 : kind == EntityKind::sheep ? .141 : .167
                                                                             : kind == EntityKind::cow ? .134 : kind == EntityKind::sheep ? .138 : .163;
            require(std::abs(usual - recorded) < .0015, std::format("{} kind {} walks {:.4f} a turn", game, int(kind), usual));
        }
}
CIRCUIT_TEST("a blow makes a farm animal run off for two seconds at the recorded pace") {
    // creatures/flights: legs of up to five blocks follow each other, the last
    // one begins 39 turns after the blow at the latest.
    const std::map<EntityKind, double> paces{{EntityKind::cow, .346}, {EntityKind::sheep, .178}, {EntityKind::pig, .211}, {EntityKind::chicken, .264}};
    for (const auto game : games)
        for (const auto& [kind, usual] : paces) {
            const auto pace = game == std::string_view("java-1.21.8") ? usual * 1.02 : usual;
            Herd herd(game);
            auto state = herd.strict->dump();
            for (int z : {-21, -7, 7, 21}) for (int x : {40, 56, 72}) Herd::add(state, kind, {x + .5, ground, z + .5});
            for (auto& e : state.level(level).entities) {
                e.tick_count = 200; // nobody is near, so that it does not stroll
                e.animal().leisure.panic = AnimalLeisure::panic_turns;
            }
            const auto first = state.level(level).entities;
            herd.open(state);
            std::map<std::uint64_t, Vec3> last;
            for (const auto& e : first) last[e.id.value] = e.position;
            std::set<std::uint64_t> ran;
            double most{};
            int latest{};
            for (int t = 1; t <= 90; ++t) {
                const auto now = herd.step();
                for (const auto& e : now.level(level).entities) {
                    const auto d = across(e.position, last[e.id.value]);
                    if (d > .05) ran.insert(e.id.value), latest = t;
                    most = std::max(most, d);
                    last[e.id.value] = e.position;
                    if (t > 75) require(d < .01 && e.animal().leisure.way == AnimalLeisure::Way::none, "calm again");
                }
            }
            require(ran.size() == 12 && latest > 40 && latest < 75, std::format("{} of 12 ran, until turn {}", ran.size(), latest));
            require(std::abs(most - pace) < .004, std::format("{} kind {} runs {:.3f} a turn instead of {:.3f}", game, int(kind), most, pace));
        }
}

CIRCUIT_TEST("the causes that frighten farm animals are the recorded ones") {
    using namespace contracts::animal_arrow_event;
    const auto named = [](std::string_view type) {
        const auto wound = gameplay::animal::named_wound(std::string("minecraft:") + std::string(type));
        require(wound.has_value(), type);
        return gameplay::detail::leisure::frightens(wound->kind, wound->source);
    };
    for (const auto* type : {"player_attack", "mob_attack", "arrow", "in_fire", "on_fire", "lava", "hot_floor", "cactus", "lightning_bolt", "freeze",
                             "magic", "indirect_magic", "wither", "sting", "explosion", "sonic_boom", "fireworks"})
        require(named(type), std::format("{} frightens", type));
    for (const auto* type : {"generic", "fall", "campfire", "sweet_berry_bush", "drown", "in_wall", "starve", "thorns", "falling_block", "stalagmite",
                             "cramming", "dry_out"})
        require(!named(type), std::format("{} does not", type));
}

CIRCUIT_TEST("farm animals stay on the grass and out of water and deep pits") {
    // creatures/strolls: of some hundred walks beside stone none ends on it,
    // and none enters water or a pit of four blocks. Two blocks down they go.
    for (const auto game : games)
        for (const int place : {0, 1, 2, 3}) {
            Herd herd(game);
            herd.watch({56.5, ground, .5});
            std::vector<CommandBody> build;
            const auto& change = place == 0 ? blocks::stone() : place == 1 ? blocks::water_source() : blocks::air();
            const int depth = place == 0 ? 1 : place == 1 ? 1 : place == 2 ? 4 : 2;
            for (int x = 51; x <= 58; ++x) for (int z = -8; z <= 8; ++z) {
                for (int y = 64 - depth; y < 64; ++y) build.push_back(circuit::test::place({x, y, z}, change));
                if (place) build.push_back(circuit::test::place({x, 63 - depth, z}, blocks::stone()));
            }
            if (!place) {
                const auto& grass = scenes::state_of(herd.bundle.schema.content_release, "grass_block[snowy=false]");
                for (int x = 36; x <= 70; ++x) for (int z = -20; z <= 20; ++z)
                    if (x < 51 || x > 58 || z < -8 || z > 8) build.push_back(circuit::test::place({x, 63, z}, grass));
            }
            herd.step(std::move(build));
            auto state = herd.strict->dump();
            for (int i = 0; i < 12; ++i) Herd::add(state, EntityKind::cow, {40.5 + 4 * (i % 3), ground, -7.5 + 5 * (i / 3)});
            herd.open(state);
            int inside{}, walks{}, ended{};
            std::map<std::uint64_t, AnimalLeisure::Way> before;
            for (int t = 1; t <= 1500; ++t) {
                herd.strict->advance(herd.admit({}));
                for (const auto& e : state.level(level).entities) {
                    const auto now = *herd.strict->entity(level, e.id);
                    const auto& p = now.position;
                    const bool in = p.x > 51.5 && p.x < 58.5 && p.z > -7.5 && p.z < 8.5;
                    inside += in && (place == 0 || p.y < 63.9);
                    auto& way = before[e.id.value];
                    if (way != AnimalLeisure::Way::none && now.animal().leisure.way == AnimalLeisure::Way::none) ++walks, ended += in;
                    way = now.animal().leisure.way;
                }
            }
            const auto told = std::format("{} place {}: {} walks, {} ended there, {} turns inside", game, place, walks, ended, inside);
            require(walks > 60, told);
            if (place == 0) require(ended <= walks / 50, told);
            else if (place < 3) require(!inside, told);
            else require(inside > 0, told);
        }
}
} // namespace
} // namespace circuit::test::species

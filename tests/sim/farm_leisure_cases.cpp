// SPDX-License-Identifier: AGPL-3.0-only
// What farm animals do on their own as on the official servers (probes
// creatures/idlers, creatures/pasture and creatures/strolls).
#include "species_scene.hpp"
#include <map>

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
        a.activity.origin = age < 0 ? BreedOrigin::born : kind == EntityKind::cow ? BreedOrigin::wild_cow : BreedOrigin::wild_flock;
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
            else { ++out.standing; if (b.moving) lengths.push_back(b.way); }
            b.moving = moving;
        }
    }
    const auto median = [](std::vector<double>& v) { if (v.empty()) return 0.; std::ranges::nth_element(v, v.begin() + v.size() / 2); return v[v.size() / 2]; };
    out.length = median(lengths);
    out.pace = median(paces);
    return out;
}

CIRCUIT_TEST("farm animals near a player stroll as often, as far and as fast as recorded") {
    // Both releases, twelve of a kind for 2400 turns: one walk in about 126
    // turns of standing, about 7.3 blocks long.
    const std::map<EntityKind, double> paces{{EntityKind::cow, .081}, {EntityKind::sheep, .109}, {EntityKind::pig, .130}, {EntityKind::chicken, .130}};
    for (const auto game : games)
        for (const auto& [kind, pace] : paces) {
            const auto seen = watch_herd(game, kind, 2400, Vec3{56.5, ground, .5});
            const auto told = std::format("{} kind {}: one walk in {:.0f} turns, {:.2f} blocks, {:.3f} a turn", game, int(kind), seen.chance(), seen.length, seen.pace);
            require(seen.chance() > 95 && seen.chance() < 165, told);
            require(seen.length > 5.5 && seen.length < 9., told);
            require(std::abs(seen.pace - pace) < .004, told);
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
            const auto recorded = kind == EntityKind::cow ? .1335 : kind == EntityKind::sheep ? .1375 : .16;
            require(std::abs(usual - recorded) < .005, std::format("{} kind {} walks {:.3f} a turn", game, int(kind), usual));
        }
}
} // namespace
} // namespace circuit::test::species

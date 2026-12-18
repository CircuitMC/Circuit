// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto primary = DimensionId::overworld;
using animal::CowOrigin;
using animal::CowDecision;
using circuit::entity::Uuid;

struct Pasture {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Pasture(std::string_view game) : bundle(*BundleRegistry::select_for_replay(game, portal_rules).value()) {
        WorldDump seed;
        seed.entity_namespace = Uuid{11, 79};
        seed.next_entity_id = 1;
        open(seed);
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
        require(strict->dump() == oracle->dump(), "identical restored cows and tickets");
    }
    WorldDump step(std::vector<CommandBody> commands = {}) {
        const auto list = admit(std::move(commands));
        strict->advance(list);
        oracle->advance(list);
        auto now = strict->dump();
        const auto other = oracle->dump();
        require(now == other && digest(now) == digest(other), "matching turns and identities");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events(), "matching birth effects");
        require(strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "matching dirty columns and visible records");
        return now;
    }
    WorldDump ready(bool both, bool loot, bool leading = false) {
        step({ticket(2, {}, 1), SetGameRule{"doMobLoot", loot ? 1 : 0}});
        auto state = step({place({15, 63, 0}, blocks::stone()), place({16, 63, 0}, blocks::stone())});
        auto& level = state.level(primary);
        const auto add = [&](std::uint64_t id, double x, bool enabled, bool willing) {
            auto& e = level.entities.emplace_back(EntityKind::cow);
            e.assign_spawn_id({id});
            e.uuid = {7, id};
            e.position = {x, 64, 0.5};
            e.animal().no_gravity = true;
            e.animal().timers.no_ai = !enabled;
            if (willing) e.animal().timers.in_love = 600;
            if (enabled) e.animal().activity.origin = CowOrigin::controlled;
        };
        if (leading) add(2, 6.5, false, false);
        add(4, 15.5, true, true);
        add(9, 16.5, both, true);
        state.next_entity_id = 10;
        open(state);
        return state;
    }
};

CIRCUIT_TEST("cow births honor the full opening order and enroll newborns on the next turn") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool both : {false, true}) for (bool loot : {false, true}) {
        Pasture herd(game);
        auto state = herd.ready(both, loot);
        const auto before = state;
        const auto limit = both ? 58 : 59;
        for (int t = 1; t < limit; ++t) {
            state = herd.step();
            require(state.next_entity_id == 10, "no early spawn");
            if (t == 28) herd.open(state);
        }
        state = herd.step();
        const auto& now = state.level(primary).entities;
        require(now.size() == (loot ? 4U : 3U) && state.next_entity_id == (loot ? 12U : 11U),
                "one calf and an optional orb");
        for (unsigned i : {0U, 1U}) {
            require(now[i].uuid == before.level(primary).entities[i].uuid && !now[i].animal().timers.in_love &&
                    now[i].animal().timers.age == (both && i == 0 ? 6000 : 5999) &&
                    now[i].animal().activity.target == Uuid{}, "both owners updated in turn order");
        }
        const auto& newborn = now[2];
        require(newborn.uuid != Uuid{} && newborn.uuid != now[0].uuid && newborn.uuid != now[1].uuid &&
                newborn.id.value == 10 && newborn.kind == EntityKind::cow && newborn.tick_count == 0 &&
                newborn.animal().activity.origin == CowOrigin::born && !newborn.animal().timers.no_ai &&
                !newborn.animal().no_gravity && newborn.animal().timers.age == -24000 &&
                newborn.position == now[both ? 1 : 0].position, "birth in the initiating column");
        if (loot) {
            const auto& orb = now[3];
            require(orb.kind == EntityKind::experience_orb && orb.id.value == 11 && !orb.tick_count &&
                    orb.uuid != newborn.uuid && orb.orb().experience >= 1 && orb.orb().experience <= 7,
                    "an independent drop identity and value");
        }
        herd.open(state);
        const auto next = herd.step();
        const auto& calf = next.level(primary).entities[2];
        require(calf.tick_count == 1 && calf.animal().timers.age == -23999 && calf.uuid == newborn.uuid,
                "first independent turn after a checkpoint");
    }
}

CIRCUIT_TEST("logical startup resets courtship but a checkpoint preserves the decision phase") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.ready(false, false, true);
        auto state = herd.step();
        const auto mind = state.level(primary).entities[1].animal().activity;
        require(mind.next == CowDecision::evaluate && mind.target == Uuid{7, 9}, "preceding actor shifts parity");
        for (int i = 1; i < 32; ++i) state = herd.step();
        const auto saved = state;
        for (int i = 32; i < 58; ++i) state = herd.step();
        require(state.next_entity_id == 11, "the extra opening slot advances calving by one turn");
        herd.open(saved);
        for (int i = 32; i < 58; ++i) state = herd.step();
        require(state.next_entity_id == 11, "mid-courtship checkpoint retained the countdown");
        herd.open(saved);
        state = herd.step({LevelsStarted{}});
        require(state.started == saved.time && state.level(primary).entities[1].animal().activity == mind,
                "a fresh opening resets just the decision state");
        for (int i = 1; i < 57; ++i) state = herd.step();
        require(state.next_entity_id == 10 && herd.step().next_entity_id == 11, "startup begins a full interval");
    }
}

CIRCUIT_TEST("pending cow returns preserve identities and do not enter the opening order early") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.ready(true, true);
        for (int i = 0; i < 5; ++i) herd.step();
        const auto stopped = herd.step({RemoveTicket{2}});
        const auto loaded = herd.step({ticket(3, {}, 1)});
        const auto& original = stopped.level(primary).entities.front();
        const auto due = loaded.level(primary).entities.front().returns;
        require(due > loaded.time, "real return queue");
        herd.open(loaded);
        auto state = loaded;
        while (state.time + 1 < due) state = herd.step();
        require(state.level(primary).entities.front().animal() == original.animal(), "inactive brain stays byte stable");
        state = herd.step();
        const auto& active = state.level(primary).entities.front();
        require(active.uuid == original.uuid && active.id != original.id && !active.returns,
                "return allocates a new runtime id only");
        require(active.animal().activity.next != CowDecision::opening, "courtship survives a column reload");
    }
}

CIRCUIT_TEST("controlled cows reject the wrong history, corrupt state and missing owners at restore") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        const auto state = herd.ready(true, true);
        auto reject = [&](WorldDump invalid, std::string_view rules = portal_rules) {
            const auto& bundle = **BundleRegistry::select_for_replay(game, rules);
            for (auto make : {rt::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
                bool refused = false;
                try { (void)make(bundle, 41, {}, &invalid); }
                catch (const std::invalid_argument&) { refused = true; }
                require(refused, "unsupported state rejected before the first turn");
            }
        };
        reject(state, player_rules);
        auto broken = state;
        broken.started = broken.time + 1;
        reject(broken);
        broken = state;
        broken.level(primary).entities.front().animal().timers.no_ai = true;
        reject(broken);
        broken = state;
        broken.level(primary).entities.front().position.x = 5000;
        reject(broken);
        broken = state;
        broken.level(primary).entities.front().uuid = broken.level(primary).entities.back().uuid;
        reject(broken);
    }
}

CIRCUIT_TEST("animal contact follows the stored origin and rejects pending or inactive targets") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        auto state = herd.ready(false, false);
        auto& adults = state.level(primary).entities;
        require(can_contact_animal(adults[0], portal_rules, primary) &&
                !can_contact_animal(adults[0], player_rules, primary) &&
                !can_contact_animal(adults[0], portal_rules, DimensionId::the_end), "primary active profile only");
        require(can_contact_animal(adults[1], player_rules, primary) &&
                can_contact_animal(adults[1], portal_rules, primary), "stationary animals keep both histories");
        auto calf = adults[0];
        calf.animal().timers = {.age = -24000};
        calf.animal().activity.origin = CowOrigin::born;
        require(!can_contact_animal(calf, portal_rules, primary), "a calf cannot claim a gravity override");
        calf.animal().no_gravity = false;
        require(can_contact_animal(calf, portal_rules, primary), "normal gravity calf");
        calf.returns = 8;
        require(!can_contact_animal(calf, portal_rules, primary), "a retired runtime ID is never a target");
    }
}

SpawnAnimal walking_cow(double x) {
    return {.species = AnimalSpecies::cow, .position = {x, 64, 5.5}, .in_love = 600, .mobile_cow = true};
}

CIRCUIT_TEST("walking pairs use one sealed census and resume from their exact in-progress waypoints") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1), SetGameRule{"doMobLoot", 0}});
        herd.step({place({15, 63, 5}, blocks::stone()), place({16, 63, 5}, blocks::stone()),
                   place({17, 63, 5}, blocks::stone()), place({18, 63, 5}, blocks::stone())});
        auto state = herd.step({walking_cow(15.5), walking_cow(17.5)});
        const auto& first = state.level(primary).entities;
        require(first.size() == 2 && first[0].animal().activity.origin == CowOrigin::mobile &&
                !first[0].animal().no_gravity && !first[0].animal().timers.no_ai && first[0].tick_count == 1 &&
                first[1].tick_count == 1 && first[0].animal().activity.target == first[1].uuid &&
                first[1].animal().activity.target == first[0].uuid, "both command inputs in encounter order");
        require(can_contact_animal(first[1], portal_rules, primary) && !can_contact_animal(first[0], player_rules, primary),
                "only the active domain can address the walking cow");
        for (int i = 1; i < 6; ++i) state = herd.step();
        const auto legs = state;
        const auto& active = legs.level(primary).entities;
        require(active[0].animal().activity.waypoint_code && active[1].animal().activity.waypoint_code, "mid-route");
        for (int i = 6; i < 32; ++i) state = herd.step();
        const auto stopped = state;
        for (int i = 32; i < 58; ++i) state = herd.step();
        const auto& family = state.level(primary).entities;
        require(family.size() == 3 && family[2].animal().activity.origin == CowOrigin::born &&
                family[2].position == family[1].position && !family[2].tick_count &&
                family[0].tick_count == 58 && family[1].tick_count == 58 &&
                family[0].animal().timers.age == 6000 && family[1].animal().timers.age == 5999, "ordered birth");
        require(chunk_of(block_of(family[0].position)) == ChunkPos{1, 0}, "walked across the seam");
        herd.open(legs);
        auto replay = legs;
        for (int i = 6; i < 58; ++i) replay = herd.step();
        require(replay == state, "restoration without a logical start retains both legs and a single birth");
        herd.open(stopped);
        replay = herd.step({LevelsStarted{}});
        for (int i = 1; i < 57; ++i) replay = herd.step();
        require(replay.level(primary).entities.size() == 2, "new start does not complete the old interval");
        replay = herd.step();
        const auto& after = replay.level(primary).entities;
        require(after.size() == 3 && after[0].position == family[0].position && after[1].position == family[1].position &&
                after[2].position == family[2].position && !after[2].tick_count, "full interval after restart");
    }
}

CIRCUIT_TEST("a walking cow requires a complete supported body before reserving an identity") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1)});
        herd.step({place({15, 63, 5}, blocks::stone()), place({17, 63, 5}, blocks::stone()),
                   place({17, 65, 5}, blocks::glass())});
        const auto state = herd.step({walking_cow(15.9), walking_cow(17.5), walking_cow(15.5)});
        const auto& accepted = state.level(primary).entities;
        require(accepted.size() == 1 && accepted.front().position.x == 15.5 &&
                accepted.front().id.value == 1 && state.next_entity_id == 2, "unsupported and obstructed sites refused");
    }
}

CIRCUIT_TEST("a walking cow resumes the same flight and birth from a nonintegral checkpoint pose") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int delta : {1, -3}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1), SetGameRule{"doMobLoot", 0}});
        std::vector<CommandBody> floor;
        for (int x = 11; x < 23; ++x)
            for (int z = 4; z <= 6; ++z)
                for (int y = 60; y < 64 + (x < 16 ? 0 : delta); ++y)
                    floor.emplace_back(place({x, y, z}, blocks::stone()));
        herd.step(std::move(floor));
        auto mate = walking_cow(19.5);
        mate.mobile_cow = false;
        mate.position.y += delta;
        auto state = herd.step({walking_cow(13.5), mate});
        require(state.level(primary).entities.size() == 2, "pair admitted on the two levels");
        auto saved = state;
        int flight = 0;
        for (int turn = 2; turn <= 59; ++turn) {
            state = herd.step();
            const auto& body = state.level(primary).entities[0];
            if (!flight && body.position.y != std::floor(body.position.y)) {
                saved = state;
                flight = turn;
            }
        }
        require(flight && state.level(primary).entities.size() == 3 &&
                state.level(primary).entities[0].position.y == 64 + delta, "landed and bred once");
        herd.open(saved);
        auto replay = saved;
        for (int turn = flight + 1; turn <= 59; ++turn) replay = herd.step();
        require(replay == state, "the pending leg coasts through the same seam and gives birth once");
    }
}

CIRCUIT_TEST("a walking cow crosses a dirt and grass seam after reload and calves once") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1), SetGameRule{"doMobLoot", 0}, SetGameRule{"randomTickSpeed", 0}});
        const auto soil = [&](std::string_view name) {
            const auto id = registry::find_block(herd.bundle.schema.content_release, name).value();
            return BlockState::registered(registry::block(id).default_state);
        };
        const auto dirt = soil("dirt"), grass = soil("grass_block");
        std::vector<CommandBody> floor;
        for (int x = 11; x < 23; ++x)
            for (int z = 4; z <= 6; ++z)
                floor.emplace_back(place({x, 63, z}, x < 16 ? dirt : grass));
        herd.step(std::move(floor));
        auto mate = walking_cow(19.5);
        mate.mobile_cow = false;
        auto state = herd.step({walking_cow(13.5), mate});
        require(state.level(primary).entities.size() == 2, "admitted on dry soil");
        for (int turn = 2; turn <= 59; ++turn) {
            if (turn == 30) herd.open(state);
            state = herd.step();
        }
        const auto& family = state.level(primary).entities;
        require(family.size() == 3 && family[0].position.x > 16 && family[0].on_ground &&
                family[0].animal().timers.age == 5999 && family[1].animal().timers.age == 5999 &&
                family[2].animal().timers.age == -24000, "one crossing and one calf on grass");
    }
}

CIRCUIT_TEST("a born cow starts walking on adult feeding and keeps its identity across the next birth") {
    constexpr PlayerKey who{13, 22};
    constexpr PlayerUseAnimal use{who, {1}, 0, true};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1), SetGameRule{"doMobLoot", 0}});
        auto calf = herd.step({place({15, 63, 5}, blocks::stone()), place({16, 63, 5}, blocks::stone()),
                              place({17, 63, 5}, blocks::stone()), place({18, 63, 5}, blocks::stone()),
                              PlayerPresence{who, {15.5, 64, 7.5}}, PlayerMode{who, 0}});
        auto& body = calf.level(primary).entities.emplace_back(EntityKind::cow);
        body.assign_spawn_id({1});
        body.uuid = {40, 1};
        body.position = {15.5, 64, 5.5};
        body.animal().no_gravity = false;
        body.animal().timers = {.age = -1};
        body.animal().activity.origin = CowOrigin::born;
        calf.next_entity_id = 2;
        herd.open(calf);
        const auto grown = herd.step();
        const auto& adult = grown.level(primary).entities.front();
        require(!adult.animal().timers.age && adult.animal().activity.origin == CowOrigin::born &&
                adult.uuid == body.uuid, "maturity alone preserves origin");
        herd.open(grown);
        const auto idle = herd.step({use});
        require(idle.level(primary).entities.front().animal().activity.origin == CowOrigin::born &&
                !idle.level(primary).entities.front().animal().timers.in_love, "an empty hand starts no route");
        const std::vector<CommandBody> feed{SetPlayerSlot{who, 36, {items::wheat, 2}}, use, use, walking_cow(17.5)};
        auto started = herd.step(feed);
        const auto& pair = started.level(primary).entities;
        require(pair.size() == 2 && pair[0].uuid == body.uuid && pair[0].id == body.id &&
                pair[0].own_random == body.own_random && pair[0].animal().activity.origin == CowOrigin::walking_born &&
                pair[0].animal().love_cause == who && pair[0].animal().timers.in_love == 599 &&
                pair[1].animal().activity.origin == CowOrigin::mobile &&
                herd.strict->player(who)->slots[36] == ItemStack{items::wheat, 1}, "one meal and no replacement");
        herd.open(idle);
        require(herd.step(feed) == started, "the same admitted feeding recovers the same two actors");
        for (int i = 1; i < 16; ++i) started = herd.step();
        require(started.level(primary).entities.front().position.x > body.position.x, "following the other adult");
        herd.open(started);
        auto result = started;
        for (int i = 16; i < 64 && result.next_entity_id == 3; ++i) result = herd.step();
        const auto& next = result.level(primary).entities;
        require(next.size() == 3 && next[0].uuid == body.uuid &&
                next[0].animal().activity.origin == CowOrigin::walking_born &&
                next[1].animal().activity.origin == CowOrigin::mobile &&
                next[2].animal().activity.origin == CowOrigin::born && next[2].animal().timers.age == -24000 &&
                next[2].uuid != body.uuid && next[2].uuid != next[1].uuid, "one new generation without movement overrides");
    }
}

CIRCUIT_TEST("growth feeds and unsupported terrain cannot assign walking state to a born cow") {
    constexpr PlayerKey who{13, 22};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1)});
        auto saved = herd.step({place({15, 63, 5}, blocks::obsidian()), PlayerPresence{who, {15.5, 64, 7.5}},
                                PlayerMode{who, 0}, SetPlayerSlot{who, 36, {items::wheat, 2}}});
        auto& cow = saved.level(primary).entities.emplace_back(EntityKind::cow);
        cow.assign_spawn_id({1});
        cow.uuid = {23, 1};
        cow.position = {15.5, 64, 5.5};
        cow.animal().no_gravity = false;
        cow.animal().activity.origin = CowOrigin::born;
        saved.next_entity_id = 2;
        for (int age : {-400, 0}) {
            cow.animal().timers = {.age = age};
            herd.open(saved);
            const auto state = herd.step({PlayerFeedAnimal{who, {1}}});
            const auto& animal = state.level(primary).entities.front().animal();
            require(animal.activity.origin == CowOrigin::born && !animal.activity.walking() &&
                    animal.timers.age == (age ? -359 : 0) && animal.timers.in_love == (age ? 0 : 599),
                    "the ordinary timing effect is preserved without a route");
        }
    }
}


CIRCUIT_TEST("controlled flocks follow the loaded opening order across a chunk seam and resume atomically") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::sheep, EntityKind::chicken}) {
        const bool bird = kind == EntityKind::chicken;
        for (bool both : {false, true}) {
            Pasture herd(game);
            auto state = herd.ready(both, true);
            for (auto& e : state.level(primary).entities) {
                const auto prior = e.animal();
                e.set_kind(kind);
                e.animal() = prior;
                if (bird) e.animal().timers.egg_lay_time = 6800;
            }
            herd.open(state);
            const int when = both ? 58 : 59;
            for (int i = 1; i < when; ++i) {
                state = herd.step();
                require(state.next_entity_id == 10, "no premature birth");
                if (i == 30) herd.open(state);
            }
            const auto family = herd.step();
            const auto& actors = family.level(primary).entities;
            require(actors.size() == 4 && family.next_entity_id == 12 && actors[2].kind == kind &&
                    actors[3].kind == EntityKind::experience_orb, "one newborn and one orb");
            require(actors[0].animal().timers.age == (both ? 6000 : 5999) && actors[1].animal().timers.age == 5999 &&
                    actors[2].position == actors[both ? 1 : 0].position && !actors[2].tick_count &&
                    actors[2].animal().timers.age == -24000, "location and counters on birth");
            const auto initial = actors[2].animal().timers.egg_lay_time;
            require(initial.has_value() == bird, "egg timer belongs to chickens");
            if (bird) {
                require(*initial >= 6000 && *initial < 12000 && actors[0].animal().timers.egg_lay_time == 6800 - when &&
                        actors[1].animal().timers.egg_lay_time == 6800 - when, "each adult advances once");
            }
            herd.open(state);
            require(herd.step() == family, "restoring the last tick replays the same birth, random state and identities");
            herd.open(family);
            for (int n = 1; n <= 2; ++n) {
                const auto next = herd.step();
                const auto& baby = next.level(primary).entities.at(2);
                constexpr auto fall = -0.0784000015258789;
                require(baby.uuid == actors[2].uuid && baby.animal().timers.age == -24000 + n &&
                        baby.animal().timers.egg_lay_time == initial && baby.position == actors[2].position &&
                        baby.velocity.y == (bird && n == 1 ? fall * 0.6 : fall) && baby.on_ground == (n == 2),
                        "observed first turn, landing and frozen chick timer");
            }
        }
    }
}

CIRCUIT_TEST("a growing or cooling stationary animal cannot hide an eligible adult") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int age : {-6, 6}) {
        Pasture herd(game);
        auto state = herd.ready(false, false);
        auto& animals = state.level(primary).entities;
        auto closer = animals.back();
        closer.id = {6};
        closer.uuid = {7, 6};
        closer.position.x = 15.75;
        closer.animal().timers.age = age;
        animals.insert(animals.begin() + 1, closer);
        herd.open(state);
        state = herd.step();
        const auto& seen = state.level(primary).entities;
        const auto& timer = seen[1].animal().timers;
        require(seen[0].animal().activity.target == seen[2].uuid && !timer.in_love &&
                timer.age == (age < 0 ? -5 : 5), "only one mature mate and an independent stationary tick");
    }
}

CIRCUIT_TEST("a newborn crosses the lower build limit without losing its owner, clock or acceleration") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::chicken}) {
            Pasture herd(game);
            auto seed = herd.ready(false, false);
            auto& actors = seed.level(primary).entities;
            actors.resize(1);
            auto& baby = actors.front();
            baby.set_kind(kind);
            baby.animal() = {};
            baby.animal().activity.origin = CowOrigin::born;
            baby.animal().timers.age = -24000;
            if (kind == EntityKind::chicken) baby.animal().timers.egg_lay_time = 6800;
            double y = -64, vy = 0;
            baby.position.y = y;
            herd.open(seed);
            for (int n = 1; n <= 36; ++n) {
                auto state = herd.step();
                const auto& actor = state.level(primary).entities.at(0);
                y += vy;
                vy = (vy - 0.08) * 0.98F;
                if (kind == EntityKind::chicken) vy *= 0.6;
                require(actor.position.y == y && actor.velocity.y == vy && !actor.on_ground &&
                        actor.uuid == baby.uuid && actor.animal().timers.age == -24000 + n,
                        "the observed descent continues below the build limit");
                if (n == 12 || n == 35) herd.open(state);
            }
        }
    }
}
} // namespace

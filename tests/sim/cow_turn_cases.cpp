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
            for (const auto& e : herd.strict->events())
                require(e.kind != TraceKind::animal_bred, "no announcement during courtship");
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
        const auto& events = herd.strict->events();
        unsigned births = 0;
        for (std::size_t i = 0; i < events.size(); ++i) {
            const auto& e = events[i];
            if (e.kind != TraceKind::animal_bred) continue;
            ++births;
            require(e.key.phase == Phase::entities && e.key.root == e.a && e.dimension == primary &&
                        e.a == now[both ? 1 : 0].id.value && e.b == newborn.id.value && e.c == now[both ? 0 : 1].id.value &&
                        e.pos == block_of(newborn.position), "one event on the acting parent's turn");
            require(i + 1 < events.size() && events[i + 1].kind == TraceKind::entity_spawned &&
                        events[i + 1].a == e.b && events[i + 1].key.seq == e.key.seq + 1,
                    "the newborn is announced next");
        }
        require(births == 1, "one birth with or without loot");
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
        for (const auto& e : herd.strict->events())
            require(e.kind != TraceKind::animal_bred, "a restored family has no new birth");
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

WorldDump descending(Pasture& herd, EntityKind kind, double y) {
    auto state = herd.ready(false, false);
    auto& bodies = state.level(primary).entities;
    bodies.resize(1);
    auto& baby = bodies.front();
    baby.set_kind(kind);
    baby.animal() = {};
    baby.animal().activity.origin = CowOrigin::born;
    baby.animal().timers.age = -24000;
    if (kind == EntityKind::chicken) baby.animal().timers.egg_lay_time = 6800;
    baby.position.y = y;
    herd.open(state);
    return state;
}

CIRCUIT_TEST("falling young take void damage before displacement and persist for nineteen dying turns") {
    struct Trial {
        EntityKind kind;
        double start;
        int first, fatal, health;
    };
    constexpr Trial cases[]{
        {EntityKind::chicken, -128.03125, 1, 1, 4},
        {EntityKind::sheep, -128.03125, 1, 11, 8},
        {EntityKind::cow, -128.03125, 1, 21, 10},
        {EntityKind::chicken, -128, 3, 3, 4},
        {EntityKind::chicken, -127, 13, 13, 4},
        {EntityKind::sheep, -64, 48, 58, 8},
        {EntityKind::cow, -64, 48, 68, 10},
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const auto& c : cases) {
        Pasture herd(game);
        auto state = descending(herd, c.kind, c.start);
        const auto baby = state.level(primary).entities.front();
        double y = c.start, vy = 0;
        for (int n = 1; n < c.fatal + 19; ++n) {
            const auto feet = block_of(state.level(primary).entities.at(0).position);
            state = herd.step();
            const auto& actor = state.level(primary).entities.at(0);
            y += vy;
            vy = (vy - 0.08) * 0.98F;
            if (c.kind == EntityKind::chicken) vy *= 0.6;
            const auto dead = std::max(0, n - c.fatal + 1);
            const auto hits = n < c.first ? 0 : 1 + (std::min(n, c.fatal) - c.first) / 10;
            const auto remaining = hits ? std::max(0, c.first + 10 * hits - n - 1) : 0;
            const auto& injury = actor.animal().injury;
            const bool hit = n >= c.first && n <= c.fatal && (n - c.first) % 10 == 0;
            const auto events = of_kind(herd.strict->events(), TraceKind::animal_void_hurt);
            require(events.size() == static_cast<unsigned>(hit), "only the actual damage turn");
            if (hit) {
                const auto& e = events.front();
                require(e.key.phase == Phase::entities && e.key.root == actor.id.value && e.pos == feet &&
                            e.a == actor.id.value && e.b == static_cast<unsigned>(c.health - injury.damage) &&
                            e.c == static_cast<unsigned>(c.health - 4 * (hits - 1)), "identity, old feet and both health values");
            }
            require(injury.damage == std::min(c.health, 4 * hits) && injury.hurt_time == remaining &&
                    injury.death_time == dead, "exact accumulated injury and transient times");
            require(actor.position.y == y && actor.velocity.y == vy && actor.uuid == baby.uuid &&
                    actor.animal().timers.age == -24000 + n - dead &&
                    actor.animal().timers.egg_lay_time == baby.animal().timers.egg_lay_time &&
                    can_contact_animal(actor, portal_rules, primary) == !dead,
                    "only living animals grow and accept interactions while the body keeps falling");
            if (n == c.first || n == c.fatal + 4 || n == c.fatal + 18) herd.open(state);
        }
        state = herd.step();
        const auto gone = of_kind(herd.strict->trace(), TraceKind::entity_removed);
        require(state.level(primary).entities.empty() && gone.size() == 1 && gone[0].a == baby.id.value &&
                gone[0].b == static_cast<std::uint64_t>(RemovalReason::fell_out_of_world),
                "one final removal after restoring the last saved body");
        herd.open(state);
        require(herd.step().level(primary).entities.empty(), "no resurrection on the next turn");
    }
}

CIRCUIT_TEST("leaving the void preserves health loss and spends the remaining hurt delay") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int leave : {3, 12}) {
        Pasture herd(game);
        auto state = descending(herd, EntityKind::sheep, -129);
        const int lethal = leave == 3 ? 11 : 18;
        for (int n = 1; n <= lethal; ++n) {
            if (n == 6 || n == 6 + leave) {
                auto& baby = state.level(primary).entities.front();
                baby.position.y = n == 6 ? 64 : -129;
                baby.velocity = {};
                baby.on_ground = false;
                herd.open(state);
            }
            state = herd.step();
            const auto& hurt = state.level(primary).entities.at(0).animal().injury;
            require(hurt.damage == (n == lethal ? 8 : 4) && hurt.death_time == (n == lethal) &&
                    hurt.hurt_time == (n == lethal ? 9 : std::max(10 - n, 0)),
                    "interrupted exposure does not reset hit points or grant extra immunity");
        }
    }
}

WorldDump falling_group(Pasture& herd, EntityKind kind, int age, bool loot, unsigned n = 1) {
    auto seed = herd.ready(false, loot);
    auto& actors = seed.level(primary).entities;
    actors.clear();
    for (unsigned i = 0; i < n; ++i) {
        auto& animal = actors.emplace_back(kind);
        animal.assign_spawn_id({i + 1});
        animal.uuid = {7, i + 1};
        animal.position = {1.5 + 1.5 * i, -129, 0.5};
        animal.animal().activity.origin = CowOrigin::born;
        animal.animal().timers.age = age;
        if (kind == EntityKind::chicken) animal.animal().timers.egg_lay_time = 6800;
    }
    herd.open(seed);
    return seed;
}

CIRCUIT_TEST("natural adult void deaths use the observed ordered loot and independent named streams") {
    // Nine adults per species, seed 41. The observed orders are those
    // of the drops, not the order of commands across multiple columns.
    struct Death {
        EntityKind kind;
        int fatal;
        std::uint16_t first, second;
        std::uint8_t counts[9][2];
        const char* sequence;
        RandomSequence final;
    };
    constexpr Death cases[]{
        {EntityKind::chicken, 1, items::feather, items::chicken,
         {{1,1},{1,1},{2,1},{1,1},{2,1},{1,1},{1,1},{1,1},{0,1}},
         "minecraft:entities/chicken", {0x99bced10b1ac78d2ULL, 0x8597288be751f31bULL}},
        {EntityKind::sheep, 11, items::mutton, items::white_wool,
         {{2,1},{1,1},{2,1},{2,1},{1,1},{2,1},{1,1},{2,1},{1,1}},
         "minecraft:entities/sheep", {0x887ca1f164da4328ULL, 0x675160224529f2ffULL}},
        {EntityKind::cow, 21, items::leather, items::beef,
         {{1,2},{2,3},{0,3},{2,1},{1,3},{1,2},{0,3},{0,3},{1,1}},
         "minecraft:entities/cow", {0xdfe018af5e24a477ULL, 0x3b3fe60fd4a0cca1ULL}},
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const auto& c : cases) {
        Pasture herd(game);
        auto before = falling_group(herd, c.kind, 0, true, 9);
        for (int i = 1; i < c.fatal; ++i) before = herd.step();
        require(before.level(primary).sequences.empty(), "no rolls before death");
        herd.open(before);
        const auto state = herd.step();
        const auto& level = state.level(primary);
        const auto& all = level.entities;
        require(level.sequences.size() == 1 && level.sequences[0].first == c.sequence &&
                level.sequences[0].second == c.final, "observed low and high words after the entire cohort");
        std::size_t out = 9;
        for (unsigned i = 0; i < 9; ++i) {
            const auto start = before.level(primary).entities[i].position;
            for (unsigned j = 0; j < 2; ++j) {
                auto count = c.counts[i][j];
                if (!count) continue;
                const auto& e = all.at(out++);
                require(e.id.value == out && e.uuid != Uuid{} && e.position == start && !e.tick_count &&
                        e.kind == EntityKind::item && e.item().stack == ItemStack{j ? c.second : c.first, count},
                        "eligible parent and actual nonempty roll reserve a fresh body at the opening feet");
                require(e.item().pickup_delay == 10 && e.item().age == 0 && e.item().health == 5 &&
                        e.item().fire == (herd.bundle.protocol == 769 ? -1 : 0) && !e.command_summoned_item() &&
                        e.item().rotation.pitch == 0 && e.item().rotation.yaw >= 0 && e.item().rotation.yaw < 360 &&
                        e.velocity.y == 0.2 && std::abs(e.velocity.x) <= 0.1 && std::abs(e.velocity.z) <= 0.1,
                        "natural launch payload, vertical velocity and measured horizontal bounds");
            }
        }
        require(all.size() == out && state.next_entity_id == out + 1, "no bonus drops or extra reservations");
        herd.open(before);
        require(herd.step() == state, "pre-death restore reproduces timers, streams, UUIDs and launch vectors");
        herd.open(state);
        const auto after = herd.step();
        require(after.level(primary).entities.size() == 9 && after.level(primary).sequences == level.sequences &&
                after.next_entity_id == state.next_entity_id, "loaded drops below the floor expire once without rerolling");
    }
}

CIRCUIT_TEST("void loot skips young and disabled cohorts and reserves only positive rolls") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        for (int age : {0, -24000}) {
            falling_group(herd, EntityKind::chicken, age, age < 0);
            const auto result = herd.step();
            require(result.level(primary).entities.size() == 1 && result.level(primary).sequences.empty() &&
                    result.next_entity_id == 10, "no rolls for a juvenile or for a disabled loot rule");
        }
        auto state = falling_group(herd, EntityKind::chicken, 0, true);
        state.next_entity_id = UINT64_MAX - 1;
        herd.open(state);
        for (auto* engine : {herd.strict.get(), herd.oracle.get()}) {
            bool exhausted = false;
            try { engine->advance({}); } catch (const std::overflow_error&) { exhausted = true; }
            require(exhausted, "one remaining identity cannot cover the first two-stack roll");
        }
        // An existing stream whose next optional feather count is zero.
        state.level(primary).sequences.emplace_back("minecraft:entities/chicken", RandomSequence{1, 1});
        herd.open(state);
        const auto single = herd.step();
        require(single.next_entity_id == UINT64_MAX && single.level(primary).entities.size() == 2 &&
                single.level(primary).entities.back().item().stack == ItemStack{items::chicken, 1},
                "only the mandatory stack reserves the last identity");
    }
}

CIRCUIT_TEST("removing a walking adult's last support allows a complete flight, void exposure and disposal") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto origin : {CowOrigin::mobile, CowOrigin::walking_born}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1), SetGameRule{"doMobLoot", 1}});
        const BlockPos support{8, -64, 5};
        herd.step({place(support, blocks::stone())});
        auto source = walking_cow(8.5);
        source.position.y = -63;
        auto state = herd.step({source});
        auto& spawned = state.level(primary).entities.at(0);
        require(spawned.animal().activity.origin == CowOrigin::mobile, "supported admission");
        if (origin == CowOrigin::walking_born) {
            spawned.animal().activity.origin = origin;
            herd.open(state);
        }
        auto y = spawned.position.y;
        auto vy = spawned.velocity.y;
        const auto uuid = spawned.uuid;
        const auto initial = spawned.animal().timers.in_love;
        int first = 0;
        for (int n = 1; n <= 100; ++n) {
            if (!first && y < -128) first = n;
            const bool exposed = first && n >= first;
            const auto fatal = first + 20;
            const auto before = state;
            state = n == 1 ? herd.step({place(support, blocks::air())}) : herd.step();
            const auto& bodies = state.level(primary).entities;
            if (exposed && n == fatal + 19) {
                require(bodies.empty() && state.next_entity_id == 4 &&
                        of_kind(herd.strict->trace(), TraceKind::entity_removed).size() == 1,
                        "the dead cow leaves exactly once");
                break;
            }
            const auto& cow = bodies.at(0);
            const auto& life = cow.animal();
            const int damage = !exposed ? 0 : std::min(10, 4 + 4 * ((n - first) / 10));
            const int dead = exposed ? std::max(0, n - fatal + 1) : 0;
            y += vy;
            vy = (vy - 0.08) * 0.98F;
            require(cow.uuid == uuid && life.activity.origin == origin && !life.activity.waypoint_code &&
                    life.activity.target == Uuid{} && cow.position.y == y && cow.velocity.y == vy && !cow.on_ground,
                    "a lost floor cancels steering but does not stop gravity or change provenance");
            require(life.injury.damage == damage && life.injury.death_time == dead &&
                    life.timers.in_love == initial - n + dead && bodies.size() == (dead == 1 ? 3U : 1U),
                    "the opening position determines injury, biological timers and one set of drops");
            if (dead == 1) {
                require(bodies[1].position == before.level(primary).entities[0].position &&
                        bodies[1].item().stack == ItemStack{items::leather, 1} &&
                        bodies[2].item().stack == ItemStack{items::beef, 2}, "ordinary death order");
                herd.open(before);
                require(herd.step() == state, "replay across the fatal hit retains the sequence and both UUIDs");
            }
            if (n == 10 || (exposed && (n == first + 3 || dead == 1 || dead == 19))) herd.open(state);
        }
        require(first && state.level(primary).entities.empty(), "the complete descent is bounded");
    }
}
} // namespace

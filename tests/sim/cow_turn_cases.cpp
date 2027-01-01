// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/wool.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <array>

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
    void open(const WorldDump& state, std::shared_ptr<const GameData> data = {}) {
        rt::EngineOptions options;
        options.data = std::move(data);
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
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
                can_contact_animal(adults[0], portal_rules, DimensionId::the_end),
                "a command can take a controlled animal to any level, under the current rules only");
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

CIRCUIT_TEST("a summoned walking cow needs neither ground nor room") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1)});
        herd.step({place({15, 63, 5}, blocks::stone()), place({17, 63, 5}, blocks::stone()),
                   place({17, 65, 5}, blocks::glass())});
        const auto state = herd.step({walking_cow(15.9), walking_cow(17.5), walking_cow(15.5)});
        const auto& accepted = state.level(primary).entities;
        // The first one's turn pushes the third, which then has its own turn.
        const double pushed = 15.5 - accepted.at(2).position.x;
        require(accepted.size() == 3 && accepted[0].position.x == 15.9 && accepted[1].position.x == 17.5 &&
                pushed > 0 && pushed < .05 && state.next_entity_id == 4,
                "the edge of the ground and a block at the head refuse nobody");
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
SpawnAnimal walking_flock(AnimalSpecies species, double x, int love = 600) {
    SpawnAnimal request{.species = species, .position = {x, 64, 5.5}, .in_love = love, .mobile_livestock = true};
    if (species == AnimalSpecies::chicken) request.egg_lay_time = 6800;
    return request;
}

CIRCUIT_TEST("walking flocks pursue on a shared floor and resume the same ordered birth after restore") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto species : {AnimalSpecies::sheep, AnimalSpecies::chicken}) {
        const bool bird = species == AnimalSpecies::chicken;
        Pasture herd(game);
        herd.step({ticket(2, {}, 1), SetGameRule{"doMobLoot", 1}});
        std::vector<CommandBody> floor;
        for (int x = 11; x <= 21; ++x)
            for (int z = 4; z <= 6; ++z) floor.emplace_back(place({x, 63, z}, blocks::stone()));
        herd.step(std::move(floor));
        auto state = herd.step({walking_flock(species, 13.75), walking_flock(species, 19.25)});
        const auto& pair = state.level(primary).entities;
        constexpr auto fall = -0.0784000015258789;
        require(pair.size() == 2 && pair[0].animal().activity.origin == CowOrigin::walking_flock &&
                !pair[0].animal().timers.no_ai && !pair[1].animal().no_gravity &&
                pair[0].animal().activity.target == pair[1].uuid && pair[1].animal().activity.target == pair[0].uuid &&
                pair[0].velocity.y == (bird ? fall * 0.6 : fall), "admission, intent and initial gravity");
        herd.open(state);
        state = herd.step();
        require(state.level(primary).entities.at(0).velocity.y == fall, "grounded profile");
        state = herd.step();
        const bool later = herd.bundle.protocol == 772;
        const auto vx = bird ? (later ? 0.03412500396370888 : 0.0334425045353175)
                             : (later ? 0.028883404402804506 : 0.028305737774353114);
        require(state.level(primary).entities.at(0).velocity.x == vx, "species and input damping on the first stride");
        const auto leg = state;
        for (int i = 3; i < 57; ++i) state = herd.step();
        require(state.next_entity_id == 3, "no early family or experience");
        const auto birth = herd.step();
        const auto& family = birth.level(primary).entities;
        require(family.size() == 4 && family[0].animal().timers.age == 6000 && family[1].animal().timers.age == 5999 &&
                family[2].kind == *animal_kind(species) && !family[2].tick_count && family[2].animal().timers.age == -24000 &&
                family[2].animal().activity.origin == CowOrigin::born && family[3].kind == EntityKind::experience_orb,
                "one young, an orb and separate parent turns");
        if (bird) {
            const auto fresh = family[2].animal().timers.egg_lay_time;
            require(family[0].animal().timers.egg_lay_time == 6742 && family[1].animal().timers.egg_lay_time == 6742 &&
                    fresh && *fresh >= 6000 && *fresh < 12000, "independent egg clocks");
        }
        herd.open(leg);
        for (int i = 3; i < 58; ++i) state = herd.step();
        require(state == birth, "in-flight restoration replays the same movement, family, identities and random streams");
    }
}

CIRCUIT_TEST("a summoned hen lays by its own clock beside a sheep that has no room") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1), SetGameRule{"doMobLoot", 1}});
        herd.step({place({15, 63, 5}, blocks::stone())});
        auto hen = walking_flock(AnimalSpecies::chicken, 15.5, 0);
        hen.egg_lay_time = 1;
        const auto state = herd.step({place({15, 65, 5}, blocks::stone()),
                                      walking_flock(AnimalSpecies::sheep, 15.5), hen});
        const auto& actors = state.level(primary).entities;
        require(actors.size() == 3 && actors[0].kind == EntityKind::sheep && actors[0].id.value == 1 &&
                actors[1].kind == EntityKind::chicken && actors[1].id.value == 2 &&
                actors[2].kind == EntityKind::item && actors[2].item().stack.item == items::egg,
                "both are placed and the hen lays once");
        const auto delay = actors[1].animal().timers.egg_lay_time.value();
        require(delay >= 6000 && delay < 12000, "fresh egg countdown");
        herd.open(state);
        const auto next = herd.step();
        require(next.level(primary).entities.at(1).animal().timers.egg_lay_time == delay - 1, "restore advances once");
    }
}

CIRCUIT_TEST("feeding a born ewe or hen starts the first route without changing identity on maturity or load") {
    constexpr PlayerKey who{13, 22};
    constexpr PlayerUseAnimal use{who, {1}, 0, true};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto species : {AnimalSpecies::sheep, AnimalSpecies::chicken}) {
        const bool bird = species == AnimalSpecies::chicken;
        Pasture herd(game);
        herd.step({ticket(2, {}, 1), SetGameRule{"doMobLoot", 0}});
        auto state = herd.step({place({15, 63, 5}, blocks::stone()), place({16, 63, 5}, blocks::stone()),
                                place({17, 63, 5}, blocks::stone()), place({18, 63, 5}, blocks::stone()),
                                PlayerPresence{who, {15.5, 64, 7.5}}, PlayerMode{who, 0}});
        auto& body = state.level(primary).entities.emplace_back(*animal_kind(species));
        body.assign_spawn_id({1});
        body.uuid = {40, 1};
        body.position = {15.5, 64, 5.5};
        body.animal().no_gravity = false;
        body.animal().timers = {.age = -1};
        if (bird) body.animal().timers.egg_lay_time = 6800;
        body.animal().activity.origin = CowOrigin::born;
        state.next_entity_id = 2;
        herd.open(state);
        const auto grown = herd.step();
        const auto& adult = grown.level(primary).entities.front();
        require(adult.uuid == body.uuid && !adult.animal().timers.age && adult.animal().activity.origin == CowOrigin::born,
                "maturation keeps the old profile");
        herd.open(grown);
        const auto wrong = herd.step({SetPlayerSlot{who, 36, {bird ? items::wheat : items::wheat_seeds, 1}}, use});
        require(wrong.level(primary).entities.front().animal().activity.origin == CowOrigin::born, "wrong food");
        const auto fed = herd.step({SetPlayerSlot{who, 36, {bird ? items::wheat_seeds : items::wheat, 1}}, use,
                                    walking_flock(species, 17.5)});
        const auto& pair = fed.level(primary).entities;
        require(pair.size() == 2 && pair[0].animal().activity.origin == CowOrigin::flock_born &&
                pair[0].uuid == body.uuid && pair[0].animal().love_cause == who &&
                pair[0].animal().activity.target == pair[1].uuid, "only a successful adult feed enables the new profile");
        herd.open(fed);
        require(herd.step().level(primary).entities.at(0).animal().activity.origin == CowOrigin::flock_born,
                "the origin survives restoration");
    }
}


CIRCUIT_TEST("walking pigs approach in opening order and retain one piglet through a reloaded birth") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int mover : {0, 1, 2}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1), SetGameRule{"doMobLoot", 1}});
        std::vector<CommandBody> floor;
        for (int x = 10; x <= 21; ++x)
            for (int z = 4; z <= 6; ++z) floor.emplace_back(place({x, 63, z}, blocks::stone()));
        herd.step(std::move(floor));
        const auto gap = mover == 2 ? 5.5 : 3.125;
        auto left = walking_flock(AnimalSpecies::pig, 16.5 - gap / 2);
        auto right = walking_flock(AnimalSpecies::pig, 16.5 + gap / 2);
        left.mobile_livestock = mover != 1;
        right.mobile_livestock = mover != 0;
        auto state = herd.step({left, right});
        require(state.next_entity_id == 3, "two adults");
        const int opening = mover == 0 ? 59 : 58;
        for (int i = 2; i < opening; ++i) {
            state = herd.step();
            const auto& pair = state.level(primary).entities;
            require(pair.size() == 2 && state.next_entity_id == 3, "no early piglet");
            if (i <= 4)
                require((pair[0].position.x > left.position.x) == (left.mobile_livestock && i >= 3) &&
                        (pair[1].position.x < right.position.x) == (right.mobile_livestock && i >= 4),
                        "first movement depends on the opening order");
            if (i == 28) herd.open(state);
        }
        const auto birth = herd.step();
        const auto& family = birth.level(primary).entities;
        require(family.size() == 4 && family[0].animal().timers.in_love == 0 && family[1].animal().timers.in_love == 0 &&
                family[2].kind == EntityKind::pig && family[2].animal().timers.age == -24000 &&
                !family[2].animal().timers.egg_lay_time && family[2].animal().activity.origin == CowOrigin::born &&
                family[3].kind == EntityKind::experience_orb, "one newborn without an egg timer and one orb");
        herd.open(state);
        require(herd.step() == birth, "redoing a birth preserves every identity and the random stream");
        const auto first = herd.step();
        const auto& falling = first.level(primary).entities.at(2);
        require(!falling.on_ground && falling.uuid == family[2].uuid && falling.tick_count == 1 &&
                falling.position.y == family[2].position.y && falling.velocity.y == -0.08 * 0.98F,
                "newborn gravity starts on its own first turn");
        herd.open(first);
        const auto second = herd.step();
        const auto& landed = second.level(primary).entities.at(2);
        require(landed.on_ground && landed.uuid == falling.uuid && landed.tick_count == 2 &&
                landed.position.y == falling.position.y && landed.velocity.y == falling.velocity.y,
                "newborn lands even when reloaded between turns");
    }
}

CIRCUIT_TEST("nonmoving pigs cannot silently choose a walking or cross-species mate") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool zero_speed : {false, true}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1)});
        const SpawnAnimal first{.species = AnimalSpecies::pig, .position = {15.5, 64, 0.5},
                                .in_love = 600, .controlled_livestock = zero_speed};
        const SpawnAnimal other{.species = AnimalSpecies::pig, .position = {18.625, 64, 0.5}, .in_love = 600};
        const SpawnAnimal sheep{.species = AnimalSpecies::sheep, .position = {14.5, 64, 0.5}, .in_love = 600};
        auto state = herd.step({first, other, sheep});
        for (int i = 1; i < 68; ++i) state = herd.step();
        const auto& bodies = state.level(primary).entities;
        require(bodies.size() == 3 && bodies[0].position == first.position && bodies[1].position == other.position &&
                bodies[0].animal().timers.in_love == 532 && bodies[1].animal().timers.in_love == 532 &&
                bodies[2].kind == EntityKind::sheep, "no ground generated, no movement or birth");
    }
}

CIRCUIT_TEST("pig deaths roll exactly one unburned pork pool per eligible adult") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        auto prior = falling_group(herd, EntityKind::pig, 0, true, 9);
        for (int i = 1; i < 21; ++i) prior = herd.step();
        require(prior.level(primary).sequences.empty(), "no early loot");
        const auto after = herd.step();
        const auto& level = after.level(primary);
        // First nine table draws, seed 41, without fire or looting.
        constexpr std::uint8_t counts[]{3, 3, 3, 1, 1, 2, 1, 2, 1};
        require(level.entities.size() == 18 && level.sequences.size() == 1 &&
                level.sequences[0].first == "minecraft:entities/pig" &&
                level.sequences[0].second == RandomSequence{0xc7e36261c9179aaaULL, 0x84fd743e41e44438ULL},
                "nine drops and one stream");
        for (std::size_t i = 0; i < 9; ++i) {
            const auto& item = level.entities[i + 9];
            require(item.kind == EntityKind::item && item.item().stack == ItemStack{items::porkchop, counts[i]} &&
                    item.position == prior.level(primary).entities[i].position, "the pork count belongs to this parent");
        }
        herd.open(prior);
        require(herd.step() == after, "exact loot replay");
    }
}

CIRCUIT_TEST("a restored adventure player attracts livestock but a spectator holding the same food cannot") {
    constexpr PlayerKey key{48, 107};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture farm(game);
        farm.step({ticket(2, {}, 1)});
        std::vector<CommandBody> setup;
        for (int x = 10; x <= 21; ++x)
            for (int z = 4; z <= 6; ++z) setup.emplace_back(place({x, 63, z}, blocks::stone()));
        setup.emplace_back(PlayerPresence{key, {11.5, 64, 5.5}});
        setup.emplace_back(PlayerMode{key, 2, true});
        setup.emplace_back(SetPlayerSlot{key, offhand_slot, {items::carrot, 2}});
        const auto start = farm.step(std::move(setup));
        const auto pig = walking_flock(AnimalSpecies::pig, 19.5, 0);
        for (bool spectator : {false, true}) {
            farm.open(start);
            if (spectator) farm.step({PlayerMode{key, 3}});
            farm.step({pig});
            const auto prior = farm.step();
            farm.open(prior);
            const auto state = farm.step();
            const auto& actor = state.level(primary).entities.at(0);
            require(actor.animal().food_follow.active != spectator &&
                    (actor.position.x < pig.position.x) != spectator &&
                    state.players.at(0).slots[offhand_slot] == ItemStack{items::carrot, 2},
                    "only the visible player attracts the pig without spending the food");
        }
    }
}

CIRCUIT_TEST("pig attraction follows the actual held food and preserves the interruption across a cold snapshot") {
    constexpr PlayerKey who{13, 22};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1)});
        std::vector<CommandBody> setup;
        for (int x = 10; x <= 21; ++x)
            for (int z = 4; z <= 6; ++z) setup.emplace_back(place({x, 63, z}, blocks::stone()));
        setup.emplace_back(PlayerPresence{who, {11.5, 64, 5.5}});
        setup.emplace_back(PlayerMode{who, 0});
        setup.emplace_back(SetPlayerSlot{who, hotbar_first, {items::wheat, 1}});
        setup.emplace_back(SetPlayerSlot{who, offhand_slot, {items::carrot, 1}});
        herd.step(std::move(setup));
        const auto pig = walking_flock(AnimalSpecies::pig, 19.5, 0);
        auto state = herd.step({pig});
        const auto actor = state.level(primary).entities.at(0).uuid;
        for (int tick = 2; tick <= 12; ++tick) {
            const auto prior = state.level(primary).entities.at(0).position;
            if (tick == 8) herd.open(state);
            state = herd.step();
            const auto& e = state.level(primary).entities.at(0);
            const auto f = e.animal().food_follow;
            require(e.uuid == actor && f.active == (tick >= 3) && (prior.x > e.position.x) == (tick >= 3),
                    "first grounded sensor check and continuous motion");
            if (tick == 3) {
                const double first = herd.bundle.protocol == 769 ? .08820001237 : .09000000715;
                require(std::abs(prior.x - e.position.x - first) < 1e-8, "axis impulse from the two food traces");
            }
            require(!e.animal().timers.in_love && !e.animal().love_cause && e.animal().activity.target == Uuid{},
                    "looking at a held stack cannot feed or mate");
        }
        const auto before = state.level(primary).entities.at(0).position;
        state = herd.step({SetPlayerSlot{who, offhand_slot, {}}});
        const auto& stopped = state.level(primary).entities.at(0);
        require(stopped.animal().food_follow == FoodFollow{false, 99, 0} && stopped.position.x < before.x,
                "first turn of the delay still carries momentum");
        for (int tick = 14; tick <= 112; ++tick) {
            if (tick == 32) herd.open(state);
            state = tick == 21 ? herd.step({SetPlayerSlot{who, hotbar_first, {items::potato, 1}}}) : herd.step();
            const auto& e = state.level(primary).entities.at(0);
            require(!e.animal().food_follow.active && e.animal().food_follow.cooldown == 112 - tick,
                    "new food does not bypass the interruption");
        }
        herd.open(state);
        const auto resume = herd.step();
        const auto& resumed = resume.level(primary).entities.at(0);
        require(resumed.uuid == actor && resumed.animal().food_follow.active &&
                resumed.position.x < state.level(primary).entities.at(0).position.x,
                "after a hundred idle turns the player is sensed again");
        herd.open(state);
        const auto absent = herd.step({PlayerPresence{who, {}, false, false}});
        require(!absent.level(primary).entities.at(0).animal().food_follow.active, "offline inventories do not attract");
    }
}

CIRCUIT_TEST("pig attraction respects the selected hand and the animal profile, and goes up to a gap") {
    constexpr PlayerKey who{3, 5};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1)});
        std::vector<CommandBody> setup;
        for (int x = 1; x <= 10; ++x) setup.emplace_back(place({x, 63, 5}, blocks::stone()));
        setup.emplace_back(PlayerPresence{who, {9.5, 64, 5.5}});
        setup.emplace_back(PlayerMode{who, 0});
        setup.emplace_back(SetPlayerSlot{who, hotbar_first + 1, {items::beetroot, 1}});
        const auto start = herd.step(std::move(setup));
        for (int condition = 0; condition < 5; ++condition) {
            herd.open(start);
            auto pig = walking_flock(AnimalSpecies::pig, 1.5, 0);
            if (condition == 1) pig.mobile_livestock = false;
            if (condition == 2) {
                pig.mobile_livestock = false;
                pig.controlled_livestock = true;
            }
            if (condition == 3) herd.step({place({7, 63, 5}, blocks::air())});
            if (condition != 4) herd.step({SetPlayerSlot{who, hotbar_first, {items::beetroot, 1}}});
            herd.step({pig});
            herd.step();
            const auto observed = herd.step();
            const auto& body = observed.level(primary).entities.at(0);
            // Beyond a gap it goes as near as it can, as recorded walkers do.
            const bool walks = condition == 0 || condition == 3;
            require(body.animal().food_follow.active == walks &&
                    (body.position.x > pig.position.x) == walks, "only the walker sees the beetroot");
        }
    }
}

CIRCUIT_TEST("a pig crossing the braking radius finishes only its current leg between sensor turns") {
    constexpr PlayerKey who{3, 5};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1)});
        std::vector<CommandBody> setup;
        for (int x = 10; x <= 15; ++x)
            for (int z = 4; z <= 6; ++z) setup.emplace_back(place({x, 63, z}, blocks::stone()));
        setup.emplace_back(PlayerPresence{who, {11.5, 64, 5.5}});
        setup.emplace_back(PlayerMode{who, 0});
        setup.emplace_back(SetPlayerSlot{who, hotbar_first, {items::carrot, 1}});
        herd.step(std::move(setup));
        auto crossing = herd.step({walking_flock(AnimalSpecies::pig, 13.91, 0)});
        auto& e = crossing.level(primary).entities.at(0);
        e.on_ground = true;
        e.velocity = {0, -0.08 * 0.98F, 0};
        e.animal().food_follow = {true, 0, 4};
        e.animal().activity.yaw = 90;
        for (auto next : {CowDecision::evaluate, CowDecision::skip}) {
            e.animal().activity.next = next;
            herd.open(crossing);
            const auto first = herd.step();
            const auto& a = first.level(primary).entities.at(0);
            const bool advance = next == CowDecision::skip;
            require((a.position.x < e.position.x) == advance &&
                    (a.animal().food_follow.waypoint != 0) == advance, "the sampling turn controls braking");
            const auto second = herd.step();
            const auto& b = second.level(primary).entities.at(0);
            require(!b.animal().food_follow.waypoint && b.position.x == a.position.x + a.velocity.x,
                    "a stopped route only coasts");
        }
    }
}

CIRCUIT_TEST("cattle sheep and chickens distinguish held ingredients without consuming food or skipping timers") {
    constexpr PlayerKey who{48, 31};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto species : {AnimalSpecies::cow, AnimalSpecies::sheep, AnimalSpecies::chicken}) {
            Pasture farm(game);
            farm.step({ticket(2, {}, 1)});
            std::vector<CommandBody> setup;
            for (int x = 10; x <= 21; ++x)
                for (int z = 4; z <= 6; ++z) setup.emplace_back(place({x, 63, z}, blocks::stone()));
            setup.emplace_back(PlayerPresence{who, {11.5, 64, 5.5}});
            setup.emplace_back(PlayerMode{who, 0});
            const auto empty = farm.step(std::move(setup));
            const bool bird = species == AnimalSpecies::chicken;
            auto actor = species == AnimalSpecies::cow ? walking_cow(19.5) : walking_flock(species, 19.5);
            actor.in_love = 0;
            const auto held = bird ? offhand_slot : hotbar_first;
            const auto wrong = bird ? items::wheat : items::wheat_seeds;
            const auto right = bird ? items::wheat_seeds : items::wheat;
            auto waiting = farm.step({SetPlayerSlot{who, held, {wrong, 3}}, actor});
            for (int n = 0; n < 5; ++n) waiting = farm.step();
            require(waiting.level(primary).entities.at(0).position == actor.position, "irrelevant food ignored");
            farm.open(empty);
            auto current = farm.step({SetPlayerSlot{who, held, {right, 3}}, actor});
            const bool damped = farm.bundle.protocol == 769;
            const auto first = species == AnimalSpecies::sheep ? (damped ? .062728815 : .064008996) :
                                                                  (damped ? .061250001 : .0625);
            for (int tick = 2; tick <= 113; ++tick) {
                const auto prior = current.level(primary).entities.at(0).position;
                if (tick == 7 || tick == 39 || tick == 113) farm.open(current);
                if (tick == 13) current = farm.step({SetPlayerSlot{who, held, {}}});
                else if (tick == 21) current = farm.step({SetPlayerSlot{who, held, {right, 3}}});
                else current = farm.step();
                const auto& e = current.level(primary).entities.at(0);
                const auto& a = e.animal();
                require(!a.timers.in_love && !a.love_cause && a.activity.target == Uuid{}, "independent food route");
                if (bird) require(a.timers.egg_lay_time == 6800 - tick, "one countdown per turn");
                if (tick == 3) require(std::abs(prior.x - e.position.x - first) < 5e-9, "measured acceleration");
                if (tick >= 13 && tick < 113)
                    require(!a.food_follow.active && a.food_follow.cooldown == 112 - tick, "no premature reacquisition");
                if (tick == 113)
                    require(a.food_follow.active && e.position.x < prior.x, "the interruption ends at a sensor turn");
            }
            require(current.players.at(0).slots[held] == ItemStack{right, 3}, "no use action or item cost");
        }
    }
}

CIRCUIT_TEST("the shared shearing sequence matches the twelve successful hand and dispenser rolls") {
    constexpr PlayerKey who{3, 8};
    constexpr unsigned expected[]{2, 1, 3, 2, 2, 2, 1, 1, 1, 3, 2, 3};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture farm(game);
        auto seed = farm.step({ticket(1, {}, 1)});
        seed.level(primary).sequences.emplace_back("minecraft:shearing/sheep",
            RandomSequence::create(0, {0x3f8780693c33d3ecULL, 0x51afb3b735791d35ULL}, {}));
        farm.open(seed);
        std::vector<CommandBody> inputs{PlayerPresence{who, {8.5, 64, 6.5}},
                                       PlayerMode{who, 0}, SetPlayerSlot{who, 36, {items::shears, 1}}};
        for (int i = 0; i < 12; ++i) inputs.emplace_back(SpawnAnimal{AnimalSpecies::sheep, {8.5, 64, 4.5}});
        auto state = farm.step(std::move(inputs));
        for (unsigned i = 0; i < 12; ++i) {
            if (i == 7) farm.open(state);
            state = farm.step({PlayerUseAnimal{who, {i + 1}, 0, true}});
            const auto wool = of_kind(farm.strict->trace(), TraceKind::entity_spawned);
            require(wool.size() == expected[i], "one entity per unit, in the observed order");
            for (const auto& item : wool)
                require(item.pos == BlockPos{8, 65, 4} && item.b == pack_stack({items::white_wool, 1}),
                        "the initial drop is one block above the feet");
        }
        const auto& rolls = state.level(primary).sequences;
        require(rolls.size() == 1 && rolls.front().second ==
                RandomSequence{0xf2b07e37190ee10aULL, 0x84d50b30746b8063ULL}, "observed sequence after twelve cuts");
    }
}

CIRCUIT_TEST("a cut adult retains the mutton draw but cannot drop a second fleece") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture farm(game);
        auto input = falling_group(farm, EntityKind::sheep, 0, true);
        input.level(primary).entities.front().animal().sheared = true;
        farm.open(input);
        for (int n = 0; n < 11; ++n) input = farm.step();
        const auto& level = input.level(primary);
        require(level.entities.size() == 2 && level.entities[1].item().stack == ItemStack{items::mutton, 2},
                "meat only on the first death turn");
    }
}

struct Meadow : Pasture {
    static constexpr BlockPos feet{8, 64, 5}, below{8, 63, 5};

    explicit Meadow(const char* id) : Pasture(id) {}
    BlockState block(std::string_view name) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(registry::block(id).default_state);
    }
    WorldDump prepare(bool grief, bool tuft, bool juvenile = false) {
        step({ticket(2, {}, 0), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"mobGriefing", grief ? 1 : 0}});
        auto state = step({place(below, block("grass_block")), place(feet, tuft ? block("short_grass") : blocks::air())});
        auto& e = state.level(primary).entities.emplace_back(EntityKind::sheep);
        e.assign_spawn_id({1});
        e.uuid = {7, 1};
        e.own_random = 0; // first eligible draw is zero for either age
        e.position = {8.5, 64, 5.5};
        auto& p = e.animal();
        p.no_gravity = !juvenile;
        p.sheared = !juvenile;
        p.activity.origin = juvenile ? CowOrigin::born : CowOrigin::controlled;
        if (juvenile) {
            p.timers.age = -24000;
            e.on_ground = true;
        }
        state.next_entity_id = 2;
        open(state);
        return state;
    }
    bool began() const {
        for (const auto& entry : strict->events())
            if (entry.kind == TraceKind::sheep_grazing)
                return entry.a == 1 && !entry.b && !entry.c && entry.pos == feet;
        return false;
    }
};

CIRCUIT_TEST("lamb coats follow both parent orders across a cold seam without inheriting a sheared flag") {
    struct Cross { std::uint8_t a, b, result; };
    constexpr Cross recipes[]{{14, 4, 1}, {14, 11, 10}, {11, 13, 9}, {15, 0, 7}, {7, 0, 8},
                              {14, 0, 6}, {6, 10, 2}, {11, 0, 3}, {13, 0, 5}};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture farm(game);
        auto state = farm.ready(true, false);
        for (auto& e : state.level(primary).entities) {
            const auto p = e.animal();
            e.set_kind(EntityKind::sheep);
            e.animal() = p;
        }
        farm.open(state);
        for (int i = 0; i < 57; ++i) state = farm.step();
        const auto cross = [&](std::uint8_t a, std::uint8_t b, int expected) {
            auto input = state;
            auto& pair = input.level(primary).entities;
            pair[0].animal().wool_color = a;
            pair[0].animal().sheared = true;
            pair[1].animal().wool_color = b;
            farm.open(input);
            const auto family = farm.step();
            const auto& actors = family.level(primary).entities;
            require(actors.size() == 3 && actors[0].animal().wool_color == a && actors[0].animal().sheared &&
                    actors[1].animal().wool_color == b, "unchanged parents");
            const auto& child = actors[2].animal();
            require(child.timers.age == -24000 && !child.sheared &&
                    (expected >= 0 ? child.wool_color == expected : child.wool_color == a || child.wool_color == b),
                    "an intact lamb with the mixed color or either unmatched parent");
            farm.open(input);
            require(farm.step() == family, "deterministic inheritance and random state on restart");
        };
        for (std::uint8_t i = 0; i < 16; ++i) cross(i, i, i);
        for (const auto [a, b, color] : recipes) {
            cross(a, b, color);
            cross(b, a, color);
        }
        for (const auto& [a, b] : {std::pair{1, 15}, std::pair{2, 13}, std::pair{4, 11}}) {
            cross(a, b, -1);
            cross(b, a, -1);
        }
    }
}

CIRCUIT_TEST("lamb coats use the active crafting recipes including replacements for identical parents") {
    const auto mix = [](const char* id, std::uint16_t a, std::uint16_t b, std::uint16_t output) {
        return recipes::Recipe{recipes::Recipe::Kind::shapeless, id, 0, 0,
                               {recipes::Ingredient{{a}}, recipes::Ingredient{{b}}}, {output, 1}};
    };
    auto data = std::make_shared<GameData>();
    data->crafting = {
        mix("test:instead", items::red_dye, items::blue_dye, items::yellow_dye),
        mix("test:new", items::orange_dye, items::black_dye, items::purple_dye),
        mix("test:nondye", items::yellow_dye, items::blue_dye, items::stick),
        mix("test:retained", items::blue_dye, items::green_dye, items::cyan_dye),
        mix("test:same", items::red_dye, items::red_dye, items::blue_dye),
        mix("test:white", items::white_dye, items::white_dye, items::light_gray_dye)};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture farm(game);
        auto state = farm.ready(true, false);
        for (auto& e : state.level(primary).entities) {
            const auto before = e.animal();
            e.set_kind(EntityKind::sheep);
            e.animal() = before;
        }
        farm.open(state, data);
        for (int i = 0; i < 57; ++i) state = farm.step();
        auto child = [&](std::uint8_t a, std::uint8_t b, std::shared_ptr<const GameData> pack) {
            auto snapshot = state;
            auto& pair = snapshot.level(primary).entities;
            pair[0].animal().wool_color = a;
            pair[1].animal().wool_color = b;
            farm.open(snapshot, pack);
            const auto born = farm.step();
            farm.open(snapshot, pack);
            require(farm.step() == born, "same pack and restored parents repeat the birth");
            const auto& herd = born.level(primary).entities;
            require(herd.size() == 3 && herd.back().animal().timers.age == -24000 &&
                    herd.front().animal().wool_color == a && herd[1].animal().wool_color == b, "intact parents");
            return born;
        };
        struct Cross { std::uint8_t a, b; int color; };
        for (auto cross : {Cross{14, 11, 4}, Cross{1, 15, 10}, Cross{14, 14, 11}, Cross{0, 0, 8},
                           Cross{4, 11, -1}, Cross{14, 4, -1}, Cross{11, 13, 9}}) {
            for (int order = 0; order < 2; ++order) {
                const auto born = child(cross.a, cross.b, data);
                const auto color = born.level(primary).entities.back().animal().wool_color;
                require(cross.color >= 0 ? color == cross.color : color == cross.a || color == cross.b,
                        "both parent orders, absent recipes and non-dye outputs");
                std::swap(cross.a, cross.b);
            }
        }
        const auto empty = std::make_shared<GameData>();
        const auto disabled = child(14, 11, empty);
        const auto color = disabled.level(primary).entities.back().animal().wool_color;
        require(color == 14 || color == 11, "an empty recipe list disables the usual purple result");
        require(child(0, 0, empty) == child(0, 0, {}), "ordinary white births preserve the random state");
    }
}

CIRCUIT_TEST("a cut sheep regrows the original color with or without terrain changes") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool grief : {false, true}) {
        Meadow farm(game);
        auto state = farm.prepare(grief, false);
        state.level(primary).entities.front().animal().wool_color = 13;
        farm.open(state);
        for (int i = 0; i < 34; ++i) state = farm.step();
        require(state.level(primary).entities.front().animal().sheared, "no early wool");
        farm.open(state);
        const auto restored = farm.step();
        const auto& p = restored.level(primary).entities.front().animal();
        require(!p.sheared && p.wool_color == 13 &&
                state_at(restored, farm.below) == farm.block(grief ? "dirt" : "grass_block"),
                "the bite restores a green fleece");
    }
}

CIRCUIT_TEST("an uncut adult drops the matching wool while a shorn adult drops only meat") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool cut : {false, true}) {
        Pasture farm(game);
        auto state = falling_group(farm, EntityKind::sheep, 0, true);
        auto& sheep = state.level(primary).entities.front().animal();
        sheep.wool_color = 6;
        sheep.sheared = cut;
        farm.open(state);
        for (int n = 0; n < 11; ++n) state = farm.step();
        const auto& dead = state.level(primary).entities;
        require(dead.size() == (cut ? 2U : 3U) && dead[1].item().stack == ItemStack{items::mutton, 2} &&
                (cut || dead[2].item().stack == ItemStack{items::pink_wool, 1}), "one possible pink fleece");
    }
}

CIRCUIT_TEST("grazing starts once and restores wool on the 35th turn across a checkpoint") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool grief : {true, false}) for (bool tuft : {true, false}) {
        Meadow farm(id);
        auto state = farm.prepare(grief, tuft);
        const auto initial = state_at(state, farm.feet);
        for (int delta = 0; delta <= 39; ++delta) {
            state = farm.step();
            const auto& p = state.level(primary).entities.front().animal();
            require(p.timers.grazing == 39 - delta && farm.began() == (delta == 0), "one complete action");
            require(p.sheared == (delta < 34), "coats recover on the bite even with griefing disabled");
            const bool consumed = delta >= 34 && grief;
            require(state_at(state, farm.feet) == (consumed ? blocks::air() : initial), "plant first");
            require(state_at(state, farm.below) == farm.block(consumed && !tuft ? "dirt" : "grass_block"),
                    "consume exactly one cell");
            if (delta == 33) farm.open(state);
        }
    }
}

CIRCUIT_TEST("grazing a lamb advances its age and ignores the terrain change rule for growth") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool grief : {true, false}) {
        Meadow farm(id);
        farm.prepare(grief, false, true);
        for (int tick = 1; tick <= 40; ++tick) {
            const auto state = farm.step();
            const auto& p = state.level(primary).entities.front().animal();
            require(p.timers.age == -24000 + tick + (tick < 35 ? 0 : 1200), "extra minute only on a complete bite");
            require(p.forced_age == 0 && !p.sheared, "no forced growth or coat removal");
            if (tick == 1) require(farm.began(), "eligible before the first downward collision");
        }
    }
}

CIRCUIT_TEST("grazing rechecks the plant and respects the actor decision and restart boundaries") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Meadow farm(id);
        const auto base = farm.prepare(true, false);
        auto state = farm.step();
        for (int i = 1; i < 34; ++i) state = farm.step();
        farm.open(state);
        const auto missed = farm.step({place(farm.below, blocks::stone())});
        require(missed.level(primary).entities.front().animal().sheared && state_at(missed, farm.below) == blocks::stone(),
                "the missing grass cannot restore wool");
        farm.open(state);
        const auto restarted = farm.step({LevelsStarted{}});
        require(restarted.level(primary).entities.front().animal().sheared &&
                state_at(restarted, farm.below) == farm.block("grass_block"), "a startup has no old pending bite");
        for (bool enabled : {true, false}) {
            state = base;
            auto& sheep = state.level(primary).entities.front();
            sheep.last_tick = state.time;
            sheep.animal().timers.no_ai = !enabled;
            if (enabled) sheep.animal().activity.next = CowDecision::skip;
            else sheep.animal().activity = {};
            farm.open(state);
            const auto idle = farm.step();
            const auto& e = idle.level(primary).entities.front();
            require(!farm.began() && !e.animal().timers.grazing && e.own_random == 0, "no speculative roll");
        }
    }
}

CIRCUIT_TEST("grazing requires a supported meal even at rest and before the first collision") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Meadow farm(id);
        const auto initial = farm.prepare(true, false);
        for (bool tuft : {false, true}) {
            farm.open(initial);
            const auto state = farm.step({place(farm.below, tuft ? blocks::air() : farm.block("dirt")),
                                          place(farm.feet, tuft ? farm.block("short_grass") : blocks::air())});
            const auto& e = state.level(primary).entities.front();
            require(!farm.began() && !e.animal().timers.grazing && e.own_random == 0 &&
                    e.position == Vec3{8.5, 64, 5.5} && e.animal().sheared, "no roll or movement without pasture");
        }
        farm.open(initial);
        farm.step({place(farm.below, farm.block("dirt")), place(farm.feet, farm.block("short_grass"))});
        require(farm.began(), "short grass can be rooted on dirt");
    }
}

CIRCUIT_TEST("a first grazing decision followed by an immediate second evaluation bites one turn earlier") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Meadow farm(id);
        auto state = farm.prepare(true, false, true);
        auto& group = state.level(primary).entities;
        auto lamb = group.front();
        lamb.assign_spawn_id({2});
        lamb.uuid = {7, 2};
        lamb.on_ground = false;
        group.front().position.x = 3.5;
        group.front().animal().activity = {};
        group.front().animal().timers.no_ai = true;
        group.front().animal().no_gravity = true;
        group.push_back(lamb);
        state.next_entity_id = 3;
        farm.open(state);
        for (int tick = 1; tick <= 35; ++tick) {
            state = farm.step();
            const auto& p = state.level(primary).entities.back().animal();
            require(p.timers.grazing == 39 - tick && p.timers.age == -24000 + tick + (tick < 34 ? 0 : 1200),
                    "the first pair of consecutive evaluations shortens the delay");
            if (tick == 33) farm.open(state);
        }
    }
}

WorldDump ledge(Pasture& herd, EntityKind kind, double height, bool walking, bool loot, int age = 0) {
    auto state = herd.ready(false, loot);
    auto& actors = state.level(primary).entities;
    actors.resize(1);
    auto& e = actors.front();
    e.set_kind(kind);
    e.animal() = {};
    e.position.y = 64 + height;
    auto& p = e.animal();
    p.activity.origin = !walking ? CowOrigin::born : kind == EntityKind::cow ? CowOrigin::mobile :
                        CowOrigin::walking_flock;
    p.timers.age = age;
    if (kind == EntityKind::chicken) p.timers.egg_lay_time = 6800;
    herd.open(state);
    return state;
}

CIRCUIT_TEST("impact damage counts the observed descent and the version-specific last step") {
    struct Trial { double height; int tick, older, newer; };
    constexpr Trial cases[]{
        {2.25, 9, 0, 0}, {3.125, 10, 0, 0}, {3.5, 11, 1, 0}, {3.9375, 11, 1, 0},
        {4, 11, 1, 1}, {4.125, 12, 2, 1}, {4.5, 12, 2, 1}, {5, 13, 2, 2},
        {7, 15, 4, 4}, {9, 17, 6, 6}, {11, 19, 8, 8}, {12, 19, 8, 9},
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool walking : {false, true}) {
        for (auto c : cases) {
            Pasture herd(game);
            auto state = ledge(herd, EntityKind::cow, c.height, walking, false);
            const int loss = herd.bundle.protocol == 769 ? c.older : c.newer;
            for (int t = 1; t <= c.tick; ++t) {
                if (t == c.tick) herd.open(state);
                state = herd.step();
                const auto& cow = state.level(primary).entities.at(0);
                const auto& wound = cow.animal().injury;
                require(cow.on_ground == (t == c.tick) && (t != c.tick || cow.position.y == 64),
                        "exact collision turn");
                const bool impact = t == c.tick && loss;
                require(wound.damage == (impact ? loss : 0) && wound.hurt_time == (impact ? 10 : 0) &&
                        wound.landed == impact && !wound.death_time, "the safe threshold and impact countdown");
                const auto hits = of_kind(herd.strict->trace(), TraceKind::animal_fall_hurt);
                require(hits.size() == (impact ? 1U : 0U) &&
                        of_kind(herd.strict->trace(), TraceKind::animal_void_hurt).empty(), "announce only a loss");
            }
            herd.open(state);
            for (int i = 1; i <= 10; ++i) {
                state = herd.step();
                const auto& wound = state.level(primary).entities.at(0).animal().injury;
                require(wound.damage == loss && wound.hurt_time == (loss ? 10 - i : 0) &&
                        wound.landed == (loss != 0), "keep health after the transient clock expires");
            }
        }
    }
}

CIRCUIT_TEST("fractional wounds retain the exact remainder through a landing and lethal void exposure") {
    using circuit::contracts::read_animal_health;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool walking : {false, true}) {
        Pasture herd(game);
        auto state = ledge(herd, EntityKind::cow, 4, walking, false);
        auto& cow = state.level(primary).entities.front();
        cow.animal().injury.hurt_time = 10;
        require(cow.set_animal_health(9.75f, .25f), "earlier melee strike");
        herd.open(state);
        for (int i = 1; i <= 11; ++i) state = herd.step();
        auto& survivor = state.level(primary).entities.front();
        const auto impact = of_kind(herd.strict->events(), TraceKind::animal_fall_hurt);
        require(impact.size() == 1 && read_animal_health(impact.front().b) == 8.75f &&
                read_animal_health(impact.front().c) == 9.75f && survivor.animal_health() == 8.75f &&
                survivor.animal().injury.landed && survivor.animal_last_hit() == 0,
                "landing keeps health, replaces direct-hit source and resets immunity");
        survivor.position.y = -129;
        survivor.velocity = {};
        survivor.on_ground = false;
        herd.open(state);
        for (int i = 1; i <= 31; ++i) {
            if (i == 11 || i == 21 || i == 31) herd.open(state);
            state = herd.step();
            const auto& body = state.level(primary).entities.front();
            const auto hits = of_kind(herd.strict->events(), TraceKind::animal_void_hurt);
            const float hp = i <= 10 ? 8.75f : i <= 20 ? 4.75f : i <= 30 ? .75f : 0.f;
            require(body.animal_health() == hp && body.animal_fractions().present() == (hp > 0) &&
                    body.animal().injury.death_time == (hp == 0), "death consumes the final fractional remainder");
            if (i % 10 == 1 && i != 1) {
                require(hits.size() == 1 && read_animal_health(hits.front().b) == hp &&
                        read_animal_health(hits.front().c) == (hp ? hp + 4 : .75f), "void health before and after");
            } else require(hits.empty(), "protected turn");
        }
    }
}

CIRCUIT_TEST("a fatal landing has one reward group and death time zero even across a restart") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig}) {
        for (int age : {-24000, 0}) for (bool loot : {false, true}) {
            Pasture herd(game);
            auto state = ledge(herd, kind, 13.5, age == 0, loot, age);
            for (int t = 1; t <= 21; ++t) state = herd.step();
            const auto& actors = state.level(primary).entities;
            const auto& body = actors.at(0);
            const auto& wound = body.animal().injury;
            require(wound.dead(kind) && wound.landed && wound.hurt_time == 10 && !wound.death_time &&
                    !can_contact_animal(body, portal_rules, primary), "already dead before death time starts");
            const auto hp = AnimalInjury::maximum(kind);
            const auto events = herd.strict->events();
            const auto hit = std::ranges::find(events, TraceKind::animal_fall_hurt, &TraceRecord::kind);
            require(hit != events.end() && hit->a == body.id.value && !hit->b && hit->c == hp &&
                    hit->pos == block_of(body.position), "impact at the feet");
            const auto expected = age == 0 && loot;
            require((actors.size() > 1) == expected, "no young drops or extras when disabled");
            for (std::size_t i = 1; i < actors.size(); ++i) {
                const auto& item = actors[i];
                require(item.kind == EntityKind::item && item.position == body.position &&
                        item.item().pickup_delay == 10 && item.item().age == 0, "fresh drop at the landing point");
                const auto spawn = std::ranges::find(events, TraceKind::entity_spawned, &TraceRecord::kind);
                require(spawn != events.end() && hit < spawn, "impact before drops");
            }
            const auto reserved = state.next_entity_id;
            const auto rolls = state.level(primary).sequences;
            const auto actor_id = body.id;
            herd.open(state);
            for (int t = 1; t <= 20; ++t) {
                state = herd.step();
                const auto& level = state.level(primary);
                require(state.next_entity_id == reserved && rolls == level.sequences, "no double roll or reservation");
                const auto found = std::ranges::find(level.entities, actor_id, &Entity::id);
                if (t == 20) {
                    require(found == level.entities.end(), "retire only at the twentieth update");
                    const auto gone = of_kind(herd.strict->trace(), TraceKind::entity_removed);
                    require(!gone.empty() && gone.front().a == actor_id.value &&
                            gone.front().b == static_cast<std::uint64_t>(RemovalReason::hurt) &&
                            gone.front().c == static_cast<std::uint64_t>(kind), "distinguish species from legacy hurt");
                } else {
                    require(found != level.entities.end() && found->animal().injury.death_time == t &&
                            found->animal().injury.hurt_time == std::max(10 - t, 0), "one post-impact countdown");
                }
            }
        }
    }
}

CIRCUIT_TEST("a second landing uses a fresh distance and descending chickens are unharmed") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool walking : {false, true}) {
        // The frozen reference clears the shelf after stepping through
        // tick 19. Inputs run before movement, so it takes effect on 20.
        for (int release : {19, 20}) {
            Pasture herd(game);
            ledge(herd, EntityKind::sheep, 15, walking, false);
            const BlockPos shelf{15, 71, 0};
            auto state = herd.step({place(shelf, blocks::stone())});
            const auto second = release == 20 ? 34 : 33;
            for (int t = 2; t <= second; ++t) {
                state = t == release ? herd.step({place(shelf, blocks::air())}) : herd.step();
                const auto& body = state.level(primary).entities.front();
                const auto& wound = body.animal().injury;
                if (t >= 15 && t < release)
                    require(body.position.y == 72 && body.on_ground && body.fall_distance == 0,
                            "the shelf resets the distance until release");
                if (t == release)
                    require(body.position.y < 72 && !body.on_ground && body.fall_distance > 0,
                            "the first unblocked turn starts the second fall");
                require(wound.damage == (t < 15 ? 0 : t < second ? 4 : 8) &&
                        wound.dead(EntityKind::sheep) == (t == second), "two separate losses");
                if (t == release - 1 || t == second - 1) herd.open(state);
            }
        }
        Pasture birds(game);
        ledge(birds, EntityKind::chicken, 4.5, walking, true);
        for (int t = 1; t <= 42; ++t) {
            const auto now = birds.step();
            const auto& chicken = now.level(primary).entities.at(0);
            require(chicken.on_ground == (t == 42) && !chicken.animal().injury.active(),
                    "flight has its own landing turn and no damage");
        }
    }
}

SpawnAnimal farm_adult(AnimalSpecies kind, AnimalVariant variant, int mode, double x) {
    const bool cow = kind == AnimalSpecies::cow;
    SpawnAnimal body{.species = kind, .position = {x, 64, 5.5}, .controlled_cow = cow && mode == 1,
                     .mobile_cow = cow && mode == 2, .controlled_livestock = !cow && mode == 1,
                     .mobile_livestock = !cow && mode == 2, .variant = variant};
    if (kind == AnimalSpecies::chicken) body.egg_lay_time = 6677;
    return body;
}

CIRCUIT_TEST("farm animal variants survive walking and a controlled birth across the column edge") {
    for (auto kind : {AnimalSpecies::cow, AnimalSpecies::pig, AnimalSpecies::chicken}) {
        for (int mode : {1, 2}) {
            Pasture herd("java-1.21.8");
            herd.step({ticket(2, {}, 1), SetGameRule{"doMobLoot", 0}});
            std::vector<CommandBody> floor;
            for (int x = 12; x <= 20; ++x)
                for (int z = 4; z <= 6; ++z) floor.emplace_back(place({x, 63, z}, blocks::stone()));
            herd.step(std::move(floor));
            auto a = farm_adult(kind, AnimalVariant::cold, mode, 15.5);
            auto b = farm_adult(kind, AnimalVariant::warm, mode, 17.5);
            a.in_love = b.in_love = 600;
            auto state = herd.step({a, b});
            require(state.next_entity_id == 3, "the adults are present");
            for (int i = 1; i < 57; ++i) state = herd.step();
            const auto birth = herd.step();
            const auto& family = birth.level(primary).entities;
            require(family.size() == 3 && family.at(0).animal().variant == a.variant &&
                    family.at(1).animal().variant == b.variant && family.at(2).kind == *animal_kind(kind),
                    "adults retain their appearance and only one child appears");
            const auto& offspring = family.at(2).animal();
            require((offspring.variant == a.variant || offspring.variant == b.variant) &&
                    offspring.timers.age == -24000 && !offspring.hatched &&
                    offspring.timers.egg_lay_time.has_value() == (kind == AnimalSpecies::chicken),
                    "inherit the variant independently of species timers");
            herd.open(state);
            require(herd.step() == birth, "reload repeats the same draw and identity at birth");
        }
    }
}

CIRCUIT_TEST("farm animal variants select the laid egg in all three adult profiles and preserve a young timer") {
    for (int mode : {0, 1, 2}) for (auto variant : {AnimalVariant::cold, AnimalVariant::warm, AnimalVariant::temperate}) {
        Pasture herd("java-1.21.8");
        herd.step({ticket(2, {}, 1), SetGameRule{"doMobLoot", 0}, SetGameRule{"doEntityDrops", 0}});
        herd.step({place({15, 63, 5}, blocks::stone())});
        auto hen = farm_adult(AnimalSpecies::chicken, variant, mode, 15.5);
        hen.egg_lay_time = 1;
        auto chick = farm_adult(AnimalSpecies::chicken, variant, 0, 8.5);
        chick.age = -5;
        chick.egg_lay_time = 1;
        const auto laid = herd.step({hen, chick});
        const auto& actors = laid.level(primary).entities;
        const auto item = variant == AnimalVariant::cold ? items::blue_egg :
                          variant == AnimalVariant::warm ? items::brown_egg : items::egg;
        require(actors.size() == 3 && actors.at(0).animal().variant == variant &&
                actors.at(1).animal().timers.egg_lay_time == 1 && actors.at(1).animal().timers.age == -4 &&
                actors.at(2).kind == EntityKind::item && actors.at(2).item().stack.item == item,
                "adult lays the selected egg and the young timer stays at one");
        const auto delay = actors.at(0).animal().timers.egg_lay_time.value();
        require(delay >= 6000 && delay < 12000, "a fresh timer");
        herd.open(laid);
        const auto next = herd.step();
        const auto& adult = next.level(primary).entities.at(0).animal();
        require(adult.timers.egg_lay_time == delay - 1 && adult.variant == variant, "ordinary renewal after restore");
    }
}

CIRCUIT_TEST("a 1.21.4 world rejects a farm animal variant before admitting any part of a batch") {
    Pasture herd("java-1.21.4");
    const auto seed = herd.step({ticket(2, {}, 1)});
    for (const auto& factory : {rt::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
        for (auto kind : {AnimalSpecies::cow, AnimalSpecies::pig, AnimalSpecies::chicken}) {
            const auto base = farm_adult(kind, AnimalVariant::temperate, 0, 4.5);
            const auto extra = farm_adult(kind, AnimalVariant::warm, 0, 8.5);
            auto engine = factory(herd.bundle, 41, {}, &seed);
            bool rejected{};
            try { engine->advance({{1, base}, {2, extra}}); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected && engine->dump() == seed && engine->events().empty(),
                    "no identity, time or event before rejection");
            engine->advance({{1, base}});
            auto invalid = engine->dump();
            invalid.level(primary).entities.at(0).animal().variant = AnimalVariant::cold;
            rejected = false;
            try { (void)factory(herd.bundle, 41, {}, &invalid); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "an incompatible variant cannot enter through restore");
        }
    }
}

CIRCUIT_TEST("natural spawning is unavailable without the fixed plains runtime") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        const auto initial = herd.ready(false, false);
        for (const auto& factory : {rt::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            rt::EngineOptions options;
            options.native_plains_habitat = true;
            bool rejected{};
            try { (void)factory(herd.bundle, 41, options, &initial); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "an arbitrary world has no known plains habitat");
        }
    }
}

CIRCUIT_TEST("an opted-in plains herd observes the server clock, player, rule and loaded boundary") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture farm(game);
        rt::EngineOptions native;
        native.native_plains_habitat = true;
        native.flat_layers = {{"minecraft:grass_block", 1}};
        native.overworld_spawn = {0, -64, 0};
        auto open = [&](const WorldDump& state, const rt::EngineOptions& o) {
            farm.strict = rt::strict_engine_factory()(farm.bundle, 41, o, &state);
            farm.oracle = circuit::oracle::oracle_engine_factory()(farm.bundle, 41, o, &state);
        };
        WorldDump seed;
        seed.entity_namespace = Uuid{91, 86};
        seed.next_entity_id = 1;
        seed.time = 398;
        open(seed, native);
        const PlayerKey key{1, 777};
        const PlayerPresence nearby{key, {.5, -63, .5}};
        const auto before = farm.step({ticket(2, {2, 0}, 2), SetGameRule{"randomTickSpeed", 0}, nearby});
        require(before.time == 399 && before.next_entity_id == 1, "no early births");
        auto plain = native;
        plain.native_plains_habitat = false;
        open(before, plain);
        const auto control = farm.step();
        require(control.next_entity_id == 1, "ordinary worlds do not opt in");
        open(before, native);
        const auto live = farm.step();
        const auto& group = live.level(primary).entities;
        require(!group.empty() && group.size() <= 13 && live.next_entity_id == group.size() + 1,
                "one local cap and at most one final started group");
        require(live.level(primary).chunks.size() == before.level(primary).chunks.size(),
                "no extra ticket or implicit generation");
        const auto births = of_kind(farm.strict->trace(), TraceKind::entity_spawned);
        require(births.size() == group.size(), "one announcement per admission");
        std::uint64_t next = 1;
        for (const auto& animal : group) {
            require(animal.id.value == next++ && animal.uuid != Uuid{} && animal.animal().activity.wild(),
                    "ordered unique identities and persistent origin");
            const auto dx = animal.position.x - .5, dz = animal.position.z - .5;
            require(dx * dx + dz * dz > 24 * 24 && animal.position.y == -63, "on the surface away from the player");
            if (animal.kind == EntityKind::chicken)
                require(animal.animal().timers.egg_lay_time.value() >= 5999, "a fresh clock");
        }
        open(before, native);
        require(farm.step() == live, "the saved random state reproduces the same actors");
        const auto after = farm.step();
        open(live, native);
        require(farm.step() == after && after.next_entity_id == live.next_entity_id, "one turn, one group phase");
        for (const auto& make : {rt::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            bool rejected{};
            try { (void)make(farm.bundle, 41, plain, &live); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "the habitat is part of the replay context");
        }
        open(before, native);
        const auto adventurer = farm.step({PlayerMode{key, 2, true}});
        require(adventurer.players.at(0).avatar->game_mode == 2 &&
                adventurer.level(primary).entities == group, "adventure participates in the same group phase");
        for (auto none : {PlayerPresence{key, nearby.position, true}, PlayerPresence{key, nearby.position, false, false}}) {
            open(before, native);
            const auto state = farm.step({none});
            require(state.next_entity_id == 1 && state.level(primary).random == control.level(primary).random,
                    "a spectator or logout cannot drive the spawning stream");
        }
        open(before, native);
        const auto disabled = farm.step({SetGameRule{"doMobSpawning", 0}});
        require(disabled.next_entity_id == 1 && disabled.level(primary).random == control.level(primary).random,
                "the current rule takes effect before the group phase");
        auto capped = live;
        capped.time = 799;
        while (capped.level(primary).entities.size() < 10) {
            auto copy = group.front();
            copy.id = {capped.next_entity_id++};
            copy.uuid = {39, copy.id.value};
            capped.level(primary).entities.push_back(copy);
        }
        open(capped, native);
        require(farm.step().next_entity_id == capped.next_entity_id, "a full population blocks the next round");
    }
}

CIRCUIT_TEST("an active cage separates range, capacity, delay and delivery from ambient population") {
    constexpr BlockPos pos{14, -59, 6};
    constexpr PlayerKey key{124, 22};
    const PlayerPresence live{key, {7.5, -60, 6.5}};
    const PassiveSpawner profile{AnimalSpecies::cow, 1, 200, 200, 4, 1, 16, 4};
    const SetBlock set{pos, registry_block("spawner").raw(), std::nullopt, true, profile};
    const auto delay = [](const WorldDump& state) {
        return state.level(primary).block_entities.at(0).second.spawner.value().delay;
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture farm(game);
        farm.step({ticket(1, {}, 1), SetGameRule{"doMobSpawning", 0}, SetGameRule{"randomTickSpeed", 0}});
        const auto initial = farm.step({set});
        require(delay(initial) == 1, "no player in range");
        const auto adventurer = farm.step({live, PlayerMode{key, 2, true}});
        require(adventurer.players.at(0).avatar->game_mode == 2 && !delay(adventurer), "adventure drives the clock");
        farm.open(initial);
        const auto inactive = farm.step({PlayerPresence{key, {7.5, -60, 6.5}, true}});
        require(delay(inactive) == 1, "a spectator does not drive the clock");
        require(delay(farm.step({PlayerPresence{key, {-12.5, -60, 6.5}}})) == 1, "too far");
        const auto ready = farm.step({live});
        require(delay(ready) == 0, "one step down to zero");
        auto blocked = farm.step();
        require(delay(blocked) == 0 && blocked.level(primary).entities.empty(), "no valid terrain, retry");
        auto& level = blocked.level(primary);
        auto& cow = level.entities.emplace_back(EntityKind::cow);
        cow.assign_spawn_id({1});
        cow.uuid = {14, 9};
        cow.position = {15.5, -60, 6.5};
        cow.animal().no_gravity = cow.animal().timers.no_ai = true;
        blocked.next_entity_id = 2;
        farm.open(blocked);
        const auto capped = farm.step();
        const auto reset = of_kind(farm.strict->trace(), TraceKind::spawner_reset);
        require(delay(capped) == 200 && capped.level(primary).entities.size() == 1 &&
                capped.level(primary).block_events.size() == 1 && reset.size() == 1 &&
                reset[0].a == 1 && !reset[0].b && !reset[0].c, "nearby same species triggers one cooldown");
        farm.open(capped);
        require(delay(farm.step()) == 199, "resumed clock");
        const auto delivery = of_kind(farm.strict->trace(), TraceKind::spawner_reset);
        require(delivery.size() == 1 && delivery[0].key.phase == Phase::block_events && delivery[0].b == 1,
                "the action is delivered after reopening and before the next block entity turn");
        farm.open(capped);
        const auto removed = farm.step({place(pos, blocks::stone())});
        require(removed.level(primary).block_entities.empty() && removed.level(primary).block_events.empty() &&
                of_kind(farm.strict->trace(), TraceKind::spawner_reset).empty(), "replacement cancels a stale action");
        farm.open(inactive);
        auto other = set;
        other.spawner->species = AnimalSpecies::pig;
        other.spawner->delay = 27;
        const auto changed = farm.step({other});
        const auto announcement = of_kind(farm.strict->trace(), TraceKind::spawner_reset);
        require(changed.level(primary).next_block_entity_order == inactive.level(primary).next_block_entity_order,
                "one creation order");
        const auto rejected = of_kind(farm.strict->trace(), TraceKind::command_rejected);
        if (farm.bundle.protocol == 769)
            require(announcement.empty() && rejected.size() == 1 &&
                    changed.level(primary).block_entities == inactive.level(primary).block_entities,
                    "legacy setblock fails on the same cage block");
        else
            require(announcement.size() == 1 && announcement.front().b == 2 && delay(changed) == 27 &&
                    rejected.empty() && changed.level(primary).block_entities.front().second.spawner == other.spawner,
                    "the newer command installs the changed profile");
        farm.step({other});
        require(of_kind(farm.strict->trace(), TraceKind::spawner_reset).empty(), "no duplicate announcement");
        farm.open(capped);
        const auto continued = farm.step({other});
        const auto pair = of_kind(farm.strict->trace(), TraceKind::spawner_reset);
        const bool updated = farm.bundle.protocol == 772;
        require(pair.size() == (updated ? 2U : 1U) && pair.back().b == 1 &&
                pair.back().key.phase == Phase::block_events && (!updated || pair.front().b == 2) &&
                delay(continued) == (updated ? 26 : 199), "an already queued action still names a cage");
    }
}

CIRCUIT_TEST("single-species cage placement checks stale states, exhausted counters and recovery before replacing a block") {
    constexpr BlockPos pos{2, 0, 3};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture farm(game);
        const SetBlock set{pos, registry_block("spawner").raw(), std::nullopt, true, PassiveSpawner{AnimalSpecies::pig}};
        farm.step({ticket(3, {}, 1)});
        const auto original = farm.step({place(pos, blocks::stone())});
        for (int fault = 0; fault < 3; ++fault) {
            auto attempt = set;
            auto before = original;
            if (!fault) attempt.state = blocks::stone().raw();
            if (fault == 1) attempt.expected_generation = Generation{9999};
            if (fault == 2) before.level(primary).next_block_entity_order = UINT64_MAX;
            farm.open(before);
            const auto rejected = farm.step({attempt});
            require(rejected.level(primary).block_entities.empty() &&
                    rejected.level(primary).blocks == before.level(primary).blocks &&
                    of_kind(farm.strict->trace(), TraceKind::command_rejected).size() == 1,
                    "no partial change on rejection");
        }
        farm.open(original);
        auto stored = farm.step({set});
        stored.level(primary).blocks.front().second = blocks::stone().raw();
        for (const auto& make : {rt::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            bool rejected{};
            try { (void)make(farm.bundle, 41, {}, &stored); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "a cage needs its own block");
        }
    }
}

CIRCUIT_TEST("configured spawners create normal adults on grass without an ambient habitat and replay exactly") {
    constexpr BlockPos pos{14, -59, 6};
    const auto raw = registry_block("spawner").raw();
    const PlayerPresence near{{2, 11}, {7.5, -60, 6.5}};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture farm(game);
        rt::EngineOptions options;
        options.flat_layers = {{"minecraft:grass_block", 4}};
        const auto open = [&](const WorldDump& state) {
            farm.strict = rt::strict_engine_factory()(farm.bundle, 41, options, &state);
            farm.oracle = circuit::oracle::oracle_engine_factory()(farm.bundle, 41, options, &state);
        };
        WorldDump seed;
        seed.entity_namespace = Uuid{91, 87};
        seed.next_entity_id = 1;
        open(seed);
        const auto origin = farm.step({ticket(1, {}, 1), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}});
        for (auto kind : {AnimalSpecies::cow, AnimalSpecies::pig, AnimalSpecies::sheep, AnimalSpecies::chicken}) {
            open(origin);
            auto ready = farm.step({SetBlock{pos, raw, std::nullopt, true, PassiveSpawner{kind, 0, 20, 40, 4, 2, 16, 4}}});
            WorldDump state;
            for (int attempt = 0; attempt < 20; ++attempt) {
                state = farm.step({near});
                if (!state.level(primary).entities.empty()) break;
                ready = state;
            }
            const auto& level = state.level(primary);
            require(!level.entities.empty() && level.entities.size() <= 2 &&
                    level.chunks.size() == origin.level(primary).chunks.size(), "bounded attempts in loaded columns");
            const auto& cage = *level.block_entities.at(0).second.spawner;
            require(cage.delay >= 20 && cage.delay < 40, "bounded cooldown after a successful placement");
            const auto& trace = farm.strict->events();
            std::size_t count{};
            for (std::size_t i = 0; i < trace.size(); ++i) {
                if (trace[i].kind != TraceKind::level_event || trace[i].a != 2004) continue;
                ++count;
                require(i >= 3 && trace[i - 3].kind == TraceKind::entity_spawned &&
                        trace[i - 2].kind == TraceKind::entity_spawn_position && trace[i - 1].kind == TraceKind::entity_spawn_velocity &&
                        trace[i].pos == pos && trace[i].key.phase == Phase::block_entities,
                        "the cage effect immediately follows this successful adult");
            }
            require(count == level.entities.size(), "exactly one effect per birth");
            for (const auto& body : level.entities) {
                require(animal_species(body.kind) == kind && body.animal().activity.from_spawner() &&
                        !body.animal().activity.wild() && !body.tick_count && body.uuid != Uuid{} &&
                        body.position.y == -60 && std::abs(body.position.x - 14.5) <= 4 &&
                        std::abs(body.position.z - 6.5) <= 4, "species, origin and placement");
                if (kind == AnimalSpecies::chicken)
                    require(body.animal().timers.egg_lay_time.value() >= 6000, "fresh chicken egg clock");
            }
            open(ready);
            require(farm.step({near}) == state, "same clock and draws produce the same entities");
            const auto next = farm.step();
            open(state);
            require(farm.step() == next, "one turn after a real world restoration");
        }
    }
}

CIRCUIT_TEST("wheat leads adult cattle and sheep over grass to a single meal after an airborne restore") {
    constexpr PlayerKey who{13, 22};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto species : {AnimalSpecies::cow, AnimalSpecies::sheep}) {
        for (const int rise : {-1, 1}) {
            Pasture herd(game);
            herd.step({ticket(2, {}, 1), SetGameRule{"randomTickSpeed", 0}});
            const auto id = registry::find_block(herd.bundle.schema.content_release, "grass_block").value();
            const auto grass = BlockState::registered(registry::block(id).default_state);
            std::vector<CommandBody> floor;
            for (int x = 11; x <= 21; ++x) for (int z = 4; z <= 6; ++z) {
                const auto y = 63 + (x < 16 ? 0 : rise);
                floor.emplace_back(place({x, y - 1, z}, blocks::stone()));
                floor.emplace_back(place({x, y, z}, grass));
            }
            const Vec3 goal{19.5, 64. + rise, 5.5};
            const auto hand = rise < 0 ? offhand_slot : hotbar_first;
            floor.emplace_back(PlayerPresence{who, goal});
            floor.emplace_back(PlayerMode{who, 0});
            floor.emplace_back(SetPlayerSlot{who, hand, {items::wheat, 3}});
            herd.step(std::move(floor));
            auto request = species == AnimalSpecies::cow ? walking_cow(12.5) : walking_flock(species, 12.5);
            request.in_love = 0;
            auto state = herd.step({request});
            const auto identity = state.level(primary).entities.at(0).uuid;
            auto suspended = state;
            int airborne = 0;
            for (int i = 2; i <= 70; ++i) {
                state = herd.step();
                const auto& body = state.level(primary).entities.at(0);
                if (!airborne && body.position.y != std::floor(body.position.y)) {
                    const auto follow = body.animal().food_follow;
                    require(follow.active && !follow.waypoint && !body.on_ground, "replan at fractional height");
                    suspended = state;
                    airborne = i;
                }
            }
            const auto& arrived = state.level(primary).entities.at(0);
            require(airborne && arrived.uuid == identity && arrived.position.x > 16 && arrived.on_ground &&
                    arrived.position.y == goal.y && std::abs(goal.x - arrived.position.x) < 3 &&
                    !arrived.animal().timers.in_love && !arrived.animal().injury.damage &&
                    herd.strict->player(who)->slots[hand] == ItemStack{items::wheat, 3},
                    "the loaded grass step brought one unhurt adult within feeding range");
            herd.open(suspended);
            auto replay = suspended;
            for (int i = airborne + 1; i <= 70; ++i) replay = herd.step();
            require(replay == state, "same landing and braking through restore");
            const PlayerUseAnimal use{who, arrived.id, static_cast<std::uint8_t>(rise < 0), true};
            const auto fed = herd.step({use, use});
            const auto& adult = fed.level(primary).entities.at(0);
            require(adult.uuid == identity && adult.animal().love_cause == who &&
                    adult.animal().timers.in_love == 599 && !adult.animal().food_follow.present() &&
                    herd.strict->player(who)->slots[hand] == ItemStack{items::wheat, 2},
                    "actual use spends one wheat and starts courtship");
            herd.open(suspended);
            auto lost = herd.step({SetPlayerSlot{who, hand, {}}});
            lost = herd.step();
            const auto& interrupted = lost.level(primary).entities.at(0);
            require(!interrupted.animal().food_follow.active && interrupted.animal().food_follow.cooldown &&
                    interrupted.position.y != suspended.level(primary).entities.at(0).position.y,
                    "removing the wheat in flight ends interest but preserves gravity");
        }
    }
}

CIRCUIT_TEST("a cooling adult can follow wheat without spending it or starting another courtship") {
    constexpr PlayerKey who{22, 1};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto species : {AnimalSpecies::cow, AnimalSpecies::sheep}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1)});
        std::vector<CommandBody> setup;
        for (int x = 10; x <= 21; ++x) for (int z = 4; z <= 6; ++z)
            setup.emplace_back(place({x, 63, z}, blocks::stone()));
        setup.emplace_back(PlayerPresence{who, {11.5, 64, 5.5}});
        setup.emplace_back(PlayerMode{who, 0});
        const auto slot = species == AnimalSpecies::cow ? hotbar_first : offhand_slot;
        const std::uint8_t hand = slot == offhand_slot;
        const ItemStack wheat{items::wheat, 3};
        const auto start = herd.step(std::move(setup));
        auto adult = species == AnimalSpecies::cow ? walking_cow(18.5) : walking_flock(species, 18.5);
        adult.in_love = 0;
        adult.age = 6000;
        auto idle = herd.step({SetPlayerSlot{who, hotbar_first + 1, wheat}, adult});
        for (int n = 1; n < 8; ++n) idle = herd.step();
        require(idle.level(primary).entities.at(0).position == adult.position, "unselected wheat is not a lure");
        auto shown = herd.step({SetPlayerSlot{who, slot, wheat}});
        for (int n = 1; n < 8; ++n) shown = herd.step();
        require(shown.level(primary).entities.at(0).position.x < adult.position.x - 0.3, "acquisition after a hand change");
        for (int initial : {0, 1, 60, 6000}) {
            herd.open(start);
            adult.age = initial;
            auto state = herd.step({SetPlayerSlot{who, slot, wheat}, adult});
            const auto id = state.level(primary).entities.at(0).id;
            double baseline = adult.position.x;
            for (int t = 2; t <= 60; ++t) {
                state = herd.step();
                const auto& e = state.level(primary).entities.at(0);
                require(e.animal().timers.age == std::max(0, initial - t) && !e.animal().timers.in_love &&
                        !e.animal().love_cause && e.position.x <= baseline && herd.strict->player(who)->slots[slot] == wheat,
                        "pursuit, cooldown and feeding are independent");
                if (t == 8) {
                    require(e.animal().food_follow.active && e.position.x < adult.position.x - 0.3,
                            "a visible lure starts movement during the cooldown");
                    herd.open(state);
                }
                baseline = e.position.x;
            }
            require(baseline - 11.5 < 3 && baseline > 11.5, "within reach after restore");
            state = herd.step({PlayerUseAnimal{who, id, hand, true}});
            const auto& animal = state.level(primary).entities.at(0).animal();
            const bool ready = initial <= 60;
            require(animal.timers.in_love == (ready ? 599 : 0) &&
                    animal.love_cause.has_value() == ready &&
                    herd.strict->player(who)->slots[slot].count == (ready ? 2 : 3),
                    "one use consumes wheat only when the cooldown has expired");
        }
    }
}

CIRCUIT_TEST("a cooling adult's wheat route yields to a willing partner without losing either clock") {
    constexpr PlayerKey who{23, 1};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto species : {AnimalSpecies::cow, AnimalSpecies::sheep}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1)});
        std::vector<CommandBody> floor;
        for (int x = 10; x <= 22; ++x) for (int z = 4; z <= 6; ++z)
            floor.emplace_back(place({x, 63, z}, blocks::stone()));
        floor.emplace_back(PlayerPresence{who, {11.5, 64, 5.5}});
        floor.emplace_back(PlayerMode{who, 0});
        floor.emplace_back(SetPlayerSlot{who, hotbar_first, {items::wheat, 3}});
        const auto start = herd.step(std::move(floor));
        auto adult = species == AnimalSpecies::cow ? walking_cow(18.5) : walking_flock(species, 18.5);
        adult.in_love = 0;
        auto control = herd.step({adult});
        for (int n = 1; n < 8; ++n) control = herd.step();
        herd.open(start);
        adult.in_love = 600;
        auto state = herd.step({adult});
        for (int n = 1; n < 8; ++n) state = herd.step();
        const auto& solo = state.level(primary).entities.at(0);
        const auto& baseline = control.level(primary).entities.at(0);
        require(solo.animal().timers.in_love == 592 && solo.animal().food_follow.active &&
                solo.position == baseline.position && solo.velocity == baseline.velocity &&
                solo.position.x < adult.position.x - .3 && !solo.animal().love_cause,
                "an unmatched willing adult follows the same approach as a ready one");
        herd.open(state);
        const SpawnAnimal mate{species, {20.5, 64, 5.5}, 0, 600};
        state = herd.step({mate});
        state = herd.step();
        const auto& pair = state.level(primary).entities;
        require(pair.size() == 2 && pair.at(0).animal().activity.target == pair.at(1).uuid &&
                !pair.at(0).animal().food_follow.present() && pair.at(0).animal().timers.in_love == 590 &&
                herd.strict->player(who)->slots[hotbar_first].count == 3,
                "mate selection supersedes food steering without a second meal");
    }
}

CIRCUIT_TEST("natural animal summons select the observed neighboring biome and retain it after recovery") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int mode = 0; mode < 4; ++mode) {
        Pasture herd(game);
        rt::EngineOptions options;
        const bool generated = mode >= 2;
        if (!generated) options.flat_biome = "minecraft:desert";
        // At seed zero, (0,-60,-5) selects quart (-1,-15,-2), across the
        // western column boundary. Only this one cell is cold.
        constexpr ChunkPos neighbor{-1, -1};
        constexpr auto index = 16 + 2 * 4 + 3;
        if (generated) {
            const std::array names{std::string("minecraft:plains"), std::string("minecraft:frozen_river")};
            const auto source = BiomeField::create(herd.bundle, 0, names, [=](ChunkPos at) {
                BiomeField::Cells cells(24 * 64);
                if (at == neighbor) cells[index] = 1;
                return cells;
            }).value();
            const std::array materials{std::string("minecraft:stone")};
            options.terrain = Terrain::create(herd.bundle, 0, materials,
                [](ChunkPos) { return Terrain::Cells(384 * 256); }, source).value();
        }
        const auto open = [&](const WorldDump& state) {
            herd.strict = rt::strict_engine_factory()(herd.bundle, 0, options, &state);
            herd.oracle = circuit::oracle::oracle_engine_factory()(herd.bundle, 0, options, &state);
            require(herd.strict->dump() == herd.oracle->dump(), "identical saved starting palette");
        };
        open(herd.strict->dump());
        herd.step({ticket(2, {}, 1)});
        auto prior = herd.step({place({0, -61, -5}, blocks::stone())});
        if (mode == 1 || mode == 3) {
            auto& columns = prior.level(primary).chunks;
            const auto found = std::ranges::find(columns, neighbor, &LevelDump::Chunk::pos);
            require(found != columns.end(), "adjacent column loaded");
            if (mode == 1) {
                BiomeField::Cells cells(24 * 64);
                cells[index] = 1;
                found->biomes = ColumnBiomes::create(primary, {"minecraft:plains", "minecraft:taiga"}, cells).value();
            } else {
                found->biomes = ColumnBiomes::create(primary, {"minecraft:mangrove_swamp"}, {}).value();
            }
        }
        const auto expected = herd.bundle.protocol == 769 ? AnimalVariant::temperate :
                              mode == 1 || mode == 2 ? AnimalVariant::cold : AnimalVariant::warm;
        for (auto species : {AnimalSpecies::cow, AnimalSpecies::pig, AnimalSpecies::chicken}) {
            open(prior);
            const SpawnAnimal request{.species = species, .position = {.5, -60, -4.5}, .natural = true};
            auto arrived = herd.step({request});
            require(arrived.level(primary).entities.size() == 1, "one accepted natural animal");
            const auto& body = arrived.level(primary).entities.front();
            const auto& p = body.animal();
            const auto timer = p.timers.egg_lay_time;
            require(animal_species(body.kind) == species && p.variant == expected &&
                    !p.no_gravity && !p.timers.no_ai && !p.timers.age && !p.timers.in_love &&
                    (species == AnimalSpecies::chicken ? timer && *timer >= 5999 && *timer < 12000 : !timer),
                    "the adult inherits its environment with a fresh chicken timer only when needed");
            open(prior);
            require(herd.step({request}) == arrived, "replaying the same command also reproduces the timer");
            const auto next = herd.step();
            open(arrived);
            require(herd.step() == next && next.level(primary).entities.front().animal().variant == expected,
                    "recovery retains the resolved variant without another random draw");
            open(prior);
            auto explicit_input = request;
            explicit_input.natural = false;
            explicit_input.mobile_cow = species == AnimalSpecies::cow;
            explicit_input.mobile_livestock = !explicit_input.mobile_cow;
            if (species == AnimalSpecies::chicken) explicit_input.egg_lay_time = 7711;
            const auto legacy = herd.step({explicit_input});
            require(legacy.level(primary).entities.size() == 1 &&
                    legacy.level(primary).entities.front().animal().variant == AnimalVariant::temperate,
                    "an explicit compound still defaults to temperate");
        }
    }
}

CIRCUIT_TEST("animal movement effects expire before steering while a held meal remains visible") {
    constexpr PlayerKey who{18, 4};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture herd(game);
        herd.step({ticket(2, {}, 1)});
        std::vector<CommandBody> setup;
        for (int x = 11; x <= 21; ++x) for (int z = 4; z <= 6; ++z)
            setup.emplace_back(place({x, 63, z}, blocks::stone()));
        setup.emplace_back(PlayerPresence{who, {19.5, 64, 5.5}});
        setup.emplace_back(PlayerMode{who, 0});
        setup.emplace_back(SetPlayerSlot{who, hotbar_first, {items::wheat, 1}});
        herd.step(std::move(setup));
        auto adult = walking_cow(12.5);
        adult.in_love = 0;
        auto state = herd.step({adult});
        for (int t = 0; t < 8 && !state.level(primary).entities.front().animal().food_follow.active; ++t)
            state = herd.step();
        auto& cow = state.level(primary).entities.front();
        require(cow.animal().food_follow.active && cow.velocity.x > .003, "established approach");
        require(cow.set_splash_effects({{0, {{0, 2}}}}), "two turns of speed");
        for (int t = 0; t < 3; ++t) {
            herd.open(state);
            const auto before = state.level(primary).entities.front();
            state = herd.step();
            const auto& body = state.level(primary).entities.front();
            const bool old = herd.bundle.protocol == 769;
            const double impulse = t == 0 ? (old ? .0882000123739246 : .0900000071525575)
                                           : (old ? .0612500011920929 : .0625);
            require(body.animal_effects().empty() == (t > 0) &&
                    std::abs(body.position.x - before.position.x - before.velocity.x - impulse) < 2e-14,
                    "expiry precedes the input for this turn");
        }
    }
}

CIRCUIT_TEST("animal movement effects raise safe landing distance after an airborne checkpoint") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig}) {
        for (int height : {4, 5, 8}) for (int boost : {1, 3}) {
            Pasture herd(game);
            auto state = ledge(herd, kind, height, true, false);
            require(state.level(primary).entities.front().set_splash_effects({{7, {{boost - 1, 80}}}}),
                    "jump boost on a healthy walking body");
            herd.open(state);
            for (int t = 1; t <= 18; ++t) {
                state = herd.step();
                if (t == 7) herd.open(state);
            }
            const auto& body = state.level(primary).entities.front();
            require(body.on_ground && body.position.y == 64 &&
                    body.animal().injury.damage == std::max(0, height - 3 - boost),
                    "each level forgives one additional block of descent");
        }
    }
}

CIRCUIT_TEST("restored animal hurt expires once per turn and yields to a fresh protected hit") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool injured : {false, true}) {
        Pasture herd(game);
        auto state = herd.step({ticket(2, {}, 1), SetGameRule{"doMobLoot", 0}});
        auto& body = state.level(primary).entities.emplace_back(EntityKind::cow);
        body.assign_spawn_id({state.next_entity_id++});
        body.uuid = {12, 99};
        body.position = {4.5, 64.5, 3.5};
        body.animal().no_gravity = body.animal().timers.no_ai = true;
        if (injured) require(body.set_animal_health(8, 2), "an earlier wound");
        body.animal().restored_hurt = 10;
        herd.open(state);
        for (int i = 1; i <= 11; ++i) {
            auto now = herd.step();
            const auto& p = now.level(primary).entities.front().animal();
            require(p.restored_hurt == std::max(0, 10 - i) && !p.injury.hurt_time, "no invulnerability after import");
            if (i == 4) herd.open(now);
        }
        herd.open(state);
        const auto id = registry::find_block(herd.bundle.schema.content_release, "lava_cauldron").value();
        const auto lava = BlockState::registered(registry::block(id).default_state);
        auto hit = herd.step({place({4, 64, 3}, lava)});
        const auto& fresh = hit.level(primary).entities.front();
        require(fresh.animal_health() == (injured ? 4 : 6) && !fresh.animal().restored_hurt &&
                fresh.animal().injury.hurt_time == 10, "contact starts a new protection window");
        herd.open(hit);
        const auto saved = herd.step();
        const auto& protected_body = saved.level(primary).entities.front();
        require(protected_body.animal_health() == fresh.animal_health() &&
                protected_body.animal().injury.hurt_time == 9, "a native checkpoint preserves that protection");
    }
}


CIRCUIT_TEST("shearing uses component damage only after a successful cut and keeps inert tools across reload") {
    constexpr PlayerKey who{3, 8};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture farm(game);
        const auto protocol = farm.bundle.protocol;
        const auto cap = ComponentPatch::make(protocol, {{2, {std::byte{2}}}}, {},
                                              {.max_stack_size = {}, .max_damage = 2});
        ItemStack exhausted{items::shears, 1, 0, cap};
        require(items::assign_damage(exhausted, protocol, 21), "over-limit shears");
        const auto protected_tool = ComponentPatch::make(protocol, {{4, protocol == 769 ? std::vector{std::byte{1}} :
                                                                                           std::vector<std::byte>{}}}, {}, {});
        const std::array<ItemStack, 5> tools{{
            {items::shears, 1, 0, ComponentPatch::make(protocol, {}, {2}, {})},
            {items::shears, 1, 0, ComponentPatch::make(protocol, {}, {3}, {})},
            {items::shears, 1, 0, protected_tool}, {items::shears, 1, 0, cap}, exhausted}};
        const auto seed = farm.step({ticket(1, {}, 1)});
        for (std::size_t i = 0; i < tools.size(); ++i) {
            farm.open(seed);
            farm.step({PlayerPresence{who, {8.5, 64, 6.5}}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, tools[i]},
                       SpawnAnimal{AnimalSpecies::sheep, {8.5, 64, 4.5}}});
            auto result = farm.step({PlayerUseAnimal{who, {1}, 0, true}});
            require(of_kind(farm.strict->trace(), TraceKind::sheep_sheared).size() == 1, "a successful cut");
            auto expected = tools[i];
            if (i == 3) expected.damage = 1;
            if (i == 4) expected = {};
            require(result.players.at(0).slots[36] == expected, "only genuine damage consumes durability");
            farm.open(result);
            result = farm.step({PlayerUseAnimal{who, {1}, 0, true}});
            require(result.players.at(0).slots[36] == expected && of_kind(farm.strict->trace(), TraceKind::sheep_sheared).empty(),
                    "a second use on the shorn sheep has no effect");
        }
    }
}
} // namespace

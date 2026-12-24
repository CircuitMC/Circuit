// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include "../../src/gameplay/zombie_loot.hpp"
#include <circuit/gameplay/level_random.hpp>
#include <algorithm>
#include <initializer_list>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
constexpr auto ow = DimensionId::overworld;

CIRCUIT_TEST("named creature loot streams retain the exact next draw under Looting") {
    using namespace circuit::gameplay;
    using namespace circuit::gameplay::detail;
    // Both releases, /random reset with neither the world seed nor the
    // sequence id mixed in. The final value is /random value 0..1023.
    const auto check = [](EntityKind kind, int salt, int level, int next, std::initializer_list<ItemStack> want) {
        Entity body(kind);
        body.seeded = true;
        body.own_random = LevelRandom(47).state();
        const auto random = RandomSequence::create(0, {}, {salt, false, false});
        const auto result = [&] {
            if (body.undead_family()) return zombie_drops(body, random, true, {}, level);
            if (kind == EntityKind::creeper) return creeper_drops(body, random, true, false, level);
            if (kind == EntityKind::spider) return spider_drops(body, random, true, level);
            return ground_drops(body, random, true, level);
        }();
        require(result.count == want.size() && std::equal(want.begin(), want.end(), result.stacks.begin()),
                "table order and stack splitting");
        auto after = result.sequence;
        require(after.next_int(1024) == next, "table stream remains in step");
    };
    check(EntityKind::witch, 0, 3, 827, {{items::stick, 4}, {items::spider_eye, 3}, {items::redstone, 7}});
    check(EntityKind::zombie, 0, 3, 318, {{items::rotten_flesh, 4}});
    check(EntityKind::spider, 0, 3, 903, {{items::string, 4}});
    check(EntityKind::creeper, 0, 3, 155, {{items::gunpowder, 4}});
    check(EntityKind::wither_skeleton, 0, 3, 1012, {{items::coal, 3}});
    check(EntityKind::breeze, 0, 3, 155, {{items::breeze_rod, 7}});
    check(EntityKind::drowned, 0, 3, 318, {{items::rotten_flesh, 4}});
    check(EntityKind::witch, 1, 3, 218, {{items::sugar, 4}, {items::redstone, 5}});
    check(EntityKind::zombie, 1, 3, 684, {{items::rotten_flesh, 2}});
    check(EntityKind::spider, 1, 3, 182, {{items::string, 2}});
    check(EntityKind::creeper, 1, 3, 196, {{items::gunpowder, 2}});
    check(EntityKind::wither_skeleton, 1, 3, 543, {{items::coal, 1}});
    check(EntityKind::breeze, 1, 3, 196, {{items::breeze_rod, 5}});
    check(EntityKind::drowned, 1, 3, 684, {{items::rotten_flesh, 2}});
    check(EntityKind::witch, 2, 3, 1021, {{items::glowstone_dust, 2}, {items::sugar, 3}, {items::redstone, 7}});
    check(EntityKind::zombie, 2, 3, 847, {{items::rotten_flesh, 3}});
    check(EntityKind::spider, 2, 3, 167, {{items::string, 3}, {items::spider_eye, 2}});
    check(EntityKind::creeper, 2, 3, 304, {{items::gunpowder, 3}});
    check(EntityKind::wither_skeleton, 2, 3, 690, {{items::coal, 2}, {items::bone, 2}});
    check(EntityKind::breeze, 2, 3, 304, {{items::breeze_rod, 6}});
    check(EntityKind::drowned, 2, 3, 847, {{items::rotten_flesh, 3}});
    check(EntityKind::witch, 3, 3, 371, {{items::stick, 3}, {items::stick, 2}, {items::glass_bottle, 3}, {items::redstone, 6}});
    check(EntityKind::zombie, 3, 3, 607, {{items::rotten_flesh, 3}});
    check(EntityKind::spider, 3, 3, 839, {{items::string, 3}, {items::spider_eye, 2}});
    check(EntityKind::creeper, 3, 3, 349, {{items::gunpowder, 3}});
    check(EntityKind::wither_skeleton, 3, 3, 345, {{items::coal, 2}, {items::bone, 3}});
    check(EntityKind::breeze, 3, 3, 349, {{items::breeze_rod, 6}});
    check(EntityKind::drowned, 3, 3, 607, {{items::rotten_flesh, 3}});
    check(EntityKind::witch, 0, 0, 671, {{items::spider_eye, 2}, {items::redstone, 5}});
    check(EntityKind::skeleton, 1, 255, 182, {{items::arrow, 64}, {items::arrow, 26}, {items::bone, 12}});
}

WorldDump initial() {
    WorldDump world;
    world.entity_namespace = circuit::entity::Uuid{11, 79};
    world.next_entity_id = 1;
    return world;
}

WorldDump saved(EntityKind kind) {
    auto world = initial();
    world.next_entity_id = 2;
    auto& level = world.level(ow);
    level.chunks.push_back({{-1, 0}, 1, ChunkLevel::unloaded, 34, 34});
    auto& e = level.entities.emplace_back(kind);
    e.id = {1};
    e.uuid = {29, 30};
    e.position = {-0.25, 8, 2};
    e.seeded = true;
    e.own_random = 17;
    e.animal().no_gravity = e.animal().timers.no_ai = true;
    if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 0;
    require(!entity_payload_fault(e), "valid stationary record");
    return world;
}

CIRCUIT_TEST("stationary timers and random state dirty their owning column") {
    const auto before = saved(EntityKind::chicken);
    const auto change = [&](auto update) {
        auto after = before;
        update(after.level(ow).entities.front());
        require(digest(before) != digest(after) && before != after, "distinguish timer and random data");
        require(runtime::persistence_between(before, after) == runtime::PersistenceChanges{false, {}, {{ow, {-1, 0}}}},
                "only the owning column changes");
    };
    change([](Entity& e) { e.animal().timers.age = -1; });
    change([](Entity& e) { e.animal().timers.in_love = INT32_MIN; });
    change([](Entity& e) { e.animal().forced_age = -35; });
    change([](Entity& e) { e.animal().love_cause.emplace(); });
    change([](Entity& e) { e.animal().love_cause = PlayerKey{UINT64_MAX, 1}; });
    change([](Entity& e) { e.animal().timers.egg_lay_time = INT32_MAX; });
    change([](Entity& e) { e.own_random = 18; });
}

CIRCUIT_TEST("inactive animal kinds are unavailable to restoration and legacy summon") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        for (const auto& factory : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            auto start = initial();
            auto engine = factory(bundle, 7, {}, &start);
            Admissions admit;
            engine->advance(admit({AddTicket{1, {-1, 0}, 0, TicketType::unknown, 33}}));
            for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::sheep}) {
                const auto state = saved(kind);
                bool refused = false;
                try {
                    factory(**BundleRegistry::select_for_replay(id, identity_rules), 7, {}, &state);
                } catch (const std::invalid_argument& ex) {
                    refused = std::string_view(ex.what()).contains("inactive entity kind");
                }
                require(refused, "v13 cannot admit stationary animals");
                const auto before = engine->dump().next_entity_id;
                engine->advance(admit({SummonEntity{std::string(entity_kind_name(kind)), {-0.25, 8, 2}, {}}}));
                const auto after = engine->dump();
                require(after.next_entity_id == before && after.overworld().entities.empty(), "no allocation on refusal");
                require(std::ranges::any_of(engine->trace(), [](const auto& r) {
                    return r.kind == TraceKind::command_rejected && r.b == static_cast<std::uint64_t>(ErrorCode::unknown_command);
                }), "legacy input has no stationary animal state");
            }
        }
    }
}

CIRCUIT_TEST("stationary animal restoration requires a real host and a valid timer snapshot") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        for (const auto& factory : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            const auto invalid = [&](auto modify) {
                auto state = saved(EntityKind::chicken);
                modify(state, state.level(ow).entities.front());
                bool refused = false;
                try { (void)factory(bundle, 7, {}, &state); } catch (const std::invalid_argument&) { refused = true; }
                require(refused, "reject invalid animal before it can run");
            };
            invalid([](auto&, auto& e) { e.position.x = 0.25; }); // acceptable for a first-load item only
            invalid([](auto&, auto& e) { e.position.y = 320; });
            invalid([](auto&, auto& e) { e.last_tick = 1; });
            invalid([](auto&, auto& e) { e.animal().timers.egg_lay_time.reset(); });
            invalid([](auto&, auto& e) { e.animal().timers.no_ai = false; });
            invalid([](auto&, auto& e) { e.velocity.x = 1; });
            invalid([](auto&, auto& e) { e.own_random = std::uint64_t{1} << 48; });
            invalid([](auto&, auto& e) { e.returns = 5; }); // pending return on unloaded terrain
            invalid([](auto& state, auto&) { state.entity_namespace.reset(); });
        }
    }
}

CIRCUIT_TEST("stationary animal timers advance only on active ticks across unload and return") {
    for (bool fed : {false, true})
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::sheep}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        auto start = saved(kind);
        auto& first = start.level(ow).entities.front();
        first.animal().timers.age = -2;
        first.animal().timers.in_love = 7;
        if (fed) {
            first.animal().forced_age = -15;
            first.animal().love_cause = PlayerKey{0, UINT64_MAX};
        }
        if (kind == EntityKind::chicken) first.animal().timers.egg_lay_time = 1;
        auto strict = runtime::strict_engine_factory()(bundle, 7, {}, &start);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &start);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> bodies = {}) {
            const auto inputs = admit(std::move(bodies));
            strict->advance(inputs);
            oracle->advance(inputs);
            const auto state = strict->dump();
            require(state == oracle->dump() && digest(state) == digest(oracle->dump()) &&
                    strict->trace() == oracle->trace() && strict->changes() == oracle->changes() &&
                    strict->events() == oracle->events() && strict->persistence() == oracle->persistence(),
                    "same state, ordering, projections and dirty columns");
            return state.overworld().entities;
        };
        const auto restart = [&] {
            auto state = strict->dump();
            strict = runtime::strict_engine_factory()(bundle, 7, {}, &state);
            require(strict->dump() == state, "restart at the same logical tick");
        };

        const auto waiting = step({AddTicket{1, {-1, 0}, 0, TicketType::unknown, 33}}).front();
        require(waiting.returns && waiting.id == first.id, "saved until its return");
        restart();
        const auto loaded = step().front();
        require(!loaded.returns && loaded.id != first.id && loaded.uuid == first.uuid, "new logical ID only");
        require(step().front() == loaded && loaded.animal() == first.animal() && loaded.own_random == first.own_random,
                "loaded outside entity simulation");
        const auto younger = step({RemoveTicket{1}, ticket(2, {-1, 0}, 0)}).front();
        require(younger.animal().timers.age == -1 && !younger.animal().timers.in_love && younger.tick_count == 1 &&
                younger.own_random == first.own_random, "first active tick");
        require(step({RemoveTicket{2}}).front() == younger, "unload before another step");
        restart();
        for (int i = 0; i < 120; ++i) require(step().front() == younger, "frozen throughout unloaded interval");
        require(step({ticket(3, {-1, 0}, 0)}).front().returns != 0, "second pending return");
        restart();
        const auto returned = step().front();
        require(returned.uuid == first.uuid && returned.id != younger.id && returned.tick_count == 0 &&
                returned.animal() == younger.animal() && returned.own_random == first.own_random, "rekey without reseeding");
        const auto active = step();
        const auto& adult = active.front();
        const bool lays = kind == EntityKind::chicken;
        const auto expected = animal::advance({*animal_species(kind), younger.animal().timers, first.own_random}).value();
        require(adult.animal().timers == expected.after.timers && adult.own_random == expected.after.random_state &&
                adult.tick_count == 1 && adult.uuid == first.uuid && active.size() == (lays ? 2u : 1u), "maturity on return");
        require(adult.animal().forced_age == first.animal().forced_age && adult.animal().love_cause == first.animal().love_cause,
                "growth and cause survive maturity, expiry, return and rekey");
        if (lays) require(active.back().item().age == 0 && active.back().position == adult.position &&
                          active.back().uuid != adult.uuid && !active.back().tick_count, "new egg waits until next tick");
        restart();
        const auto next = step();
        if (lays) require(next.size() == 2 && next.back().item().age == 1 && next.back().item().pickup_delay == 9,
                          "egg starts ordinary item movement");
    }
}

CIRCUIT_TEST("stationary animal motion stays valid during a cross-column piston push") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        auto start = saved(EntityKind::cow);
        const auto feet = start.overworld().entities.front().position;
        auto strict = runtime::strict_engine_factory()(bundle, 7, {}, &start);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &start);
        Admissions admit;
        for (int t = 1; t <= 8; ++t) {
            std::vector<CommandBody> inputs;
            if (t == 1) inputs = {ticket(1, {-1, 0}, 1)};
            if (t == 4) inputs = {place({-3, 8, 2}, blocks::piston(Direction::east)), place({-2, 8, 2}, blocks::slime()),
                                  SpawnItem{{-0.25, 8.5, 2.5}, {}, {items::stone, 1}}, place({-4, 8, 2}, blocks::redstone_block())};
            const auto commands = admit(std::move(inputs));
            strict->advance(commands);
            oracle->advance(commands);
            const auto state = strict->dump();
            require(state == oracle->dump() && strict->trace() == oracle->trace(), "same motion and trace");
            const auto& cow = state.overworld().entities.front();
            require(cow.kind == EntityKind::cow && cow.position == feet && !entity_payload_fault(cow),
                    "no unsupported motion or push state in the stationary model");
            if (t == 8) {
                require(state_at(state, {-1, 8, 2}) == blocks::slime() && state.overworld().entities.back().position.x > 0,
                        "the piston pushes the ordinary item into the next column");
                const auto loaded = runtime::strict_engine_factory()(bundle, 7, {}, &state);
                require(loaded->dump() == state, "the state remains restorable");
            }
        }
    }
}
} // namespace

// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <ranges>
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
constexpr PlayerKey first{1, 9}, second{4, 2};
constexpr auto ow = DimensionId::overworld;
using Commands = std::vector<Command>;

template <class F> void each_engine(F check) {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        for (const auto& factory : {circuit::oracle::oracle_engine_factory(), runtime::strict_engine_factory(),
                                    runtime::server_engine_factory()})
            check(bundle, factory);
    }
}

template <class Exception, class F> void refuses(F op) {
    try {
        op();
    } catch (const Exception&) {
        return;
    }
    require(false, "invalid engine operation was accepted");
}

void same(const runtime::Engine& closed, const runtime::Engine& split) {
    require(closed.time() == split.time() && closed.globals() == split.globals(), "one completed tick");
    require(closed.dump() == split.dump() && closed.player(first) == split.player(first), "complete state");
    require(closed.events() == split.events() && closed.trace() == split.trace(), "ordered output");
    require(closed.changes() == split.changes() && closed.persistence() == split.persistence(), "commit projections");
    require(closed.light_candidates() == split.light_candidates(), "light candidates");
}

CIRCUIT_TEST("command prefixes keep per-group slot values, cursor, order and full components") {
    each_engine([](const VersionBundle& bundle, const runtime::EngineFactory& factory) {
        auto closed = factory(bundle, 17, {}, nullptr);
        auto split = factory(bundle, 17, {}, nullptr);
        const auto stone = named(items::stone, 3, "three stones", 0, bundle.game_version == "1.21.4" ? 769 : 772);
        const ItemStack other{items::stone, 2};
        Admissions admit;
        const auto setup = admit({SetPlayerSlot{second, 42, other}});
        closed->advance(setup);
        split->advance(setup);
        const auto put = admit({SetPlayerSlot{second, 42, {}}, SetPlayerSlot{first, 36, other}, SetPlayerSlot{first, 36, stone}});
        const auto pick = admit({ContainerClick{first, std::nullopt, 36, 0, 0, false, {}, {}}});
        const auto drop = admit({ContainerClick{first, std::nullopt, 37, 0, 0, false, {}, {}}});
        Commands all = put;
        all.insert(all.end(), pick.begin(), pick.end());
        all.insert(all.end(), drop.begin(), drop.end());
        closed->advance(all);
        const auto a = split->apply_command_prefix(put);
        const auto b = split->apply_command_prefix(pick);
        const auto c = split->apply_command_prefix(drop);
        require(a.target == 2 && b.target == 2 && c.target == 2 && split->time() == 1, "same target tick");
        require(a.first_root == 0 && b.first_root == 3 && c.first_root == 4, "absolute command indices");
        require(a.slots == std::vector<runtime::CommandSlot>{{first, 36, stone}, {second, 42, {}}}, "final values sorted by key");
        require(b.slots == std::vector<runtime::CommandSlot>{{first, 36, {}}, {first, player_slots, stone}}, "carry every component");
        require(c.slots == std::vector<runtime::CommandSlot>{{first, 37, stone}, {first, player_slots, {}}}, "clear cursor");
        require(std::ranges::count(a.events, TraceKind::player_slot_changed, &TraceRecord::kind) == 3,
                "both writes to one slot remain visible");
        std::vector<TraceRecord> events;
        for (const auto* group : {&a, &b, &c}) events.insert(events.end(), group->events.begin(), group->events.end());
        split->advance({});
        same(*closed, *split);
        require(std::ranges::equal(events, closed->events() | std::views::filter([](const auto& e) {
                    return e.key.phase == Phase::commands;
                })), "each command event belongs to exactly one group");
        split->advance({});
        require(a.slots.at(0).value == stone && b.slots.back().value == stone, "prefix owns copied values");
    });
}

CIRCUIT_TEST("command prefixes preserve weather draws, ticket phases, rejected commands and block reactions") {
    each_engine([](const VersionBundle& bundle, const runtime::EngineFactory& factory) {
        constexpr BlockPos at{15, 0, 2};
        Admissions admit;
        const auto setup = admit({ticket(1, {0, 0}, 1), SetGameRule{"doWeatherCycle", 1}, SetDayTime{90}});
        const auto batch = admit({SetWeather{WeatherKind::rain, 0}, place(at, blocks::dispenser(Direction::east)),
                                  insert(at, 0, items::stone, 1), SetDifficulty{12}, SetWeather{WeatherKind::clear, 0},
                                  place(at.relative(Direction::west), blocks::redstone_block()),
                                  SetWeather{WeatherKind::thunder, 0}, SetDayTime{320}, AddTicket{2, {1, 0}, 0}});
        auto control = factory(bundle, 27, {}, nullptr);
        control->advance(setup);
        const auto start = control->dump();
        for (std::size_t cut = 1; cut <= batch.size(); ++cut) {
            auto closed = factory(bundle, 27, {}, &start);
            auto split = factory(bundle, 27, {}, &start);
            closed->advance(batch);
            const auto before = split->time();
            std::size_t n = 0;
            for (; n < cut; ++n) {
                const auto part = split->apply_command_prefix({batch[n]});
                require(part.target == before + 1 && part.first_root == n && split->time() == before, "reopened clock");
                require(!part.events.empty() && std::ranges::all_of(part.events, [&](const auto& e) {
                    return e.key.phase == Phase::commands && e.key.root == n && e.key.tick == part.target;
                }), "prefix contains only new command events");
                const auto rejects = std::ranges::count(part.events, TraceKind::command_rejected, &TraceRecord::kind);
                require(rejects == (n == 3 ? 1 : 0), "application rejection stays in its own root");
            }
            split->advance(Commands(batch.begin() + cut, batch.end()));
            same(*closed, *split);
            for (int step = 0; step < 6; ++step) {
                closed->advance({});
                split->advance({});
                same(*closed, *split);
            }
        }
    });
}

CIRCUIT_TEST("command prefixes reject unsupported input and prevent an intermediate snapshot") {
    each_engine([](const VersionBundle& bundle, const runtime::EngineFactory& factory) {
        auto closed = factory(bundle, 7, {}, nullptr);
        auto split = factory(bundle, 7, {}, nullptr);
        Admissions admit;
        const auto one = admit({SetDayTime{53}});
        const auto unsupported = admit({SetDayTime{74}, PlayerSneak{first, false}});
        const auto tail = admit({SetDifficulty{1}});
        auto all = one;
        all.insert(all.end(), tail.begin(), tail.end());
        closed->advance(all);
        refuses<std::invalid_argument>([&] { (void)split->apply_command_prefix({}); });
        refuses<std::invalid_argument>([&] { (void)split->apply_command_prefix(unsupported); });
        require(split->time() == 0 && split->events().empty(), "initial refusal leaves the engine idle");
        const auto prefix = split->apply_command_prefix(one);
        require(prefix.target == 1 && prefix.first_root == 0 && split->time() == 0, "first group starts tick one");
        refuses<std::invalid_argument>([&] { (void)split->apply_command_prefix({}); });
        refuses<std::invalid_argument>([&] { split->advance(unsupported); });
        refuses<std::logic_error>([&] { (void)split->dump(); });
        refuses<std::logic_error>([&] { (void)split->events(); });
        refuses<std::logic_error>([&] { (void)split->player(first); });
        refuses<std::logic_error>([&] { (void)split->trace(); });
        refuses<std::logic_error>([&] { (void)split->changes(); });
        refuses<std::logic_error>([&] { (void)split->persistence(); });
        refuses<std::logic_error>([&] { (void)split->light_candidates(); });
        refuses<std::logic_error>([&] { (void)split->column({ow, {0, 0}}); });
        refuses<std::logic_error>([&] { (void)split->block(ow, {}); });
        split->advance(tail);
        same(*closed, *split);
    });
}

template <class Check> void milking(std::uint8_t count, Check check) {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        WorldDump start;
        start.entity_namespace = circuit::entity::Uuid{17, 79};
        start.next_entity_id = 1;
        runtime::EngineOptions options;
        options.overworld_floor_y = -61;
        Admissions admit;
        const auto load = admit({ticket(1, {0, 0}, 0)});
        std::vector<CommandBody> setup{
            PlayerPresence{first, {0.5, -60, 0.5}}, PlayerMode{first, 0},
            SpawnAnimal{AnimalSpecies::cow, {0.5, -60, 1.5}},
            SetPlayerSlot{first, 36, {items::bucket, count}}, PlayerSneak{first, true}};
        if (count == 1) setup.push_back(SetPlayerSlot{first, 37, {items::bucket, 1}});
        const auto join = admit(setup);
        const auto left = admit({PlayerUseAnimal{first, {1}, 0, true}});
        std::vector<CommandBody> next{PlayerUseAnimal{first, {1}, 0, true}};
        if (count == 1) next.insert(next.begin(), PlayerResume{first, 1});
        const auto right = admit(next);
        auto group = left;
        group.insert(group.end(), right.begin(), right.end());

        for (const auto& factory : {circuit::oracle::oracle_engine_factory(), runtime::strict_engine_factory(),
                                    runtime::server_engine_factory()}) {
            auto split = factory(bundle, 41, options, &start);
            split->advance(load);
            split->advance(join);
            const auto loaded = split->dump();
            require(loaded.overworld().entities.size() == 1 && loaded.overworld().entities.front().id == EntityId{1},
                    "stationary cow admitted");
            auto closed = factory(bundle, 41, options, &loaded);
            auto together = factory(bundle, 41, options, &loaded);
            const auto merged = together->apply_command_prefix(group);
            together->advance({});
            closed->advance(group);
            same(*closed, *together);
            const auto one = split->apply_command_prefix(left);
            const auto two = split->apply_command_prefix(right);
            check(one.slots, two.slots, merged.slots);
            require(split->time() == 2 && one.target == 3 && two.target == 3, "passive time still frozen");
            split->advance({});
            same(*closed, *split);
            for (const auto& update : merged.slots)
                require(split->player(first)->slots[update.slot] == update.value, "closed player agrees with the last prefix");
            const auto saved = split->dump();
            auto reopened = factory(bundle, 41, options, &saved);
            split->advance({});
            reopened->advance({});
            require(split->dump() == reopened->dump() && split->events() == reopened->events(), "continue after a closed split tick");
        }
    }
}

using Updates = std::vector<runtime::CommandSlot>;
const ItemStack milk{items::milk_bucket, 1};

CIRCUIT_TEST("command prefixes keep two current-hand cow uses separate in a single player tick") {
    milking(1, [](const Updates& one, const Updates& two, const Updates& merged) {
        require(one == Updates{{first, 36, milk}}, "first hand update");
        require(two == Updates{{first, 37, milk}}, "changed selection takes effect in the open tick");
        require(merged == Updates{{first, 36, milk}, {first, 37, milk}}, "both uses applied exactly once");
    });
}

CIRCUIT_TEST("command prefixes retain the intermediate bucket count only across separate action groups") {
    milking(16, [](const Updates& one, const Updates& two, const Updates& merged) {
        require(one == Updates{{first, 36, {items::bucket, 15}}, {first, 37, milk}}, "first delayed use");
        require(two == Updates{{first, 36, {items::bucket, 14}}, {first, 38, milk}}, "second delayed use");
        require(merged == Updates{{first, 36, {items::bucket, 14}}, {first, 37, milk}, {first, 38, milk}}, "two uses together");
    });
}

CIRCUIT_TEST("entity reservations follow command prefixes without exposing provisional state") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        WorldDump start;
        start.entity_namespace = circuit::entity::Uuid{47, 8};
        start.next_entity_id = 1;
        Admissions admit;
        const auto load = admit({ticket(1, {0, 0}, 0)});
        const auto birth = admit({SpawnAnimal{AnimalSpecies::cow, {0.5, 68, 1.5}}});
        const auto remove = admit({RemoveEntity{{1}}});
        auto group = birth;
        group.insert(group.end(), remove.begin(), remove.end());
        for (const auto& factory : {circuit::oracle::oracle_engine_factory(), runtime::strict_engine_factory(),
                                    runtime::server_engine_factory()}) {
            auto closed = factory(bundle, 13, {}, &start);
            closed->advance(load);
            const auto loaded = closed->dump();
            auto reference = factory(bundle, 13, {}, &loaded);
            reference->advance(birth);
            const auto observed = reference->dump();
            require(observed.overworld().entities.size() == 1, "one recorded animal");
            const auto uuid = observed.overworld().entities.front().uuid;
            // Light candidates depend on the preceding tick's change feed. Match
            // histories both before and after restoring a checkpoint.
            for (const bool restore : {false, true}) {
                if (restore) closed = factory(bundle, 13, {}, &loaded);
                auto split = factory(bundle, 13, {}, restore ? &loaded : &start);
                if (!restore) split->advance(load);
                require(!split->entity_occupied(uuid) && reference->entity_occupied(uuid), "only the live animal has a reservation");
                (void)split->apply_command_prefix(birth);
                require(split->time() == loaded.time && split->entity_occupied(uuid), "a birth reserves the UUID before the tail");
                refuses<std::logic_error>([&] { (void)split->dump(); });
                (void)split->apply_command_prefix(remove);
                require(!split->entity_occupied(uuid), "a later removal frees the UUID");
                split->advance({});
                closed->advance(group);
                same(*closed, *split);
                require(!split->entity_occupied(uuid), "an ephemeral birth leaves no stale reservation");
            }
        }
    }
}
} // namespace

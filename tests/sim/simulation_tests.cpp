// SPDX-License-Identifier: AGPL-3.0-only
// Differential tests: the engine under test (tests/support/engine_under_test.hpp,
// behind runtime::Engine) against the oracle, the specification of strict
// mode, on the 41 fixed scenarios of tests/support/scenarios.hpp, 64 seeded
// random machines, restores and replays: traces, states and change feeds
// plus ordered events and persistence after every tick. The first generation's cases about its
// region-parallel engine (worker counts, region layouts, seeded schedules,
// injected aborts, region merging, its statistics) went with that engine.
#include "../oracle/oracle.hpp"
#include "../support/check.hpp"
#include "../support/engine_run.hpp"
#include "../support/light_reference.hpp"
#include "../support/scenarios.hpp"
#include "../support/saved_ticks.hpp"
#include <cmath>
#include <limits>
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/rng.hpp>
#include <circuit/runtime/engine.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <map>
#include <ranges>
#include <set>
#include <tuple>

using namespace circuit::test;
using circuit::oracle::Oracle;
using circuit::runtime::ChangeFeed;
using circuit::runtime::Engine;
using circuit::runtime::changes_between;

namespace {
const VersionBundle& bundle() { return **BundleRegistry::select_for_simulation("java-1.21.8"); }

struct Inputs {
    std::vector<std::vector<Command>> per_tick; // index t-1
};
Inputs materialize(const Scenario& s) {
    Inputs in;
    Admissions admit;
    for (Tick t = 1; t <= s.ticks; ++t) in.per_tick.push_back(admitted(admit, s, t));
    return in;
}

struct Reference {
    std::vector<std::vector<TraceRecord>> traces;
    std::map<Tick, WorldDump> dumps;
};
Reference run_oracle(const Scenario& s, const Inputs& in, const VersionBundle& b = bundle(), std::optional<std::int64_t> level_random_seed = {}) {
    Reference ref;
    Oracle oracle(b, s.seed, {}, level_random_seed);
    for (Tick t = 1; t <= s.ticks; ++t) {
        const bool checkpoint = t % s.dump_every == 0 || t == s.ticks;
        oracle.advance(in.per_tick[t - 1]);
        ref.traces.push_back(oracle.trace());
        if (checkpoint) ref.dumps[t] = oracle.dump();
    }
    return ref;
}

// Numeric equality accepts opposite signs of zero. The checkpoint bytes
// retain them. Check signs independently of the engine's dirty set after
// first_difference has established matching values, lengths and order.
std::string exact_difference(const WorldDump& a, const WorldDump& b) {
    if (auto diff = first_difference(a, b); !diff.empty()) return diff;
    const auto signs = [](Vec3 v) {
        return std::tuple{std::signbit(v.x), std::signbit(v.y), std::signbit(v.z)};
    };
    if (std::signbit(a.weather.rain_level) != std::signbit(b.weather.rain_level)
        || std::signbit(a.weather.thunder_level) != std::signbit(b.weather.thunder_level))
        return "weather level sign";
    for (std::size_t i = 0; i < a.players.size(); ++i)
        if (std::signbit(a.players[i].xp_progress) != std::signbit(b.players[i].xp_progress))
            return std::format("player {} experience sign", i);
    for (std::size_t i = 0; i < a.levels.size(); ++i) {
        const auto& l = a.levels[i];
        const auto& r = b.levels[i];
        for (std::size_t j = 0; j < l.presences.size(); ++j)
            if (signs(l.presences[j].position) != signs(r.presences[j].position))
                return std::format("{} presence {} position sign", dimension_name(l.dimension), j);
        for (std::size_t j = 0; j < l.entities.size(); ++j) {
            const auto& x = l.entities[j];
            const auto& y = r.entities[j];
            if (signs(x.position) != signs(y.position) || signs(x.velocity) != signs(y.velocity)
                || signs(x.piston_push) != signs(y.piston_push) || std::signbit(x.saved_yaw()) != std::signbit(y.saved_yaw())
                || std::signbit(x.saved_last_dy()) != std::signbit(y.saved_last_dy())
                || std::signbit(x.fall_distance) != std::signbit(y.fall_distance))
                return std::format("{} entity {} floating-point sign", dimension_name(l.dimension), x.id.value);
        }
    }
    return {};
}

// Independently project the oracle trace. Scheduling, random draws, internal
// signal propagation and command block diagnostics stay in the trace only.
std::vector<TraceRecord> expected_events(const std::vector<TraceRecord>& trace) {
    using enum TraceKind;
    constexpr std::array internal{tick_scheduled, tick_executed, chain_truncated, piston_blocked, signal_changed,
                                  level_random_draw, block_executed, command_edited, cart_executed, cart_edited};
    std::vector<TraceRecord> out;
    for (const auto& r : trace)
        if (!std::ranges::contains(internal, r.kind)) out.push_back(r);
    return out;
}

CIRCUIT_TEST("ordered events retain visible records and exclude each diagnostic kind") {
    using enum TraceKind;
    std::vector<TraceRecord> trace;
    for (auto kind : {tick_scheduled, command_applied, tick_executed, chain_truncated, entity_spawned, piston_blocked,
                      signal_changed, level_random_draw, block_executed, command_edited, cart_executed, cart_edited,
                      entity_removed, command_rejected, command_applied})
        trace.push_back({{}, kind, {}, trace.size()});
    const std::vector<TraceRecord> expected{trace[1], trace[4], trace[12], trace[13], trace[14]};
    require(expected_events(trace) == expected, "the reference event sequence");
    require(circuit::runtime::visible_events(trace) == expected, "the runtime event sequence");
}

// Keep only two oracle dumps. Restored engines join the comparison after
// their split, so no tick (including the first after restore) goes unchecked.
std::string compare(const Scenario& s, const Inputs& in, const VersionBundle& b,
                    const circuit::runtime::EngineFactory& factory = engine_under_test(), bool restore = false) {
    Oracle oracle(b, s.seed);
    auto before = oracle.dump();
    std::vector<std::pair<Tick, std::unique_ptr<Engine>>> engines;
    engines.emplace_back(0, factory(b, s.seed, {}, nullptr));
    for (Tick t = 1; t <= s.ticks; ++t) {
        const auto& commands = in.per_tick[t - 1];
        oracle.advance(commands);
        auto after = oracle.dump();
        const auto feed = changes_between(before, after);
        const auto events = expected_events(oracle.trace());
        const auto dirty = circuit::runtime::persistence_between(before, after);
        for (auto& [split, engine] : engines) {
            engine->advance(commands);
            if (const auto at = first_divergence(engine->trace(), oracle.trace())) {
                const auto show = [&](const auto& v) { return *at < v.size() ? describe(v[*at]) : std::string("<end>"); };
                return std::format("{} {} split {} tick {} trace record {}: engine {} | oracle {}", b.id, s.name, split, t,
                                   *at, show(engine->trace()), show(oracle.trace()));
            }
            const auto diff = exact_difference(engine->dump(), after);
            if (!diff.empty()) return std::format("{} {} split {} tick {} state: {}", b.id, s.name, split, t, diff);
            if (engine->changes() != feed)
                return std::format("{} {} split {} tick {}: the change feed differs", b.id, s.name, split, t);
            if (engine->events() != events)
                return std::format("{} {} split {} tick {}: ordered events differ", b.id, s.name, split, t);
            if (engine->persistence() != dirty)
                return std::format("{} {} split {} tick {}: persistence differs", b.id, s.name, split, t);
        }
        if (restore && (t == 1 || t == s.ticks / 3 || t == 2 * s.ticks / 3 || t == s.ticks - 1)) {
            const auto saved = engines.front().second->dump();
            const auto opened = round_trip({std::string(b.id), std::string(b.rules->id), s.seed, saved, {}});
            auto restored = factory(b, s.seed, {}, &opened.state);
            if (auto diff = exact_difference(restored->dump(), saved); !diff.empty())
                return std::format("{} {}: restored state at {}: {}", b.id, s.name, t, diff);
            engines.emplace_back(t, std::move(restored));
        }
        before = std::move(after);
    }
    return {};
}

// Every command in one level.
Scenario in_level(Scenario s, DimensionId level) {
    auto inputs = s.inputs;
    s.levels = [inputs, level](Tick t) { return std::vector<DimensionId>(inputs(t).size(), level); };
    s.name += std::format("@{}", dimension_name(level));
    return s;
}

// Scenarios in several levels, raised so that every position is inside the
// Nether and the End (y from 0).
std::vector<Scenario> level_scenarios() {
    const auto drops = raised(drops_scenario(), 8);
    return {in_levels(drops, DimensionId::overworld, drops, DimensionId::the_nether),
            in_levels(raised(hopper_scenario(), 8), DimensionId::overworld, raised(clock_scenario(), 8), DimensionId::the_end),
            in_levels(raised(piston_chain_scenario(), 8), DimensionId::the_nether, raised(comparator_chest_scenario(), 8),
                      DimensionId::the_end)};
}

// A level's state without its entities. Entity ids count over all levels,
// as in the target versions, and a resting item moves only when its tick
// count plus its id is a multiple of 4: beside another level that spawns
// entities, a level's items move, and so merge, at other times. Where they
// spawn, and with which velocity, is in the records (level_records).
LevelDump without_entities(LevelDump l) {
    l.entities.clear();
    return l;
}

// The records of one level that name no entity id, without their order keys.
std::vector<std::tuple<TraceKind, BlockPos, std::uint64_t, std::uint64_t, std::uint64_t>> level_records(
    const std::vector<std::vector<TraceRecord>>& traces, DimensionId level) {
    std::vector<std::tuple<TraceKind, BlockPos, std::uint64_t, std::uint64_t, std::uint64_t>> out;
    for (const auto& tick : traces)
        for (const auto& r : tick) {
            if (r.dimension != level) continue;
            switch (r.kind) {
            case TraceKind::block_changed: case TraceKind::tick_scheduled: case TraceKind::tick_executed:
            case TraceKind::block_event_queued: case TraceKind::block_event_executed: case TraceKind::chunk_loaded:
            case TraceKind::chunk_unloaded: case TraceKind::chunk_level_changed: case TraceKind::inventory_changed:
            case TraceKind::signal_changed: case TraceKind::piston_blocked:
                out.emplace_back(r.kind, r.pos, r.a, r.b, r.c);
                break;
            default: break;
            }
        }
    return out;
}

// Alter one result on a chosen tick. A bad projection can still have
// the right trace and dump. A bad dump can have the right projections.
enum class Fault { command, changes, events, persistence, zero_sign };
class FaultyEngine final : public Engine {
public:
    FaultyEngine(std::unique_ptr<Engine> inner, Tick drop_at, Fault fault = Fault::command)
        : inner_(std::move(inner)), drop_at_(drop_at), fault_(fault) {}
    void advance(const std::vector<Command>& commands) override {
        auto kept = commands;
        if (fault_ == Fault::command && inner_->time() + 1 == drop_at_ && !kept.empty()) kept.pop_back();
        inner_->advance(kept);
    }
    Tick time() const override { return inner_->time(); }
    circuit::runtime::Globals globals() const override { return inner_->globals(); }
    const circuit::gameplay::MapData* map(std::int32_t id) const override { return inner_->map(id); }
    const std::vector<TraceRecord>& trace() const override { return inner_->trace(); }
    WorldDump dump() const override {
        auto state = inner_->dump();
        if (fault_ == Fault::zero_sign && time() == drop_at_) {
            auto& x = state.levels.at(0).presences.at(0).position.x;
            require(x == 0.0, "the test needs a zero coordinate");
            x = -x;
        }
        return state;
    }
    const ChangeFeed& changes() const override {
        static const ChangeFeed empty;
        return fault_ == Fault::changes && time() == drop_at_ ? empty : inner_->changes();
    }
    const std::vector<TraceRecord>& events() const override {
        static const std::vector<TraceRecord> empty;
        return fault_ == Fault::events && time() == drop_at_ ? empty : inner_->events();
    }
    const circuit::runtime::PersistenceChanges& persistence() const override {
        static const circuit::runtime::PersistenceChanges empty;
        return fault_ == Fault::persistence && time() == drop_at_ ? empty : inner_->persistence();
    }
    const std::vector<ChunkKey>& light_candidates() const override { return inner_->light_candidates(); }
    std::optional<circuit::runtime::ColumnSnapshot> column(ChunkKey key) const override { return inner_->column(key); }
    std::optional<circuit::gameplay::Motion> piston_motion_at_start(DimensionId level, BlockPos pos) const override {
        return inner_->piston_motion_at_start(level, pos);
    }
    circuit::contracts::Result<BlockState> block(DimensionId level, BlockPos pos) const override { return inner_->block(level, pos); }
    circuit::contracts::Result<std::optional<circuit::gameplay::BlockEntity>> block_entity(DimensionId level, BlockPos pos) const override {
        return inner_->block_entity(level, pos);
    }
    std::optional<circuit::gameplay::Entity> entity(DimensionId level, EntityId id) const override { return inner_->entity(level, id); }
    std::pair<std::uint8_t, std::uint8_t> light(DimensionId level, BlockPos pos) const override { return inner_->light(level, pos); }

private:
    std::unique_ptr<Engine> inner_;
    Tick drop_at_;
    Fault fault_;
};

// The 41 fixed scenarios of the first generation's simulation_tests
// (pre-refactor:tests/sim/scenarios.hpp, all_scenarios()), by name.
const std::vector<std::string> first_generation_scenarios{
    "vertical_slice", "observer_clocks", "pistons", "hoppers_and_items", "water_corner", "wheat_observers",
    "many_machines", "tickets", "piston_chains", "comparators_and_double_chests", "piston_pulses", "drops_and_pushes",
    "observed_pistons", "transient_heads", "registry_blocks", "chunk_levels", "crop_light", "falling_blocks",
    "primed_tnt", "projectiles", "vehicles", "torches_buttons", "plates_targets", "doors", "honey", "push_classes",
    "daylight", "note_blocks", "rails", "minecart_rails", "minecart_meeting", "detector_rails", "coral_fans",
    "dispensers", "tnt_duper", "flying_engine", "item_sorter", "lava_water", "waterlogged", "fire", "snow"};

} // namespace

int main() {
    Suite suite("simulation_tests");
    const auto scenarios = all_scenarios();
    std::vector<Inputs> inputs;
    for (const auto& s : scenarios) inputs.push_back(materialize(s));
    // The oracle's run of a scenario, made when a case first needs it, so
    // that a shard runs only the oracle runs of its own cases.
    std::vector<std::optional<Reference>> reference_cache(scenarios.size());
    const auto reference_of = [&](std::size_t i) -> const Reference& {
        if (!reference_cache[i]) reference_cache[i] = run_oracle(scenarios[i], inputs[i]);
        return *reference_cache[i];
    };

    suite.run("the scenario list is the first generation's", [&] {
        std::vector<std::string> names;
        for (const auto& s : scenarios) names.push_back(s.name);
        std::string listed;
        for (const auto& n : names) listed += std::format(" \"{}\",", n);
        require(names.size() == 41 && names == first_generation_scenarios,
                std::format("{} scenarios; the list must keep every scenario of pre-refactor, by name:{}", names.size(), listed));
    });

    // Keep the original input on 1.21.8. On 1.21.4 name items in its
    // component protocol and omit the fire rule that did not exist yet.
    for (const auto id : {"java-1.21.8", "java-1.21.4"}) {
        const auto* version = *BundleRegistry::select_for_simulation(id);
        for (std::size_t i = 0; i < scenarios.size(); ++i)
            suite.run(std::format("scenario {} matches the oracle and continues after restores ({})", scenarios[i].name, id),
                      [&, i, version] {
                auto s = scenarios[i];
                if (s.name == "registry_blocks") s = registry_block_scenario(version->protocol);
                if (s.name == "fire") s = fire_scenario(version->schema.game_rule("allowFireTicksAwayFromPlayer") != nullptr);
                EngineRun run;
                const auto diff = compare(s, materialize(s), *version, run.factory(), true);
                require(diff.empty(), diff);
                run.finish(s.name);
            });
    }

    suite.run("an engine that differs from the oracle is caught", [&] {
        // The comparison itself: an engine that leaves out one command must fail it.
        const auto& s = scenarios[0];
        Tick with_commands = 0;
        for (Tick t = 1; t <= s.ticks && !with_commands; ++t)
            if (!inputs[0].per_tick[t - 1].empty()) with_commands = t;
        require(with_commands > 0, "the scenario has commands");
        const auto inner = engine_under_test();
        const circuit::runtime::EngineFactory dropping = [&](const VersionBundle& b, std::uint64_t seed, const circuit::runtime::EngineOptions& o,
                                                            const WorldDump* state) -> std::unique_ptr<Engine> {
            return std::make_unique<FaultyEngine>(inner(b, seed, o, state), with_commands);
        };
        const auto diff = compare(s, inputs[0], bundle(), dropping);
        require(!diff.empty(), "a dropped command went unnoticed");
        std::cout << "  caught: " << diff.substr(0, 120) << "\n";
    });

    suite.run("incorrect state bits or missing outputs between checkpoints are caught", [&] {
        constexpr Tick tick = 2;
        const Scenario s{"output_check", 7, 3, [](Tick t) -> std::vector<CommandBody> {
            if (t == 1) return {ticket(1, {0, 0}, 0), PlayerPresence{{7, 1}, {0.0, 5, 3}}};
            if (t == 2) return {place({2, 1, 2}, blocks::stone()), place({2, 1, 2}, blocks::air())};
            return {};
        }};
        require(tick < s.ticks && tick % s.dump_every != 0, "fault must be between checkpoints");
        const auto inner = engine_under_test();
        const auto check_fault = [&](Fault fault, std::string_view expected) {
            const circuit::runtime::EngineFactory broken = [&](const auto& b, auto seed, const auto& options, const auto* state) {
                return std::make_unique<FaultyEngine>(inner(b, seed, options, state), tick, fault);
            };
            for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
                const auto& version = **BundleRegistry::select_for_simulation(id);
                const auto diff = compare(s, materialize(s), version, broken);
                require(diff.contains("tick 2") && diff.contains(expected),
                        std::format("{} missed {} at tick 2: {}", id, expected, diff));
            }
        };
        check_fault(Fault::events, "ordered events");
        check_fault(Fault::persistence, "persistence");
        check_fault(Fault::zero_sign, "presence");
    });

    suite.run("a missing change feed between checkpoints is caught", [&] {
        const auto& s = scenarios.front();
        const Tick tick = 2;
        require(tick < s.ticks && tick % s.dump_every != 0, "fault must be between checkpoints");
        const auto inner = engine_under_test();
        const circuit::runtime::EngineFactory broken = [&](const auto& b, auto seed, const auto& options, const auto* state) {
            return std::make_unique<FaultyEngine>(inner(b, seed, options, state), tick, Fault::changes);
        };
        const auto diff = compare(s, inputs.front(), bundle(), broken);
        require(diff.contains("tick 2") && diff.contains("change feed"), "missing feed went unnoticed: " + diff);
    });

    suite.run("references are non-trivial", [&] {
        for (std::size_t i = 0; i < scenarios.size(); ++i) {
            std::size_t records = 0, changes = 0;
            for (const auto& t : reference_of(i).traces) {
                records += t.size();
                changes += of_kind(t, TraceKind::block_changed).size();
            }
            const auto& last = reference_of(i).dumps.rbegin()->second;
            std::cout << std::format("  {}: {} trace records, {} block changes, {} blocks, {} entities\n",
                                     scenarios[i].name, records, changes, last.overworld().blocks.size(), last.overworld().entities.size());
            require(changes > 20 && !last.overworld().blocks.empty(), scenarios[i].name);
        }
    });

    suite.run("scenarios exercise cross-chunk entities", [&] {
        std::size_t migrations = 0, pickups = 0;
        for (const auto& t : reference_of(3).traces) {
            migrations += of_kind(t, TraceKind::entity_changed_chunk).size();
            for (const auto& r : of_kind(t, TraceKind::entity_removed))
                pickups += r.b == static_cast<std::uint64_t>(RemovalReason::picked_up);
        }
        require(migrations > 3 && pickups > 3, std::format("migrations {} pickups {}", migrations, pickups));
    });

    suite.run("block events queue events in the same phase", [&] {
        // Events queued while the block-event phase drains run in that phase; the
        // runtime must rebuild their global order from per-region queues.
        std::size_t chained = 0;
        for (const auto& t : reference_of(8).traces)
            for (const auto& r : of_kind(t, TraceKind::block_event_queued)) chained += r.key.phase == Phase::block_events;
        require(chained >= 50, std::format("events queued during the block-event phase: {}", chained));
    });

    suite.run("comparators and double chests are exercised", [&] {
        std::size_t signals = 0, inventory = 0, chest_types = 0;
        for (const auto& t : reference_of(9).traces) {
            signals += of_kind(t, TraceKind::signal_changed).size();
            inventory += of_kind(t, TraceKind::inventory_changed).size();
            for (const auto& r : of_kind(t, TraceKind::block_changed))
                chest_types += BlockState::decode(static_cast<std::uint32_t>(r.b)).value().is(BlockType::chest);
        }
        require(signals >= 10 && inventory >= 100 && chest_types >= 3,
                std::format("signals {} inventory {} chest states {}", signals, inventory, chest_types));
    });

    suite.run("observers fire on piston writes across the edge", [&] {
        std::size_t fired = 0;
        for (const auto& t : reference_of(12).traces)
            for (const auto& r : of_kind(t, TraceKind::tick_executed))
                fired += r.pos == BlockPos{16, 1, 0} || r.pos == BlockPos{15, 0, 1} || r.pos == BlockPos{16, 0, 13};
        require(scenarios[12].name == "observed_pistons" && fired >= 20, std::format("{} observer ticks", fired));
    });

    suite.run("piston pulses drop, pull and destroy", [&] {
        std::size_t moving = 0, executed = 0;
        for (const auto& t : reference_of(10).traces) {
            executed += of_kind(t, TraceKind::block_event_executed).size();
            for (const auto& r : of_kind(t, TraceKind::block_changed))
                moving += BlockState::decode(static_cast<std::uint32_t>(r.b)).value().is(BlockType::moving_piston);
        }
        require(moving >= 60 && executed >= 40, std::format("moving pistons {} events {}", moving, executed));
    });

    suite.run("drops spawn in parallel phases and items cross edges", [&] {
        std::size_t parallel_spawns = 0, pushed_across = 0;
        for (const auto& t : reference_of(11).traces) {
            for (const auto& r : of_kind(t, TraceKind::entity_spawned)) parallel_spawns += r.key.phase == Phase::block_events;
            for (const auto& r : of_kind(t, TraceKind::entity_changed_chunk)) pushed_across += r.key.phase == Phase::block_entities;
        }
        require(parallel_spawns >= 60 && pushed_across >= 25,
                std::format("drops in block events {}, pushes across edges {}", parallel_spawns, pushed_across));
    });

    suite.run("oracle is deterministic", [&] {
        for (std::size_t i = 0; i < scenarios.size(); ++i) {
            const auto again = run_oracle(scenarios[i], inputs[i]);
            require(again.traces == reference_of(i).traces && again.dumps == reference_of(i).dumps, scenarios[i].name);
        }
    });

    suite.run("replay record reproduces the run", [&] {
        const auto& s = scenarios[2];
        ReplayLog log{"java-1.21.8", std::string(bundle().rules->id), s.seed, {}, std::string(bundle().rules->block_registry)};
        for (Tick t = 1; t <= s.ticks; ++t) log.ticks.push_back({t, inputs[2].per_tick[t - 1]});
        const auto bytes = encode_replay(log);
        require(bytes.has_value(), "encode");
        const auto decoded = decode_replay(*bytes);
        require(decoded.has_value() && *decoded == log, "decode");
        const auto replay_bundle = BundleRegistry::select_for_simulation(decoded->bundle_id);
        require(replay_bundle.has_value() && check_replay_rules(*decoded, **replay_bundle).has_value(), "bundle and rules from record");
        auto engine = make_engine(**replay_bundle, decoded->seed);
        for (const auto& t : decoded->ticks) engine->advance(t.commands);
        require(exact_difference(engine->dump(), reference_of(2).dumps.at(s.ticks)).empty(), "replayed final state");
    });

    suite.run("transient heads consume block-entity creation order", [&] {
        // Hand-derived: the first piston's head is created (0), the second piston
        // moves the power source (1) and creates its head (2), then the first
        // piston retracts, removing its head and moving its base (3). Four
        // creation values are consumed; three block entities survive.
        const std::vector<CommandBody> build{place({0, 0, 0}, blocks::piston(D::east)),
                                             place({-1, 0, -1}, blocks::piston(D::east)),
                                             place({0, 0, -1}, blocks::redstone_block()),
                                             place({-1, 0, -2}, blocks::redstone_block())};
        {
            auto engine = make_engine(bundle(), 0);
            Oracle oracle(bundle(), 0);
            Admissions admit;
            for (Tick t = 1; t <= 6; ++t) {
                const auto commands = admit(t == 1 ? std::vector<CommandBody>{ticket(1, {0, 0}, 1)}
                                                   : t == 2 ? build : std::vector<CommandBody>{});
                engine->advance(commands);
                oracle.advance(commands);
                const auto dump = engine->dump();
                require(!first_divergence(engine->trace(), oracle.trace()) && exact_difference(dump, oracle.dump()).empty(),
                        std::format("tick {} matches the oracle", t));
                if (t == 2)
                    require(dump.overworld().next_block_entity_order == 4 && dump.overworld().block_entities.size() == 3,
                            std::format("order {} with {} block entities", dump.overworld().next_block_entity_order,
                                        dump.overworld().block_entities.size()));
            }
        }
    });

    // Bounded exploration: random placements of redstone components, pistons,
    // slime, hoppers, chests and stone around the chunk corner at (0, 0),
    // compared with the oracle after every tick. 64 seeds, in 8 cases of 8.
    for (const auto id : {"java-1.21.8", "java-1.21.4"})
      for (unsigned batch = 0; batch < 8; ++batch)
      suite.run(std::format("seeded random machines {} to {} match the oracle ({})", batch * 8 + 1, batch * 8 + 8, id), [batch, id] {
        const auto& b = **BundleRegistry::select_for_simulation(id);
        for (unsigned seed = batch * 8 + 1; seed <= batch * 8 + 8; ++seed) {
            circuit::gameplay::Rng rng(seed);
            EngineRun run;
            auto engine = run.factory()(b, seed, {}, nullptr);
            Oracle oracle(b, seed);
            auto before = oracle.dump();
            Admissions admit;
            for (Tick t = 1; t <= 60; ++t) {
                std::vector<CommandBody> bodies;
                if (t == 1) {
                    bodies.push_back(ticket(1, {0, 0}, 1));
                    bodies.push_back(SetGameRule{"randomTickSpeed", 0});
                }
                for (unsigned j = 0; t > 1 && j < (t == 2 ? 150u : 8u); ++j) {
                    const BlockPos p{static_cast<std::int32_t>(rng.bounded(14)) - 7, static_cast<std::int32_t>(rng.bounded(3)),
                                     static_cast<std::int32_t>(rng.bounded(14)) - 7};
                    const auto d = horizontal_directions[rng.bounded(4)];
                    BlockState s;
                    switch (rng.bounded(15)) {
                    case 0: s = blocks::piston(d); break;
                    case 1: s = blocks::piston(d, true); break;
                    case 2: s = blocks::slime(); break;
                    case 3: s = blocks::observer(d); break;
                    case 4: s = blocks::wire(); break;
                    case 5: s = blocks::repeater(d, static_cast<std::uint8_t>(1 + rng.bounded(4))); break;
                    case 6: s = blocks::redstone_block(); break;
                    case 7: s = blocks::lever(rng.bounded(2) == 1); break;
                    case 8: s = blocks::stone(); break;
                    case 9: s = blocks::hopper(d); break;
                    case 10: s = blocks::comparator(d); break;
                    case 11: s = blocks::chest(d); break;
                    case 12: s = blocks::lamp(); break;
                    default: s = blocks::air(); break;
                    }
                    bodies.push_back(place(p, s));
                }
                const auto commands = admit(std::move(bodies));
                engine->advance(commands);
                oracle.advance(commands);
                const auto at = first_divergence(engine->trace(), oracle.trace());
                auto after = oracle.dump();
                require(engine->changes() == changes_between(before, after), std::format("seed {} tick {} change feed", seed, t));
                require(engine->events() == expected_events(oracle.trace()),
                        std::format("seed {} tick {} ordered events", seed, t));
                require(engine->persistence() == circuit::runtime::persistence_between(before, after),
                        std::format("seed {} tick {} persistence", seed, t));
                const auto diff = exact_difference(engine->dump(), after);
                before = std::move(after);
                require(!at && diff.empty(),
                        std::format("seed {} tick {}: {}{}", seed, t, diff,
                                    at && *at < engine->trace().size() ? " trace " + describe(engine->trace()[*at]) : ""));
            }
            run.finish("random_machine");
        }
    });

    suite.run("out-of-range inputs are rejected on both executors", [&] {
        const double top = static_cast<double>(bundle().world.min_y + bundle().world.height);
        const double border = world_border, huge = 1e300, nan = std::nan("");
        const auto spawn = [](double x, double y, double z) -> CommandBody { return SpawnItem{{x, y, z}, {}, {items::stone, 1}}; };
        const std::vector<CommandBody> invalid{
            spawn(4294967296.0, 1.0, 0.0), // would alias block (0, 1, 0)
            spawn(0, -huge, 0), spawn(0, huge, 0), spawn(-huge, 0, 0), spawn(huge, 0, 0), spawn(0, 0, -huge), spawn(0, 0, huge),
            spawn(nan, 0, 0), spawn(0, nan, 0), spawn(0, 0, std::numeric_limits<double>::infinity()), spawn(border, 0, 0),
            spawn(std::nextafter(-border, -huge), 0, 0), spawn(0, 0, border), spawn(0, 0, std::nextafter(-border, -huge)), spawn(0, top, 0),
            spawn(0, std::nextafter(static_cast<double>(bundle().world.min_y), -huge), 0),
            ticket(2, {INT32_MIN, 0}, 0), ticket(3, {INT32_MAX, 0}, 0), ticket(4, {0, INT32_MIN}, 8),
            ticket(5, {0, INT32_MAX}, 8)};
        auto engine = make_engine(bundle(), 1);
        Oracle oracle(bundle(), 1);
        Admissions admit;
        for (const auto& bodies : {std::vector<CommandBody>{ticket(1, {0, 0}, 0)}, invalid}) {
            const auto commands = admit(bodies);
            engine->advance(commands);
            oracle.advance(commands);
        }
        for (const auto* trace : {&engine->trace(), &oracle.trace()}) {
            const auto rejected = of_kind(*trace, TraceKind::command_rejected);
            require(rejected.size() == invalid.size(), std::format("{} of {} rejected", rejected.size(), invalid.size()));
            for (const auto& r : rejected)
                require(r.b == static_cast<std::uint64_t>(ErrorCode::out_of_bounds), "rejected as out of bounds");
        }
        const auto dump = engine->dump();
        require(dump.overworld().entities.empty() && dump.tickets.size() == 1 && exact_difference(dump, oracle.dump()).empty(), "no effect on either executor");
    });

    suite.run("query views and failure handling", [&] {
        auto engine = make_engine(bundle(), 1);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 0)}));
        engine->advance(admit({place({1, 2, 3}, blocks::stone()), place({4, 0, 4}, blocks::chest()),
                              SpawnItem{at_block(8.5, 3, 8.5), {}, {items::stone, 1}}}));
        constexpr auto ow = DimensionId::overworld, nether = DimensionId::the_nether;
        require(engine->time() == 2 && engine->block(ow, {1, 2, 3}).value() == blocks::stone(), "queries read the last tick's state");
        require(engine->block(ow, {100, 0, 0}).error() == ErrorCode::unloaded_chunk, "unloaded");
        require(engine->block(ow, {0, 999, 0}).error() == ErrorCode::out_of_bounds, "height");
        require(engine->block(nether, {1, 2, 3}).error() == ErrorCode::unloaded_chunk, "the same position in another level");
        require(engine->block_entity(ow, {4, 0, 4}).value().has_value(), "block entity copy");
        require(!engine->block_entity(ow, {1, 2, 3}).value().has_value(), "no block entity");
        require(engine->entity(ow, EntityId{1}).has_value() && !engine->entity(nether, EntityId{1}).has_value(),
                "entity copy, in its level only");
        const auto& feed = engine->changes();
        require(std::ranges::find(feed.blocks, ChangeFeed::Block{ow, {1, 2, 3}, blocks::stone()}) != feed.blocks.end()
                    && std::ranges::find(feed.block_entities, std::pair{ow, BlockPos{4, 0, 4}}) != feed.block_entities.end()
                    && std::ranges::find(feed.entities, std::pair{ow, EntityId{1}}) != feed.entities.end(),
                "the change feed names the placed blocks, the chest and the item");
        engine->advance(admit({place({1, 2, 3}, blocks::air())}));
        require(engine->block(ow, {1, 2, 3}).value() == blocks::air(), "queries follow the next tick");
        require(std::ranges::find(engine->changes().blocks, ChangeFeed::Block{ow, {1, 2, 3}, blocks::air()}) != engine->changes().blocks.end()
                    && std::ranges::find(engine->changes().block_entities, std::pair{ow, BlockPos{4, 0, 4}}) == engine->changes().block_entities.end(),
                "the next feed names the removed block and not the unchanged chest");

        bool rejected = false;
        try {
            auto e = make_engine(**BundleRegistry::find("java-1.20.4"), 1);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        require(rejected, "candidate without rules cannot run");

        auto limited = bundle();
        limited.limits.max_block_events_per_tick = 1;
        auto small = make_engine(limited, 1);
        Admissions a2;
        small->advance(a2({ticket(1, {0, 0}, 1)}));
        small->advance(a2({place({0, 0, 0}, blocks::piston(D::north)), place({20, 0, 0}, blocks::piston(D::north))}));
        bool failed = false;
        try {
            small->advance(a2({place({1, 0, 0}, blocks::redstone_block()), place({21, 0, 0}, blocks::redstone_block())}));
        } catch (const std::runtime_error&) {
            failed = true;
        }
        bool refused = false;
        try { small->advance({}); } catch (const std::logic_error&) { refused = true; }
        require(failed && refused, "capacity failure is explicit and final");
    });

    suite.run("levels keep identical coordinates apart", [&] {
        const auto all = level_scenarios();
        for (const auto& s : all) {
            const auto in = materialize(s);
            const auto ref = run_oracle(s, in);
            // The engine under test matches the oracle.
            const auto diff = compare(s, in, bundle());
            require(diff.empty(), diff);
            const auto& last = ref.dumps.rbegin()->second;
            require(last.levels.size() == 2, std::format("{}: two levels hold state", s.name));
        }
        // Each level of the two-level run is the one-level run of its
        // scenario: columns, blocks, block entities, scheduled ticks, block
        // events and the per-level counters exactly, and the same records.
        const auto drops = raised(drops_scenario(), 8);
        const auto both = in_levels(drops, DimensionId::overworld, drops, DimensionId::the_nether);
        const auto both_ref = run_oracle(both, materialize(both));
        for (const auto level : {DimensionId::overworld, DimensionId::the_nether}) {
            const auto alone = in_level(drops, level);
            const auto alone_ref = run_oracle(alone, materialize(alone));
            for (const auto& [t, dump] : alone_ref.dumps) {
                const auto a = without_entities(both_ref.dumps.at(t).level(level));
                const auto b = without_entities(dump.level(level));
                require(a == b, std::format("{} at {}: the level alone and beside the other agree", dimension_name(level), t));
            }
            require(level_records(both_ref.traces, level) == level_records(alone_ref.traces, level),
                    std::format("{}: the same records", dimension_name(level)));
        }
        // Each level draws from its own random sequence, which places the
        // drops: the two sequences differ.
        for (const auto& [t, dump] : both_ref.dumps)
            require(dump.overworld().random != dump.level(DimensionId::the_nether).random, std::format("separate random sequences at {}", t));
        // Started from the same seed, the same machines at the same
        // coordinates behave the same in both levels, and spawn the same
        // items at the same places with the same velocities.
        const auto same_seed = run_oracle(both, materialize(both), bundle(), 0);
        for (const auto& [t, dump] : same_seed.dumps) {
            auto nether = without_entities(dump.level(DimensionId::the_nether));
            nether.dimension = DimensionId::overworld;
            require(nether == without_entities(dump.level(DimensionId::overworld)), std::format("mirror at {}", t));
        }
        require(level_records(same_seed.traces, DimensionId::overworld) == level_records(same_seed.traces, DimensionId::the_nether),
                "mirrored records");
        // Entity ids are counted over all levels: in each tick the overworld's
        // spawns come first, then the Nether's.
        const auto& last = both_ref.dumps.rbegin()->second;
        require(!last.overworld().entities.empty() && last.next_entity_id > 2 * last.overworld().entities.size(), "ids shared");
        // Random ticks draw from each level's own stream.
        const auto wheat = raised(wheat_scenario(), 8);
        const auto grown = in_levels(wheat, DimensionId::overworld, wheat, DimensionId::the_nether);
        const auto grown_ref = run_oracle(grown, materialize(grown));
        const auto& end = grown_ref.dumps.rbegin()->second;
        require(end.overworld().blocks != end.level(DimensionId::the_nether).blocks, "wheat grows independently in each level");
        const auto grown_diff = compare(grown, materialize(grown), bundle());
        require(grown_diff.empty(), grown_diff);
    });

    suite.run("blocks fall across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("falling_blocks"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the falling block scenario");
        const auto& ref = reference_of(index);
        std::size_t falling = 0, items = 0;
        for (const auto& trace : ref.traces)
            for (const auto& r : trace)
                if (r.kind == TraceKind::entity_spawned)
                    ++(r.c == static_cast<std::uint64_t>(circuit::gameplay::EntityKind::falling_block) ? falling : items);
        require(falling >= 30 && items >= 4, std::format("{} falling blocks, {} dropped items", falling, items));
        const auto& end = ref.dumps.rbegin()->second;
        require(state_at(end, {12, 0, 6}) == registry_block("white_concrete") && state_at(end, {20, 1, 6}) == registry_block("gravel"),
                "powder in water became concrete; gravel landed on the hopper");
    });

    suite.run("TNT is primed and explodes across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("primed_tnt"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the TNT scenario");
        const auto& ref = reference_of(index);
        std::size_t primed = 0, explosions = 0, destroyed = 0;
        for (const auto& trace : ref.traces)
            for (const auto& r : trace) {
                if (r.kind == TraceKind::entity_spawned && r.c == static_cast<std::uint64_t>(circuit::gameplay::EntityKind::primed_tnt)) ++primed;
                if (r.kind == TraceKind::explosion) ++explosions;
                if (r.kind == TraceKind::entity_removed && r.b == static_cast<std::uint64_t>(circuit::gameplay::RemovalReason::exploded))
                    ++destroyed;
            }
        // Explosions break the dust line, the piston and the floor around
        // them and destroy the items they drop; what later rounds can still
        // prime by redstone, and what explosions prime, decide the counts.
        // (Since a removed head takes its base, the piston goes with the
        // first explosion that reaches its head.) Random ticks at the default
        // speed draw from the same level random as the explosions.
        require(primed == 14 && explosions == 13 && destroyed == 30,
                std::format("{} primed, {} explosions, {} entities exploded or destroyed", primed, explosions, destroyed));
    });

    suite.run("arrows and snowballs fly across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("projectiles"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the projectile scenario");
        const auto& ref = reference_of(index);
        std::size_t arrows = 0, primed = 0, crossed = 0;
        for (const auto& trace : ref.traces)
            for (const auto& r : trace) {
                if (r.kind == TraceKind::entity_spawned && r.c == static_cast<std::uint64_t>(circuit::gameplay::EntityKind::arrow)) ++arrows;
                if (r.kind == TraceKind::entity_spawned && r.c == static_cast<std::uint64_t>(circuit::gameplay::EntityKind::primed_tnt)) ++primed;
                if (r.kind == TraceKind::entity_changed_chunk) ++crossed;
            }
        require(arrows == 30 && primed == 6 && crossed >= 24, std::format("{} arrows, {} primed, {} chunk changes", arrows, primed, crossed));
    });

    suite.run("boats and minecarts move across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("vehicles"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the vehicle scenario");
        const auto& ref = reference_of(index);
        std::size_t crossed = 0;
        for (const auto& trace : ref.traces)
            for (const auto& r : trace)
                if (r.kind == TraceKind::entity_changed_chunk) ++crossed;
        const auto& end = ref.dumps.rbegin()->second;
        const auto vehicles = std::ranges::count_if(end.overworld().entities, [](const auto& e) {
            return e.kind == circuit::gameplay::EntityKind::boat || e.kind == circuit::gameplay::EntityKind::minecart;
        });
        // Four vehicles a round, three rounds; nothing removes them.
        require(crossed >= 4 && vehicles == 12, std::format("{} chunk changes, {} vehicles", crossed, vehicles));
    });

    suite.run("torches burn out and arrows press buttons across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("torches_buttons"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the torch and button scenario");
        const auto& ref = reference_of(index);
        std::vector<Tick> relit;
        std::size_t arrow_presses = 0, releases = 0;
        for (const auto& trace : ref.traces)
            for (const auto& r : of_kind(trace, TraceKind::block_changed)) {
                const auto next = BlockState::decode(static_cast<std::uint32_t>(r.b)).value();
                if (r.pos == BlockPos{16, 0, 0} && next.is(BlockType::redstone_wall_torch) && next.flag()) relit.push_back(r.key.tick);
                if (r.pos == BlockPos{16, 1, -2} && next.is(BlockType::button))
                    (next.flag() && r.key.phase == Phase::entities ? arrow_presses : releases) += 1;
            }
        Tick longest = 0;
        for (std::size_t i = 1; i < relit.size(); ++i) longest = std::max(longest, relit[i] - relit[i - 1]);
        // Turned off every 8 ticks, the torch burns out on its eighth
        // turn-off and relights 160 ticks later.
        require(relit.size() > 10 && longest >= 160 && longest < 170, std::format("{} relights, longest gap {}", relit.size(), longest));
        require(arrow_presses == 3, std::format("{} buttons pressed by arrows", arrow_presses));
        bool kept = false;
        for (const auto& [t, d] : ref.dumps) kept = kept || !d.overworld().turn_offs.empty();
        require(kept, "turn-offs are world state");
    });

    suite.run("plates and targets sense entities across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("plates_targets"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the plate and target scenario");
        const auto& ref = reference_of(index);
        std::size_t wooden = 0, light_max = 0, heavy_max = 0, targets = 0;
        for (const auto& trace : ref.traces)
            for (const auto& r : of_kind(trace, TraceKind::block_changed)) {
                const auto next = BlockState::decode(static_cast<std::uint32_t>(r.b)).value();
                if (r.pos == BlockPos{16, 0, 0} && next.is(BlockType::pressure_plate) && next.flag()) ++wooden;
                if (r.pos == BlockPos{15, 0, 3} && next.is(BlockType::weighted_plate)) light_max = std::max<std::size_t>(light_max, next.level());
                if (r.pos == BlockPos{17, 0, 3} && next.is(BlockType::weighted_plate)) heavy_max = std::max<std::size_t>(heavy_max, next.level());
                if (next.is(BlockType::target) && next.level() > 0) ++targets;
            }
        // Four rounds: a sliding item presses the wooden plate each time;
        // the items reaching across the edge pile up on the light plate.
        require(wooden == 4 && light_max >= 3 && heavy_max >= 1 && targets == 8,
                std::format("wooden {} light {} heavy {} targets {}", wooden, light_max, heavy_max, targets));
    });

    suite.run("doors, trapdoors and gates open across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("doors"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the door scenario");
        const auto& ref = reference_of(index);
        std::size_t doors = 0, trapdoors = 0, gates = 0, fell = 0;
        for (const auto& trace : ref.traces) {
            for (const auto& r : of_kind(trace, TraceKind::block_changed)) {
                const auto next = BlockState::decode(static_cast<std::uint32_t>(r.b)).value();
                if (!next.flag()) continue;
                doors += next.is(BlockType::door) && !upper_half(next);
                trapdoors += next.is(BlockType::trapdoor);
                gates += next.is(BlockType::fence_gate);
            }
            for (const auto& r : of_kind(trace, TraceKind::entity_removed))
                fell += r.b == static_cast<std::uint64_t>(RemovalReason::fell_out_of_world);
        }
        // The lever opens the door every 40 ticks; the redstone block opens
        // the trapdoor and the gate every 40; the items on the trapdoor
        // fall through the hole below it out of the world.
        require(doors == 5 && trapdoors == 5 && gates == 5 && fell >= 1,
                std::format("doors {} trapdoors {} gates {} fell {}", doors, trapdoors, gates, fell));
    });

    suite.run("honey carries and lets things slide across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("honey"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the honey scenario");
        const auto& ref = reference_of(index);
        std::size_t crossed = 0, slid = 0;
        for (const auto& [t, d] : ref.dumps)
            for (const auto& e : d.overworld().entities)
                slid += e.velocity.y == (-0.05 - 0.08) * static_cast<double>(0.98f) * 0.98;
        for (const auto& trace : ref.traces) crossed += of_kind(trace, TraceKind::entity_changed_chunk).size();
        const auto& end = ref.dumps.rbegin()->second;
        // The carried item goes over the edge with the honey and back; the
        // slime block went without the honey.
        require(crossed >= 4 && slid >= 6 && state_at(end, {15, 0, -2}).is(BlockType::honey_block) && state_at(end, {16, 0, -3}).is(BlockType::slime_block),
                std::format("{} chunk changes, {} sliding", crossed, slid));
    });

    suite.run("pistons move blocks without rules across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("push_classes"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the push class scenario");
        const auto& ref = reference_of(index);
        const auto& end = ref.dumps.rbegin()->second;
        // Four pushes and four pulls: the sticky piston pulls the dirt back
        // each time; the cobblestone and the terracotta stay where the first
        // push left them, out of the next pushes' reach; the enchanting
        // table never moves.
        require(state_at(end, {13, 0, 0}) == registry_block("dirt") && state_at(end, {15, 0, 0}) == registry_block("cobblestone")
                    && state_at(end, {16, 0, 0}) == registry_block("white_glazed_terracotta", {{"facing", "north"}}),
                "the dirt pulled back, the rest across the edge");
        require(state_at(end, {16, 0, 5}) == registry_block("enchanting_table") && !state_at(end, {15, 0, 5}).flag(), "the table holds");
        require(state_at(end, {16, 0, 3}) == registry_block("cobblestone") || state_at(end, {15, 0, 3}) == registry_block("cobblestone"),
                "the cobblestone that destroyed the dandelion");
    });

    suite.run("daylight detectors follow the sky across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("daylight"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the daylight scenario");
        const auto& ref = reference_of(index);
        const auto at = [&](Tick t, BlockPos p) { return state_at(ref.dumps.at(t), p); };
        // Evening (day time 12539 at tick 40): darkened by 3, the normal
        // detector gives 4 to the dust, the inverted one 3 to the lamp.
        require(at(50, {15, 0, 0}).level() == 4 && at(50, {16, 0, 0}).level() == 3 && at(50, {17, 0, 0}).flag()
                    && at(50, {14, 0, 0}).level() == 4,
                "the evening");
        // Midnight: the normal ones give nothing; the roofed one, used,
        // gives 15 - (14 - 11).
        require(at(100, {15, 0, 0}).level() == 0 && at(100, {16, 0, 0}) == blocks::daylight_detector(true, 11)
                    && at(100, {15, 0, 2}) == blocks::daylight_detector(true, 12) && at(100, {14, 0, 0}).level() == 0,
                "midnight");
        // Noon in a thunderstorm whose levels reach 0.81 by tick 200: darkened by 4.
        require(at(200, {15, 0, 0}).level() == 11 && at(200, {16, 0, 0}).level() == 4, "noon in the storm");
    });

    suite.run("note blocks play across chunk edges", [&] {
        using circuit::gameplay::registry::Instrument;
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("note_blocks"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the note block scenario");
        const auto& ref = reference_of(index);
        const auto at = [&](Tick t, BlockPos p) { return state_at(ref.dumps.at(t), p); };
        const auto& end = ref.dumps.rbegin()->second;
        // Uses at ticks 3 mod 7 from 10 on: 16 by the end. Set by a command,
        // it keeps the harp: nothing above or below it changes.
        require(note_of(state_at(end, {17, 0, 0})) == 16 && at(50, {17, 0, 0}).variant() == static_cast<std::uint8_t>(Instrument::harp),
                "the note block across the edge counted its uses");
        require(state_at(end, {16, 0, 2}) == blocks::note_block(static_cast<std::uint8_t>(Instrument::bell)), "pushed onto gold");
        require(state_at(end, {15, 0, 0}).variant() == static_cast<std::uint8_t>(Instrument::zombie), "a zombie head above");
        // Six rising signals play both note blocks, and each use the one it
        // uses; at tick 10 the use and the signal give one event.
        std::size_t note_events = 0;
        for (const auto& records : ref.traces)
            for (const auto& r : records)
                if (r.kind == TraceKind::block_event_executed && r.a == static_cast<std::uint64_t>(BlockType::note_block)) ++note_events;
        require(note_events == 6 * 2 + 16 - 1, std::format("{} note block events", note_events));
    });

    suite.run("rails join and pass power across chunk edges", [&] {
        using circuit::gameplay::blocks::RailKind;
        using circuit::gameplay::blocks::RailShape;
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("rails"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the rail scenario");
        const auto& ref = reference_of(index);
        const auto at = [&](Tick t, BlockPos p) { return state_at(ref.dumps.at(t), p); };
        // The line over the edge, turning south at its end.
        require(at(20, {15, 0, 0}) == blocks::rail(RailKind::rail, RailShape::east_west) && at(20, {16, 0, 0}) == at(20, {15, 0, 0})
                    && at(20, {20, 0, 0}) == blocks::rail(RailKind::rail, RailShape::south_west),
                "the line over the edge");
        // One lever at x=11 powers its rail and eight more, over the edge.
        require(at(30, {20, 0, 3}).flag() && at(30, {16, 0, 3}).flag() && !at(50, {16, 0, 3}).flag(), "powered rails over the edge");
        // The junction at the edge: south-east unpowered, south-west powered (its east arm a lever away).
        require(at(30, {16, 0, 5}) == blocks::rail(RailKind::rail, RailShape::south_west)
                    && at(50, {16, 0, 5}) == blocks::rail(RailKind::rail, RailShape::south_east),
                std::format("the junction: {} then {}", block_notation(at(30, {16, 0, 5})), block_notation(at(50, {16, 0, 5}))));
        // The pushed rail joined the line across the edge.
        require(at(30, {16, 0, -2}) == blocks::rail(RailKind::rail, RailShape::east_west), "the pushed rail joined the line");
    });

    suite.run("minecarts ride rails across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("minecart_rails"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the minecart rail scenario");
        const auto& ref = reference_of(index);
        const auto& end = ref.dumps.rbegin()->second;
        std::vector<circuit::gameplay::Entity> carts;
        for (const auto& e : end.overworld().entities)
            if (e.kind == circuit::gameplay::EntityKind::minecart) carts.push_back(e);
        require(carts.size() == 3, std::format("{} minecarts", carts.size()));
        // Every cart crossed the edge; the one in the curve went south, and
        // by tick 40 the one on the slope had climbed it.
        for (const auto& e : carts) require(e.position.x > 16.0, std::format("a cart at x={}", e.position.x));
        require(std::ranges::any_of(carts, [](const auto& e) { return e.position.z > 5.0; }), "the curve");
        const auto& mid = ref.dumps.at(40);
        require(std::ranges::any_of(mid.overworld().entities, [](const auto& e) { return e.kind == circuit::gameplay::EntityKind::minecart && e.position.y > 1.0; }),
                "the slope");
    });

    suite.run("minecarts meet across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("minecart_meeting"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the minecart meeting scenario");
        const auto& ref = reference_of(index);
        const auto& end = ref.dumps.rbegin()->second;
        std::vector<circuit::gameplay::Entity> carts;
        for (const auto& e : end.overworld().entities)
            if (e.kind == circuit::gameplay::EntityKind::minecart) carts.push_back(e);
        std::ranges::sort(carts, {}, [](const auto& e) { return e.id.value; });
        require(carts.size() == 4, std::format("{} minecarts", carts.size()));
        // Head-on: they met and bounced back, neither passing the other.
        require(carts[0].position.x < carts[1].position.x && carts[0].velocity.x <= 0.0 && carts[1].velocity.x >= 0.0, "the head-on pair");
        // From behind: the cart at rest beyond the edge was pushed on.
        require(carts[3].position.x > 17.5 && carts[2].position.x < carts[3].position.x, "pushed over the edge");
    });

    suite.run("detector rails sense minecarts across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("detector_rails"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the detector rail scenario");
        const auto& ref = reference_of(index);
        const auto at = [&](Tick t, BlockPos p) { return state_at(ref.dumps.at(t), p); };
        // The running cart pressed both rails by tick 30 and both were released by tick 80.
        bool seen15 = false, seen17 = false, lamp = false;
        for (const auto& [t, d] : ref.dumps) {
            seen15 = seen15 || state_at(d, {15, 0, 0}).flag();
            seen17 = seen17 || state_at(d, {17, 0, 0}).flag();
            lamp = lamp || state_at(d, {17, 0, 1}).flag();
        }
        require(seen15 && seen17 && lamp && !at(90, {15, 0, 0}).flag() && !at(90, {17, 0, 0}).flag(), "the running cart");
        // The cart at rest keeps its detector rail and the powered rails over the edge on.
        require(at(90, {15, 0, 4}).flag() && at(90, {16, 0, 4}).flag() && at(90, {20, 0, 4}).flag(), "the cart at rest");
    });

    suite.run("coral fans die across chunk edges", [&] {
        using circuit::gameplay::blocks::CoralKind;
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("coral_fans"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the coral fan scenario");
        const auto& ref = reference_of(index);
        const auto at = [&](Tick t, BlockPos p) { return state_at(ref.dumps.at(t), p); };
        require(at(40, {15, 0, 0}) == blocks::coral_fan(CoralKind::brain) && at(110, {15, 0, 0}) == blocks::coral_fan(CoralKind::brain, true)
                    && at(110, {16, 0, 0}) == blocks::coral_fan(CoralKind::bubble, true),
                "the dry fans died between 60 and 100 ticks");
        require(at(100, {15, 0, 3}) == blocks::coral_fan(CoralKind::horn) && at(160, {15, 0, 3}) == blocks::coral_fan(CoralKind::horn, true),
                "the fan beside water lived until the water went, then died");
        require(at(70, {15, 0, 5}).is(BlockType::piston_head), "the piston broke the living fan");
    });

    suite.run("dispensers and droppers work across chunk edges", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("dispensers"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the dispenser scenario");
        const auto& ref = reference_of(index);
        const auto& end = ref.dumps.rbegin()->second;
        const auto count = [&](BlockPos p) {
            unsigned n = 0;
            if (const auto* be = block_entity_at(end, p))
                for (const auto& stack : be->slots) n += stack.count;
            return n;
        };
        // Three pulses (rising at 10, 30 and 50) fire each three times.
        require(count({16, 0, 1}) == 3 && count({15, 0, 0}) == 0, "the dropper's stone reached the chest through the hopper");
        require(count({15, 0, 3}) == 1, "three of four items ejected");
        std::size_t carts = 0, items = 0;
        for (const auto& e : end.overworld().entities) {
            carts += e.kind == circuit::gameplay::EntityKind::minecart;
            items += e.kind == circuit::gameplay::EntityKind::item ? e.item().stack.count : 0;
        }
        require(carts == 1 && items == 3, std::format("{} minecarts, {} items", carts, items));
        // Poured, taken back and poured again.
        require(state_at(end, {16, 0, 6}) == blocks::water_source(), "the water is back");
        // One item of nine slots left: the comparator gives 1 to the dust beside it.
        require(state_at(end, {13, 0, 3}).level() == 1, std::format("dust at {}", state_at(end, {13, 0, 3}).level()));
    });

    suite.run("a TNT duplicator works across a chunk edge", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("tnt_duper"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the TNT duplicator scenario");
        const auto& ref = reference_of(index);
        const auto primed = [&](Tick t) {
            std::size_t n = 0;
            for (const auto& e : ref.dumps.at(t).overworld().entities) n += e.kind == circuit::gameplay::EntityKind::primed_tnt;
            return n;
        };
        const auto tnt_blocks = [&](Tick t) {
            std::size_t n = 0;
            for (const auto& [pos, raw] : ref.dumps.at(t).overworld().blocks) n += raw == registry_block("tnt").raw();
            return n;
        };
        // Pushes at 10 (grabbing the TNT), 30, 50, 70 and 90 (each priming it):
        // four primed TNT by tick 100, none before the second push.
        require(primed(20) == 0 && primed(100) == 4, std::format("{} and {} primed", primed(20), primed(100)));
        require(tnt_blocks(100) == 1 && tnt_blocks(220) == 1, "the TNT block stays in the machine");
    });

    suite.run("a flying engine crosses a chunk edge and stops at a wall", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("flying_engine"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the flying engine scenario");
        const auto& ref = reference_of(index);
        const auto at = [&](Tick t, BlockPos p) { return state_at(ref.dumps.at(t), p); };
        // It moves one block a step until its front column meets the wall at
        // x=24, then stays: slime A at x=22, slime B at x=23, observers on top.
        require(at(220, {22, 0, 2}) == blocks::slime() && at(220, {23, 0, 3}) == blocks::slime(), "stopped against the wall");
        require(at(220, {22, 1, 2}).is(BlockType::observer) && at(220, {23, 1, 3}).is(BlockType::observer), "with its observers");
        require(at(220, {10, 0, 2}).is_air() && at(220, {10, 2, 2}) == blocks::stone(), "it left its start, and the block that started it");
        require(ref.dumps.at(200).overworld().blocks == ref.dumps.at(220).overworld().blocks, "at rest");
    });

    suite.run("an item sorter sorts across a chunk edge", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("item_sorter"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the item sorter scenario");
        const auto& end = reference_of(index).dumps.rbegin()->second;
        const auto count = [&](BlockPos p, std::uint16_t item) {
            unsigned n = 0;
            if (const auto* be = block_entity_at(end, p))
                for (const auto& s : be->slots) n += s.item == item ? s.count : 0;
            return n;
        };
        // Every sorted item stays in its slice: its chest, its filter hopper or
        // its bottom hopper (which may hold one it pulled before the torch
        // locked it again); nothing else reaches the chests; cobblestone overflows.
        const auto kept = [&](int z, std::uint16_t item) { return count({9, 3, z}, item) + count({8, 4, z}, item) + count({8, 3, z}, item); };
        require(kept(15, items::diamond) == 41 + 6, "diamonds kept by their slice");
        require(kept(16, items::iron_ingot) == 41 + 6, "iron kept by its slice");
        require(count({9, 3, 15}, items::diamond) >= 5 && count({9, 3, 16}, items::iron_ingot) >= 5, "most of them sorted");
        require(count({9, 3, 15}, items::iron_ingot) == 0 && count({9, 3, 16}, items::diamond) == 0, "no item in the wrong chest");
        require(count({8, 5, 17}, items::cobblestone) == 4, "cobblestone reaches the overflow chest");
    });

    suite.run("chunk levels decide what runs", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("chunk_levels"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the chunk level scenario");
        const auto& ref = reference_of(index);
        const auto at = [&](Tick t) -> const WorldDump& { return ref.dumps.at(t); };
        using enum DimensionId;
        const auto stored = [&](Tick t, std::int32_t x, DimensionId level = overworld) {
            const auto* chest = block_entity_at(at(t), {x + 9, 1, 2}, level);
            unsigned n = 0;
            if (chest)
                for (const auto& stack : chest->slots) n += stack.count;
            return n;
        };
        // The items spawned at `tick` above a probe at x, by height.
        const auto heights = [&](Tick t, std::int32_t x, DimensionId level = overworld) {
            std::vector<double> out;
            for (const auto& e : at(t).level(level).entities)
                if (e.position.x == x + 12.5) out.push_back(e.position.y);
            return out;
        };
        const auto lit = [&](Tick t, std::int32_t x) { return state_at(at(t), {x + 2, 0, 2}).flag(); };
        const auto head = [&](Tick t, std::int32_t x) { return state_at(at(t), {x + 5, 1, 2}).is(BlockType::piston_head); };
        // Tick 50: entity ticking (chunk 0) runs everything; block ticking
        // (chunk 1) all but entities; border (chunk 2) and loaded without
        // simulation (chunk 6) nothing.
        require(!lit(50, 0) && !lit(50, 16) && lit(50, 32) && lit(50, 96), "scheduled ticks at simulation level 32 and lower");
        require(head(50, 0) && head(50, 16) && !head(50, 32) && !head(50, 96), "block events at simulation level 32 and lower");
        require(stored(50, 0) > 0 && stored(50, 16) == stored(50, 0) && stored(50, 32) == 0 && stored(50, 96) == 0,
                "block entities at simulation level 32 and lower");
        require(heights(50, 0) == std::vector<double>{1.0} && heights(50, 16) == std::vector<double>{4.0}
                    && heights(50, 32) == std::vector<double>{4.0} && heights(50, 96) == std::vector<double>{4.0},
                "entities at simulation level 31 and lower");
        // Ticks 60-79: the player's simulation ticket simulates chunk 6; its
        // two items fall and, landed in one place, merge.
        const auto count = [&](Tick t, std::int32_t x) {
            unsigned n = 0;
            for (const auto& e : at(t).overworld().entities)
                if (e.position.x == x + 12.5) n += e.saved_stack().count;
            return n;
        };
        require(!lit(70, 96) && head(70, 96) && stored(80, 96) > 0 && heights(80, 96) == std::vector<double>{1.0} && count(80, 96) == 2,
                "a simulation ticket simulates the loaded chunks");
        require(stored(90, 96) == stored(80, 96) && stored(80, 96) < stored(80, 0), "without it, chunk 6 stops");
        // Chunk (-12,0) dropped at tick 4 with its lamp's tick due at 7: back
        // at 30, the tick is due at 32 and the chunk runs ticks and block
        // entities again from 32; its block event ran before it dropped.
        const auto lamp_off = [&](Tick t) {
            for (const auto& r : ref.traces[t - 1])
                if (r.kind == TraceKind::block_changed && r.pos == BlockPos{-190, 0, 2} && r.dimension == overworld) return true;
            return false;
        };
        Tick off = 0;
        for (Tick t = 1; t <= 60; ++t)
            if (lamp_off(t)) off = t;
        require(off == 32, std::format("a dropped chunk's tick waits out its delay, off at {}", off));
        require(state_at(at(10), {-187, 1, 2}).is(BlockType::moving_piston) && !head(30, -192) && head(40, -192),
                "its moving piston waits");
        require(stored(30, -192) == stored(10, -192) && stored(40, -192) > stored(30, -192), "its hopper waits too");
        // The post-teleport ticket loads chunk (-6,0) at tick 90 and expires at 95.
        const auto chunk_record = [&](Tick t, TraceKind kind) {
            return std::ranges::count_if(ref.traces[t - 1], [&](const TraceRecord& r) {
                return r.kind == kind && r.pos == chunk_origin({-6, 0});
            });
        };
        require(chunk_record(90, TraceKind::chunk_loaded) == 1 && chunk_record(95, TraceKind::chunk_unloaded) == 1,
                "a ticket's lifetime");
        // The Nether, without players or forced chunks: idle after tick 300
        // until a player arrives at 400; awake again for 300 ticks after
        // they leave at 420.
        require(stored(300, 0, the_nether) > stored(290, 0, the_nether) && stored(390, 0, the_nether) == stored(300, 0, the_nether),
                "an idle level stops its block entities");
        // Items there, by height, counting each item of a merged stack.
        const auto items_at = [&](Tick t, double height) {
            unsigned n = 0;
            for (const auto& e : at(t).level(the_nether).entities)
                if (e.position.x == 12.5 && e.position.y == height) n += e.saved_stack().count;
            return n;
        };
        require(items_at(390, 1.0) + items_at(390, 4.0) == 8 && items_at(390, 4.0) == 2, "and its entities");
        require(stored(420, 0, the_nether) > stored(390, 0, the_nether) && stored(450, 0, the_nether) > stored(420, 0, the_nether)
                    && items_at(450, 1.0) == 9,
                "a player wakes it at once");
        require(at(450).level(the_nether).last_active == 419 && at(450).overworld().last_active == 450 && at(450).started == 0,
                "the last active ticks");
    });

    suite.run("random ticks run where each version runs them", [&] {
        // A wheat field in chunk (0,0), with a player in the chunk, 120
        // blocks away or 130 blocks away; and a spectator in the chunk.
        const auto grown = [&](std::string_view version, std::optional<PlayerPresence> player) {
            const auto& b = **BundleRegistry::select_for_simulation(version);
            auto engine = make_engine(b, 5);
            Oracle oracle(b, 5);
            Admissions admit;
            std::vector<CommandBody> setup;
            for (int x = 0; x < 16; ++x)
                for (int z = 0; z < 16; ++z) {
                    setup.push_back(place({x, -1, z}, registry_block("farmland")));
                    setup.push_back(place({x, 0, z}, blocks::wheat()));
                }
            if (player) setup.push_back(*player);
            for (Tick t = 1; t <= 200; ++t) {
                const auto commands = admit(t == 1 ? std::vector<CommandBody>{ticket(1, {0, 0}, 0)}
                                            : t == 2 ? setup
                                                     : std::vector<CommandBody>{});
                engine->advance(commands);
                oracle.advance(commands);
                require(engine->trace() == oracle.trace(), std::format("{} tick {}: both executors agree", version, t));
            }
            require(exact_difference(engine->dump(), oracle.dump()).empty() && oracle.dump().overworld().blocks.size() == 512, "both executors end alike");
            unsigned ages = 0;
            for (int x = 0; x < 16; ++x)
                for (int z = 0; z < 16; ++z) ages += state_at(oracle.dump(), {x, 0, z}).level();
            return ages;
        };
        const auto player = [](double x, bool spectator = false) {
            return PlayerPresence{{1, 1}, at_block(x, 0.0, 8.5), spectator};
        };
        require(grown("java-1.21.8", std::nullopt) > 0, "1.21.8: without players");
        require(grown("java-1.21.4", std::nullopt) == 0 && grown("java-1.21.4", player(8.5, true)) == 0,
                "1.21.4: not without a player, nor for a spectator");
        require(grown("java-1.21.4", player(8.5)) > 0 && grown("java-1.21.4", player(127.5)) > 0, "1.21.4: within 128 blocks");
        require(grown("java-1.21.4", player(136.5)) == 0, "1.21.4: not 128 blocks from the chunk's center");
    });

    suite.run("light decides where crops grow", [&] {
        const auto index = static_cast<std::size_t>(std::ranges::find(scenarios, std::string("crop_light"), &Scenario::name) - scenarios.begin());
        require(index < scenarios.size(), "the crop scenario");
        const auto& ref = reference_of(index);
        // Crops grown by tick `t`, by their distance from the glowstone at
        // (4,0,4) and from the lamp at (12,0,12).
        const auto grown = [&](Tick t, auto&& where) {
            unsigned n = 0;
            for (int x = 0; x < 16; ++x)
                for (int z = 0; z < 16; ++z) {
                    const auto w = state_at(ref.dumps.at(t), {x, 0, z});
                    if (w.is(BlockType::wheat) && w.level() > 0 && where(x, z)) ++n;
                }
            return n;
        };
        const auto near_glowstone = [](int x, int z) { return std::abs(x - 4) + std::abs(z - 4) <= 6; };
        const auto near_lamp = [](int x, int z) { return std::abs(x - 12) + std::abs(z - 12) <= 6; };
        const auto anywhere = [](int, int) { return true; };
        require(grown(120, near_glowstone) > 0 && grown(120, anywhere) == grown(120, near_glowstone), "only crops in light 9 or more grew");
        require(grown(240, near_lamp) > 0 && grown(240, [&](int x, int z) { return !near_glowstone(x, z) && !near_lamp(x, z); }) == 0,
                "the lit lamp lets the crops around it grow");
    });

    suite.run("light follows the blocks of the previous tick", [&] {
        // The engine's incremental light against light computed from scratch
        // from the previous tick's blocks, in columns sampled from scenarios
        // with lamps switching, pistons moving and chunks dropping and
        // returning. A column's light depends only on the columns around it.
        for (const auto& s : {chunk_levels_scenario(), many_machines_scenario(), piston_pulse_scenario()}) {
            const auto in = materialize(s);
            auto engine = make_engine(bundle(), s.seed);
            std::size_t compared = 0;
            // Light is read at these ticks only, so that changes in between
            // are followed together.
            for (Tick t = 1; t <= std::min<Tick>(s.ticks, 66); ++t) {
                const bool check = t == 2 || t == 3 || t == 17 || t == 31 || t == 32 || t == 45 || t == 66;
                std::optional<WorldDump> before;
                if (check) before = engine->dump();
                engine->advance(in.per_tick[t - 1]);
                if (!check) continue;
                const DumpLightWorld world(*before, DimensionId::overworld);
                const auto& shape = bundle().world;
                const auto top = std::min(shape.min_y + shape.height - 1, std::max(world.highest(), shape.min_y) + 16);
                std::size_t k = 0;
                for (const auto c : world.columns()) {
                    if (k++ % 23 != t % 23) continue;
                    std::set<ChunkPos> around;
                    for (int dx = -1; dx <= 1; ++dx)
                        for (int dz = -1; dz <= 1; ++dz)
                            if (world.loaded({c.x + dx, c.z + dz})) around.insert({c.x + dx, c.z + dz});
                    const ReferenceLight reference(world, around, shape.min_y, top);
                    for (auto y = shape.min_y; y <= top; ++y)
                        for (int i = 0; i < 256; ++i) {
                            const BlockPos p{c.x * 16 + (i & 15), y, c.z * 16 + (i >> 4)};
                            const auto [block, sky] = engine->light(DimensionId::overworld, p);
                            if (block != reference.get(LightKind::block, p) || sky != reference.get(LightKind::sky, p))
                                throw std::runtime_error(std::format("{} tick {}: light at ({},{},{}) {}/{} instead of {}/{}", s.name, t, p.x, p.y,
                                                                     p.z, block, sky, reference.get(LightKind::block, p),
                                                                     reference.get(LightKind::sky, p)));
                        }
                    ++compared;
                }
            }
            require(compared > 5, std::format("{}: {} columns compared", s.name, compared));
        }
    });

    suite.run("crafters 128 blocks apart extend maps in tick order", [&] {
        using circuit::contracts::ComponentPatch;
        using circuit::contracts::InsertItem;
        using circuit::contracts::PlayerPresence;
        using circuit::contracts::PlayerUseItem;
        using circuit::contracts::SetPlayerSlot;
        using Kind = circuit::gameplay::recipes::Special::Kind;
        // Stand-ins for the server's encoding: type 1 a map's id, type 2 its
        // post-processing, a byte each.
        const auto marks = [](std::optional<std::int32_t> id, std::optional<std::int32_t> post) {
            std::vector<ComponentPatch::Added> added;
            if (id) added.push_back({1, {static_cast<std::byte>(*id)}});
            if (post) added.push_back({2, {static_cast<std::byte>(*post)}});
            return added.empty() ? ComponentPatch{} : ComponentPatch::make(772, std::move(added), {}, {});
        };
        const auto value = [](const ComponentPatch& p, std::uint16_t type) -> std::optional<std::int32_t> {
            for (const auto& a : p.added())
                if (a.type == type) return static_cast<std::int32_t>(a.value.at(0));
            return std::nullopt;
        };
        auto data = std::make_shared<circuit::gameplay::GameData>();
        data->special = {{Kind::map_extending, "minecraft:map_extending"}};
        data->int_component = [=](const ComponentPatch& p, std::string_view name) {
            return value(p, name == "map_id" ? 1 : name == "map_post_processing" ? 2 : 0);
        };
        data->with_int_component = [=](const ComponentPatch& base, std::string_view name, std::optional<std::int32_t> v) -> std::optional<ComponentPatch> {
            auto id = value(base, 1), post = value(base, 2);
            if (name == "map_id") id = v;
            else if (name == "map_post_processing") post = v;
            else return std::nullopt;
            return marks(id, post);
        };
        const PlayerKey alex{4, 2};
        // Two maps made; four crafters facing up, two 128 blocks apart in
        // separate regions, each with a map amid paper, all powered at once.
        // At the chunk edges they update and throw into other columns too:
        // the maps a region adds are taken back as it conflicts and merges.
        // Inside their columns with chests above, the maps are all they
        // share: the regions conflict over them alone.
        struct Variant {
            const char* name;
            std::array<BlockPos, 4> crafters;
            bool chests;
        };
        for (const auto& v : {Variant{"at chunk edges", {{{0, 0, 0}, {128, 0, 0}, {0, 0, 4}, {128, 0, 4}}}, false},
                              Variant{"inside their columns", {{{8, 0, 8}, {136, 0, 8}, {8, 0, 12}, {136, 0, 12}}}, true}}) {
            const auto& crafters = v.crafters;
            std::vector<std::vector<CommandBody>> ticks{{ticket(1, {0, 0}, 1), ticket(2, {8, 0}, 1), SetGameRule{"randomTickSpeed", 0},
                                                         PlayerPresence{alex, {0.5, 1, 0.5}, false, true, 0}, SetPlayerSlot{alex, 36, {items::map, 4}}},
                                                        {PlayerUseItem{alex, 36, {0.5, 2.62, 0.5}, 0.0f, 90.0f, 4.5, true, {}}},
                                                        {PlayerUseItem{alex, 36, {0.5, 2.62, 0.5}, 0.0f, 90.0f, 4.5, true, {}}}};
            {
                auto& fill = ticks.emplace_back();
                for (std::size_t c = 0; c < crafters.size(); ++c) {
                    fill.push_back(place(crafters[c], blocks::crafter(D::up, D::north)));
                    if (v.chests) fill.push_back(place({crafters[c].x, crafters[c].y + 1, crafters[c].z}, blocks::chest()));
                    for (std::uint8_t k = 0; k < 9; ++k)
                        fill.push_back(InsertItem{crafters[c], k, k == 4 ? ItemStack{items::filled_map, 1, 0, marks(static_cast<std::int32_t>(c % 2), std::nullopt)}
                                                                         : ItemStack{items::paper, 1}});
                }
            }
            {
                auto& power = ticks.emplace_back();
                for (const auto at : {crafters[1], crafters[0], crafters[3], crafters[2]}) power.push_back(place({at.x, at.y, at.z - 1}, blocks::redstone_block()));
            }
            ticks.resize(ticks.size() + 8);
            {
                circuit::runtime::EngineOptions options;
                options.data = data;
                auto engine = make_engine(bundle(), 7, options);
                Oracle oracle(bundle(), 7, data);
                Admissions admit;
                for (std::size_t t = 0; t < ticks.size(); ++t) {
                    const auto commands = admit(ticks[t]);
                    engine->advance(commands);
                    oracle.advance(commands);
                    require(!first_divergence(engine->trace(), oracle.trace()) && exact_difference(engine->dump(), oracle.dump()).empty(),
                            std::format("{}: tick {} matches the oracle", v.name, t + 1));
                }
                const auto d = engine->dump();
                require(d.last_map_id == 5 && d.maps.size() == 6 && std::ranges::all_of(d.maps | std::views::drop(2), [](const auto& m) { return m.scale == 1; }),
                        std::format("{}: four new maps of scale 1", v.name));
                // Each new map's id and where it went (x / 64: 0 or 2), thrown out or in the chest above.
                std::vector<std::int32_t> made;
                for (const auto& e : d.overworld().entities)
                    if (e.saved_stack().item == items::filled_map) made.push_back(value(e.saved_stack().components, 1).value_or(-1) * 1000 + static_cast<std::int32_t>(e.position.x) / 64);
                if (v.chests)
                    for (const auto at : crafters)
                        if (const auto* chest = block_entity_at(d, {at.x, at.y + 1, at.z}); chest && !chest->slots[0].empty())
                            made.push_back(value(chest->slots[0].components, 1).value_or(-1) * 1000 + at.x / 64);
                std::ranges::sort(made);
                // Powered in the order 1, 0, 3, 2: each crafter at x 128 or 136 ticks before the one at x 0 or 8 beside it.
                require((made == std::vector<std::int32_t>{2002, 3000, 4002, 5000}), std::format("{}: maps 2 and 4 east, 3 and 5 west", v.name));
            }
        }
    });

    suite.run("dispensers 128 blocks apart put armor on players in tick order", [&] {
        using circuit::contracts::InsertItem;
        using circuit::contracts::PlayerPresence;
        const PlayerKey alex{4, 2}, sam{4, 3};
        // Two dispensers 128 blocks apart in separate regions, each before a
        // player: a helmet goes on, and a second, over it, is ejected. At the
        // chunk edges a dispenser faces the next column, and its change of
        // contents updates there after the helmet went on: the region
        // conflicts and the attempt, with the player's slot, is taken back.
        struct Variant {
            const char* name;
            std::array<BlockPos, 2> dispensers;
            Direction facing;
        };
        for (const auto& v : {Variant{"at chunk edges", {{{15, 1, 8}, {143, 1, 8}}}, D::east},
                              Variant{"inside their columns", {{{8, 1, 8}, {136, 1, 8}}}, D::south}}) {
            const std::array<PlayerKey, 2> players{alex, sam};
            std::vector<std::vector<CommandBody>> ticks{{ticket(1, {0, 0}, 1), ticket(2, {8, 0}, 1), SetGameRule{"randomTickSpeed", 0}}};
            {
                auto& setup = ticks.emplace_back();
                for (std::size_t k = 0; k < 2; ++k) {
                    const auto at = v.dispensers[k];
                    const auto front = at.relative(v.facing);
                    setup.push_back(place(at, blocks::dispenser(v.facing)));
                    setup.push_back(PlayerPresence{players[k], {front.x + 0.5, static_cast<double>(front.y), front.z + 0.5}, false, true, 0});
                }
            }
            const auto fire = [&](std::uint16_t item) {
                auto& fill = ticks.emplace_back();
                for (const auto at : v.dispensers) fill.push_back(InsertItem{at, 0, ItemStack{item, 1}});
                auto& on = ticks.emplace_back();
                for (const auto at : v.dispensers) on.push_back(place({at.x, at.y + 1, at.z}, blocks::redstone_block()));
                ticks.resize(ticks.size() + 6);
                auto& off = ticks.emplace_back();
                for (const auto at : v.dispensers) off.push_back(place({at.x, at.y + 1, at.z}, blocks::air()));
                ticks.emplace_back();
            };
            fire(items::iron_helmet);
            fire(items::iron_helmet);
            {
                auto engine = make_engine(bundle(), 7);
                Oracle oracle(bundle(), 7);
                Admissions admit;
                for (std::size_t t = 0; t < ticks.size(); ++t) {
                    const auto commands = admit(ticks[t]);
                    engine->advance(commands);
                    oracle.advance(commands);
                    require(!first_divergence(engine->trace(), oracle.trace()) && exact_difference(engine->dump(), oracle.dump()).empty(),
                            std::format("{}: tick {} matches the oracle", v.name, t + 1));
                }
                const auto d = engine->dump();
                for (const auto who : players) {
                    const auto it = std::ranges::find(d.players, who, &PlayerInventory::player);
                    require(it != d.players.end() && it->slots[5] == ItemStack{items::iron_helmet, 1}, std::format("{}: a helmet on each player", v.name));
                }
                const auto ejected = std::ranges::count_if(d.overworld().entities, [](const auto& e) { return e.saved_stack().item == items::iron_helmet; });
                require(ejected == 2, std::format("{}: the second helmets ejected", v.name));
            }
        }
    });

    suite.run("commands in levels that do not exist are refused", [&] {
        auto engine = make_engine(bundle(), 1);
        Oracle oracle(bundle(), 1);
        const std::vector<Command> commands{{1, AddTicket{1, {0, 0}, 0}, static_cast<DimensionId>(7)},
                                            {2, AddTicket{2, {0, 0}, 0}, DimensionId::the_end}};
        engine->advance(commands);
        oracle.advance(commands);
        require(engine->trace() == oracle.trace() && exact_difference(engine->dump(), oracle.dump()).empty(), "both executors agree");
        require(engine->trace()[0].kind == TraceKind::command_rejected && engine->trace()[1].kind == TraceKind::command_applied,
                "an unknown level is refused");
        require(engine->dump().levels.size() == 1 && engine->dump().levels[0].dimension == DimensionId::the_end, "only the End loaded");
    });

    return suite.finish();
}

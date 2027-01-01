// SPDX-License-Identifier: AGPL-3.0-only
// circuit-trace fixtures: format, content mapping, recording and evaluation
// on the selected engine, with independent oracle recordings.
#include "../oracle/fixture_executor.hpp"
#include "../support/newest_rules.hpp"
#include "../support/engine_run.hpp"
#include "../support/check.hpp"
#include "../support/fixture_parts.hpp"
#include "../support/light_reference.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/evidence/content.hpp>
#include <circuit/evidence/fixture_runner.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/light.hpp>
#include <circuit/gameplay/maps.hpp>
#include <circuit/gameplay/potions.hpp>
#include <tuple>
#include <array>
#include <charconv>
#include <cmath>
#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>

using namespace circuit::evidence;
using circuit::test::EngineRun;
using circuit::test::engine_under_test;
using circuit::test::fixture_parts;
using circuit::test::part_of;
using circuit::test::require;
using circuit::test::sorted_entries;
using Outcome = FixtureReport::Outcome;
using circuit::evidence::EntityEvent;
using circuit::evidence::EntityOrder;
using circuit::evidence::Vec3d;
namespace fs = std::filesystem;

namespace {
using circuit::oracle::oracle_executor;

ExecutorFactory tested_executor() { return engine_executor(engine_under_test()); }

std::string read_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Scenarios whose drops come from loot tables run only with data packs.
bool needs_data_packs(const Fixture& f) { return std::ranges::find(f.mechanisms, "loot") != f.mechanisms.end(); }

void check_recording(const fs::path& path, const Fixture& f,
                     circuit::test::SelectedEngine engine = circuit::test::selected_engine()) {
    EngineRun run;
    FixtureOptions options;
    if (f.source == circuit::contracts::EvidenceSource::harness_trace) options.late_loading = circuit::test::loading_delay(path);
    const auto r = evaluate_fixture(f, engine_executor(run.factory(engine)), options);
    const bool missing_packs = r.outcome == Outcome::unsupported &&
                               r.detail == "the scenario's loot tables need the official data packs (--vanilla-jar)";
    require(needs_data_packs(f) ? missing_packs : r.outcome == Outcome::passed,
            std::format("{} {}: {}", engine.name, path.string(), r.detail));
    run.finish((path.parent_path().filename() / path.filename()).generic_string(), outcome_name(r.outcome));
}

Fixture parse(std::string_view text) {
    const auto f = parse_fixture(text);
    if (!f) throw std::runtime_error(std::format("parse error at line {}: {}", f.error().line, f.error().message));
    return *f;
}

const char* header = "circuit-trace 1\ntitle Test\ngame-version 1.21.8\nsource circuit_reference\nharness -\n"
                     "mechanisms piston\narea -2 0 -2 2 1 2\nticks 4\n";

const char* skeleton_text = R"(circuit-trace 1
title Two pistons and a lamp
game-version 1.21.8
source circuit_reference
harness -
mechanisms piston redstone_lamp
area -3 0 -3 3 1 3
ticks 6
changes ordered

at 0 set 1 0 0 minecraft:stone
at 0 set 0 0 0 minecraft:piston[extended=false,facing=east]
at 0 set -1 0 1 minecraft:redstone_lamp[lit=false]
at 0 set 0 0 2 minecraft:piston[extended=false,facing=south]
at 1 set -1 0 0 minecraft:lever[face=floor,facing=east,powered=true]
at 3 use -1 0 0
block 1 2 0 0 ?
block 1 -1 0 1 ?
block 4 1 0 0 ?
block 5 -1 0 1 ?
)";

const char* items_text = R"(circuit-trace 2
title Items falling onto a hopper and onto stone
game-version 1.21.8
source circuit_reference
harness -
mechanisms item_entity hopper
area -2 0 -2 2 3 2
ticks 30
changes ordered
entities observed

at 0 set -1 0 0 minecraft:stone
at 0 set 1 0 0 minecraft:hopper[enabled=true,facing=down]
at 1 spawn-item 1.5 2.5 0.5 0 0 0 minecraft:redstone 3
at 1 spawn-item -0.5 2.5 0.5 0.125 0.25 0 minecraft:stone 1
slot 30 1 0 0 0 ?
)";

const char* header2 = "circuit-trace 2\ntitle Test\ngame-version 1.21.8\nsource circuit_reference\nharness -\n"
                      "mechanisms item_entity\narea -2 0 -2 2 1 2\nticks 4\n";
// A target-version trace has harness provenance and was recorded from the
// scenario currently in the repository.
void require_recorded_from_skeleton(const fs::path& fixtures, const fs::path& path, const Fixture& trace, std::string_view version) {
    require(trace.source == circuit::contracts::EvidenceSource::harness_trace && trace.harness.starts_with("circuit-harness:") &&
                trace.game_version == version && trace.harness.ends_with(std::string("+mc") + std::string(version)),
            std::format("{}: harness provenance", path.string()));
    fs::path origin;
    for (const auto* dir : {"skeletons", "documented", "open-skeletons"})
        if (fs::exists(fixtures / dir / path.filename())) {
            origin = fixtures / dir / path.filename();
            break;
        }
    require(!origin.empty(), std::format("{}: no skeleton", path.string()));
    auto skeleton = parse(read_text(origin));
    // This game rule first exists on the newer release.
    if (version == "1.21.4" && skeleton.game_version == "1.21.8")
        std::erase_if(skeleton.gamerules, [](const auto& r) { return r.first == "allowFireTicksAwayFromPlayer"; });
    const auto same_action = [](Action a, Action b) {
        a.line = b.line = 0;
        return a == b;
    };
    // Probes may be written in another order. Keep duplicates and ignore
    // the answers supplied by a recording.
    const auto requests = [](const Fixture& f) {
        std::vector<std::tuple<Tick, BlockPos, int>> out;
        for (const auto& p : f.block_probes) out.emplace_back(p.tick, p.pos, -1);
        for (const auto& p : f.light_probes) out.emplace_back(p.tick, p.pos, -2);
        for (const auto& p : f.slot_probes) out.emplace_back(p.tick, p.pos, p.slot);
        std::ranges::sort(out);
        return out;
    };
    require(trace.format == skeleton.format && trace.observe_entities == skeleton.observe_entities
                && trace.observe_chunks == skeleton.observe_chunks && trace.observe_rng == skeleton.observe_rng
                && trace.dimension == skeleton.dimension && trace.tolerance == skeleton.tolerance
                && trace.load_area == skeleton.load_area && trace.observe_window == skeleton.observe_window
                && requests(trace) == requests(skeleton),
            std::format("{}: recorded with other observations than its skeleton", path.string()));
    require(trace.title == skeleton.title && trace.area_min == skeleton.area_min && trace.area_max == skeleton.area_max
                && trace.ticks == skeleton.ticks && trace.changes == skeleton.changes
                && trace.random_tick_speed == skeleton.random_tick_speed
                && trace.neighbor_update_limit == skeleton.neighbor_update_limit && trace.gamerules == skeleton.gamerules
                && trace.mechanisms == skeleton.mechanisms && std::ranges::equal(trace.actions, skeleton.actions, same_action),
            std::format("{}: recorded from a different scenario; re-record it", path.string()));
}
} // namespace

int main(int argc, char** argv) {
    circuit::test::Suite suite("evidence_tests");
    const fs::path fixtures = argc > 1 ? fs::path(argv[1]) : fs::path("tests/fixtures");

    suite.run("a harness recording must match command arguments and requested probes", [&] {
        const auto rejects = [&](const char* name, auto change) {
            const auto path = fixtures / "harness" / name;
            auto trace = parse(read_text(path));
            require_recorded_from_skeleton(fixtures, path, trace, "1.21.8");
            change(trace);
            try {
                require_recorded_from_skeleton(fixtures, path, trace, "1.21.8");
            } catch (const std::runtime_error&) {
                return;
            }
            require(false, std::format("{} accepted a different scenario", name));
        };
        rejects("orbs.ctrace", [](Fixture& f) {
            const auto orb = std::ranges::find(f.actions, Action::Kind::command, &Action::kind);
            require(orb != f.actions.end(), "a summon action");
            orb->command += " changed";
        });
        rejects("dust_steps.ctrace", [](Fixture& f) { f.block_probes.at(0).pos.x += 1; });
    });

    suite.run("state notation", [] {
        const auto s = parse_state("minecraft:repeater[delay=1,facing=west,powered=false]");
        require(s && s->id == "minecraft:repeater" && s->properties.size() == 3, "valid state");
        require(parse_state("minecraft:stone").has_value(), "no properties");
        for (auto bad : {"stone", ":stone", "minecraft:", "minecraft:Stone", "minecraft:a[", "minecraft:a[]", "minecraft:a[x]",
                         "minecraft:a[x=1,x=2]", "minecraft:a[x=1,]", "minecraft:a:b", "minecraft:a[x=A]"})
            require(!parse_state(bad).has_value(), std::format("rejects {}", bad));
    });

    suite.run("format errors carry line numbers", [] {
        const auto expect = [](std::string text, std::size_t line, std::string_view fragment) {
            const auto f = parse_fixture(text);
            require(!f && f.error().line == line && f.error().message.find(fragment) != std::string::npos,
                    std::format("expected line {} `{}`, got {}", line, fragment,
                                f ? std::string("success") : std::format("{} {}", f.error().line, f.error().message)));
        };
        const std::string h = header;
        expect("circuit-trace 3\n", 1, "unsupported format");
        expect("title x\n", 1, "first line");
        expect("circuit-trace 1\ntitle a\ntitle b\n", 3, "duplicate");
        expect("circuit-trace 1\ntitle a\nat 0 use 0 0 0\n", 3, "missing required key `game-version`");
        expect(h + "bogus 1\n", 9, "unknown key");
        expect(h + "neighbor-update-limit 0\n", 9, "invalid neighbor update limit");
        expect(h + "at 0 use 0 0 0\nticks 5\n", 10, "after the body");
        expect(h + "at 5 use 0 0 0\n", 9, "tick outside");
        expect(h + "at 0 use 9 0 0\n", 9, "outside the area");
        expect(h + "change 1 0 0 0 minecraft:air minecraft:stone\n", 9, "require `changes");
        expect(h + "at 0 set 0 0 0 minecraft:stone[\n", 9, "unterminated");
        expect(h + "at 2 use 0 0 0\nat 1 use 0 0 0\n", 10, "tick order");
        expect(h + "slot 1 0 0 0 0 empty 3\n", 9, "count 0");
        expect(h + "at 0 insert 0 0 0 0 minecraft:stone 100\n", 9, "invalid count");
        expect(std::string(header).replace(std::string(header).find("area"), 18, "area 0 0 0 200 0 0"), 7, "extent");
    });

    suite.run("version 2 format errors", [] {
        const auto expect = [](std::string text, std::size_t line, std::string_view fragment) {
            const auto f = parse_fixture(text);
            require(!f && f.error().line == line && f.error().message.find(fragment) != std::string::npos,
                    std::format("expected line {} `{}`, got {}", line, fragment,
                                f ? std::string("success") : std::format("{} {}", f.error().line, f.error().message)));
        };
        const std::string h = header2, e = std::string(header2) + "entities observed\n";
        expect(std::string(header) + "entities observed\n", 9, "needs circuit-trace 2");
        expect(std::string(header) + "at 0 spawn-item 0.5 0.5 0.5 0 0 0 minecraft:stone 1\n", 9, "needs circuit-trace 2");
        expect(h + "entity-added 1 commands e1 minecraft:item 0.5 0.5 0.5 0 0 0\n", 9, "require `entities observed`");
        expect(h + "chunk 1 commands 0 0 border\n", 9, "require `chunks observed`");
        expect(h + "draws 1 random_ticks level 2\n", 9, "require `rng observed`");
        expect(h + "rng observed\nchanges ordered\nchange 1 commands 0 0 0 minecraft:air minecraft:stone\n", 11, "requires `entities observed`");
        expect(h + "tolerance 2\n", 9, "invalid tolerance");
        expect(h + "chunks observed\nchunk 1 commands 0 0 loaded\n", 10, "unknown chunk status");
        expect(e + "entity-added 1 commands e2 minecraft:item 0.5 0.5 0.5 0 0 0\n", 10, "the next entity is e1");
        expect(e + "entity-added 1 brewing e1 minecraft:item 0.5 0.5 0.5 0 0 0\n", 10, "unknown stage");
        expect(e + "entity-added 1 commands e1 minecraft:item 0.5 nan 0.5 0 0 0\n", 10, "invalid decimal");
        expect(e + "entity-removed 1 entities e1 discarded\n", 10, "was not added");
        expect(e + "entity-added 1 commands e1 minecraft:item 0.5 0.5 0.5 0 0 0\nentity-removed 1 entities e1 discarded\n"
                   "entity 1 e1 0.5 0.5 0.5 0 0 0\n", 12, "was removed");
        expect(e + "entity-added 2 commands e1 minecraft:item 0.5 0.5 0.5 0 0 0 count=1 count=2\n", 10, "duplicate property");
        expect(e + "entity-added 2 commands e1 minecraft:item 0.5 0.5 0.5 0 0 0\nentity-changed 1 entities e1 count=2\n", 11, "tick order");
        expect(h + "changes ordered\nchange 1 0 0 0 minecraft:air minecraft:stone\n", 10, "tick, stage");
    });

    suite.run("format limits", [] {
        std::string big = header;
        for (int i = 0; i < 20; ++i) big += "block 1 0 0 0 ?\n";
        require(parse_fixture(big, {.max_lines = 10}).error().message.find("too many lines") != std::string::npos, "lines");
        require(parse_fixture(big, {.max_bytes = 64}).error().line == 0, "bytes");
        require(parse_fixture(std::string(header) + "# " + std::string(5000, 'c') + "\n").error().message == "line too long", "length");
    });

    suite.run("scenarios that load their own chunks", [&] {
        const std::string head = "circuit-trace 2\ntitle Loading\ngame-version 1.21.8\nsource circuit_reference\nharness -\n"
                                 "mechanisms chunk_tickets\narea 0 0 0 15 3 15\nticks 5\nchunks observed\nload none\nobserve -2 -2 2 2\n";
        const auto f = parse(head + "at 1 command forceload add 0 0\nat 3 command forceload remove all\n");
        require(!f.load_area && f.observe_window == std::array<std::int32_t, 4>{-2, -2, 2, 2} && f.actions.size() == 2
                    && f.actions[0].kind == Action::Kind::command && f.actions[0].command == "forceload add 0 0",
                "headers and commands");
        require(write_fixture(parse(write_fixture(f))) == write_fixture(f), "canonical text");
        for (const auto* bad : {"load some\n", "observe 2 0 1 0\n", "observe 0 0 64 0\n"}) {
            const auto r = circuit::evidence::parse_fixture("circuit-trace 2\ntitle Loading\ngame-version 1.21.8\nsource circuit_reference\n"
                                                            "harness -\nmechanisms chunk_tickets\narea 0 0 0 15 3 15\nticks 5\n" + std::string(bad));
            require(!r, std::format("refused: {}", bad));
        }
        require(!circuit::evidence::parse_fixture("circuit-trace 1\ntitle Loading\ngame-version 1.21.8\nsource circuit_reference\n"
                                                  "harness -\nmechanisms chunk_tickets\narea 0 0 0 15 3 15\nticks 5\n"
                                                  "at 1 command forceload add 0 0\n"),
                "commands need version 2");
        // Circuit records the chunks it loads: the forced chunk and its two
        // rings, all within the observed window.
        auto recorded = record_fixture(f, oracle_executor());
        require(recorded.has_value(), recorded ? std::string() : recorded.error());
        std::map<std::pair<std::int32_t, std::int32_t>, std::string> status;
        for (const auto& c : recorded->chunk_events)
            if (c.tick == 1) status[{c.x, c.z}] = c.status;
        require(status.size() == 25 && status.at({0, 0}) == "entity_ticking" && status.at({1, 1}) == "block_ticking"
                    && status.at({2, -2}) == "border",
                std::format("{} chunks at tick 1", status.size()));
        require(evaluate_fixture(*recorded, tested_executor()).outcome == Outcome::passed, "its own recording passes");
        // A radius change requires an explicit initial spawn.
        const auto other = parse(head + "at 1 command gamerule spawnChunkRadius 3\n");
        require(evaluate_fixture(other, tested_executor()).outcome == Outcome::unsupported, "missing spawn header");
        const auto big = parse(head + "at 1 command forceload add 0 0 300 300\n");
        require(evaluate_fixture(big, tested_executor()).outcome == Outcome::unsupported, "more than 256 chunks");
    });

    suite.run("explicit spawn radius changes replace the start ticket independently of forced chunks", [&] {
        for (const auto* version : {"1.21.4", "1.21.8"}) {
            const auto head = std::format("circuit-trace 2\ntitle Spawn rings\ngame-version {}\nsource circuit_reference\nharness -\n"
                                          "mechanisms chunk_tickets\narea 0 0 0 15 3 15\nticks 8\nchunks observed\nload none\n"
                                          "observe -5 -5 5 5\ngamerule spawnChunkRadius 2\n", version);
            auto f = parse(head + "at 1 command gamerule spawnChunkRadius 0\nat 2 command gamerule spawnChunkRadius 3\n"
                                  "at 3 command gamerule spawnChunkRadius 1\nat 4 command forceload add 16 0\n"
                                  "at 5 command gamerule spawnChunkRadius 0\nat 6 command gamerule spawnChunkRadius 2\n"
                                  "at 7 command forceload remove all\nat 8 command gamerule spawnChunkRadius 0\n");
            const auto recorded = record_fixture(f, oracle_executor());
            require(recorded.has_value(), recorded ? std::string() : recorded.error());
            std::map<std::pair<int, int>, std::string> state;
            constexpr std::array radii{2, 0, 3, 1, 1, 0, 2, 2, 0};
            for (int x = -3; x <= 3; ++x)
                for (int z = -3; z <= 3; ++z) {
                    const auto ring = std::max(std::abs(x), std::abs(z));
                    state[{x, z}] = ring < 2 ? "entity_ticking" : ring == 2 ? "block_ticking" : "border";
                }
            for (std::size_t tick = 1; tick < radii.size(); ++tick) {
                for (const auto& event : recorded->chunk_events)
                    if (event.tick == tick) state[{event.x, event.z}] = event.status;
                for (int x = -5; x <= 5; ++x)
                    for (int z = -5; z <= 5; ++z) {
                        const int radius = radii[tick];
                        int ring = radius ? std::max(std::abs(x), std::abs(z)) - radius : 2;
                        if (tick >= 4 && tick < 7) ring = std::min(ring, std::max(std::abs(x - 1), std::abs(z)) - 1);
                        const auto expected = ring < 0 ? "entity_ticking" : ring == 0 ? "block_ticking" : ring == 1 ? "border" : "unloaded";
                        const auto it = state.find({x, z});
                        const auto seen = it == state.end() ? "unloaded" : it->second;
                        require(seen == expected, std::format("{} tick {} ({}, {}): {} instead of {}", version, tick, x, z, seen, expected));
                    }
            }
            require(evaluate_fixture(*recorded, tested_executor()).outcome == Outcome::passed, "replay every transition");
            auto broken = *recorded;
            require(!broken.chunk_events.empty(), "recorded changes");
            broken.chunk_events.erase(broken.chunk_events.begin());
            require(evaluate_fixture(broken, tested_executor()).outcome == Outcome::failed, "missing initial unload");
            broken = *recorded;
            broken.chunk_events.pop_back();
            require(evaluate_fixture(broken, tested_executor()).outcome == Outcome::failed, "missing change is a difference");
        }
    });

    suite.run("work limits reject oversized random ticks in fixture settings and actions", [&] {
        const std::string head = "circuit-trace 2\ntitle Speed\ngame-version 1.21.8\nsource circuit_reference\nharness -\n"
                                 "mechanisms random_ticks\narea 0 0 0 15 3 15\nticks 4\nchunks observed\nload none\n";
        for (const auto* prefix : {"", "at 1 command "}) {
            const auto inputs = fixture_inputs(parse(head + prefix + "gamerule randomTickSpeed 2147483647\n"));
            require(!inputs && inputs.error().contains("randomTickSpeed") && inputs.error().contains("250000"),
                    "refuse before running a tick and name the maximum");
        }
    });

    suite.run("minecart speed in fixture headers and commands requires the selected experiment", [] {
        const auto game = std::make_shared<circuit::gameplay::GameData>();
        game->minecart_improvements = true;
        const DataSource data = [game](const auto&) { return game; };
        const FixtureOptions options{{}, circuit::contracts::portal_rules};
        for (const auto version : {"1.21.4", "1.21.8"}) {
            const auto head = std::format("circuit-trace 2\ntitle Cart\ngame-version {}\nsource circuit_reference\nharness -\n"
                                          "mechanisms vehicle\narea 0 0 0 15 8 15\nticks 6\nentities observed\n", version);
            for (const auto prefix : {"", "at 1 command "}) {
                const auto rule = head + prefix + "gamerule minecartMaxSpeed ";
                const auto f = parse(rule + "8\n");
                require(!fixture_inputs(f) && !record_fixture(f, oracle_executor(), options), "no implicit experiment");
                for (const auto value : {"0", "1001"}) {
                    const auto rejected = record_fixture(parse(rule + value + "\n"), oracle_executor(data), options);
                    require(!rejected && rejected.error().contains("1-1000"), "validate speed before running the fixture");
                }
            }
            const auto f = parse(head + "gamerule minecartMaxSpeed 1000\n"
                                 "at 1 command summon minecraft:minecart 1.5 6 1.5 {Motion:[1.0d,0.0d,0.0d]}\n"
                                 "at 4 command gamerule minecartMaxSpeed 1\n");
            const auto recorded = record_fixture(f, oracle_executor(data), options);
            require(recorded.has_value(), recorded ? "" : recorded.error());
            const auto& probes = recorded->entity_probes;
            const auto before = std::ranges::find(probes, 3, &EntityProbe::tick);
            const auto after = std::ranges::find(probes, 4, &EntityProbe::tick);
            require(before != probes.end() && after != probes.end() && before->velocity[0] > .4 && after->velocity[0] <= .05,
                    "start above the default speed and apply the new limit on tick four");
            const auto result = evaluate_fixture(*recorded, engine_executor(engine_under_test(), data), options);
            require(result.outcome == Outcome::passed, result.detail);
            require(evaluate_fixture(*recorded, tested_executor(), options).outcome == Outcome::invalid,
                    "the recording also needs the experiment on replay");
        }
    });

    suite.run("spawn radius fixture input validation and changes within one tick", [&] {
        using namespace circuit::contracts;
        const std::string head = "circuit-trace 2\ntitle Radius\ngame-version 1.21.8\nsource circuit_reference\nharness -\n"
                                 "mechanisms chunk_tickets\narea 0 0 0 15 3 15\nticks 4\nchunks observed\nload none\n"
                                 "gamerule spawnChunkRadius ";
        const auto f = parse(head + "0\nat 1 command gamerule spawnChunkRadius 1\nat 1 command gamerule spawnChunkRadius 32\n"
                             "at 2 command gamerule spawnChunkRadius 0\nat 2 command gamerule spawnChunkRadius 32\n"
                             "at 3 command gamerule spawnChunkRadius 2\nat 4 command gamerule spawnChunkRadius 0\n");
        const auto inputs = fixture_inputs(f);
        require(inputs.has_value(), inputs ? "" : inputs.error());
        const auto& rows = inputs->by_tick;
        ReplayLog replay{std::string(inputs->bundle.id), std::string(inputs->bundle.rules->id), 0, {},
                         std::string(inputs->bundle.rules->block_registry)};
        for (const auto& [tick, commands] : rows) replay.ticks.push_back({tick, commands});
        const auto bytes = encode_replay(replay);
        require(bytes.has_value(), "admissions increase across ticks after synthetic ticket changes");
        const auto decoded = decode_replay(*bytes);
        require(decoded && *decoded == replay, "spawn radius commands survive replay");
        const auto& maximum = rows.at(3);
        require(maximum.size() == 3 && circuit::contracts::get<SetGameRule>(maximum[0].body).value == 1 &&
                    circuit::contracts::get<SetGameRule>(maximum[1].body).value == 32, "every rule change survives");
        const auto ticket = circuit::contracts::get<AddTicket>(maximum[2].body);
        require(ticket.type == TicketType::start && ticket.center == ChunkPos{} && ticket.level == 0 && ticket.radius == 0,
                "maximum radius starts at level zero");
        require(rows.at(4).size() == 2 && rows.at(5).size() == 3 && rows.at(6).size() == 2, "at most one net transition");
        require(circuit::contracts::get<RemoveTicket>(rows.at(5)[1].body).ticket == ticket.ticket &&
                    circuit::contracts::get<AddTicket>(rows.at(5)[2].body).level == 30 &&
                    circuit::contracts::get<RemoveTicket>(rows.at(6)[1].body).ticket == ticket.ticket, "replace and remove the same start ticket");
        for (const auto* value : {"-1", "33", "2147483648", "1x", "false"}) {
            require(!fixture_inputs(parse(head + value + "\n")), "invalid initial radius");
            require(!fixture_inputs(parse(head + "1\nat 1 command gamerule spawnChunkRadius " + value + "\n")), "invalid update");
        }
    });

    suite.run("players break blocks with tools in fixtures", [&] {
        const std::string head = "circuit-trace 2\ntitle Breaking\ngame-version 1.21.8\nsource circuit_reference\nharness -\n"
                                 "mechanisms support\narea 0 0 0 3 3 3\nticks 4\nchanges ordered\nentities observed\n";
        const auto f = parse(head + "at 0 set 1 0 1 minecraft:stone\nat 2 break 1 0 1 minecraft:air\n"
                                    "at 3 break 2 0 2 minecraft:diamond_pickaxe minecraft:fortune=3 minecraft:unbreaking=2\n");
        require(f.actions.size() == 3 && f.actions[1].kind == Action::Kind::break_block && f.actions[1].item == "minecraft:air"
                    && f.actions[1].enchantments.empty() && f.actions[2].item == "minecraft:diamond_pickaxe"
                    && f.actions[2].enchantments == std::vector<std::pair<std::string, std::uint8_t>>{{"minecraft:fortune", 3}, {"minecraft:unbreaking", 2}},
                "items and enchantments");
        require(write_fixture(parse(write_fixture(f))) == write_fixture(f), "canonical text");
        for (const auto* bad : {"at 2 break 1 0 1\n", "at 2 break 1 0 1 minecraft:air fortune=1\n", "at 2 break 1 0 1 minecraft:air minecraft:fortune=0\n",
                                "at 2 break 1 0 1 minecraft:air minecraft:fortune\n", "at 2 break 9 0 1 minecraft:air\n"})
            require(!circuit::evidence::parse_fixture(head + bad), std::format("refused: {}", bad));
        // An empty hand breaks stone without a drop; an enchanted tool needs
        // the data packs' enchantments.
        const auto plain = parse(head + "at 0 set 1 0 1 minecraft:stone\nat 2 break 1 0 1 minecraft:air\n");
        auto recorded = record_fixture(plain, oracle_executor());
        require(recorded.has_value(), recorded ? std::string() : recorded.error());
        require(std::ranges::any_of(recorded->recorded_changes, [](const auto& c) { return c.tick == 2 && c.after == "minecraft:air"; })
                    && recorded->entity_events.empty(),
                "broken without a drop");
        require(evaluate_fixture(*recorded, tested_executor()).outcome == Outcome::passed, "its own recording passes");
        const auto enchanted = record_fixture(f, oracle_executor());
        require(!enchanted && enchanted.error().find("enchanted tools need the official data packs") != std::string::npos,
                enchanted ? "recorded without data packs" : enchanted.error());
    });

    suite.run("heightmap properties match both official servers", [&] {
        // tests/fixtures/heightmap: which states count for MOTION_BLOCKING, by
        // block when its states agree, as the official servers report them.
        namespace registry = circuit::gameplay::registry;
        std::size_t states = 0;
        for (const auto& [file, release] : {std::pair{"motion-blocking-1.21.8.tsv", "1.21.8"}, std::pair{"motion-blocking-1.21.4-only.tsv", "1.21.4"}}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            const auto check = [&](std::uint32_t internal, bool expected) {
                const auto notation = registry::notation(internal);
                const auto state = mapping->block(notation);
                require(state.has_value(), notation);
                require(circuit::gameplay::motion_blocking(*state) == expected, std::format("{} {}: {}", release, notation, !expected));
                const bool leaves = notation.find("_leaves") != std::string::npos;
                require(circuit::gameplay::motion_blocking_no_leaves(*state) == (expected && !leaves), std::format("{} {}: leaves", release, notation));
                ++states;
            };
            std::istringstream lines(read_text(fixtures / "heightmap" / file));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto tab = line.find('\t');
                require(tab != std::string::npos, line);
                const auto name = line.substr(0, tab), value = line.substr(tab + 1);
                if (name.find('[') != std::string::npos) {
                    const auto state = mapping->block(name);
                    require(state.has_value(), name);
                    require(circuit::gameplay::motion_blocking(*state) == (value == "1"), std::format("{} {}", release, name));
                    ++states;
                    continue;
                }
                const auto block = registry::find_block(release, name);
                require(block.has_value(), name);
                const auto info = registry::block(*block);
                for (auto s = info.first_state; s < info.first_state + info.state_count; ++s) {
                    bool waterlogged = false;
                    for (const auto& [key, v] : registry::properties(s)) waterlogged |= key == "waterlogged" && v == "true";
                    check(s, value == "waterlogged" ? waterlogged : value == "1");
                }
            }
        }
        require(states == 27946 + 12, std::format("{} states", states));
    });

    suite.run("collision boxes match both official servers", [&] {
        // tests/fixtures/collision: every state's collision boxes as the
        // official servers report them, in 1/32 block; Circuit's through its
        // own state representation (modeled states included).
        namespace registry = circuit::gameplay::registry;
        using Boxes = std::vector<std::array<int, 6>>;
        const auto parse_boxes = [](std::string_view text) {
            Boxes out;
            if (text == "-") return out;
            for (std::size_t i = 0; i < text.size();) {
                const auto end = std::min(text.find(';', i), text.size());
                std::array<int, 6> b{};
                std::size_t at = i;
                for (auto& v : b) {
                    const auto stop = std::min(text.find_first_of(",;", at), end);
                    std::from_chars(text.data() + at, text.data() + stop, v);
                    at = stop + 1;
                }
                out.push_back(b);
                i = end + 1;
            }
            std::ranges::sort(out);
            return out;
        };
        const auto circuit_boxes = [](circuit::gameplay::BlockState s, std::string_view release) {
            Boxes out;
            for (const auto& b : circuit::gameplay::physics::collision_boxes(s, release)) {
                std::array<int, 6> v{};
                const std::array<double, 6> d{b.min_x, b.min_y, b.min_z, b.max_x, b.max_y, b.max_z};
                for (std::size_t i = 0; i < 6; ++i) {
                    v[i] = static_cast<int>(std::lround(d[i] * 32.0));
                    require(static_cast<double>(v[i]) == d[i] * 32.0, "boxes in 1/32 block");
                }
                out.push_back(v);
            }
            std::ranges::sort(out);
            return out;
        };
        // The official boxes of a release's states, by Circuit state.
        const auto official = [&](std::string_view file, std::string_view release, std::map<std::uint32_t, Boxes>& out) {
            const auto* mapping = ContentMapping::for_game_version(release);
            std::istringstream lines(read_text(fixtures / "collision" / std::string(file)));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto tab = line.find('\t');
                require(tab != std::string::npos, line);
                const auto name = line.substr(0, tab);
                const auto boxes = parse_boxes(std::string_view(line).substr(tab + 1));
                if (name.find('[') != std::string::npos) {
                    const auto state = mapping->block(name);
                    require(state.has_value(), name);
                    out[state->raw()] = boxes;
                    continue;
                }
                const auto block = registry::find_block(release, name);
                require(block.has_value(), name);
                const auto info = registry::block(*block);
                for (auto s = info.first_state; s < info.first_state + info.state_count; ++s) {
                    const auto state = mapping->block(registry::notation(s));
                    require(state.has_value(), registry::notation(s));
                    out[state->raw()] = boxes;
                }
            }
        };
        std::map<std::uint32_t, Boxes> latest, older;
        official("collision-1.21.8.tsv", "1.21.8", latest);
        older = latest;
        official("collision-1.21.4-only.tsv", "1.21.4", older);
        std::size_t states = 0;
        for (const auto& [release, expected] : {std::pair{"1.21.8", &latest}, std::pair{"1.21.4", &older}}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            for (std::uint32_t wire = 0; wire < registry::wire_state_count(release); ++wire) {
                const auto internal = registry::from_wire(release, static_cast<std::int32_t>(wire));
                require(internal.has_value(), std::format("{} wire state {}", release, wire));
                const auto notation = registry::notation(*internal);
                const auto state = mapping->block(notation);
                require(state.has_value(), notation);
                const auto it = expected->find(state->raw());
                require(it != expected->end(), std::format("{} {}: no official boxes", release, notation));
                require(circuit_boxes(*state, release) == it->second, std::format("{} {}", release, notation));
                ++states;
            }
        }
        require(states == 27946 + 27866, std::format("{} states", states));
    });

    suite.run("replaceable blocks match both official servers", [&] {
        // tests/fixtures/collision/replaceable-*.txt: the blocks whose states
        // a falling block lands in (and falls into), by release.
        namespace registry = circuit::gameplay::registry;
        std::size_t states = 0, replaceable = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            std::set<std::string> blocks;
            std::istringstream lines(read_text(fixtures / "collision" / std::format("replaceable-{}.txt", release)));
            for (std::string line; std::getline(lines, line);)
                if (!line.empty() && line.front() != '#') blocks.insert(line);
            const auto* mapping = ContentMapping::for_game_version(release);
            for (std::uint32_t wire = 0; wire < registry::wire_state_count(release); ++wire) {
                const auto internal = registry::from_wire(release, static_cast<std::int32_t>(wire)).value();
                const auto notation = registry::notation(internal);
                const auto name = notation.substr(0, notation.find('['));
                const auto state = mapping->block(notation).value();
                const bool expected = blocks.contains(name);
                require(circuit::gameplay::block_replaceable(state) == expected, std::format("{} {}: replaceable {}", release, notation, expected));
                ++states;
                replaceable += expected ? 1 : 0;
            }
        }
        require(states == 27946 + 27866 && replaceable > 0, std::format("{} states, {} replaceable", states, replaceable));
    });

    // Rows of a fixture keyed by the properties that decide them
    // (tests/fixtures/collision/fluids-*.txt and flows-*.txt): the 1.21.8 file
    // and the 1.21.4 file of the blocks whose rows differ.
    using KeyedRows = std::map<std::string, std::vector<std::pair<std::map<std::string, std::string>, std::string>>>;
    const auto split_state = [](const std::string& key) {
        const auto open = key.find('[');
        std::map<std::string, std::string> props;
        if (open != std::string::npos) {
            std::istringstream parts(key.substr(open + 1, key.size() - open - 2));
            for (std::string kv; std::getline(parts, kv, ',');) props[kv.substr(0, kv.find('='))] = kv.substr(kv.find('=') + 1);
        }
        return std::pair{key.substr(0, open), props};
    };
    const auto read_keyed = [&](const std::string& file) {
        KeyedRows rows;
        std::istringstream lines(read_text(fixtures / "collision" / file));
        for (std::string line; std::getline(lines, line);) {
            if (line.empty() || line.front() == '#') continue;
            const auto space = line.find(' ');
            auto [name, props] = split_state(line.substr(0, space));
            rows[name].push_back({props, line.substr(space + 1)});
        }
        return rows;
    };
    const auto keyed_row = [&](const KeyedRows& latest, const KeyedRows& older_only, std::string_view release,
                               const std::string& notation) -> const std::string* {
        const auto [name, props] = split_state(notation);
        const auto& rows = release == "1.21.4" && older_only.contains(name) ? older_only : latest;
        const auto block = rows.find(name);
        if (block == rows.end()) return nullptr;
        const auto row = std::ranges::find_if(block->second, [&](const auto& r) {
            return std::ranges::all_of(r.first, [&](const auto& kv) { return props.contains(kv.first) && props.at(kv.first) == kv.second; });
        });
        return row == block->second.end() ? nullptr : &row->second;
    };

    suite.run("fluids and buckets treat every state as both official servers do", [&] {
        // tests/fixtures/collision/fluids-*.txt: each state's fluid, whether
        // it takes poured water and whether fluids replace it.
        namespace registry = circuit::gameplay::registry;
        const auto latest = read_keyed("fluids-1.21.8.txt"), older_only = read_keyed("fluids-1.21.4-only.txt");
        std::size_t states = 0, wet = 0, replaced = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            for (std::uint32_t wire = 0; wire < registry::wire_state_count(release); ++wire) {
                const auto notation = registry::notation(registry::from_wire(release, static_cast<std::int32_t>(wire)).value());
                const auto* row = keyed_row(latest, older_only, release, notation);
                require(row != nullptr, std::format("{} {}: no official row", release, notation));
                const auto state = mapping->block(notation).value();
                const auto fluid = circuit::gameplay::fluid_state(state);
                const auto ours = std::format("{} {} {}", fluid ? std::format("{}:{}", fluid->first, fluid->second) : "-",
                                              circuit::gameplay::takes_poured_water(state) ? 1 : 0,
                                              circuit::gameplay::fluids_replace(state) ? 1 : 0);
                require(ours == *row, std::format("{} {}: {} officially, {} here", release, notation, *row, ours));
                ++states;
                wet += ours.find(" 1 ") != std::string::npos ? 1 : 0;
                replaced += ours.ends_with(" 1") ? 1 : 0;
            }
        }
        std::cout << std::format("  {} states: {} take poured water, {} replaced by fluids\n", states, wet, replaced);
        require(states == 27946 + 27866 && wet > 0 && replaced > 0, std::format("{} states", states));
    });

    suite.run("flowing water and lava go into the states both official servers let them", [&] {
        // tests/fixtures/collision/flows-*.txt: whether each fluid took a
        // state's cell, where the report could tell.
        namespace registry = circuit::gameplay::registry;
        const auto latest = read_keyed("flows-1.21.8.txt"), older_only = read_keyed("flows-1.21.4-only.txt");
        std::size_t states = 0, told = 0, washed = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            for (std::uint32_t wire = 0; wire < registry::wire_state_count(release); ++wire) {
                const auto notation = registry::notation(registry::from_wire(release, static_cast<std::int32_t>(wire)).value());
                const auto* row = keyed_row(latest, older_only, release, notation);
                require(row != nullptr, std::format("{} {}: no official row", release, notation));
                ++states;
                if (*row == "-") continue;
                const auto state = mapping->block(notation).value();
                const auto ours = std::format("{}{}", circuit::gameplay::fluid_flows_into(state, false) ? 1 : 0,
                                              circuit::gameplay::fluid_flows_into(state, true) ? 1 : 0);
                require(ours == *row, std::format("{} {}: {} officially, {} here", release, notation, *row, ours));
                ++told;
                washed += *row == "11" ? 1 : 0;
            }
        }
        std::cout << std::format("  {} states, {} told: fluids go into {}\n", states, told, washed);
        require(states == 27946 + 27866 && washed > 0, std::format("{} states", states));
    });

    suite.run("blast resistance matches both official servers", [&] {
        // tests/fixtures/collision/resistance-*.txt: every block's
        // resistance as the official block report gives it.
        namespace registry = circuit::gameplay::registry;
        std::size_t blocks = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            std::istringstream lines(read_text(fixtures / "collision" / std::format("resistance-{}.txt", release)));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                const auto name = line.substr(std::string("minecraft:").size(), space - std::string("minecraft:").size());
                const auto expected = std::stof(line.substr(space + 1));
                const auto block = registry::find_block(release, name);
                require(block.has_value(), std::format("{} {}: in the registry", release, name));
                require(registry::block(*block).resistance == expected,
                        std::format("{} {}: {} != {}", release, name, registry::block(*block).resistance, expected));
                // The rules' resistance of its default state: the block's, or
                // its water's (100) when that state is waterlogged.
                const auto internal = registry::block(*block).default_state;
                bool waterlogged = false;
                for (const auto& [key, value] : registry::properties(internal)) waterlogged |= key == "waterlogged" && value == "true";
                const auto rules = circuit::gameplay::blast_resistance(circuit::gameplay::BlockState::registered(internal));
                require(rules == (waterlogged ? std::max(expected, 100.0f) : expected), std::format("{} {}: the rules' resistance {}", release, name, rules));
                ++blocks;
            }
        }
        require(blocks == 1105 + 1095, std::format("{} blocks", blocks));
    });

    suite.run("map colors match both official servers in every observed state", [&] {
        // tests/fixtures/maps/colors-*.txt: the base color a held map drew
        // for every state the probe placed (0 NONE, 12 WATER). The registry's
        // states, and the rules' own states of blocks they model.
        namespace registry = circuit::gameplay::registry;
        std::size_t states = 0, modeled = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            const auto& looks = circuit::gameplay::map_looks(release);
            std::istringstream lines(read_text(fixtures / "maps" / std::format("colors-{}.txt", release)));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                const auto notation = line.substr(0, space);
                const auto expected = std::stoi(line.substr(space + 1));
                const auto open = notation.find('[');
                const auto name = notation.substr(10, open == std::string::npos ? std::string::npos : open - 10);
                std::vector<registry::Property> props;
                if (open != std::string::npos)
                    for (std::size_t i = open + 1; i < notation.size() - 1;) {
                        const auto comma = std::min(notation.find(',', i), notation.size() - 1);
                        const auto eq = notation.find('=', i);
                        props.emplace_back(notation.substr(i, eq - i), notation.substr(eq + 1, comma - eq - 1));
                        i = comma + 1;
                    }
                const auto block = registry::find_block(release, name);
                const auto state = block ? registry::state_of(*block, props) : std::nullopt;
                require(state.has_value(), std::format("{} {}: in the registry", release, notation));
                const auto color = looks.of_registry(*state).color;
                require(color == expected, std::format("{} {}: Circuit draws {}, official {}", release, notation, color, expected));
                if (const auto s = mapping->block(notation); s && !s->is(circuit::gameplay::BlockType::other)) {
                    require(looks.of(*s).color == expected, std::format("{} {}: the rules' state draws {}", release, notation, looks.of(*s).color));
                    ++modeled;
                }
                ++states;
            }
        }
        require(states == 6639 + 6538 && modeled > 1000, std::format("{} states, {} modeled", states, modeled));
    });

    suite.run("piston push classes match both official servers", [&] {
        // tests/fixtures/collision/push-*.txt: how the official servers'
        // pistons treat every block (unextended pistons).
        namespace registry = circuit::gameplay::registry;
        using circuit::gameplay::BlockState;
        std::size_t blocks = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            std::istringstream lines(read_text(fixtures / "collision" / std::format("push-{}.txt", release)));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                const auto id = line.substr(0, space);
                const auto expected = line.substr(space + 1);
                const auto block = registry::find_block(release, id.substr(std::string("minecraft:").size()));
                require(block.has_value(), std::format("{} {}: in the registry", release, id));
                constexpr std::array<std::string_view, 4> names{"move", "destroy", "push_only", "immovable"};
                const auto compiled = names[static_cast<std::size_t>(registry::block(*block).push)];
                require(compiled == expected, std::format("{} {}: compiled {}, official {}", release, id, compiled, expected));
                // The rules treat the default state so, modeled or not
                // (pistons modeled by their own rules, unextended).
                const auto state = mapping->block(registry::notation(registry::block(*block).default_state));
                require(state.has_value(), std::format("{} {}: maps", release, id));
                const auto s = *state;
                const auto rules = circuit::gameplay::destroyed_by_piston(s)  ? "destroy"
                                 : !circuit::gameplay::is_movable(s) || s.is_air() ? (s.is_air() ? "push_only" : "immovable")
                                 : circuit::gameplay::push_only(s)            ? "push_only"
                                                                              : "move";
                require(rules == expected, std::format("{} {}: the rules {}, official {}", release, id, rules, expected));
                ++blocks;
            }
        }
        require(blocks == 1105 + 1095, std::format("{} blocks", blocks));
    });

    suite.run("note block instruments match both official servers", [&] {
        // tests/fixtures/collision/instrument-*.txt: the instrument every
        // block gives a note block, as the official servers report it.
        namespace registry = circuit::gameplay::registry;
        constexpr std::array<std::string_view, registry::instrument_count> names{
            "harp", "basedrum", "snare", "hat", "bass", "flute", "bell", "guitar", "chime", "xylophone", "iron_xylophone", "cow_bell",
            "didgeridoo", "bit", "banjo", "pling", "zombie", "skeleton", "creeper", "dragon", "wither_skeleton", "piglin", "custom_head"};
        std::size_t blocks = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            std::istringstream lines(read_text(fixtures / "collision" / std::format("instrument-{}.txt", release)));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                const auto id = line.substr(0, space);
                const auto block = registry::find_block(release, id.substr(std::string("minecraft:").size()));
                require(block.has_value(), std::format("{} {}: in the registry", release, id));
                const auto compiled = names[static_cast<std::size_t>(registry::block(*block).instrument)];
                require(compiled == line.substr(space + 1), std::format("{} {}: compiled {}, official {}", release, id, compiled, line.substr(space + 1)));
                ++blocks;
            }
        }
        require(blocks == 1105 + 1095, std::format("{} blocks", blocks));
    });

    suite.run("redstone conductors match both official servers in every state", [&] {
        // tests/fixtures/collision/conductor-*.txt: whether each block conducts
        // in every state, in none, or in the states with one property value.
        namespace registry = circuit::gameplay::registry;
        std::size_t blocks = 0, states = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            std::istringstream lines(read_text(fixtures / "collision" / std::format("conductor-{}.txt", release)));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                const auto id = line.substr(0, space);
                const auto expected = line.substr(space + 1);
                const auto block = registry::find_block(release, id.substr(std::string("minecraft:").size()));
                require(block.has_value(), std::format("{} {}: in the registry", release, id));
                const auto info = registry::block(*block);
                for (auto state = info.first_state; state < info.first_state + info.state_count; ++state) {
                    bool official = expected == "1";
                    if (expected.find('=') != std::string::npos) {
                        const auto eq = expected.find('=');
                        for (const auto& [key, value] : registry::properties(state))
                            if (key == expected.substr(0, eq)) official = value == expected.substr(eq + 1);
                    }
                    const auto notation = registry::notation(state);
                    require(registry::conducts(state) == official, std::format("{} {}: compiled {}", release, notation, !official));
                    // The rules agree, modeled or not.
                    const auto s = mapping->block(notation);
                    require(s.has_value(), std::format("{} {}: maps", release, notation));
                    require(circuit::gameplay::redstone_conductor(*s) == official, std::format("{} {}: the rules say {}", release, notation, !official));
                    ++states;
                }
                ++blocks;
            }
        }
        require(blocks == 1105 + 1095 && states > 50000, std::format("{} blocks, {} states", blocks, states));
    });

    suite.run("fences, panes and walls join every state as both official servers do", [&] {
        // tests/fixtures/collision/connection-*.txt: ten codes per state (or
        // per block when all its states agree); 1.21.4 as 1.21.8 except the
        // states its own file lists.
        namespace registry = circuit::gameplay::registry;
        using circuit::contracts::Direction;
        using circuit::gameplay::BlockState;
        const auto table = [&](const char* file) {
            std::map<std::string, std::string> out;
            std::istringstream lines(read_text(fixtures / "collision" / file));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                out[line.substr(0, space)] = line.substr(space + 1);
            }
            return out;
        };
        const auto newest = table("connection-1.21.8.txt");
        const auto older = table("connection-1.21.4-only.txt");
        const auto value = [](BlockState s, std::string_view key) {
            for (const auto& [k, v] : registry::properties(s.registry_state()))
                if (k == key) return v == "true" ? '1' : v == "false" ? '0' : v == "none" ? 'n' : v == "low" ? 'l' : 't';
            return '?';
        };
        std::size_t checked = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            const auto make = [&](std::string_view name) {
                const auto block = registry::find_block(release, name);
                require(block.has_value(), std::format("{} {}", release, name));
                return BlockState::registered(registry::block(*block).default_state);
            };
            const auto oak = make("oak_fence"), nether = make("nether_brick_fence"), pane = make("glass_pane"), bars = make("iron_bars"),
                       wall = make("cobblestone_wall");
            std::size_t states = 0;
            std::set<std::uint32_t> seen;
            for (const auto& [key, _] : newest) {
                const auto name = key.substr(0, key.find('['));
                const auto block = registry::find_block(release, name.substr(std::string("minecraft:").size()));
                if (!block) continue;
                const auto info = registry::block(*block);
                for (auto state = info.first_state; state < info.first_state + info.state_count; ++state) {
                    const auto notation = registry::notation(state);
                    if (!seen.insert(state).second) continue;
                    const auto find = [&](const std::map<std::string, std::string>& t) -> const std::string* {
                        for (const auto& k : {notation, name})
                            if (const auto it = t.find(k); it != t.end()) return &it->second;
                        return nullptr;
                    };
                    const std::string* row = release == std::string_view("1.21.4") ? find(older) : nullptr;
                    if (!row) row = find(newest);
                    require(row && row->size() == 10, std::format("{} {}: a row", release, notation));
                    const auto s = mapping->block(notation);
                    require(s.has_value(), std::format("{} {}: maps", release, notation));
                    std::string got;
                    for (const auto c : {oak, nether, pane, bars}) got += circuit::gameplay::connector_joins(c, *s, Direction::east) ? '1' : '0';
                    got += circuit::gameplay::connector_joins(wall, *s, Direction::east) ? 'l' : 'n';
                    const auto joined = circuit::gameplay::wall_under(wall, {false, true, false, true}, *s, release);
                    const auto east = circuit::gameplay::wall_under(wall, {false, true, false, false}, *s, release);
                    const auto alone = circuit::gameplay::wall_under(wall, {false, false, false, false}, *s, release);
                    got += {value(joined, "east"), value(joined, "up"), value(east, "east"), value(east, "up"), value(alone, "up")};
                    require(got == *row, std::format("{} {}: official {}, Circuit {}", release, notation, *row, got));
                    ++states;
                }
            }
            require(states == (release == std::string_view("1.21.8") ? 27946u : 27866u), std::format("{}: {} states", release, states));
            checked += states;
        }
        require(checked == 27946 + 27866, std::format("{} states", checked));
    });

    suite.run("stairs take their shapes from the stairs beside them as both official servers do", [&] {
        // tests/fixtures/collision/stairs.txt: every combination of air and
        // stairs of each facing and half on the four sides of oak stairs.
        namespace registry = circuit::gameplay::registry;
        using circuit::gameplay::BlockState;
        constexpr std::array<std::string_view, 4> facings{"north", "east", "south", "west"};
        constexpr std::array<std::string_view, 5> shapes{"straight", "inner_left", "inner_right", "outer_left", "outer_right"};
        std::size_t checked = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto stairs = [&](std::string_view kind, std::string_view facing, std::string_view half, std::string_view shape = "straight") {
                const auto block = registry::find_block(release, kind);
                require(block.has_value(), std::format("{} {}", release, kind));
                const std::vector<registry::Property> props{{"facing", std::string(facing)}, {"half", std::string(half)}, {"shape", std::string(shape)}};
                return BlockState::registered(registry::state_of(*block, props).value());
            };
            std::istringstream lines(read_text(fixtures / "collision" / "stairs.txt"));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                std::istringstream fields(line);
                std::string facing, half, kind, codes;
                fields >> facing >> half >> kind >> codes;
                require(codes.size() == 6561, line.substr(0, 40));
                std::array<BlockState, 9> options{BlockState::of(circuit::gameplay::BlockType::air)};
                for (std::size_t f = 0; f < 4; ++f)
                    for (std::size_t h = 0; h < 2; ++h) options[1 + 2 * f + h] = stairs(kind, facings[f], h == 0 ? "bottom" : "top");
                const auto center = stairs("oak_stairs", facing, half);
                for (std::size_t i = 0; i < codes.size(); ++i) {
                    std::array<BlockState, 4> around{};
                    for (std::size_t k = i, d = 0; d < 4; ++d, k /= 9) around[d] = options[k % 9];
                    const auto got = circuit::gameplay::stairs_with_neighbors(center, around);
                    const auto want = stairs("oak_stairs", facing, half, shapes[static_cast<std::size_t>(codes[i] - '0')]);
                    require(got == want, std::format("{} {} {} {} neighbors #{}: official {}, Circuit {}", release, facing, half, kind, i,
                                                     circuit::gameplay::block_notation(want), circuit::gameplay::block_notation(got)));
                    ++checked;
                }
            }
        }
        require(checked == 2 * 104976, std::format("{} combinations", checked));
    });

    suite.run("plants grow on the ground both official servers let them", [&] {
        // tests/fixtures/collision/plants-*.txt: for every state as support,
        // whether each plant stays on it with nothing else around. The rules
        // model them all: those that need only the block below or above, sugar
        // cane and cacti (more below), mushrooms in full light.
        namespace registry = circuit::gameplay::registry;
        using circuit::contracts::Direction;
        using circuit::gameplay::BlockState;
        const auto table = [&](const char* file) {
            std::map<std::string, std::string> out;
            std::istringstream lines(read_text(fixtures / "collision" / file));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                out[line.substr(0, space)] = line.substr(space + 1);
            }
            return out;
        };
        const auto newest = table("plants-1.21.8.txt");
        const auto older = table("plants-1.21.4-only.txt");
        // The modeled columns: the plant and the property its tested state has.
        const std::vector<std::pair<std::size_t, std::pair<std::string_view, std::vector<registry::Property>>>> modeled{
            {0, {"fern", {}}}, {1, {"tall_grass", {{"half", "lower"}}}}, {2, {"large_fern", {{"half", "lower"}}}}, {3, {"dead_bush", {}}},
            {4, {"short_grass", {}}}, {5, {"bush", {}}}, {6, {"short_dry_grass", {}}}, {7, {"tall_dry_grass", {}}}, {8, {"firefly_bush", {}}},
            {9, {"crimson_fungus", {}}}, {10, {"warped_fungus", {}}}, {11, {"crimson_roots", {}}}, {12, {"warped_roots", {}}},
            {13, {"nether_sprouts", {}}}, {14, {"wither_rose", {}}}, {15, {"mangrove_propagule", {}}}, {16, {"pink_petals", {}}},
            {17, {"wildflowers", {}}}, {19, {"azalea", {}}}, {20, {"flowering_azalea", {}}}, {22, {"nether_wart", {}}},
            {23, {"sweet_berry_bush", {}}}, {24, {"carrots", {}}}, {25, {"potatoes", {}}}, {26, {"beetroots", {}}},
            {27, {"melon_stem", {}}}, {28, {"pumpkin_stem", {}}}, {29, {"torchflower_crop", {}}}, {34, {"bamboo_sapling", {}}},
            {35, {"bamboo", {}}}, {36, {"sugar_cane", {}}}, {37, {"cactus", {}}}, {38, {"lily_pad", {}}}, {39, {"sea_pickle", {}}},
            {33, {"twisting_vines", {}}}, {42, {"weeping_vines", {}}}, {43, {"hanging_roots", {}}}, {44, {"spore_blossom", {}}},
            {45, {"cave_vines", {}}}, {46, {"pale_hanging_moss", {}}}, {31, {"small_dripleaf", {{"half", "lower"}}}},
            {32, {"big_dripleaf", {}}}, {40, {"brown_mushroom", {}}}, {41, {"red_mushroom", {}}}};
        // The last five columns hang under the state.
        constexpr std::size_t first_hanging = 42;
        std::size_t checked = 0, grows = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            std::vector<std::pair<std::size_t, BlockState>> plants;
            for (const auto& [column, plant] : modeled)
                if (const auto block = registry::find_block(release, plant.first))
                    plants.push_back({column, BlockState::registered(registry::state_of(*block, plant.second).value())});
            for (std::uint32_t wire = 0; wire < registry::wire_state_count(release); ++wire) {
                const auto notation = registry::notation(registry::from_wire(release, static_cast<std::int32_t>(wire)).value());
                const auto name = notation.substr(0, notation.find('['));
                const auto find = [&](const std::map<std::string, std::string>& t) -> const std::string* {
                    for (const auto& k : {notation, name})
                        if (const auto it = t.find(k); it != t.end()) return &it->second;
                    return nullptr;
                };
                const std::string* row = release == std::string_view("1.21.4") ? find(older) : nullptr;
                if (!row) row = find(newest);
                require(row != nullptr, std::format("{} {}: a row", release, notation));
                const auto support = mapping->block(notation).value();
                const auto air = BlockState::of(circuit::gameplay::BlockType::air);
                for (const auto& [column, plant] : plants) {
                    const auto side = column >= first_hanging ? Direction::up : Direction::down;
                    const auto around = [&](Direction d) { return d == side ? support : air; };
                    const char want = (*row)[column];
                    const char got = circuit::gameplay::block_supported(plant, around, release) ? '1' : '0';
                    require(want == got, std::format("{} {} on {}: official {}, Circuit {}", release, circuit::gameplay::block_notation(plant),
                                                     notation, want, got));
                    ++checked;
                    grows += got == '1' ? 1 : 0;
                }
            }
        }
        std::cout << std::format("  {} plant and support pairs, {} where the plant grows\n", checked, grows);
        require(grows > 0, "plants grow somewhere");
    });

    suite.run("sugar cane, cacti, mushrooms and small dripleaves stay where both official servers keep them", [&] {
        // tests/fixtures/collision/plant-contexts-*.txt: sugar cane on every
        // state with a water source beside it, and on sand with every state
        // beside the sand; a cactus on sand with every state beside it and
        // above it; mushrooms on every state at light 0 (but states that emit
        // light, whose own light the report did not reliably see); a small
        // dripleaf's waterlogged lower half on every state. States that did
        // not stay where they were set (?) are left out.
        namespace registry = circuit::gameplay::registry;
        using circuit::contracts::BlockPos;
        using circuit::gameplay::BlockState;
        const auto table = [&](const char* file) {
            std::map<std::string, std::string> out;
            std::istringstream lines(read_text(fixtures / "collision" / file));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                out[line.substr(0, space)] = line.substr(space + 1);
            }
            return out;
        };
        const auto newest = table("plant-contexts-1.21.8.txt");
        const auto older = table("plant-contexts-1.21.4-only.txt");
        std::size_t checked = 0, stays = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            const auto plant = [&](std::string_view name) {
                return BlockState::registered(registry::block(*registry::find_block(release, name)).default_state);
            };
            const auto cane = plant("sugar_cane"), cactus = plant("cactus"), sand = plant("sand");
            const auto brown = plant("brown_mushroom"), red = plant("red_mushroom");
            const auto wet_dripleaf = BlockState::registered(
                registry::state_of(*registry::find_block(release, "small_dripleaf"), {{{"half", "lower"}, {"waterlogged", "true"}}}).value());
            const auto water = circuit::gameplay::blocks::water_source();
            for (std::uint32_t wire = 0; wire < registry::wire_state_count(release); ++wire) {
                const auto notation = registry::notation(registry::from_wire(release, static_cast<std::int32_t>(wire)).value());
                const auto name = notation.substr(0, notation.find('['));
                const auto find = [&](const std::map<std::string, std::string>& t) -> const std::string* {
                    for (const auto& k : {notation, name})
                        if (const auto it = t.find(k); it != t.end()) return &it->second;
                    return nullptr;
                };
                const std::string* row = release == std::string_view("1.21.4") ? find(older) : nullptr;
                if (!row) row = find(newest);
                require(row != nullptr && row->size() == 7, std::format("{} {}: a row", release, notation));
                const auto state = mapping->block(notation).value();
                // The plant, and what stands where around it.
                // The plant, what stands where around it, the light at its
                // cell, the report's column.
                const bool emits = registry::light_emission(registry::from_wire(release, static_cast<std::int32_t>(wire)).value()) > 0;
                const std::array<std::tuple<BlockState, std::vector<std::pair<BlockPos, BlockState>>, const char*, std::uint8_t, std::size_t>, 7> contexts{{
                    {cane, {{{0, -1, 0}, state}, {{1, -1, 0}, water}}, "sugar cane on it, water beside", 15, 0},
                    {cane, {{{0, -1, 0}, sand}, {{1, -1, 0}, state}}, "sugar cane on sand, it beside the sand", 15, 1},
                    {cactus, {{{0, -1, 0}, sand}, {{1, 0, 0}, state}}, "a cactus on sand, it beside", 15, 2},
                    {cactus, {{{0, -1, 0}, sand}, {{0, 1, 0}, state}}, "a cactus on sand, it above", 15, 3},
                    {brown, {{{0, -1, 0}, state}}, "a brown mushroom on it in the dark", 0, 4},
                    {red, {{{0, -1, 0}, state}}, "a red mushroom on it in the dark", 0, 5},
                    {wet_dripleaf, {{{0, -1, 0}, state}}, "a small dripleaf in water on it", 15, 6}}};
                for (const auto& [what, around, label, light, column] : contexts) {
                    const char want = (*row)[column];
                    if (want == '?' || (light == 0 && emits)) continue;
                    const auto near = [&](BlockPos o) {
                        for (const auto& [at, s] : around)
                            if (at == o) return s;
                        return BlockState::of(circuit::gameplay::BlockType::air);
                    };
                    const char got = circuit::gameplay::block_supported_near(what, near, release, light) ? '1' : '0';
                    require(want == got, std::format("{} {} ({}): official {}, Circuit {}", release, notation, label, want, got));
                    ++checked;
                    stays += got == '1' ? 1 : 0;
                }
            }
        }
        std::cout << std::format("  {} pairs, {} where the plant stays\n", checked, stays);
        require(stays > 0, "they stay somewhere");
    });

    suite.run("fire stays and burns where both official servers keep it", [&] {
        // tests/fixtures/collision/fire-*.txt: fire in the air with every
        // state east of it (it stays beside a flammable block), fire on every
        // state and soul fire on every state. States that did not stay where
        // they were set (?) are left out.
        namespace registry = circuit::gameplay::registry;
        using circuit::contracts::BlockPos;
        using circuit::gameplay::BlockState;
        const auto table = [&](const char* file) {
            std::map<std::string, std::string> out;
            std::istringstream lines(read_text(fixtures / "collision" / file));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                out[line.substr(0, space)] = line.substr(space + 1);
            }
            return out;
        };
        const auto newest = table("fire-1.21.8.txt");
        const auto older = table("fire-1.21.4-only.txt");
        std::size_t checked = 0, flammable = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            const auto make = [&](std::string_view name) {
                return BlockState::registered(registry::block(*registry::find_block(release, name)).default_state);
            };
            const auto fire = make("fire"), soul_fire = make("soul_fire");
            for (std::uint32_t wire = 0; wire < registry::wire_state_count(release); ++wire) {
                const auto notation = registry::notation(registry::from_wire(release, static_cast<std::int32_t>(wire)).value());
                const auto name = notation.substr(0, notation.find('['));
                const auto find = [&](const std::map<std::string, std::string>& t) -> const std::string* {
                    for (const auto& k : {notation, name})
                        if (const auto it = t.find(k); it != t.end()) return &it->second;
                    return nullptr;
                };
                const std::string* row = release == std::string_view("1.21.4") ? find(older) : nullptr;
                if (!row) row = find(newest);
                require(row != nullptr && row->size() == 3, std::format("{} {}: a row", release, notation));
                const auto state = mapping->block(notation).value();
                const std::array<std::tuple<BlockState, BlockPos, const char*>, 3> contexts{{
                    {fire, {1, 0, 0}, "fire in the air beside it"}, {fire, {0, -1, 0}, "fire on it"}, {soul_fire, {0, -1, 0}, "soul fire on it"}}};
                for (std::size_t column = 0; column < contexts.size(); ++column) {
                    const auto& [what, at, label] = contexts[column];
                    const char want = (*row)[column];
                    if (want == '?') continue;
                    const auto near = [&](BlockPos o) { return o == at ? state : BlockState::of(circuit::gameplay::BlockType::air); };
                    const char got = circuit::gameplay::block_supported_near(what, near, release) ? '1' : '0';
                    require(want == got, std::format("{} {} ({}): official {}, Circuit {}", release, notation, label, want, got));
                    ++checked;
                    flammable += column == 0 && got == '1' ? 1 : 0;
                }
            }
        }
        std::cout << std::format("  {} pairs, {} flammable states\n", checked, flammable);
        require(flammable > 0, "some states burn");
    });

    suite.run("the block states that take random ticks are the official servers'", [&] {
        // tests/fixtures/collision/random-ticks-*.txt: every state of both versions.
        namespace registry = circuit::gameplay::registry;
        const auto table = [&](const char* file) {
            std::map<std::string, std::string> out;
            std::istringstream lines(read_text(fixtures / "collision" / file));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                out[line.substr(0, space)] = line.substr(space + 1);
            }
            return out;
        };
        const auto newest = table("random-ticks-1.21.8.txt");
        const auto older = table("random-ticks-1.21.4-only.txt");
        std::size_t checked = 0, ticking = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            for (std::uint32_t wire = 0; wire < registry::wire_state_count(release); ++wire) {
                const auto notation = registry::notation(registry::from_wire(release, static_cast<std::int32_t>(wire)).value());
                const auto name = notation.substr(0, notation.find('['));
                const auto find = [&](const std::map<std::string, std::string>& t) -> const std::string* {
                    for (const auto& k : {notation, name})
                        if (const auto it = t.find(k); it != t.end()) return &it->second;
                    return nullptr;
                };
                const std::string* row = release == std::string_view("1.21.4") ? find(older) : nullptr;
                if (!row) row = find(newest);
                require(row != nullptr && row->size() == 1, std::format("{} {}: a row", release, notation));
                const char got = circuit::gameplay::takes_random_ticks(mapping->block(notation).value()) ? '1' : '0';
                require((*row)[0] == got, std::format("{} {}: official {}, Circuit {}", release, notation, (*row)[0], got));
                ++checked;
                ticking += got == '1' ? 1 : 0;
            }
        }
        std::cout << std::format("  {} states, {} take random ticks\n", checked, ticking);
    });

    suite.run("the blocks lava sets fire beside are the official servers'", [&] {
        // tests/fixtures/collision/lava-ignites-*.txt: every block of both versions.
        namespace registry = circuit::gameplay::registry;
        const auto table = [&](const char* file) {
            std::map<std::string, char> out;
            std::istringstream lines(read_text(fixtures / "collision" / file));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                out[line.substr(0, space)] = line[space + 1];
            }
            return out;
        };
        const auto newest = table("lava-ignites-1.21.8.txt");
        const auto older = table("lava-ignites-1.21.4-only.txt");
        std::size_t checked = 0, ignited = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            for (std::uint32_t wire = 0; wire < registry::wire_state_count(release); ++wire) {
                const auto notation = registry::notation(registry::from_wire(release, static_cast<std::int32_t>(wire)).value());
                const auto name = notation.substr(0, notation.find('['));
                auto it = release == std::string_view("1.21.4") ? older.find(name) : older.end();
                if (it == older.end()) it = newest.find(name);
                require(it != newest.end(), std::format("{} {}: a row", release, name));
                const char got = circuit::gameplay::ignited_by_lava(mapping->block(notation).value()) ? '1' : '0';
                require(it->second == got, std::format("{} {}: official {}, Circuit {}", release, notation, it->second, got));
                ++checked;
                ignited += got == '1' ? 1 : 0;
            }
        }
        std::cout << std::format("  {} states, {} ignited by lava\n", checked, ignited);
        require(ignited > 0, "lava ignites some");
    });

    suite.run("every bottle brews with every item as on the official servers", [&] {
        // tests/fixtures/collision/brewing.txt: the potion registry, the
        // ingredients and every mix of both versions.
        namespace potions = circuit::gameplay::potions;
        const auto item = [](std::string_view n) { return circuit::gameplay::items::by_name(n).value(); };
        std::istringstream lines(read_text(fixtures / "collision" / "brewing.txt"));
        std::set<std::uint16_t> ingredients;
        std::map<std::tuple<std::uint16_t, std::string, std::uint16_t>, potions::Bottle> mixes;
        std::size_t potion_count = 0;
        for (std::string line; std::getline(lines, line);) {
            if (line.empty() || line.front() == '#') continue;
            std::istringstream words(line);
            std::string kind;
            words >> kind;
            if (kind == "potion") {
                std::uint32_t id{};
                std::string name;
                words >> id >> name;
                require(potions::id(name) == id, std::format("potion {}: official id {}", name, id));
                ++potion_count;
            } else if (kind == "ingredient") {
                std::string name;
                words >> name;
                ingredients.insert(item(name));
            } else {
                std::string from, potion, with, to, made;
                words >> from >> potion >> with >> to >> made;
                const auto output = potions::id(made);
                require(kind == "mix" && potions::id(potion) && output, "known input and output potions");
                const auto key = std::tuple{item(from), potion, item(with)};
                require(mixes.emplace(key, potions::Bottle{item(to), potions::names()[*output]}).second, "unique brewing input");
            }
        }
        require(potion_count == potions::names().size(), "every potion");
        std::size_t checked = 0;
        for (std::uint16_t id = 1; circuit::gameplay::items::info(id); ++id) {
            require(potions::ingredient(id) == ingredients.contains(id), std::format("item {}: an ingredient or not", id));
            for (const auto bottle : {circuit::gameplay::items::potion, circuit::gameplay::items::splash_potion, circuit::gameplay::items::lingering_potion})
                for (const auto potion : potions::names()) {
                    const auto it = mixes.find({bottle, std::string(potion), id});
                    const auto actual = potions::mix({bottle, potion}, id);
                    require(it == mixes.end() ? !actual : actual && *actual == it->second,
                            std::format("{} {} with item {}", circuit::gameplay::items::info(bottle)->name, potion, id));
                    ++checked;
                }
        }
        std::cout << std::format("  {} bottles and items, {} mixes\n", checked, mixes.size());
        require(mixes.size() == 281, "281 mixes");
    });

    suite.run("every item burns in furnaces as long as on the official servers", [&] {
        // tests/fixtures/collision/fuel-*.txt: every item of both versions.
        const auto table = [&](const char* file) {
            std::map<std::string, std::int32_t> out;
            std::istringstream lines(read_text(fixtures / "collision" / file));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                out[line.substr(0, space)] = std::stoi(line.substr(space + 1));
            }
            return out;
        };
        const auto newest = table("fuel-1.21.8.txt");
        const auto older = table("fuel-1.21.4-only.txt");
        std::size_t checked = 0, fuels = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto& rows = release == std::string_view("1.21.4") ? older : newest;
            for (const auto& [name, ticks] : newest) {
                const auto it = rows.find(name);
                const auto want = it != rows.end() ? it->second : ticks;
                const auto item = circuit::gameplay::items::by_name(name);
                if (!item) continue;
                const auto got = circuit::gameplay::fuel_burn_time(*item);
                require(got == want, std::format("{} {}: official {}, Circuit {}", release, name, want, got));
                ++checked;
                fuels += got > 0 ? 1 : 0;
            }
        }
        std::cout << std::format("  {} items, {} fuels\n", checked, fuels);
        require(fuels > 0, "some items burn");
    });

    suite.run("snow layers stay where both official servers keep them", [&] {
        // tests/fixtures/collision/snow-*.txt: a snow layer on every state.
        // States that did not stay where they were set (?) are left out.
        namespace registry = circuit::gameplay::registry;
        using circuit::contracts::BlockPos;
        using circuit::gameplay::BlockState;
        const auto table = [&](const char* file) {
            std::map<std::string, std::string> out;
            std::istringstream lines(read_text(fixtures / "collision" / file));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                out[line.substr(0, space)] = line.substr(space + 1);
            }
            return out;
        };
        const auto newest = table("snow-1.21.8.txt");
        const auto older = table("snow-1.21.4-only.txt");
        std::size_t checked = 0, stays = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            const auto snow = BlockState::registered(registry::block(*registry::find_block(release, "snow")).default_state);
            for (std::uint32_t wire = 0; wire < registry::wire_state_count(release); ++wire) {
                const auto notation = registry::notation(registry::from_wire(release, static_cast<std::int32_t>(wire)).value());
                const auto name = notation.substr(0, notation.find('['));
                const auto find = [&](const std::map<std::string, std::string>& t) -> const std::string* {
                    for (const auto& k : {notation, name})
                        if (const auto it = t.find(k); it != t.end()) return &it->second;
                    return nullptr;
                };
                const std::string* row = release == std::string_view("1.21.4") ? find(older) : nullptr;
                if (!row) row = find(newest);
                require(row != nullptr && row->size() == 1, std::format("{} {}: a row", release, notation));
                if ((*row)[0] == '?') continue;
                const auto state = mapping->block(notation).value();
                const auto near = [&](BlockPos o) { return o == BlockPos{0, -1, 0} ? state : BlockState::of(circuit::gameplay::BlockType::air); };
                const char got = circuit::gameplay::block_supported_near(snow, near, release) ? '1' : '0';
                require((*row)[0] == got, std::format("{} snow on {}: official {}, Circuit {}", release, notation, (*row)[0], got));
                ++checked;
                stays += got == '1' ? 1 : 0;
            }
        }
        std::cout << std::format("  {} states, {} under a snow layer\n", checked, stays);
        require(stays > 0, "snow lies somewhere");
    });

    suite.run("blocks that need support stay where both official servers keep them", [&] {
        // tests/fixtures/collision/support-*.txt: for every state as support,
        // whether flowers and saplings (the poppy's column), torches, carpets,
        // lanterns standing and hanging, wall torches, ladders, signs and
        // banners standing and on walls, and skulls stay.
        namespace registry = circuit::gameplay::registry;
        using circuit::contracts::Direction;
        using circuit::gameplay::BlockState;
        const auto table = [&](const char* file) {
            std::map<std::string, std::string> out;
            std::istringstream lines(read_text(fixtures / "collision" / file));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                out[line.substr(0, space)] = line.substr(space + 1);
            }
            return out;
        };
        const auto newest = table("support-1.21.8.txt");
        const auto older = table("support-1.21.4-only.txt");
        // Blocks that removed themselves when the report set them unsupported.
        const std::set<std::string> vanished{"minecraft:rail", "minecraft:powered_rail", "minecraft:detector_rail", "minecraft:activator_rail",
                                             "minecraft:redstone_wire", "minecraft:fire", "minecraft:soul_fire"};
        constexpr std::array<std::string_view, 23> plants{
            "dandelion", "poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip", "pink_tulip",
            "oxeye_daisy", "cornflower", "lily_of_the_valley", "torchflower", "closed_eyeblossom", "open_eyeblossom", "oak_sapling",
            "spruce_sapling", "birch_sapling", "jungle_sapling", "acacia_sapling", "dark_oak_sapling", "cherry_sapling", "pale_oak_sapling"};
        std::size_t checked = 0;
        for (const auto release : {"1.21.8", "1.21.4"}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            const auto make = [&](std::string_view name, std::vector<registry::Property> props = {}) {
                const auto block = registry::find_block(release, name);
                require(block.has_value(), std::format("{} {}", release, name));
                return BlockState::registered(registry::state_of(*block, props).value());
            };
            std::vector<BlockState> plant_states;
            for (const auto p : plants) plant_states.push_back(make(p));
            const auto torch = make("torch"), carpet = make("white_carpet"), lantern = make("lantern"),
                       hanging = make("lantern", {{"hanging", "true"}}), wall_torch = make("wall_torch", {{"facing", "north"}}),
                       ladder = make("ladder", {{"facing", "north"}}), sign = make("oak_sign"), wall_sign = make("oak_wall_sign", {{"facing", "north"}}),
                       banner = make("white_banner"), wall_banner = make("white_wall_banner", {{"facing", "north"}}), skull = make("skeleton_skull");
            std::set<std::uint32_t> seen;
            for (const auto& [key, _] : newest) {
                const auto name = key.substr(0, key.find('['));
                if (vanished.contains(name)) continue;
                const auto block = registry::find_block(release, name.substr(std::string("minecraft:").size()));
                if (!block) continue;
                const auto info = registry::block(*block);
                for (auto state = info.first_state; state < info.first_state + info.state_count; ++state) {
                    if (!seen.insert(state).second) continue;
                    const auto notation = registry::notation(state);
                    const auto find = [&](const std::map<std::string, std::string>& t) -> const std::string* {
                        for (const auto& k : {notation, name})
                            if (const auto it = t.find(k); it != t.end()) return &it->second;
                        return nullptr;
                    };
                    const std::string* row = release == std::string_view("1.21.4") ? find(older) : nullptr;
                    if (!row) row = find(newest);
                    require(row && row->size() == 15, std::format("{} {}: a row", release, notation));
                    const auto x = mapping->block(notation);
                    require(x.has_value(), std::format("{} {}: maps", release, notation));
                    const auto air = BlockState::of(circuit::gameplay::BlockType::air);
                    const auto with = [&](Direction side) { return [&, side](Direction d) { return d == side ? *x : air; }; };
                    const auto on = [&](BlockState s) { return circuit::gameplay::block_supported(s, with(Direction::down), release) ? '1' : '0'; };
                    for (const auto& p : plant_states)
                        require(on(p) == (*row)[0], std::format("{} {} under {}: official {}", release, notation, circuit::gameplay::block_notation(p), (*row)[0]));
                    const auto behind = [&](BlockState s) { return circuit::gameplay::block_supported(s, with(Direction::south), release) ? '1' : '0'; };
                    const std::string got{on(plant_states[15]), on(torch), on(carpet), on(lantern),
                                          circuit::gameplay::block_supported(hanging, with(Direction::up), release) ? '1' : '0',
                                          behind(wall_torch), behind(ladder), on(sign), behind(wall_sign), on(banner), behind(wall_banner), on(skull)};
                    const std::string want{(*row)[1], (*row)[2], (*row)[3], (*row)[4], (*row)[7], (*row)[8], (*row)[9],
                                           (*row)[10], (*row)[11], (*row)[12], (*row)[13], (*row)[14]};
                    require(got == want, std::format("{} {}: official {}, Circuit {}", release, notation, want, got));
                    ++checked;
                }
            }
        }
        // Every state of both versions but the ones that vanished.
        require(checked == 52010, std::format("{} states", checked));
    });

    suite.run("placed doors take their hinges as both official servers give them", [&] {
        // tests/fixtures/placement/hinge.txt: every combination of air, stone,
        // glass and door halves beside a door, for each facing and click side.
        using circuit::contracts::Direction;
        using circuit::gameplay::BlockState;
        namespace blocks = circuit::gameplay::blocks;
        const std::map<std::string, Direction> facings{{"north", Direction::north}, {"east", Direction::east}, {"south", Direction::south}, {"west", Direction::west}};
        std::istringstream lines(read_text(fixtures / "placement" / "hinge.txt"));
        std::size_t checked = 0;
        for (std::string line; std::getline(lines, line);) {
            if (line.empty() || line.front() == '#') continue;
            std::istringstream fields(line);
            std::string facing_name, codes;
            double side{};
            fields >> facing_name >> side >> codes;
            require(codes.size() == 2401, line.substr(0, 20));
            const auto facing = facings.at(facing_name);
            const auto door = blocks::door(blocks::DoorKind::oak, facing, false);
            const std::array<BlockState, 7> options{BlockState::of(circuit::gameplay::BlockType::air), blocks::stone(),
                                                    blocks::door(blocks::DoorKind::oak, facing, false, false), blocks::door(blocks::DoorKind::oak, facing, false, true),
                                                    blocks::door(blocks::DoorKind::oak, facing, true, false), blocks::door(blocks::DoorKind::oak, facing, true, true),
                                                    blocks::glass()};
            for (std::size_t i = 0; i < codes.size(); ++i) {
                std::array<BlockState, 4> sides{};
                for (std::size_t k = i, c = 0; c < 4; ++c, k /= 7) sides[c] = options[k % 7];
                const bool right = circuit::gameplay::door_right_hinge(door, sides, side - 0.5);
                require((right ? 'R' : 'L') == codes[i], std::format("{} {} #{}: official {}", facing_name, side, i, codes[i]));
                ++checked;
            }
        }
        require(checked == 8 * 2401, std::format("{} placements", checked));
    });

    suite.run("players place blocks from items as both official servers do", [&] {
        // tests/fixtures/placement: every block item in fifteen contexts. Each
        // state Circuit places must be the official one, and under the newest
        // rules every item that the official servers place must be placed.
        using namespace circuit::test;
        using circuit::contracts::Direction;
        using circuit::contracts::PlayerUse;
        struct Context {
            Direction face;
            float y;
            Direction horizontal;
            Direction look;
        };
        const auto yaw_of = [](Direction d) { return d == Direction::south ? 0.0f : d == Direction::west ? 90.0f : d == Direction::north ? 180.0f : 270.0f; };
        constexpr auto S = Direction::south, W = Direction::west, N = Direction::north, E = Direction::east;
        const std::array<Context, 15> contexts{{{Direction::up, 1.0f, S, S}, {Direction::up, 1.0f, W, W}, {Direction::up, 1.0f, N, N},
                                                {Direction::up, 1.0f, E, E}, {Direction::up, 1.0f, N, Direction::down},
                                                {Direction::up, 1.0f, N, Direction::up}, {Direction::down, 0.0f, N, N},
                                                {N, 0.25f, S, S}, {N, 0.75f, S, S}, {E, 0.25f, W, W}, {E, 0.75f, W, W},
                                                {S, 0.25f, N, N}, {S, 0.75f, N, N}, {W, 0.25f, E, E}, {W, 0.75f, E, E}}};
        const auto read = [&](const char* file, std::set<std::string>* absent) {
            std::map<std::string, std::array<std::string, 15>> out;
            std::ifstream lines(fixtures / "placement" / file);
            require(lines.is_open(), file);
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                std::istringstream fields(line);
                std::string item;
                fields >> item;
                if (item == "absent") {
                    require(absent != nullptr, "unexpected absence list");
                    for (std::string a; fields >> a;) require(absent->insert(a).second, a);
                    continue;
                }
                std::array<std::string, 15> states;
                for (std::size_t i = 0; i < 15; ++i) {
                    require(bool(fields >> states[i]), item);
                    require(i || states[i] != "\"", item);
                    if (states[i] == "\"") states[i] = states[i - 1];
                }
                require((fields >> std::ws).eof(), item);
                require(out.emplace(item, states).second, item);
            }
            return out;
        };
        // Properties in key order, for comparing notations.
        const auto canonical = [](std::string notation) {
            const auto open = notation.find('[');
            if (open == std::string::npos) return notation;
            std::vector<std::string> props;
            std::istringstream in(notation.substr(open + 1, notation.size() - open - 2));
            for (std::string p; std::getline(in, p, ',');) props.push_back(p);
            std::ranges::sort(props);
            std::string out = notation.substr(0, open + 1);
            for (std::size_t i = 0; i < props.size(); ++i) out += (i ? "," : "") + props[i];
            return out + "]";
        };
        std::set<std::string> absent;
        const auto newest = read("placement-1.21.8.txt", nullptr);
        const auto older = read("placement-1.21.4-only.txt", &absent);
        require(newest.size() == 965 && older.size() == 4 && absent.size() == 10, "incomplete placement reports");
        for (const auto& [item, states] : older) require(newest.contains(item) && !absent.contains(item), item);
        for (const auto& item : absent) require(newest.contains(item), item);
        for (const auto& [release, newest_rule_set] : {std::pair{"java-1.21.8", false}, std::pair{"java-1.21.4", false},
                                                       std::pair{"java-1.21.8", true}, std::pair{"java-1.21.4", true}}) {
            std::size_t compared = 0;
            std::vector<std::string> mismatches;
            const bool old = release == std::string_view("java-1.21.4");
            const auto& bundle = **circuit::contracts::BundleRegistry::select_for_simulation(release);
            EngineRun run;
            auto engine = (newest_rule_set ? newest_rules(run.factory()) : run.factory())(bundle, 7, {}, nullptr);
            Admissions admit;
            engine->advance(admit({ticket(1, {2, 0}, 4)}));
            const circuit::contracts::PlayerKey alex{1, 2};
            // The newest rules take uses only from a player in the world.
            if (newest_rule_set)
                engine->advance(admit({circuit::contracts::PlayerPresence{alex, {30.5, 100.0, 8.5}}, circuit::contracts::PlayerMode{alex, 1}}));
            const auto grass = registry_block("grass_block", {{"snowy", "false"}});
            std::set<std::string> placed_items, unplaced;
            for (const auto& [item, official_8] : newest) {
                if (old && absent.contains(item)) continue;
                const auto& official = old && older.contains(item) ? older.at(item) : official_8;
                const auto id = circuit::gameplay::items::by_name(item);
                require(id.has_value(), item + ": in the item registry");
                // The cells are cleared in a tick of their own; what earlier items
                // left (the drop of a door half left without the other) goes.
                std::vector<CommandBody> clear;
                for (std::size_t k = 0; k < contexts.size(); ++k)
                    for (int dx = -1; dx <= 1; ++dx)
                        for (int dy = -1; dy <= 1; ++dy)
                            for (int dz = -1; dz <= 1; ++dz) clear.push_back(place({static_cast<std::int32_t>(k) * 4 + dx, 1 + dy, dz}, blocks::air()));
                engine->advance(admit(std::move(clear)));
                std::vector<CommandBody> commands;
                const auto before = engine->dump();
                for (const auto& e : before.overworld().entities) commands.push_back(circuit::contracts::RemoveEntity{e.id});
                commands.push_back(circuit::contracts::SetPlayerSlot{alex, 36, {*id, 1, 0}});
                for (std::size_t k = 0; k < contexts.size(); ++k) {
                    const BlockPos target{static_cast<std::int32_t>(k) * 4, 1, 0};
                    commands.push_back(place(target.relative(Direction::down), grass));
                    const auto& c = contexts[k];
                    const auto clicked = target.relative(circuit::contracts::opposite(c.face));
                    if (c.face != Direction::up) commands.push_back(place(clicked, blocks::stone()));
                    PlayerUse use{alex, 36, clicked, c.face, c.horizontal, c.look, false, false, 3, 3};
                    const auto step = [](Direction d, int axis) { return d == (axis == 0 ? E : S) ? 1.0f : d == (axis == 0 ? W : N) ? 0.0f : 0.5f; };
                    use.cursor_x = step(c.face, 0);
                    use.cursor_y = c.y;
                    use.cursor_z = step(c.face, 2);
                    use.yaw = yaw_of(c.horizontal);
                    use.barred = newest_rule_set; // The recorded player was no operator.
                    commands.push_back(use);
                }
                engine->advance(admit(std::move(commands)));
                const auto dump = engine->dump();

                for (std::size_t k = 0; k < contexts.size(); ++k) {
                    const auto s = state_at(dump, {static_cast<std::int32_t>(k) * 4, 1, 0});
                    if (s.is_air()) {
                        if (official[k] != "none") unplaced.insert(item);
                        continue;
                    }
                    placed_items.insert(item);
                    // A vine's head takes a random age (a level-random draw),
                    // which the report's draws do not reproduce here.
                    const auto ageless = [](std::string n) {
                        if (n.starts_with("minecraft:weeping_vines[") || n.starts_with("minecraft:twisting_vines[") || n.starts_with("minecraft:cave_vines[")) {
                            const auto at = n.find("age=");
                            n.erase(at, n.find_first_of(",]", at) - at + (n[n.find_first_of(",]", at)] == ',' ? 1 : 0));
                        }
                        return n;
                    };
                    const auto got = ageless(canonical(circuit::gameplay::block_notation(s)));
                    if (got != ageless(canonical(official[k]))) mismatches.push_back(std::format("{} {} context {}: official {}, Circuit {}", release, item, k, official[k], got));
                    ++compared;
                }
            }
            for (const auto& m : mismatches) std::cout << m << '\n';
            require(mismatches.empty(), std::format("{} placements differ", mismatches.size()));
            std::cout << std::format("{} under {} rules: {} comparisons, {} items placed, {} items not placed yet\n",
                                     release, newest_rule_set ? "the newest" : "the default", compared, placed_items.size(), unplaced.size());
            if (newest_rule_set) {
                for (const auto& item : unplaced) std::cout << "  not placed: " << item << '\n';
            }
            require(!newest_rule_set || unplaced.empty(), std::format("{} items not placed", unplaced.size()));
            // The coverage that was reviewed; the older rules place no more items.
            require(compared >= (newest_rule_set ? old ? 13617u : 13737u : old ? 11768u : 11843u), "fewer placements checked than the reviewed baseline");
            run.finish("placement");
        }
    });

    suite.run("light properties match both official servers", [&] {
        // tests/fixtures/light: every state's emission, dampening and
        // occlusion shape as the official servers report them.
        namespace registry = circuit::gameplay::registry;
        std::size_t states = 0;
        for (const auto& [file, release] : {std::pair{"states-1.21.8.tsv", "1.21.8"}, std::pair{"states-1.21.4-only.tsv", "1.21.4"}}) {
            const auto* mapping = ContentMapping::for_game_version(release);
            std::istringstream lines(read_text(fixtures / "light" / file));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                std::vector<std::string> f;
                for (std::size_t i = 0; i <= line.size();) {
                    const auto tab = std::min(line.find('\t', i), line.size());
                    f.push_back(line.substr(i, tab - i));
                    i = tab + 1;
                }
                require(f.size() == 4, line);
                const auto state = mapping->block(f[0]);
                require(state.has_value(), std::format("{}: {}", f[0], state ? "" : state.error()));
                const auto info = circuit::gameplay::light_info(*state);
                require(info.emission == std::stoi(f[1]) && info.dampening == std::stoi(f[2]),
                        std::format("{} {}: emission {} dampening {}", release, f[0], info.emission, info.dampening));
                if (f[3] == "-") {
                    require(info.shape == 0, std::format("{} {}: occludes by shape", release, f[0]));
                } else {
                    // The faces the reported boxes touch, against the registry's.
                    std::vector<std::array<int, 6>> boxes;
                    for (std::size_t i = 0; i <= f[3].size();) {
                        const auto semi = std::min(f[3].find(';', i), f[3].size());
                        std::array<int, 6> b{};
                        std::istringstream in(f[3].substr(i, semi - i));
                        for (auto& v : b) {
                            in >> v;
                            in.ignore(1);
                        }
                        boxes.push_back(b);
                        i = semi + 1;
                    }
                    constexpr std::array<std::pair<int, int>, 6> faces{{{1, 0}, {1, 1}, {2, 0}, {2, 1}, {0, 0}, {0, 1}}};
                    for (std::size_t d = 0; d < 6; ++d) {
                        const auto [axis, side] = faces[d];
                        const int u = axis == 0 ? 1 : 0, v = axis == 2 ? 1 : 2;
                        std::array<std::uint64_t, 4> want{};
                        for (const auto& b : boxes)
                            if ((side == 0 && b[static_cast<std::size_t>(axis)] == 0) || (side == 1 && b[static_cast<std::size_t>(axis) + 3] == 16))
                                for (int a = b[static_cast<std::size_t>(u)]; a < b[static_cast<std::size_t>(u) + 3]; ++a)
                                    for (int c = b[static_cast<std::size_t>(v)]; c < b[static_cast<std::size_t>(v) + 3]; ++c)
                                        want[static_cast<std::size_t>((a * 16 + c) / 64)] |= std::uint64_t{1} << ((a * 16 + c) % 64);
                        require(info.shape != 0 && registry::light_face(info.shape, static_cast<circuit::contracts::Direction>(d)) == want,
                                std::format("{} {}: face {}", release, f[0], d));
                    }
                }
                ++states;
            }
        }
        require(states == 27958, std::format("{} states", states));
    });

    suite.run("canonical text round trip", [&] {
        const auto f = parse(read_text(fixtures / "documented" / "lamp_timing.ctrace"));
        const auto text = write_fixture(f);
        require(write_fixture(parse(text)) == text, "write(parse(write(f))) is stable");
        require(f.source == circuit::contracts::EvidenceSource::documented_behavior && !f.is_skeleton(), "fields");
    });

    suite.run("content mapping round trips every target-version state", [] {
        namespace registry = circuit::gameplay::registry;
        // Every wire state of each version has exactly one Circuit state, whose
        // notation names every property.
        for (const auto* release : {"1.21.8", "1.21.4"}) {
            const auto* m = ContentMapping::for_game_version(release);
            require(m != nullptr, "mapping availability");
            const auto wires = registry::wire_state_count(release);
            require(wires > 27000, "every wire state");
            std::set<std::uint32_t> raws;
            for (std::uint32_t wire = 0; wire < wires; ++wire) {
                const auto internal = registry::from_wire(release, static_cast<std::int32_t>(wire));
                require(internal && registry::to_wire(release, *internal) == static_cast<std::int32_t>(wire), "wire round trip");
                const auto notation = registry::notation(*internal);
                const auto s = m->block(notation);
                require(s.has_value(), std::format("{} {}: {}", release, notation, s ? "" : s.error()));
                require(m->notation(*s) == notation, std::format("{}: {} -> {}", release, notation, m->notation(*s)));
                require(raws.insert(s->raw()).second, std::format("{}: {} shares its state", release, notation));
            }
        }
        const auto* m = ContentMapping::for_game_version("1.21.8");
        require(!ContentMapping::for_game_version("1.20.4"), "no mapping for other versions");
        // Every valid Circuit state of a 1.21.8 block is one of its wire states.
        unsigned states = 0;
        circuit::gameplay::for_each_block_state([&](circuit::gameplay::BlockState s) {
            if (s.is(circuit::gameplay::BlockType::other) && !registry::to_wire("1.21.8", s.registry_state())) return;
            ++states;
            const auto back = m->block(m->notation(s));
            require(back && *back == s, std::format("round trip {} via {}", s.raw(), m->notation(s)));
        });
        require(states == registry::wire_state_count("1.21.8"), std::format("{} states", states));
        for (std::uint16_t i = 1; i <= circuit::gameplay::items::max_id; ++i)
            require(m->item(m->item_name(i)) == i, "item round trip");
    });

    suite.run("unrepresentable content is reported", [] {
        const auto* m = ContentMapping::for_game_version("1.21.8");
        const auto unsupported = [&](std::string_view s) {
            const auto r = m->block(s);
            require(!r && r.error().find("unsupported") != std::string::npos, std::format("{} -> {}", s, r ? "ok" : r.error()));
        };
        require(m->block("minecraft:repeater[delay=1,facing=west,locked=true,powered=false]").has_value(), "locked repeaters are modeled");
        require(m->block("minecraft:chest[facing=north,type=single,waterlogged=true]")
                    == circuit::gameplay::blocks::chest(circuit::contracts::Direction::north).with_flag(true),
                "waterlogged chests are represented");
        require(m->block("minecraft:white_wool")->is(circuit::gameplay::BlockType::other), "blocks without rules of their own are registry states");
        require(m->block("minecraft:trapped_chest[facing=north,type=right,waterlogged=false]")
                    == circuit::gameplay::blocks::chest(circuit::contracts::Direction::north, circuit::gameplay::blocks::ChestType::right, true),
                "trapped chests are chests of their own kind");
        require(m->block("minecraft:chest[facing=north,type=left,waterlogged=false]")
                    == circuit::gameplay::blocks::chest(circuit::contracts::Direction::north, circuit::gameplay::blocks::ChestType::left),
                "double chest halves are modeled");
        require(m->block("minecraft:comparator[facing=north,mode=subtract,powered=true]")
                    == circuit::gameplay::blocks::comparator(circuit::contracts::Direction::south, true, true),
                "comparator facing names the input side (unverified convention)");
        unsupported("examplemod:gadget");
        const auto* old = ContentMapping::for_game_version("1.21.4");
        require(!old->block("minecraft:dried_ghast[facing=north,hydration=0,waterlogged=false]").has_value(), "1.21.8 blocks in 1.21.4");
        require(m->block("minecraft:creaking_heart[axis=y,creaking_heart_state=awake,natural=true]").has_value() &&
                    old->block("minecraft:creaking_heart[active=true,axis=y,natural=true]").has_value() &&
                    !m->block("minecraft:creaking_heart[active=true,axis=y,natural=true]").has_value(),
                "each version has its own creaking heart schema");
        require(!m->block("minecraft:stone[snowy=true]").has_value(), "unknown property");
        require(!m->block("minecraft:dirt[snowy=true]").has_value(), "unknown property of a registry block");
        require(!m->block("minecraft:repeater[delay=1,facing=west]").has_value(), "missing modeled property");
        require(!m->block("minecraft:repeater[delay=5,facing=west,powered=false]").has_value(), "range");
        using circuit::gameplay::WireSide;
        require(m->block("minecraft:redstone_wire[east=side,north=none,power=7,south=up,west=none]")
                    == circuit::gameplay::blocks::wire(7, WireSide::none, WireSide::up, WireSide::none, WireSide::side),
                "dust shape is modeled");
        require(m->block("minecraft:repeater[delay=2,facing=west,locked=false,powered=true]")
                    == circuit::gameplay::blocks::repeater(circuit::contracts::Direction::east, 2, true),
                "repeater facing names the input side (unverified convention)");
        require(m->block("minecraft:water[level=12]") == circuit::gameplay::blocks::water_falling().with_level(4), "falling water");
        require(m->block("minecraft:moving_piston[facing=east,type=sticky]")
                    == circuit::gameplay::blocks::moving_piston(circuit::contracts::Direction::east, true), "moving piston");
        require(m->item("minecraft:diamond").has_value(), "every item of the version is in the registry");
        require(!m->item("examplemod:gizmo").has_value(), "unknown item");
    });

    suite.run("evaluate an independent oracle recording on the selected engine", [] {
        const auto skeleton = parse(skeleton_text);
        require(skeleton.is_skeleton(), "placeholders");
        require(evaluate_fixture(skeleton, tested_executor()).outcome == Outcome::invalid, "skeletons are not evaluated");
        const auto by_oracle = record_fixture(skeleton, oracle_executor());
        require(by_oracle.has_value(), "recorded");
        const auto text = write_fixture(*by_oracle);
        const auto recorded = parse(text);
        require(recorded.source == circuit::contracts::EvidenceSource::circuit_reference
                    && recorded.harness == "circuit-reference-rules-v12", "provenance");
        require(!recorded.recorded_changes.empty(), "changes recorded");
        {
            const auto r = evaluate_fixture(recorded, tested_executor());
            require(r.outcome == Outcome::passed && r.changes_compared > 0 && r.probes_compared == 4, r.detail);
        }
    });

    suite.run("version 2 records entity lifecycles and states", [] {
        const auto skeleton = parse(items_text);
        const auto by_oracle = record_fixture(skeleton, oracle_executor());
        require(by_oracle.has_value(), by_oracle ? "" : by_oracle.error());
        const auto text = write_fixture(*by_oracle);
        const auto recorded = parse(text);
        require(write_fixture(recorded) == text, "the recording round-trips");
        // Both items are added in the command stage of tick 1 at their exact positions.
        require(recorded.entity_events.size() >= 3, "events recorded");
        const auto& first = recorded.entity_events[0];
        require(first.kind == EntityEvent::Kind::added && first.handle == "e1" && first.stage == "commands" && first.tick == 1
                    && first.position == Vec3d{1.5, 2.5, 0.5} && first.type == "minecraft:item",
                "e1 added at its spawn position");
        require(recorded.entity_events[1].velocity == Vec3d{0.125, 0.25, 0.0}, "e2 keeps its velocity");
        // The hopper picks up the redstone in the block-entity stage and holds it.
        const auto removal = std::ranges::find_if(recorded.entity_events, [](const EntityEvent& e) { return e.kind == EntityEvent::Kind::removed; });
        require(removal != recorded.entity_events.end() && removal->handle == "e1" && removal->stage == "block_entities"
                    && removal->reason == "discarded", "the hopper takes e1");
        require(recorded.slot_probes[0].item.value == "minecraft:redstone" && recorded.slot_probes[0].count == 3, "into its slot");
        require(!recorded.entity_probes.empty() && !recorded.entity_orders.empty(), "probes and orders recorded");
        {
            const auto r = evaluate_fixture(recorded, tested_executor());
            require(r.outcome == Outcome::passed && r.events_compared > 0 && r.probes_compared > 0, r.detail);
        }
        // A position 1/8192 block off fails exactly and passes within a declared tolerance.
        auto moved = recorded;
        moved.entity_probes[0].position[1] += 1.0 / 8192.0;
        auto r = evaluate_fixture(moved, tested_executor());
        require(r.outcome == Outcome::failed && r.detail.find("entity probe") != std::string::npos, r.detail);
        moved.tolerance = 0.001;
        require(evaluate_fixture(moved, tested_executor()).outcome == Outcome::passed, "within the tolerance");
        // Removal reasons, stages and tick order are compared.
        auto reason = recorded;
        std::ranges::find_if(reason.entity_events, [](const EntityEvent& e) { return e.kind == EntityEvent::Kind::removed; })->reason = "killed";
        r = evaluate_fixture(reason, tested_executor());
        require(r.outcome == Outcome::failed && r.detail.find("removed (killed)") != std::string::npos, r.detail);
        auto stage = recorded;
        stage.entity_events[0].stage = "entities";
        require(evaluate_fixture(stage, tested_executor()).outcome == Outcome::failed, "stages are compared");
        auto order = recorded;
        const auto two = std::ranges::find_if(order.entity_orders, [](const EntityOrder& o) { return o.handles.size() == 2; });
        require(two != order.entity_orders.end(), "both items tick");
        std::ranges::reverse(two->handles);
        r = evaluate_fixture(order, tested_executor());
        require(r.outcome == Outcome::failed && r.detail.find("entity order") != std::string::npos, r.detail);
        // Draws from the level random are counted per stage: these items draw nothing.
        auto rng = recorded;
        rng.observe_rng = true;
        rng.rng.push_back({1, "random_ticks", "level", 3, 0});
        r = evaluate_fixture(rng, tested_executor());
        require(r.outcome == Outcome::failed && r.detail.find("expected 3 draws from `level` in random_ticks, observed 0") != std::string::npos,
                r.detail);
        // Any position is exact: doubles as the target versions keep them.
        auto odd = skeleton;
        odd.actions[2].position[0] = 1.1;
        const auto odd_recorded = record_fixture(odd, oracle_executor());
        require(odd_recorded && evaluate_fixture(*odd_recorded, tested_executor()).outcome == Outcome::passed
                    && odd_recorded->entity_events[0].position[0] == 1.1,
                "positions are exact");
    });

    suite.run("mismatches name the fixture line", [] {
        const auto text = write_fixture(*record_fixture(parse(skeleton_text), oracle_executor()));
        // A wrong probe value.
        auto wrong = text;
        const auto probe = wrong.find("block 5 -1 0 1 minecraft:redstone_lamp[lit=");
        require(probe != std::string::npos, "probe present");
        const auto value = probe + std::string_view("block 5 -1 0 1 minecraft:redstone_lamp[lit=").size();
        if (wrong.compare(value, 4, "true") == 0) wrong.replace(value, 4, "false");
        else wrong.replace(value, 5, "true");
        auto r = evaluate_fixture(parse(wrong), tested_executor());
        require(r.outcome == Outcome::failed && r.detail.find("block probe (line") != std::string::npos, r.detail);
        // Two adjacent changes swapped: ordered fails, unordered passes.
        auto lines = std::vector<std::string>{};
        for (std::size_t start = 0; start < text.size();) {
            const auto end = text.find('\n', start);
            lines.push_back(text.substr(start, end - start));
            start = end + 1;
        }
        std::size_t first = 0;
        while (!lines[first].starts_with("change 1")) ++first;
        require(lines[first + 1].starts_with("change 1"), "two changes in tick 1");
        std::swap(lines[first], lines[first + 1]);
        std::string swapped;
        for (const auto& l : lines) swapped += l + "\n";
        r = evaluate_fixture(parse(swapped), tested_executor());
        require(r.outcome == Outcome::failed && r.detail.find("change 0") != std::string::npos, r.detail);
        auto unordered = swapped;
        unordered.replace(unordered.find("changes ordered"), 15, "changes unordered");
        require(evaluate_fixture(parse(unordered), tested_executor()).outcome == Outcome::passed, "unordered");
        // A missing change.
        lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(first));
        std::string missing;
        for (const auto& l : lines) missing += l + "\n";
        r = evaluate_fixture(parse(missing), tested_executor());
        require(r.outcome == Outcome::failed && r.detail.find("expected") != std::string::npos, r.detail);
    });

    suite.run("unsupported and invalid fixtures", [] {
        const std::string h = header;
        auto r = evaluate_fixture(parse(h + "changes ordered\nchange 1 0 0 0 minecraft:air examplemod:gadget\n"),
                                  tested_executor());
        require(r.outcome == Outcome::unsupported && r.detail.find("line 10") != std::string::npos, r.detail);
        r = evaluate_fixture(parse(h + "at 0 set 0 0 0 minecraft:piston[extended=true,facing=up]\n"), tested_executor());
        require(r.outcome == Outcome::unsupported && r.detail.find("rejected") != std::string::npos, r.detail);
        auto other = h;
        other.replace(other.find("mechanisms piston"), 17, "mechanisms teleport");
        require(evaluate_fixture(parse(other), tested_executor()).outcome == Outcome::invalid, "unknown mechanism");
        other = h;
        other.replace(other.find("1.21.8"), 6, "1.20.4");
        require(evaluate_fixture(parse(other), tested_executor()).outcome == Outcome::unsupported, "no mapping");
    });

    // The repository's own fixtures pass on both executors, and its skeletons
    // record as the committed reference recordings: one case per part of each
    // walk (tests/support/fixture_parts.hpp). The first part of each also
    // counts the whole walk.
    for (std::size_t part = 0; part < fixture_parts; ++part) {
        suite.run(std::format("repository fixtures pass (part {} of {})", part + 1, fixture_parts), [&fixtures, part] {
            const auto all = sorted_entries({fixtures / "documented", fixtures / "reference"});
            for (const auto& entry : part_of(all, part, fixture_parts)) {
                const auto f = parse(read_text(entry.path()));
                check_recording(entry.path(), f);
            }
            if (part == 0) require(all.size() >= 9, std::format("{} evaluated", all.size()));
        });
        suite.run(std::format("repository skeletons record as the reference recordings (part {} of {})", part + 1, fixture_parts),
                  [&fixtures, part] {
            const auto all = sorted_entries({fixtures / "skeletons"});
            for (const auto& entry : part_of(all, part, fixture_parts)) {
                // Scenarios of loot tables record only with the data packs (server_tests, with the operator's jars).
                if (needs_data_packs(parse(read_text(entry.path())))) continue;
                const auto recorded = record_fixture(parse(read_text(entry.path())), oracle_executor());
                require(recorded.has_value(), entry.path().string());
                const auto committed = fixtures / "reference" / entry.path().filename();
                require(write_fixture(*recorded) == read_text(committed),
                        std::format("{} no longer matches the reference rules; re-record and review it", committed.string()));
            }
            if (part == 0) {
                const auto rerecorded = std::ranges::count_if(all, [](const auto& e) { return !needs_data_packs(parse(read_text(e.path()))); });
                require(rerecorded >= 8, std::format("{} re-recorded", rerecorded));
            }
        });
    }

    suite.run("profiling workloads are valid scenarios", [&] {
        std::size_t workloads = 0;
        for (const auto& entry : fs::directory_iterator(fixtures / "workloads")) {
            const auto f = parse(read_text(entry.path()));
            require(f.block_probes.empty() && f.slot_probes.empty() && !f.actions.empty(), entry.path().string());
            require(fixture_inputs(f).has_value(), std::format("{}: cannot run", entry.path().string()));
            ++workloads;
        }
        require(workloads >= 5, "workloads present");
    });

    // Traces of each supported game version, recorded by the external harness:
    // one case per version and part of its directory
    // (tests/support/fixture_parts.hpp). The first part of each version also
    // counts the directory.
    for (const auto& [directory_name, version_name] : {std::pair{"harness", "1.21.8"}, std::pair{"harness-1.21.4", "1.21.4"}})
      for (std::size_t part = 0; part < fixture_parts; ++part) {
        const std::string directory = directory_name, version = version_name;
        suite.run(std::format("target-version traces pass and match their skeletons ({}, part {} of {})", version, part + 1, fixture_parts),
                  [&fixtures, directory, version, part] {
        const auto all = sorted_entries({fixtures / directory});
        for (const auto& entry : part_of(all, part, fixture_parts)) {
            const auto trace = parse(read_text(entry.path()));
            require_recorded_from_skeleton(fixtures, entry.path(), trace, version);
            for (const auto& engine : circuit::test::harness_engines()) check_recording(entry.path(), trace, engine);
        }
        if (part == 0) require(all.size() >= 20, std::format("{} target-version traces for {}", all.size(), version));
        });
      }

    suite.run("only the loading of a column may come late in a recording", [&] {
        const auto path = fixtures / "reference" / "spawn_chunk_radius.ctrace";
        const auto own = parse(read_text(path));
        const auto outcome = [](const Fixture& f, circuit::contracts::Tick allowance) {
            FixtureOptions options;
            options.late_loading = allowance;
            return evaluate_fixture(f, tested_executor(), options);
        };
        require(outcome(own, 0).outcome == Outcome::passed && outcome(own, 8).outcome == Outcome::passed, "the recording itself");
        // At tick 40 the radius grows from 0 to 3 and new columns load. At tick 80 it falls to 1.
        const auto moved = [&](circuit::evidence::Tick from, circuit::evidence::Tick by) {
            auto f = own;
            std::size_t count = 0;
            for (auto& c : f.chunk_events)
                if (c.tick == from) {
                    c.tick += by;
                    ++count;
                }
            require(count > 20, std::format("{} columns change at tick {}", count, from));
            return f;
        };
        require(outcome(moved(40, 8), 8).outcome == Outcome::passed, "loaded eight ticks later");
        require(outcome(moved(40, 1), 0).outcome == Outcome::failed, "not allowed by default");
        require(outcome(moved(40, 9), 8).outcome == Outcome::failed, "too late");
        require(outcome(moved(80, 1), 8).outcome == Outcome::failed, "falling levels keep their tick");
        auto never = own;
        std::erase_if(never.chunk_events, [](const auto& c) { return c.tick == 120 && c.status == "border"; });
        require(outcome(never, 8).outcome == Outcome::failed, "a column that stays away");
        // One column of the ring may not stop at another status.
        auto wrong = own;
        for (auto& c : wrong.chunk_events)
            if (c.tick == 40 && c.status == "entity_ticking") {
                c.status = "block_ticking";
                break;
            }
        require(outcome(wrong, 8).outcome == Outcome::failed, "a wrong status is not a late one");
    });

    suite.run("open target-version traces keep their first mismatch", [&] {
        // Traces Circuit does not match yet stay visible, apart from the passing
        // suite, with the outcome and first mismatch recorded in EXPECTED.txt.
        for (const auto& [directory, version] : {std::pair{"open", "1.21.8"}, std::pair{"open-1.21.4", "1.21.4"}}) {
            std::map<std::string, std::string> expected;
            std::istringstream lines(read_text(fixtures / directory / "EXPECTED.txt"));
            for (std::string line; std::getline(lines, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto space = line.find(' ');
                expected[line.substr(0, space)] = line.substr(space + 1);
            }
            std::size_t traces = 0;
            for (const auto& entry : fs::directory_iterator(fixtures / directory)) {
                if (entry.path().extension() != ".ctrace") continue;
                const auto trace = parse(read_text(entry.path()));
                require_recorded_from_skeleton(fixtures, entry.path(), trace, version);
                const auto name = entry.path().filename().string();
                require(expected.contains(name), std::format("{}: not listed in EXPECTED.txt", entry.path().string()));
                {
                    EngineRun run;
                    const auto r = evaluate_fixture(trace, engine_executor(run.factory()));
                    require(r.outcome != Outcome::passed,
                            std::format("{} passes now: move it to the harness directory and update the ledger", entry.path().string()));
                    require(r.outcome == Outcome::failed || r.outcome == Outcome::unsupported,
                            std::format("{}: {}", entry.path().string(), r.detail));
                    const auto observed = std::format("{} {}", outcome_name(r.outcome), r.detail.substr(0, r.detail.find(':')));
                    require(observed == expected[name], std::format("{}: the first mismatch moved from `{}` to `{}`: {}", entry.path().string(),
                                                                    expected[name], observed, r.detail));
                    run.finish((fs::path(directory) / name).generic_string(), "KNOWN_MISMATCH");
                }
                expected.erase(name);
                ++traces;
            }
            require(expected.empty(), std::format("{}: EXPECTED.txt lists missing traces", directory));
            (void)traces; // traces leave as they pass; EXPECTED.txt lists each one left
            // Every open skeleton has a trace on each version, or the harness refused it there.
            std::set<std::string> refused;
            if (fs::exists(fixtures / directory / "NOT_APPLICABLE.txt")) {
                std::istringstream na(read_text(fixtures / directory / "NOT_APPLICABLE.txt"));
                for (std::string line; std::getline(na, line);)
                    if (!line.empty() && line.front() != '#') refused.insert(line.substr(0, line.find(' ')));
            }
            for (const auto& entry : fs::directory_iterator(fixtures / "open-skeletons")) {
                const auto name = entry.path().filename().string();
                if (name == "README.md") continue;
                const bool traced = fs::exists(fixtures / directory / name);
                require(traced != refused.contains(name),
                        std::format("{}: {} needs a trace or a NOT_APPLICABLE entry, not both", directory, name));
            }
        }
    });

    suite.run("recordings of the same scenario are compared observation by observation", [&] {
        const auto official = parse(read_text(fixtures / "harness" / "item_drop_piston.ctrace"));
        const auto circuit = parse(read_text(fixtures / "reference" / "item_drop_piston.ctrace"));
        require(!first_difference(official, official).has_value(), "a recording equals itself");
        require(!first_difference(official, parse(read_text(fixtures / "harness-1.21.4" / "item_drop_piston.ctrace"))).has_value(),
                "provenance is not compared: both versions recorded the same");
        require(!first_difference(official, circuit).has_value(), "Circuit's recording equals the official one");
        // The first observation that differs is named.
        auto pushed = circuit;
        pushed.entity_probes.at(1).position[0] += 0.5;
        const auto d = first_difference(official, pushed);
        require(d && d->find("entity e1") != std::string::npos, d.value_or("no difference"));
        // Property order in block states does not matter; values do.
        auto dust = parse(read_text(fixtures / "reference" / "item_drop_piston.ctrace"));
        for (auto& c : dust.recorded_changes)
            if (c.before.starts_with("minecraft:redstone_wire")) c.before = "minecraft:redstone_wire[west=none,south=none,power=0,north=none,east=none]";
        require(!first_difference(circuit, dust).has_value(), "properties in another order");
        // Doubles within a tolerance, and different scenarios.
        auto moved = circuit;
        moved.entity_probes.front().position[0] += 1e-9;
        require(first_difference(circuit, moved).has_value() && !first_difference(circuit, moved, 1e-6).has_value(), "tolerance");
        auto other = circuit;
        other.actions.back().tick += 1;
        require(first_difference(circuit, other) == std::optional<std::string>("different scenarios: actions"), "scenario");
        // Game rules are part of the scenario; Circuit models the ones its
        // rules read (randomTickSpeed, tntExplodes) and the others' defaults.
        const auto with_rule = parse(read_text(fixtures / "harness" / "tnt_explodes_disabled.ctrace"));
        require(with_rule.gamerules == std::vector<std::pair<std::string, std::string>>{{"tntExplodes", "false"}}, "game rule read");
        require(write_fixture(parse(write_fixture(with_rule))) == write_fixture(with_rule), "game rules round-trip");
        require(first_difference(with_rule, parse(read_text(fixtures / "harness" / "tnt_redstone_ignition.ctrace")))
                    == std::optional<std::string>("different scenarios: observation headers"), "a game rule changes the scenario");
        require(evaluate_fixture(with_rule, tested_executor()).outcome == Outcome::passed, "tntExplodes is modeled");
        require(!parse_fixture(std::string(header) + "gamerule tntExplodes false\n"), "game rules need version 2");
        require(!parse_fixture(std::string(header2) + "gamerule a true\ngamerule a false\n"), "duplicate game rule");
        // A rule at its default changes nothing; randomTickSpeed and
        // tntExplodes are world state at any value (random ticks draw from
        // the level random, so a scenario recorded without them differs);
        // another rule away from its default is not modeled; a rule the
        // version lacks makes the scenario invalid there.
        auto text = read_text(fixtures / "reference" / "item_drop_piston.ctrace");
        text.insert(text.find("entities observed"), "gamerule tntExplodes true\ngamerule randomTickSpeed 0\n");
        require(evaluate_fixture(parse(text), tested_executor()).outcome == Outcome::passed, "rules at their defaults");
        auto faster = text;
        faster.replace(faster.find("randomTickSpeed 0"), 17, "randomTickSpeed 5");
        const auto ticking = evaluate_fixture(parse(faster), tested_executor());
        require(ticking.outcome == Outcome::failed && ticking.detail.find("rng") != std::string::npos,
                std::format("randomTickSpeed draws from the level random: {}", ticking.detail));
        auto off = text;
        off.replace(off.find("tntExplodes true"), 16, "tntExplodes false");
        require(evaluate_fixture(parse(off), tested_executor()).outcome == Outcome::passed, "tntExplodes off");
        auto changed = text;
        changed.replace(changed.find("tntExplodes true"), 16, "mobGriefing false");
        const auto r = evaluate_fixture(parse(changed), tested_executor());
        require(r.outcome == Outcome::unsupported && r.detail.find("mobGriefing") != std::string::npos, r.detail);
        auto old = text;
        old.replace(old.find("game-version 1.21.8"), 19, "game-version 1.21.4");
        const auto o = evaluate_fixture(parse(old), tested_executor());
        require(o.outcome == Outcome::invalid && o.detail.find("tntExplodes does not exist in 1.21.4") != std::string::npos, o.detail);
    });

    suite.run("the 1.21.4 rule set rests on identical recordings", [&] {
        // Both bundles run the same rules because every scenario recorded on
        // 1.21.4 is identical to its 1.21.8 recording. A 1.21.8 recording may
        // set a game rule 1.21.4 lacks, to run as 1.21.4 does
        // (allowFireTicksAwayFromPlayer: fire away from players).
        const auto& b4 = **circuit::contracts::BundleRegistry::select_for_simulation("java-1.21.4");
        const auto& b8 = **circuit::contracts::BundleRegistry::select_for_simulation("java-1.21.8");
        require(b4.rules->id == b8.rules->id && b4.rules->basis.find("identical") != std::string_view::npos, "the basis is stated");
        // But the scenarios of tests/fixtures/version-differences.txt, which
        // differ by a difference the bundles declare (LavaContact, RandomTickRange, OrbMotion, FallDistance).
        std::set<std::string> different;
        {
            std::istringstream lines(read_text(fixtures / "version-differences.txt"));
            for (std::string line; std::getline(lines, line);)
                if (!line.empty() && line.front() != '#') different.insert(line.substr(0, line.find(' ')));
        }
        require(b4.rules->lava != b8.rules->lava && b4.rules->random_ticks != b8.rules->random_ticks && b4.rules->orbs != b8.rules->orbs,
                "the bundles declare the differences");
        std::size_t pairs = 0;
        for (const auto& entry : fs::directory_iterator(fixtures / "harness-1.21.4")) {
            const auto name = entry.path().filename().string();
            const auto counterpart = fixtures / "harness" / entry.path().filename();
            require(fs::exists(counterpart), std::format("{} has a 1.21.8 recording", name));
            auto newer = parse(read_text(counterpart));
            std::erase_if(newer.gamerules, [&](const auto& rule) { return b4.schema.game_rule(rule.first) == nullptr; });
            auto older = parse(read_text(entry.path()));
            // The ticks in which columns load are not repeatable; each recording is held to Circuit's above.
            if (circuit::test::loading_delay(entry.path()) != 0) {
                older.chunk_events.clear();
                newer.chunk_events.clear();
            }
            const auto diff = first_difference(older, newer);
            if (different.erase(name) == 1) {
                require(diff.has_value(), std::format("{}: listed as different, but identical", name));
                continue;
            }
            require(!diff, std::format("{}: {}", name, diff.value_or("")));
            ++pairs;
        }
        require(different.empty(), "every listed difference has its recordings");
        require(pairs >= 30, std::format("{} pairs", pairs));
    });

    return suite.finish();
}

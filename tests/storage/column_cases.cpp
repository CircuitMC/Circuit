// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <format>
#include <iostream>

namespace {
using namespace circuit::test;
using circuit::storage::Checkpoint;
using circuit::storage::WorldDirectory;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;
using Bytes = circuit::protocol::Bytes;
constexpr auto versions = std::array{"java-1.21.4", "java-1.21.8"};
constexpr auto ow = DimensionId::overworld;
constexpr auto nether = DimensionId::the_nether;
constexpr circuit::entity::Uuid ns{13, 47};
const Path root = "/columns";

auto count(const MemoryFilesystem& fs, std::string_view prefix) {
    return std::ranges::count_if(fs.list(root).value(), [&](const std::string& s) { return s.starts_with(prefix); });
}

auto saves(const MemoryFilesystem& fs) {
    return std::ranges::count_if(fs.writes(), [](const auto& name) { return name.starts_with("col-"); });
}

void check_state(const Checkpoint& got, const Checkpoint& expected) {
    require(got == expected && storage::encode_checkpoint(got) == storage::encode_checkpoint(expected),
            std::format("column state at {} must also agree bit for bit", expected.state.time));
}

CIRCUIT_TEST("column generations save consumed ticks without a visible update and skip unchanged columns") {
    constexpr BlockPos lamp{2, 0, 5}, lever{1, 0, 5};
    for (const auto* id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        Checkpoint c{id, std::string(bundle.rules->id), 7, {}, {{"probe", {std::byte{9}}}}};
        auto engine = runtime::strict_engine_factory()(bundle, c.seed, {}, nullptr);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, c.seed, {}, nullptr);
        Admissions admit;
        MemoryFilesystem fs;
        WorldDirectory writer(fs, root, id, c.rules_id);
        for (Tick t = 1; t <= 9; ++t) {
            std::vector<CommandBody> commands;
            if (t == 1) commands = {ticket(1, {}, 0), SetGameRule{"randomTickSpeed", 0},
                                     SetGameRule{"doWeatherCycle", 0}, SetGameRule{"doDaylightCycle", 0}};
            if (t == 2) commands = {place(lamp, blocks::lamp()), place(lever, blocks::lever(true)), use_lever(lever), use_lever(lever)};
            if (t == 6) commands = {use_lever(lever)};
            const TickInput input{t, admit(std::move(commands))};
            if (t != 1) writer.append(input, true).value();
            engine->advance(input.commands);
            oracle->advance(input.commands);
            c.state = engine->dump();
            require(c.state == oracle->dump() && engine->trace() == oracle->trace() && engine->events() == oracle->events() &&
                    engine->persistence() == oracle->persistence() && engine->changes() == oracle->changes(), "oracle after restart");
            if (t == 5)
                require(engine->changes() == runtime::ChangeFeed{} && engine->persistence().columns == std::vector<ChunkKey>{{ow, {}}} &&
                        of_kind(engine->trace(), TraceKind::tick_executed).size() == 1 && c.state.overworld().ticks.empty(),
                        "consuming the last scheduled tick dirties only its column");
            if (t == 6) require(c.state.overworld().ticks.at(0).tick.due == 9, "no stale tick after generation switch");
            const auto before = saves(fs);
            writer.mark_dirty(t, engine->persistence().columns);
            writer.checkpoint_columns(c).value();
            if (t == 3 || t == 4) require(saves(fs) == before, "time and activity alone do not rewrite columns");
            if (t == 2 || t == 5) require(saves(fs) == before + 1, "one dirty column");
            auto disk = fs.crashed();
            auto recovered = WorldDirectory(disk, root, id, c.rules_id).recover().value().value();
            require(recovered.notes.empty() && recovered.inputs.empty(), "exact generation");
            check_state(recovered.checkpoint, c);
            engine = runtime::strict_engine_factory()(bundle, 7, {}, &recovered.checkpoint.state);
        }
        require(!writer.checkpoint(c) && !writer.begin_checkpoint(9), "v1 cannot replace a v2 directory");
        require(count(fs, "gen-") == 2 && count(fs, "wal-") == 2 && count(fs, "ckpt-") == 0, "bounded fallback");
    }
}

CIRCUIT_TEST("column generation keeps the global entity allocator and both sides of a cross-column move") {
    const SpawnItem item{{0.9, 5.25, 4.5}, {-0.6, 0, 0}, {items::stone, 1}};
    for (const auto* id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        Checkpoint c{id, std::string(bundle.rules->id), 7, {}, {}};
        auto engine = runtime::strict_engine_factory()(bundle, 7, {}, nullptr);
        auto reference = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, nullptr);
        Admissions admit;
        MemoryFilesystem fs;
        WorldDirectory w(fs, root, id, c.rules_id);
        w.checkpoint_columns(c).value();
        for (Tick t = 1; t <= 5; ++t) {
            std::vector<Command> commands;
            if (t == 1) commands = admit({ticket(1, {}, 0), ticket(2, {}, 0)}, [](auto i) { return i ? nether : ow; });
            if (t == 2) commands = admit({item, RemoveEntity{{1}}});
            if (t == 3) commands = admit({item}, [](auto) { return nether; });
            w.append({t, commands}, true).value();
            engine->advance(commands);
            reference->advance(commands);
            c.state = engine->dump();
            require(c.state == reference->dump() && engine->trace() == reference->trace() &&
                    engine->persistence() == reference->persistence(), "cross-dimension history");
            const auto before = saves(fs);
            const auto& changed = engine->persistence().columns;
            w.mark_dirty(t, changed);
            w.checkpoint_columns(c).value();
            if (t == 2) require(changed.empty() && saves(fs) == before && c.state.next_entity_id == 2, "header only");
            if (t == 3) require(c.state.level(nether).entities.at(0).id == EntityId{2}, "id consumed in another dimension");
            if (t == 4) require(changed == std::vector<ChunkKey>{{nether, {-1, 0}}, {nether, {0, 0}}}, "both ends");
            auto disk = fs.crashed();
            const auto recovered = WorldDirectory(disk, root, id, c.rules_id).recover().value().value();
            check_state(recovered.checkpoint, c);
            engine = runtime::strict_engine_factory()(bundle, 7, {}, &recovered.checkpoint.state);
        }
    }
}

CIRCUIT_TEST("column generations reconstruct three dimensions, persistent players and unloaded entities") {
    constexpr auto end = DimensionId::the_end;
    constexpr PlayerKey player{3, 9};
    for (const auto* id : versions) {
        for (auto rules : {identity_rules, player_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
            Checkpoint c{id, std::string(rules), 7, {}, {}};
            c.state.entity_namespace = ns;
            c.state.next_entity_id = 1;
            auto engine = runtime::server_engine_factory()(bundle, c.seed, {}, &c.state);
            auto reference = circuit::oracle::oracle_engine_factory()(bundle, c.seed, {}, &c.state);
            Admissions admit;
            MemoryFilesystem fs;
            WorldDirectory dir(fs, root, id, c.rules_id, ns);
            dir.checkpoint_columns(c).value();
            const auto step = [&](std::vector<Command> commands, bool observe = true, bool save = true) {
                const auto tick = engine->time() + 1;
                dir.append({tick, commands}, true).value();
                engine->advance(commands);
                reference->advance(commands);
                require(engine->dump() == reference->dump() && engine->persistence() == reference->persistence() &&
                        engine->events() == reference->events() && engine->trace().empty(), "same event stream and dirty set");
                if (observe) dir.mark_dirty(tick, engine->persistence().columns);
                if (!save) return;
                c.state = engine->dump();
                dir.checkpoint_columns(c).value();
                auto disk = fs.crashed();
                require(!WorldDirectory(disk, root, id, c.rules_id, circuit::entity::Uuid{13, 48}).recover(), "namespace pinned");
                const auto r = WorldDirectory(disk, root, id, c.rules_id, ns).recover().value().value();
                check_state(r.checkpoint, c);
                engine = runtime::server_engine_factory()(bundle, 7, {}, &r.checkpoint.state);
            };
            const auto per_level = [](auto i) { return std::array{ow, nether, end}[i % 3]; };
            step(admit({ticket(1, {}, 0), ticket(2, {}, 0), ticket(3, {}, 0)}, per_level));
            step(admit({place({-2, 2, 3}, blocks::stone()), place({-2, 2, 3}, blocks::lamp()),
                        place({-2, 2, 3}, blocks::dispenser(Direction::east)), PlayerPresence{player, {0.5, 7, 0.5}},
                        SpawnItem{{0.25, 5, 2.5}, {-0.6, 0, 0}, {items::stone, 1}},
                        insert({-2, 2, 3}, 0, items::stone, 3)}, per_level));
            require(c.state.level(end).block_entities.size() == 1 && c.state.level(nether).entities.size() == 1, "saved payloads");
            const auto uuid = c.state.level(nether).entities.front().uuid;
            step(admit({SetPlayerSlot{player, 36, {items::stone, 1}}, RemoveTicket{2}, RemoveTicket{3}}, per_level), true, false);
            step(admit({place({1, 3, 1}, blocks::stone())}), false); // unobserved tick requires full content comparison
            require(!engine->entity(nether, {1}) && c.state.level(nether).entities.front().uuid == uuid, "unloaded UUID retained");
            step(admit({PlayerPresence{player, {}, false, false}, ticket(4, {}, 0), ticket(5, {}, 0)}, per_level));
            step({});
            require(c.state.level(nether).entities.front().uuid == uuid && c.state.overworld().presences.empty(),
                    "returned entity and disconnected player");
        }
    }
}

CIRCUIT_TEST("column generation fields have separate bounds and preserve idle level counters") {
    for (const auto* id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        Checkpoint c{id, std::string(bundle.rules->id), 7, {}, {}};
        auto& l = c.state.level(nether);
        l.next_suborder = 13;
        l.random = 42;
        l.random_tick = 7;
        l.chunks.push_back({{-1, 0}, 4, ChunkLevel::unloaded, 34, 34, 1});
        l.turn_offs.push_back({{-1, 3, 1}, 0});
        l.block_events.push_back({{-1, 3, 1}, BlockType::piston, 1, 4});
        MemoryFilesystem fs;
        WorldDirectory(fs, root, id, c.rules_id).checkpoint_columns(c).value();
        check_state(WorldDirectory(fs, root, id, c.rules_id).recover().value().value().checkpoint, c);
        const auto files = fs.list(root).value();
        const auto name = *std::ranges::find_if(files, [](const auto& n) { return n.starts_with("col-"); });
        const auto bytes = fs.read_file(root / name).value();
        const auto read = [&](const Bytes& b) { return storage::detail::decode_column(b, {nether, {-1, 0}}, 53); };
        require(read(bytes) && !storage::detail::decode_column(bytes, {ow, {-1, 0}}, 53) &&
                !storage::detail::decode_column(bytes, {nether, {0, 0}}, 53), "coordinates and level bound");
        for (std::size_t n = 0; n < bytes.size(); ++n) require(!read(Bytes(bytes.begin(), bytes.begin() + n)), "truncated field");
        auto bad = bytes;
        bad.push_back(std::byte{});
        require(!read(bad), "trailing byte");
        const auto tag = circuit::protocol::as_bytes("entities");
        const auto found = std::ranges::search(bad, tag);
        require(!found.empty(), "named fields");
        bad.pop_back();
        *(found.begin() + 1) = std::byte{'?'};
        require(!read(bad), "unknown field must not be discarded");
        auto copy = bytes;
        const auto entities = std::ranges::search(copy, tag);
        std::ranges::copy(circuit::protocol::as_bytes("sections"), entities.begin() + 1);
        require(!read(copy), "duplicate field");
    }
}

struct History {
    const VersionBundle& bundle;
    std::vector<TickInput> inputs;
    std::vector<Checkpoint> snapshots;
    std::vector<std::vector<TraceRecord>> traces;
    std::vector<runtime::PersistenceChanges> dirty;

    explicit History(const VersionBundle& b) : bundle(b) {
        auto engine = runtime::strict_engine_factory()(bundle, 7, {}, nullptr);
        Admissions admit;
        const auto record = [&](std::vector<CommandBody> commands) {
            if (!snapshots.empty()) {
                const auto& input = inputs.emplace_back(engine->time() + 1, admit(std::move(commands)));
                engine->advance(input.commands);
                traces.push_back(engine->trace());
                dirty.push_back(engine->persistence());
            }
            snapshots.push_back({std::string(bundle.id), std::string(bundle.rules->id), 7, engine->dump(), {}});
        };
        record({});
        record({AddTicket{1, {-1, 0}, 0, TicketType::forced, 33}, AddTicket{2, {}, 0, TicketType::forced, 33},
                AddTicket{3, {2, 0}, 0, TicketType::forced, 33}});
        record({place({-1, 3, 2}, blocks::stone()), place({2, 3, 2}, blocks::stone())});
        record({place({-1, 3, 2}, blocks::lamp()), place({2, 3, 2}, blocks::lamp())});
        record({place({32, 3, 2}, blocks::stone())});
        record({});
        require(dirty.at(0).columns.size() == 3 && dirty.at(1).columns.size() == 2 && dirty.at(2).columns.size() == 2,
                "two changed columns and one clean column");
    }

    // Start at a committed generation and compare every replayed tick,
    // including events that leave no final state difference.
    Tick replay(const storage::Recovery& r) const {
        auto t = r.checkpoint.state.time;
        check_state(r.checkpoint, snapshots.at(t));
        auto engine = runtime::strict_engine_factory()(bundle, 7, {}, &r.checkpoint.state);
        for (const auto& input : r.inputs) {
            require(input == inputs.at(t), "WAL admission order");
            engine->advance(input.commands);
            require(engine->trace() == traces.at(t) && engine->persistence() == dirty.at(t), "replay trace and persistence");
            require(engine->dump() == snapshots.at(++t).state, "replay history");
        }
        return t;
    }

    // Save at 0, 1, 2 and 3. The fourth record is permitted to tear.
    Tick run(MemoryFilesystem& fs, bool legacy) const {
        const auto& first = snapshots.front();
        WorldDirectory w(fs, root, first.bundle_id, first.rules_id);
        if (!(legacy ? w.checkpoint(first) : w.checkpoint_columns(first))) return 0;
        Tick confirmed{};
        for (Tick t = 1; t <= 4; ++t) {
            if (!w.append(inputs[t - 1], t <= 3) || t == 4) break;
            confirmed = t;
            w.mark_dirty(t, dirty[t - 1].columns);
            if (!w.checkpoint_columns(snapshots[t])) break;
        }
        return confirmed;
    }
};

CIRCUIT_TEST("column generation crash at every file operation keeps a single cut and a replayable log") {
    for (const auto* id : versions) {
        const History h(**BundleRegistry::select_for_simulation(id));
        const auto& rules = h.snapshots.front().rules_id;
        for (bool legacy : {false, true}) {
            MemoryFilesystem clean;
            require(h.run(clean, legacy) == 3 && saves(clean) == 7 && count(clean, "col-") == 5,
                    "two complete generations retain their shared column");
            std::size_t images = 0, partial = 0, cleaning = 0;
            std::mt19937_64 torn(70);
            const auto check = [&](MemoryFilesystem image, Tick confirmed) {
                ++images;
                Tick through{};
                {
                    WorldDirectory w(image, root, id, rules);
                    const auto r = w.recover().value();
                    if (r) {
                        through = h.replay(*r);
                        if (r->checkpoint.state.time == 1 && count(image, "col-") == 4) ++partial;
                        if (r->checkpoint.state.time == 3 && count(image, "gen-") >= 3) ++cleaning;
                    }
                    require(through >= confirmed && through <= 4, "durable prefix");
                    w.checkpoint_columns(h.snapshots.at(through)).value();
                    w.append(h.inputs.at(through), true).value();
                }
                auto second = image.crashed();
                const auto after = WorldDirectory(second, root, id, rules).recover().value().value();
                require(after.notes.empty() && h.replay(after) == through + 1,
                        std::format("continuation of image {} after tick {}: {}", images, through,
                                    after.notes.empty() ? "new input not replayed" : after.notes.front()));
            };
            for (std::size_t k = 0; k <= clean.operations(); ++k) {
                MemoryFilesystem fs;
                fs.crash_at(k);
                const auto confirmed = h.run(fs, legacy);
                // Include completed renames before their directory sync.
                check(fs.crashed(), confirmed);
                check(fs.crashed(&torn, true), confirmed);
                if (k == clean.operations()) continue;
                MemoryFilesystem io;
                io.fail_once(k, "disk full");
                const auto synced = h.run(io, legacy);
                check(io.crashed(), synced);
                check(io.crashed(&torn, true), synced);
            }
            require(partial && cleaning, "observed partial new data and published data before cleanup");
            std::cout << std::format("  {} from v{}: {} operations, {} images, {} partial, {} before cleanup\n",
                                     id, legacy ? 1 : 2, clean.operations(), images, partial, cleaning);
        }
    }
}

CIRCUIT_TEST("column generation rejects mismatched records and recovers from damage through the previous log") {
    const History h(**BundleRegistry::select_for_simulation("java-1.21.8"));
    const auto& first = h.snapshots.front();
    MemoryFilesystem clean;
    require(h.run(clean, false) == 3, "history written");
    const auto all = clean.list(root).value();
    std::size_t restored{}, lost_both{};
    for (const auto& file : all) {
        if (!file.starts_with("col-")) continue;
        auto fs = clean.crashed();
        fs.bytes(root / file)->back() ^= std::byte{1};
        WorldDirectory w(fs, root, first.bundle_id, first.rules_id);
        const auto recovered = w.recover();
        if (!recovered) {
            ++lost_both;
            continue;
        }
        require(*recovered && h.replay(**recovered) == 3, "recovery follows one intact generation");
        if ((**recovered).checkpoint.state.time == 2) {
            ++restored;
            require(!(**recovered).notes.empty(), "fallback reported");
            w.checkpoint_columns(h.snapshots.at(3)).value();
            w.append(h.inputs.at(3), true).value();
            auto disk = fs.crashed();
            require(disk.exists(root / ("damaged-" + file)), "preserved damaged column");
            const auto after = WorldDirectory(disk, root, first.bundle_id, first.rules_id).recover().value().value();
            require(after.notes.empty() && h.replay(after) == 4, "repaired content slot and continued");
        }
    }
    require(restored == 2 && lost_both == 1, "current-only damage can use the fallback, shared damage cannot");
}
} // namespace

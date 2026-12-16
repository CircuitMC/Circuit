// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <zlib.h>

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

Checkpoint map_world(const char* id, std::string_view rules, std::string_view scales) {
    Checkpoint c{id, std::string(rules), 7, {}, {}};
    if (persistent_rules(rules)) {
        c.state.entity_namespace = ns;
        c.state.next_entity_id = 1;
    }
    for (const char scale : scales) {
        auto& m = c.state.maps.emplace_back();
        m.id = ++c.state.last_map_id;
        m.scale = static_cast<std::uint8_t>(scale - '0');
        m.x_center = map_center(-240, m.scale);
        m.z_center = map_center(501, m.scale);
        m.locked = m.id == 5;
        m.colors.front() = static_cast<std::uint8_t>(m.id + 1);
        m.colors.back() = 4;
    }
    return c;
}

CIRCUIT_TEST("map checkpoint counts fit even without holders or extras") {
    for (const auto* id : versions) {
        const auto v12 = (*BundleRegistry::select_for_simulation(id))->rules->id;
        for (const auto rules : {v12, identity_rules, player_rules}) {
            for (const auto* scales : {"0", "00", "0011223344", "001101010100", "0011001011110110"}) {
                auto c = map_world(id, rules, scales);
                if (c.state.maps.size() == 16) c.state.maps.front().holders.push_back({{3, 9}, 27});
                const auto decoded = storage::decode_checkpoint(storage::encode_checkpoint(c));
                require(decoded.has_value(), decoded ? "" : decoded.error());
                check_state(*decoded, c);
            }
        }
    }
}

CIRCUIT_TEST("map checkpoint formats 49 and 50 differ by the holder counts") {
    for (const auto* id : versions) {
        const auto c = map_world(id, (*BundleRegistry::select_for_simulation(id))->rules->id, "00");
        // No players, presences or block entities. The format 53 body matches 50 through 52 here.
        auto body = storage::checkpoint_body(c);
        const auto decode = [&](int format) {
            const auto compressed = circuit::protocol::deflate_bytes(body);
            circuit::protocol::Writer w;
            w.raw(circuit::protocol::as_bytes(std::string_view("CIRCKPT\0", 8))).i32(format);
            w.string(c.bundle_id, 64).string(c.rules_id, 128).string(registry::id(), 64).i64(7).i64(0);
            w.i64(static_cast<std::int64_t>(body.size())).i64(static_cast<std::int64_t>(compressed.size())).raw(compressed);
            auto file = w.take();
            const auto hex = storage::sha256_hex(file);
            for (std::size_t i = 0; i < 32; ++i) file.push_back(static_cast<std::byte>(std::stoi(hex.substr(2 * i, 2), nullptr, 16)));
            return storage::decode_checkpoint(file);
        };
        for (const auto format : {50, 51, 52}) check_state(decode(format).value(), c);
        // Two single-byte map IDs, no holders and one final zero byte for the extras table.
        body.erase(body.end() - 2);
        body.erase(body.end() - 2 - (map_pixels + 12));
        check_state(decode(49).value(), c);
        body.resize(body.size() - 3);
        require(!decode(49), "even with a valid digest the second map must have all of its pixels");
    }
}

CIRCUIT_TEST("map checkpoint survives column shutdown and player command recovery after map extensions") {
    constexpr PlayerKey player{3, 9};
    for (const auto* id : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        auto c = map_world(id, player_rules, "0011001011110110");
        // Opaque server metadata with a 21-byte data pack fingerprint adds 68 bytes after the maps.
        c.extras["circuit:server"] = Bytes(51);
        auto engine = runtime::server_engine_factory()(bundle, c.seed, {}, &c.state);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 0), PlayerPresence{player, {2.5, 1, 1.5}}, PlayerMode{player, 0}}));
        c.state = engine->dump();
        const TickInput next{2, admit({PlayerResume{player, 1}})};
        MemoryFilesystem fs;
        {
            WorldDirectory dir(fs, root, id, c.rules_id, ns);
            const auto saved = dir.checkpoint_columns(c);
            require(saved.has_value(), saved ? "" : saved.error());
            dir.append(next, true).value();
            engine->advance(next.commands);
        }
        auto disk = fs.crashed();
        WorldDirectory dir(disk, root, id, c.rules_id, ns);
        const auto recovered = dir.recover().value().value();
        check_state(recovered.checkpoint, c);
        require(recovered.inputs.size() == 1 && recovered.inputs.front() == next, "resume command preserved");
        auto reopened = runtime::server_engine_factory()(bundle, c.seed, {}, &recovered.checkpoint.state);
        reopened->advance(recovered.inputs.front().commands);
        require(reopened->dump() == engine->dump() && reopened->dump().maps.size() == 16, "maps survive replay");
    }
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

CIRCUIT_TEST("column batches keep the old manifest on a POSIX staging failure and retry exactly") {
    namespace fs = std::filesystem;
    for (const auto* id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        Checkpoint empty{id, std::string(bundle.rules->id), 7, {}, {}};
        auto next = empty;
        // Identical terrain still has distinct column identities. Include a
        // partial final batch after crossing the descriptor limit.
        auto& level = next.state.level(ow);
        for (int x = -17; x <= 17; ++x) level.chunks.push_back({{x, 0}, 1, ChunkLevel::unloaded, 34, 34});

        MemoryFilesystem expected;
        {
            WorldDirectory writer(expected, root, id, empty.rules_id);
            writer.checkpoint_columns(empty).value();
            writer.checkpoint_columns(next).value();
        }
        std::vector<Path> columns;
        for (const auto& file : expected.writes())
            if (file.starts_with("col-")) columns.push_back(Path(file).replace_extension());
        require(columns.size() == 35, "one immutable file per new column");

        auto name = (fs::temp_directory_path() / "circuit-columns-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "temporary world");
        struct Cleanup {
            Path path;
            ~Cleanup() {
                std::error_code ignored;
                fs::remove_all(path, ignored);
            }
        } cleanup{name};
        const auto& dir = cleanup.path;
        storage::PosixFilesystem disk;
        {
            WorldDirectory writer(disk, dir, id, empty.rules_id);
            writer.checkpoint_columns(empty).value();
            const auto original = disk.read_file(dir / "manifest").value();
            const auto blocked = dir / (columns[1].string() + ".tmp");
            require(fs::create_directory(blocked), "obstruct the second temporary file");
            require(!writer.checkpoint_columns(next), "a failed open prevents publication");
            require(disk.read_file(dir / "manifest").value() == original, "manifest unchanged");
#ifdef __linux__
            require(!disk.exists(dir / columns.front()), "the first temporary is still private when the batch fails");
#endif
            fs::remove(blocked);

            // A different conflict after the first full batch must never
            // replace an unrecognized file or the original manifest.
            const auto conflict = dir / columns[33];
            disk.write_file(conflict, original).value();
            require(!writer.checkpoint_columns(next), "unexpected content in an immutable slot");
            require(disk.exists(dir / columns.front()), "the earlier batch is available for reuse");
            require(disk.read_file(conflict).value() == original, "conflict preserved");
            require(disk.read_file(dir / "manifest").value() == original, "manifest unchanged after a full batch");
            disk.remove(conflict).value();
        }
        {
            WorldDirectory writer(disk, dir, id, empty.rules_id);
            check_state(writer.recover().value().value().checkpoint, empty);
            writer.checkpoint_columns(next).value();
        }
        const auto expected_files = expected.list(root).value();
        const auto actual_files = disk.list(dir).value();
        for (const auto& file : expected_files)
            require(disk.read_file(dir / file).value() == expected.read_file(root / file).value(), "identical durable files");
        for (const auto& file : actual_files) require(!file.ends_with(".tmp"), "temporary removed on retry");
        {
            WorldDirectory reader(disk, dir, id, empty.rules_id);
            check_state(reader.recover().value().value().checkpoint, next);
            auto duplicate = next;
            duplicate.state.level(ow).chunks.push_back(level.chunks.front());
            require(!reader.checkpoint_columns(duplicate), "duplicate ownership is invalid");
            reader.checkpoint_columns(next).value();
        }
        check_state(WorldDirectory(disk, dir, id, empty.rules_id).recover().value().value().checkpoint, next);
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

CIRCUIT_TEST("WAL rejects oversized shared stacks without writing or consuming the next tick") {
    // A single shared patch expands to over 64 MiB on the wire.
    const auto patch = ComponentPatch::make(769, {{3, Bytes(1u << 20)}}, {}, {});
    TickInput large{2, {}};
    for (std::uint64_t i = 0; i < 64; ++i)
        large.commands.push_back({100 + i, SetPlayerSlot{{4, 9}, 36, {5, 1, 0, patch}}});
    for (const auto* id : versions) {
        const History h(**BundleRegistry::select_for_simulation(id));
        const auto& base = h.snapshots.front();
        MemoryFilesystem fs;
        WorldDirectory w(fs, root, id, base.rules_id);
        w.checkpoint_columns(base).value();
        w.append(h.inputs[0], true).value();
        const auto log = root / storage::segment_name(0, 1);
        const auto before = fs.read_file(log).value();
        const auto operations = fs.operations();
        require(!w.append(large, true) && w.logging() && w.last_tick() == 1, "unchanged writer");
        require(fs.operations() == operations && fs.read_file(log) == before, "no I/O on rejection");
        w.append(h.inputs[1], true).value();
        w.append(h.inputs[2], true).value();
        auto disk = fs.crashed();
        const auto restored = WorldDirectory(disk, root, id, base.rules_id).recover().value().value();
        require(restored.notes.empty() && h.replay(restored) == 3, "original, retry and subsequent synced ticks replay");
    }
}

CIRCUIT_TEST("WAL distinguishes complete oversized records from short tails") {
    const History h(**BundleRegistry::select_for_simulation(versions[0]));
    const auto& base = h.snapshots.front();
    MemoryFilesystem fs;
    WorldDirectory w(fs, root, base.bundle_id, base.rules_id);
    w.checkpoint_columns(base).value();
    w.append(h.inputs[0], true).value();
    auto& log = *fs.bytes(root / storage::segment_name(0, 1));
    const auto start = log.size();
    // Reconstruct a formerly accepted record directly in the segment.
    // Repeat one encodable stack without allocating a second 64 MiB payload.
    const auto patch = ComponentPatch::make(769, {{3, Bytes(1u << 20)}}, {}, {});
    const auto one = encode_tick_input({2, {{1, SetPlayerSlot{{4, 9}, 36, {5, 1, 0, patch}}}}});
    constexpr std::size_t header = 12; // tick and count
    const auto command = std::span(one).subspan(header);
    const auto length = static_cast<std::uint32_t>(header + command.size() * 64);
    log.resize(start + 8 + length);
    auto payload = std::span(log).subspan(start + 8);
    std::copy_n(one.begin(), header, payload.begin());
    payload[8] = std::byte{64};
    for (std::size_t i = 0; i < 64; ++i) {
        auto body = payload.subspan(header + command.size() * i);
        std::ranges::copy(command, body.begin());
        body[0] = static_cast<std::byte>(100 + i); // admission
    }
    const auto crc = ::crc32(0L, reinterpret_cast<const Bytef*>(payload.data()), length);
    for (std::size_t i = 0; i < 4; ++i) {
        log[start + i] = static_cast<std::byte>((length >> (8 * i)) & 255);
        log[start + 4 + i] = static_cast<std::byte>((crc >> (8 * i)) & 255);
    }
    const auto full = w.recover();
    require(!full && full.error().contains("oversized"), "complete checksummed record cannot be discarded");
    log.pop_back();
    const auto short_tail = w.recover().value().value();
    require(!short_tail.notes.empty() && h.replay(short_tail) == 1, "incomplete last record preserves prior ticks");
}

CIRCUIT_TEST("WAL read errors prevent stale writes and preserve synced inputs for retry") {
    for (const auto* id : versions) {
        const History h(**BundleRegistry::select_for_simulation(id));
        const auto& base = h.snapshots.front();
        for (bool legacy : {false, true}) {
            MemoryFilesystem fs;
            const auto log = root / storage::segment_name(0, 1);
            WorldDirectory w(fs, root, id, base.rules_id);
            (legacy ? w.checkpoint(base) : w.checkpoint_columns(base)).value();
            w.append(h.inputs[0], true).value();
            const auto operations = fs.operations();
            fs.fail_read_once(log);
            const auto failed = w.recover();
            require(!failed && failed.error().contains("simulated read error") && failed.error().contains(log.filename().string()),
                    "required log reports its read error");
            require(!w.logging() && !w.append(h.inputs[1], true) && !w.checkpoint_columns(h.snapshots[1]) &&
                    fs.operations() == operations, "failed recovery leaves history untouched");
            auto disk = fs.crashed();
            WorldDirectory reopened(disk, root, id, base.rules_id);
            require(h.replay(reopened.recover().value().value()) == 1 && h.replay(w.recover().value().value()) == 1,
                    "reopen and same-owner retry preserve the synced input");
            reopened.checkpoint_columns(h.snapshots[1]).value();
            reopened.append(h.inputs[1], true).value();
            auto continued = disk.crashed();
            WorldDirectory next(continued, root, id, base.rules_id);
            require(h.replay(next.recover().value().value()) == 2, "continued history survives restart");
            const auto active = root / storage::segment_name(1, 2);
            continued.bytes(active)->at(8) ^= std::byte{1};
            require(!next.recover(), "complete segment header must match the cut");
            continued.remove(active).value();
            require(!next.recover(), "missing current log is fatal");
        }
    }
}

CIRCUIT_TEST("WAL fallback requires an unbroken chain across generations") {
    for (const auto* id : versions) {
        const History h(**BundleRegistry::select_for_simulation(id));
        const auto& base = h.snapshots.front();
        for (bool legacy : {false, true}) {
            MemoryFilesystem fs;
            WorldDirectory w(fs, root, id, base.rules_id);
            (legacy ? w.checkpoint(base) : w.checkpoint_columns(base)).value();
            const auto old = root / storage::segment_name(0, 1);
            w.append(h.inputs[0], true).value();
            const auto end_first = fs.read_file(old)->size();
            w.append(h.inputs[1], true).value();
            w.checkpoint_columns(h.snapshots[2]).value();
            w.append(h.inputs[2], true).value();
            fs.fail_read_once(old);
            require(h.replay(w.recover().value().value()) == 3, "current checkpoint skips fallback-only log");

            auto& index = *fs.bytes(root / "gen-00000000000000000002-0000000002.bin");
            index.back() ^= std::byte{1};
            const auto failed = w.recover();
            require(!failed && failed.error().contains("simulated read error"), "fallback requires older log");
            auto& log = *fs.bytes(old);
            const auto intact = log;
            log.resize(end_first);
            const auto gap = w.recover();
            require(!gap && gap.error().contains("does not continue") && !w.checkpoint_columns(h.snapshots[1]),
                    "a complete shorter prefix cannot replace the missing record");
            log = intact;
            log.pop_back();
            require(!w.recover(), "a torn record cannot bridge the same gap");
            log = intact;
            log.push_back(std::byte{1});
            const auto retry = w.recover().value().value();
            require(!retry.notes.empty() && h.replay(retry) == 3, "a torn tail permits an exact continuation");
        }
    }
}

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

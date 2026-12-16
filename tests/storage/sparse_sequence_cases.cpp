// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/storage/world_directory.hpp>
#include <algorithm>
#include <set>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using storage::Checkpoint;
using storage::WorldDirectory;
using protocol::Bytes;
constexpr auto ow = DimensionId::overworld;
constexpr auto nether = DimensionId::the_nether;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid ns{17, 19};
const Path root = "/sparse";

Checkpoint initial(const char* id, int base) {
    const auto& selected = **BundleRegistry::select_for_simulation(id);
    const auto rules = base == 53 ? selected.rules->id : base == 54 ? identity_rules : player_rules;
    Checkpoint c{id, std::string(rules), 7, {}, {}};
    c.state.next_entity_id = 1;
    if (base != 53) c.state.entity_namespace = ns;
    return c;
}

void add_sequence(Checkpoint& c, DimensionId dimension = ow) {
    c.state.level(dimension).sequences.emplace_back("minecraft:blocks/stone", RandomSequence{17, UINT64_MAX - 34});
}

void check(const Checkpoint& expected, const Checkpoint& actual) {
    require(actual == expected && digest(actual.state) == digest(expected.state), "all state and the digest match");
}

storage::Status save(WorldDirectory& dir, const Checkpoint& c, bool columns) {
    return columns ? dir.checkpoint_columns(c) : dir.checkpoint(c);
}

CIRCUIT_TEST("sparse sequences use format 57 only while a sequence alone retains a level") {
    for (auto id : releases) for (int base : {53, 54, 55}) {
        auto c = initial(id, base);
        const auto old = storage::encode_checkpoint(c);
        require(old.at(11) == std::byte(base), "ordinary empty world");
        add_sequence(c);
        const auto& bundle = **BundleRegistry::select_for_replay(id, c.rules_id);
        const std::vector<std::vector<storage::ColumnSections>> sections(1);
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(11) == std::byte{57} && bytes.at(15) == std::byte(base) &&
                bytes == storage::encode_checkpoint(c, sections, bundle, nullptr), "one empty column list");
        check(c, storage::decode_checkpoint(bytes).value());
        require(!storage::decode_checkpoint(bytes, {.expected_entity_namespace = circuit::entity::Uuid{3, 4}}), "namespace mismatch");
        const auto upgraded = storage::upgrade_format_53(bytes, storage::sha256_hex(bytes), {}, {}, ns);
        require(!upgraded && upgraded.error() == "expected format 53", "a wrapped base is not an identity migration proof");
        for (int inner : {0, 52, 53, 54, 55, 56, 57, 58}) {
            if (inner == base) continue;
            const auto bad = storage::detail::encode_header(c, {inner, false, true});
            require(!storage::decode_checkpoint(bad), "reject nested, unknown or mismatched versions with a valid digest");
        }
        auto& l = c.state.level(ow);
        c.state.time = l.last_active = 1;
        require(storage::encode_checkpoint(c).at(11) == std::byte(base), "activity retains the level already");
        c.state.time = l.last_active = 0;
        l.presences.push_back({{1, 2}, {}, false});
        if (base == 55) {
            auto& player = c.state.players.emplace_back();
            player.player = l.presences.front().player;
            player.avatar.emplace();
        }
        const auto occupied = storage::encode_checkpoint(c);
        require(occupied.at(11) == std::byte(base), "a player presence retains the level already");
        check(c, storage::decode_checkpoint(occupied).value());
        c.state.players.clear();
        l.presences.clear();
        l.chunks.push_back({{}, 1, ChunkLevel::unloaded, 34, 34});
        require(storage::encode_checkpoint(c).at(11) == std::byte(base), "terrain retains the level already");
        require(!storage::decode_checkpoint(storage::detail::encode_header(c, {base, false, true})), "redundant marker");
        l.chunks.clear();
        l.sequences.clear();
        canonicalize(c.state);
        require(storage::encode_checkpoint(c) == old, "losing the last sequence restores the original bytes");
    }
}

CIRCUIT_TEST("sparse sequences distinguish old sequence data from ordinary historical worlds") {
    using namespace storage::detail;
    // With no players, maps, entities or blocks the body is identical from 49 through 53.
    for (int base : {49, 50, 51, 52}) {
        auto c = initial("java-1.21.4", 53);
        add_sequence(c);
        c.state.time = c.state.level(ow).last_active = 1;
        check(c, storage::decode_checkpoint(encode_header(c, {base, false})).value());
        c.state.level(ow).last_active = 0;
        const auto old = storage::decode_checkpoint(encode_header(c, {base, false}));
        require(!old && old.error().contains("unmarked sparse"), "unsupported sequence-only level in an older checkpoint");
    }
}

CIRCUIT_TEST("sparse sequences reject missing markers before publication and migration") {
    using namespace storage::detail;
    for (auto id : releases) for (int base : {53, 54, 55}) {
        auto c = initial(id, base);
        add_sequence(c);
        const auto unmarked = encode_header(c, {base, false});
        const auto decoded = storage::decode_checkpoint(unmarked);
        require(!decoded && decoded.error().contains("unmarked sparse"), "old noncanonical state must not disappear");
        require(!storage::upgrade_format_53(unmarked, storage::sha256_hex(unmarked), {}, {}, ns), "reject invalid legacy proof");
        require(!storage::decode_checkpoint(encode_header(c, {base, true, true})), "an empty rotation marker is invalid too");
        MemoryFilesystem fs;
        WorldDirectory dir(fs, root, id, c.rules_id, c.state.entity_namespace);
        const auto pending = dir.begin_checkpoint(0).value();
        const auto saved = dir.finish_checkpoint(pending, unmarked);
        require(!saved && saved.error().contains("unmarked sparse") && !fs.exists(root / "manifest"), "refuse raw encoded input");
        const auto valid = storage::encode_checkpoint(c);
        for (std::size_t size : {11u, 12u, 15u}) {
            const auto retry = dir.begin_checkpoint(0).value();
            require(!dir.finish_checkpoint(retry, std::span(valid).first(size)) && !fs.exists(root / "manifest"),
                    "a partial marker or base cannot replace the checkpoint");
        }
        dir.checkpoint(c).value();
        auto mismatch = c;
        if (base == 55) mismatch.state.entity_namespace.reset();
        else if (base == 54) mismatch.rules_id = (*BundleRegistry::select_for_simulation(id))->rules->id;
        else mismatch.rules_id = identity_rules;
        require(!saving_format(mismatch), "a sparse world needs the namespace and rule set for its base");
        c.rules_id = "unknown";
        require(!saving_format(c), "unknown rule set");
        c = initial(id, base);
        add_sequence(c);
        c.bundle_id = "unknown";
        require(!saving_format(c), "unknown version");
    }
}

CIRCUIT_TEST("sparse sequences and item rotations use independent markers across reused columns") {
    using namespace storage::detail;
    for (auto id : releases) for (int base : {53, 54, 55}) {
        auto c = initial(id, base);
        add_sequence(c);
        auto& l = c.state.level(ow);
        l.chunks.push_back({{}, 1, ChunkLevel::unloaded, 34, 34});
        auto& drop = l.entities.emplace_back();
        drop.id = {c.state.next_entity_id++};
        drop.position = {1.5, 10, 2.5};
        drop.item().stack = {items::stone, 1};
        drop.item().rotation = {-0.0f, 3.25f};
        if (base != 53) drop.uuid = {9, 1};
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            return stage_columns(fs, root, 1, c, old, dirty, damaged).value();
        };
        const auto read = [&](const storage::detail::Generation& g) {
            bool unsupported = false;
            ColumnIndex columns;
            const auto restored = load_columns(fs, root, 1, g.bytes, base, columns, unsupported, damaged);
            require(restored && !unsupported && columns == g.columns, "validate the complete column set");
            check(c, *restored);
        };
        const auto original = stage({}, nullptr);
        read(original); // The split header alone appears sparse until the column is attached.
        auto column = encode_column(l, base);
        column.insert(column.begin() + 8, {std::byte{}, std::byte{}, std::byte{}, std::byte{57}});
        require(!decode_column(column, {ow, {}}, base), "format 57 never applies to a column");
        add_sequence(c, nether);
        const auto both = storage::encode_checkpoint(c);
        require(both.at(11) == std::byte{57} && both.at(15) == std::byte{56} && both.at(19) == std::byte(base),
                "only the outer checkpoint carries the sparse marker");
        check(c, storage::decode_checkpoint(both).value());
        require(!storage::decode_checkpoint(encode_header(c, {base, true})), "missing outer marker over 56");
        const std::set<ChunkKey> none;
        const auto writes = fs.writes().size();
        const auto sparse = stage(original.columns, &none);
        require(sparse.columns == original.columns && fs.writes().size() == writes, "reuse the rotated column");
        read(sparse);
        c.state.level(nether).sequences.clear();
        canonicalize(c.state);
        const auto again = stage(sparse.columns, &none);
        require(again.bytes == original.bytes, "original generation restored after the sparse level disappears");
        read(again);
    }
}

Path second_checkpoint(bool columns) {
    return root / (columns ? "gen-00000000000000000001-0000000002.bin" : "ckpt-00000000000000000001-0000000002.bin");
}

// A complete, checksummed old file cannot be distinguished from a new file
// with the outer marker removed and the two checksums recomputed.
void replace_current(MemoryFilesystem& fs, bool columns, const Bytes& checkpoint) {
    const auto file = second_checkpoint(columns);
    Bytes data = checkpoint;
    if (columns) {
        protocol::Writer writer;
        writer.raw(protocol::as_bytes("CIRCGEN")).u8(1).i64(2).prefixed_bytes(checkpoint).varint(0);
        data = writer.take();
    }
    const auto old = storage::sha256_hex(fs.read_file(file).value());
    const auto hash = storage::sha256_hex(data);
    auto manifest = fs.read_file(root / "manifest").value();
    const auto slot = std::ranges::search(manifest, protocol::as_bytes(old));
    require(!slot.empty(), "current checkpoint hash");
    std::ranges::copy(protocol::as_bytes(hash), slot.begin());
    fs.write_file(file, data).value();
    fs.write_file(root / "manifest", manifest).value();
}

CIRCUIT_TEST("sparse sequences prevent fallback over valid unmarked data while ordinary damage recovers") {
    using namespace storage::detail;
    for (int base : {53, 54, 55}) for (bool columns : {false, true}) {
        auto older = initial("java-1.21.8", base);
        auto current = older;
        current.state.time = 1;
        add_sequence(current);
        const auto directory = [&](MemoryFilesystem& fs) {
            return WorldDirectory(fs, root, older.bundle_id, older.rules_id, older.state.entity_namespace);
        };
        MemoryFilesystem fs;
        {
            auto dir = directory(fs);
            save(dir, older, columns).value();
            dir.append({1, {}}, true).value();
            save(dir, current, columns).value();
        }
        auto disk = fs.crashed();
        check(current, directory(disk).recover().value().value().checkpoint);
        for (const bool unmarked : {true, false}) {
            auto bad = fs.crashed();
            const auto layout = unmarked ? CheckpointFormat{base, false} : CheckpointFormat{52, false, true};
            replace_current(bad, columns, encode_header(current, layout));
            const auto manifest = bad.read_file(root / "manifest").value();
            auto dir = directory(bad);
            const auto rejected = dir.recover();
            require(!rejected && (!unmarked || rejected.error().contains("unmarked sparse")) &&
                    bad.read_file(root / "manifest").value() == manifest, "do not roll back incompatible sequence data");
        }
        auto damaged = fs.crashed();
        auto* file = damaged.bytes(second_checkpoint(columns));
        require(file && !file->empty(), "second generation exists");
        file->back() ^= std::byte{1};
        const auto fallback = directory(damaged).recover().value().value();
        require(!fallback.notes.empty() && fallback.inputs == std::vector<TickInput>{{1, {}}}, "report fallback and retain WAL");
        check(older, fallback.checkpoint);
    }
}

CIRCUIT_TEST("sparse sequences survive direct and column checkpoints followed by WAL activation") {
    for (auto id : releases) for (int base : {53, 54, 55}) for (bool columns : {false, true}) {
        auto start = initial(id, base);
        add_sequence(start);
        const auto& bundle = **BundleRegistry::select_for_replay(id, start.rules_id);
        const std::vector<TickInput> inputs{{1, {}}, {2, {{1, AddTicket{1, {}, 0, TicketType::unknown, 33}}}}};
        const auto directory = [&](MemoryFilesystem& fs) {
            return WorldDirectory(fs, root, id, start.rules_id, start.state.entity_namespace);
        };
        MemoryFilesystem fs;
        auto live = restore_engine(bundle, start.seed, start.state);
        {
            auto dir = directory(fs);
            save(dir, start, columns).value();
            for (const auto& input : inputs) {
                dir.append(input, true).value();
                live->advance(input.commands);
            }
        }
        const auto active = live->dump();
        require(active.overworld().chunks.size() == 1 && active.overworld().sequences == start.state.overworld().sequences,
                "first column uses the sequence retained by the idle level");
        auto crashed = fs.crashed();
        {
            auto dir = directory(crashed);
            const auto saved = dir.recover().value().value();
            require(saved.notes.empty() && saved.inputs == inputs, "both WAL inputs restored in order");
            check(start, saved.checkpoint);
            auto replay = restore_engine(bundle, start.seed, saved.checkpoint.state);
            for (const auto& input : saved.inputs) replay->advance(input.commands);
            require(replay->dump() == active && digest(replay->dump()) == digest(active), "same state after recovery");
            auto next = start;
            next.state = active;
            require(storage::encode_checkpoint(next).at(11) == std::byte(base), "an attached level uses its ordinary format again");
            save(dir, next, columns).value();
        }
        auto clean = crashed.crashed();
        const auto saved = directory(clean).recover().value().value();
        require(saved.notes.empty() && saved.inputs.empty() && saved.checkpoint.state == active, "durable after attachment");
    }
}

CIRCUIT_TEST("sparse sequences remain durable at each checkpoint publication boundary") {
    const auto id = "java-1.21.8";
    auto start = initial(id, 54);
    add_sequence(start);
    start.state.sequence_settings = {-11, false, true};
    auto& level = start.state.level(ow);
    level.random = 123;
    level.random_tick = 987;
    const auto& bundle = **BundleRegistry::select_for_replay(id, start.rules_id);
    const auto directory = [&](MemoryFilesystem& fs) {
        return WorldDirectory(fs, root, id, start.rules_id, ns);
    };
    for (bool attach : {false, true}) {
        TickInput input{1, {}};
        if (attach) input.commands.push_back({1, AddTicket{1, {}, 0, TicketType::unknown, 33}});
        auto engine = restore_engine(bundle, start.seed, start.state);
        engine->advance(input.commands);
        auto next = start;
        next.state = engine->dump();
        require(next.state.overworld().sequences == level.sequences, "idle and activation ticks retain the stream");
        require(storage::encode_checkpoint(next).at(11) == std::byte(attach ? 54 : 57), "only activation removes 57");
        const auto replay = [&](const storage::Recovery& recovered) {
            check(start, recovered.checkpoint);
            require(recovered.inputs == std::vector<TickInput>{input}, "previous checkpoint retains the complete WAL");
            auto restored = restore_engine(bundle, start.seed, recovered.checkpoint.state);
            restored->advance(recovered.inputs.front().commands);
            require(restored->dump() == next.state, "the previous sparse level replays to the identical state");
        };
        for (const auto& [prior_columns, columns] : {std::pair{false, false}, std::pair{false, true}, std::pair{true, true}}) {
            bool finished = false;
            for (std::size_t step = 0; !finished && step < 64; ++step) {
                MemoryFilesystem fs;
                auto dir = directory(fs);
                save(dir, start, prior_columns).value();
                dir.append(input, true).value();
                fs.crash_at(fs.operations() + step);
                finished = save(dir, next, columns).has_value();
                for (bool visible : {false, true}) {
                    auto after = fs.crashed(nullptr, visible);
                    const auto recovered = directory(after).recover().value().value();
                    if (recovered.checkpoint.state.time == 0) {
                        require(!finished, "a completed publication cannot leave the older generation current");
                        replay(recovered);
                    } else {
                        check(next, recovered.checkpoint);
                        require(recovered.inputs.empty(), "committed generation excludes earlier inputs");
                    }
                }
                if (finished) {
                    auto damaged = fs.crashed();
                    auto* file = damaged.bytes(second_checkpoint(columns));
                    require(file && !file->empty(), "second generation exists");
                    file->back() ^= std::byte{1};
                    const auto fallback = directory(damaged).recover().value().value();
                    require(!fallback.notes.empty(), "reported fallback to a sparse predecessor");
                    replay(fallback);
                }
            }
            require(finished, "all publication steps reached");
        }
    }
}
} // namespace

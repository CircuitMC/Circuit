// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
namespace runtime = circuit::runtime;
using namespace storage::detail;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

Tag field(std::string key, Tag value) {
    auto root = Tag::compound();
    root.set(std::move(key), std::move(value));
    return root;
}

StorageValue stored(const Tag& tag) {
    protocol::Writer w;
    protocol::nbt::write_network(w, tag);
    return StorageValue::read(w.bytes()).value();
}

storage::Checkpoint world(const char* id) {
    storage::Checkpoint c{id, std::string(portal_rules), 23, {}, {}};
    c.state.entity_namespace = circuit::entity::Uuid{41, 2};
    c.state.next_entity_id = 1;
    return c;
}

CIRCUIT_TEST("command storage marker 108 retains typed compounds globally without changing existing columns") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = world(id);
        auto& level = c.state.level(DimensionId::overworld);
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded});
        level.blocks.emplace_back(BlockPos{1, 2, 3}, blocks::stone().raw());
        const auto legacy = storage::encode_checkpoint(c);
        require(legacy.at(11) == std::byte{55}, "unchanged base format");
        Scoreboard board;
        board.create("count").value();
        c.state.scores = ScoreSnapshot(board.image());
        BossBar bar;
        bar.name.text = "counter";
        c.state.bossbars = BossSnapshot({{{"x:test", bar}}});
        const auto other_globals = storage::encode_checkpoint(c);
        MemoryFilesystem disk;
        std::set<std::string> damaged;
        const std::set<ChunkKey> clean;
        const auto stage = [&](const ColumnIndex& previous, const std::set<ChunkKey>* dirty) {
            const auto saved = stage_columns(disk, "/data", 1, c, previous, dirty, damaged, storage::FlatColumns{}).value();
            ColumnIndex index;
            bool unsupported{};
            const auto loaded = load_columns(disk, "/data", 1, saved.bytes, 55, index, unsupported, damaged);
            require(loaded && *loaded == c && !unsupported && index == saved.columns && damaged.empty(), "split recovery");
            return saved;
        };
        const auto base = stage({}, nullptr);
        require(base.columns.size() == 1, "one separately stored column");
        const auto writes = disk.writes();
        auto record = field("msg", Tag::string("hello world"));
        record.set("n", Tag::int_(17));
        record.set("mark", Tag::byte(1));
        record.set("box", field("name", Tag::string("alpha")));
        auto list = Tag::list(TagType::int_);
        for (auto n : {2, -3}) list.push(Tag::int_(n));
        record.set("list", std::move(list));
        auto pos = Tag::list(TagType::double_);
        for (auto n : {9.5, -60., 6.5}) pos.push(Tag::double_(n));
        record.set("pos", std::move(pos));
        auto arrays = field("a", Tag::byte_array({-1, 2}));
        arrays.set("b", Tag::int_array({INT32_MIN}));
        arrays.set("c", Tag::long_array({INT64_MAX, -1}));
        record.set("arrays", std::move(arrays));
        record.set("s", Tag::short_(-1));
        record.set("l", Tag::long_(INT64_MIN));
        record.set("f", Tag::float_(-0.f));
        const auto sample = stored(record);
        const auto other = stored(field("key", Tag::string("other")));
        c.state.command_storage = StorageSnapshot({{"audit:sample", sample}, {"minecraft:sample", other}});
        const auto bytes = storage::encode_checkpoint(c);
        const auto loaded = storage::decode_checkpoint(bytes).value();
        require(bytes.at(11) == std::byte{108} && bytes.at(15) == std::byte{68} && bytes.at(19) == std::byte{67} &&
                bytes.at(23) == std::byte{55} && loaded == c && storage::encode_checkpoint(loaded) == bytes, "ordered markers");
        protocol::Reader in(loaded.state.command_storage.image().front().value.bytes());
        require(protocol::nbt::read_network(in) == record && !in.remaining(), "all tag types retained");
        const auto changed = stage(base.columns, &clean);
        require(changed.columns == base.columns && changed.bytes != base.bytes && disk.writes() == writes, "header edit");
        c.state.command_storage = {};
        require(stage(changed.columns, &clean).bytes == base.bytes && storage::encode_checkpoint(c) == other_globals &&
                disk.writes() == writes,
                "last key removed without changing adjacent globals");
        c.state.scores = {};
        c.state.bossbars = {};
        require(storage::encode_checkpoint(c) == legacy, "legacy bytes restored");
    }
}

protocol::Bytes sealed(const storage::Checkpoint& c, const protocol::Bytes& body) {
    const auto compressed = protocol::deflate_bytes(body);
    protocol::Writer w;
    w.raw(protocol::as_bytes(std::string_view("CIRCKPT", 8))).i32(108).i32(55);
    w.string(c.bundle_id, 64).string(c.rules_id, 128).string(registry::id(), 64);
    w.i64(c.seed).i64(c.state.time).i64(body.size()).i64(compressed.size()).raw(compressed);
    const auto digest = storage::sha256_hex(w.bytes());
    for (std::size_t i = 0; i < digest.size(); i += 2)
        w.u8(static_cast<std::uint8_t>(std::stoi(digest.substr(i, 2), nullptr, 16)));
    return w.take();
}

CIRCUIT_TEST("sealed invalid command storage cannot silently fall back to a generation without its entries") {
    const auto data = stored(field("k", Tag::byte(2)));
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = world(id);
        c.state.command_storage = StorageSnapshot({{"a:x", data}, {"b:x", data}});
        const auto body = storage::checkpoint_body(c);
        require(storage::decode_checkpoint(sealed(c, body)) == c, "independent valid seal");
        constexpr std::size_t at = 19; // Time, next id, namespace and start time.
        require(body.at(at + 1) == std::byte{2} && body.at(at + 4) == std::byte{'a'} &&
                body.at(at + 11) == std::byte{10} && body.at(at + 20) == std::byte{'b'}, "fixed field offsets");
        const auto reject = [&](const protocol::Bytes& damaged) {
            bool unsupported{};
            require(!decode_header(sealed(c, damaged), {}, true, &unsupported) && unsupported, "no fallback");
        };
        for (auto [offset, value] : std::initializer_list<std::pair<int, int>>{{0, 255}, {1, 0}, {2, 2}, {4, 'X'},
                 {7, 255}, {10, 0}, {11, 9}, {12, 0}, {17, 3}, {20, 'a'}}) {
            auto invalid = body;
            invalid.at(at + offset) = std::byte(value);
            reject(invalid);
        }
        for (auto image : {CommandStore::Image{{"a:x", {}}}, CommandStore::Image{{"x", data}},
                           CommandStore::Image{{"b:x", data}, {"a:x", data}}, CommandStore::Image{{"b:x", data}, {"b:x", data}}}) {
            c.state.command_storage = StorageSnapshot(image);
            require(!saving_format(c), "invalid entry or order");
        }
        c.state.command_storage = StorageSnapshot({{"a:x", data}});
        c.rules_id = player_rules;
        require(!saving_format(c), "cannot introduce state under older rules");
        reject(body);
        auto& level = c.state.level(DimensionId::overworld);
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded});
        auto column = encode_column(level, 55);
        column.insert(column.begin() + 8, {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{108}});
        require(!decode_column(column, {DimensionId::overworld, {}}, 55), "no global marker on a column");
    }
}

CIRCUIT_TEST("command storage journal replays ordinary and interrupted prefixes once and compacts their results") {
    using Mode = storage::WalMode;
    const CommandStorage set{"x:a", stored(field("n", Tag::int_(5)))};
    const CommandStorage copy{"x:b", set.value}, erase{"x:a", {}};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto initial = world(id);
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        Admissions admit;
        const TickInput first{1, admit({set, ScoreMutation{ScoreMutation::Create{"A", "score"}}})};
        const TickInput second{1, admit({copy, set, erase})};
        auto combined = first;
        combined.commands.insert(combined.commands.end(), second.commands.begin(), second.commands.end());
        auto expected = runtime::strict_engine_factory()(bundle, 23, {}, &initial.state);
        expected->advance(combined.commands);
        auto saved = initial;
        saved.state = expected->dump();
        require(saved.state.command_storage.image() == CommandStore::Image{copy}, "only the copy survives");
        for (auto mode : {Mode::ordinary, Mode::prefixes}) {
            const auto owner = [&](MemoryFilesystem& fs) {
                return storage::WorldDirectory(fs, "/data", id, initial.rules_id, initial.state.entity_namespace, mode);
            };
            MemoryFilesystem disk;
            {
                auto writer = owner(disk);
                writer.checkpoint_columns(initial).value();
                if (mode == Mode::ordinary) writer.append(combined, true).value();
                else {
                    writer.checkpoint_with_prefix(initial, first).value();
                    writer.append_prefix(second).value();
                    require(!writer.last_tick() && !writer.checkpoint_columns(initial), "incomplete tick");
                }
            }
            auto crashed = disk.crashed();
            {
                auto reader = owner(crashed);
                const auto recovery = reader.recover().value().value();
                require(recovery.checkpoint == initial && recovery.inputs == std::vector{combined} &&
                        recovery.notes.empty() == (mode == Mode::ordinary), "one recovered tick");
                for (auto make : {runtime::strict_engine_factory(), runtime::server_engine_factory(),
                                  circuit::oracle::oracle_engine_factory()}) {
                    auto engine = make(bundle, 23, {}, &recovery.checkpoint.state);
                    engine->advance(recovery.inputs.front().commands);
                    require(engine->dump() == saved.state && engine->storage_snapshot() == saved.state.command_storage &&
                            std::ranges::equal(engine->storage_updates(), expected->storage_updates()), "same replay outcomes");
                }
                reader.checkpoint_columns(saved).value();
            }
            auto cold = crashed.crashed();
            const auto loaded = owner(cold).recover().value().value();
            require(loaded.checkpoint == saved && loaded.inputs.empty() && loaded.notes.empty(), "compacted without repeats");
        }
        auto old = initial;
        old.rules_id = player_rules;
        MemoryFilesystem disk;
        storage::WorldDirectory writer(disk, "/old", id, old.rules_id, old.state.entity_namespace);
        writer.checkpoint_columns(old).value();
        const auto count = disk.writes();
        require(!writer.append(combined, true) && !writer.last_tick() && count == disk.writes(), "historical journal unchanged");
    }
}
} // namespace

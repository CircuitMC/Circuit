// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/framing.hpp>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using namespace storage::detail;
using M = ScoreMutation;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

storage::Checkpoint snapshot(const char* id) {
    storage::Checkpoint c{id, std::string(portal_rules), 31, {}, {}};
    c.state.entity_namespace = circuit::entity::Uuid{11, 3};
    c.state.next_entity_id = 1;
    return c;
}

void grow(Scoreboard& board) {
    for (auto name : {"Aa", "BB", "#silent", "Wrap90", "Wrap701"})
        require(board.set({name, "A"}, 0).has_value(), "create zero");
    for (int i = 0; i < 64; ++i)
        require(board.set({std::to_string(i), "A"}, i - 25).has_value(), "cross expansion thresholds");
}

// An objective, the display of a holder and a team whose names are components of several parts.
Scoreboard::Image named_board() {
    const BossTitle name{R"({"extra":[{"color":"gold","text":"VIP"},{"text":"] "}],"text":"["})", std::string(BossTitle::whole)};
    auto style = name;
    style.text.clear();
    Scoreboard board;
    require(board.create("A", name.text, "dummy", style) && board.set({"x", "A"}, 1) &&
            board.control({ScoreControl::Action::name, "A", "x", 0, {}, name}), "named board");
    auto image = board.image();
    auto& team = image.teams["red"];
    team.display = team.prefix = team.suffix = name;
    return image;
}

CIRCUIT_TEST("a checkpoint keeps names of several parts of an objective, a holder and a team") {
    for (auto id : versions) {
        auto c = snapshot(id);
        c.state.scores = ScoreSnapshot(named_board());
        const auto back = storage::decode_checkpoint(storage::encode_checkpoint(c));
        require(back && *back == c, "the same scoreboard");
    }
}

CIRCUIT_TEST("global scoreboard is lossless with full, compact and separately reused columns") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        auto c = snapshot(id);
        auto& level = c.state.level(DimensionId::overworld);
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded});
        level.chunks.push_back({{1, 0}, 2, ChunkLevel::unloaded});
        level.ticks.push_back({TickList::block, {{1, 2, 3}, BlockType::other, 3, 1, 0,
                                                 registry_tick_target(registry_block("oak_leaves"))}});
        level.next_suborder = 1;
        const auto blank = storage::encode_checkpoint(c);
        require(blank.at(11) == std::byte{66}, "preserve the prior outer marker");
        const Path path = "/board";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none;
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            const auto saved = stage_columns(fs, path, 1, c, old, dirty, damaged, storage::FlatColumns{}).value();
            ColumnIndex index;
            bool unsupported{};
            const auto read = load_columns(fs, path, 1, saved.bytes, 55, index, unsupported, damaged);
            require(read && *read == c && !unsupported && index == saved.columns && damaged.empty(), "split recovery");
            return saved;
        };
        const auto initial = stage({}, nullptr);
        require(initial.columns.size() == 1, "one job-bearing column and one plain column");
        Scoreboard board;
        require(board.create("A", "茶") && board.display(18, "A") && board.render("A", true), "empty objective");
        c.state.scores = ScoreSnapshot(board.image());
        require(!c.state.scores.empty() && stage(initial.columns, &none).columns == initial.columns,
                "empty definition survives with zero holder capacity");
        grow(board);
        require(board.create("B", "") && board.set({"Aa", "B"}, INT32_MIN) &&
                board.set({"hidden", "B"}, INT32_MAX), "second objective");
        c.state.scores = ScoreSnapshot(board.image());
        const auto saved = storage::encode_checkpoint(c);
        require(saved.at(11) == std::byte{67} && saved.at(15) == std::byte{66} && saved.at(19) == std::byte{55} &&
                storage::decode_checkpoint(saved) == c, "outer marker includes every independent format");
        std::vector<std::vector<storage::ColumnSections>> sections(1);
        sections.front().resize(2);
        require(storage::encode_checkpoint(c, sections, bundle, nullptr) == saved, "section input yields identical bytes");
        const auto changed = stage(initial.columns, &none);
        require(changed.columns == initial.columns && changed.bytes != initial.bytes, "header only");
        auto restored = Scoreboard::restore(storage::decode_checkpoint(saved)->state.scores.image()).value();
        require(restored == board && restored.holders() == board.holders(), "retain probing positions");
        for (auto* current : {&board, &restored}) {
            require(current->remove("B") && current->remove("A"), "clear objectives");
            require(current->image() == Scoreboard::Image{}, "discard final holder capacity");
        }
        c.state.scores = ScoreSnapshot(restored.image());
        require(storage::encode_checkpoint(c) == blank && stage(changed.columns, &none).bytes == initial.bytes,
                "clearing restores prior bytes");
        restored = Scoreboard::restore(storage::decode_checkpoint(blank)->state.scores.image()).value();
        for (auto* current : {&board, &restored}) {
            require(current->create("A").has_value(), "recreate");
            grow(*current);
        }
        require(restored == board && restored.holders() == board.holders(), "future order after empty recovery");
    }
}

protocol::Bytes sealed(const storage::Checkpoint& c, const protocol::Bytes& body) {
    const auto packed = protocol::deflate_bytes(body);
    protocol::Writer w;
    w.raw(protocol::as_bytes(std::string_view("CIRCKPT", 8))).i32(67).i32(55);
    w.string(c.bundle_id, 64).string(c.rules_id, 128).string(registry::id(), 64);
    w.i64(c.seed).i64(c.state.time).i64(body.size()).i64(packed.size()).raw(packed);
    const auto hex = storage::sha256_hex(w.bytes());
    for (std::size_t i = 0; i < hex.size(); i += 2)
        w.u8(static_cast<std::uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return w.take();
}

CIRCUIT_TEST("scoreboard marker requires a verified v15 global image and cannot hide inside a column") {
    for (auto id : versions) {
        auto c = snapshot(id);
        Scoreboard board;
        require(board.create("A") && board.display(1, "A") && board.set({"x", "A"}, 0), "one record");
        c.state.scores = ScoreSnapshot(board.image());
        const auto body = storage::checkpoint_body(c);
        require(storage::decode_checkpoint(sealed(c, body)) == c, "independent sealed control");
        const auto reject = [&](const auto& input) {
            bool unsupported{};
            require(!decode_header(sealed(c, input), {}, true, &unsupported) && unsupported,
                    "noncanonical sealed payload never authorizes fallback");
        };
        constexpr std::size_t at = 19; // one-byte clocks and entity id around a 16-byte UUID
        require(body.at(at) == std::byte{1} && body.at(at + 3) == std::byte{'A'}, "fixed prefix");
        for (auto [offset, bad] : std::initializer_list<std::pair<std::size_t, int>>{
                 {0, 0}, {0, 129}, {1, 255}, {3, 32}, {6, 255}, {7, 2}, {8, 20}, {9, 19}, {10, 1},
                 {11, 128}, {14, 0}, {14, 31}, {15, 127}, {18, 0}, {19, 255}, {23, 255}, {25, 32}, {26, 0}, {27, 1}}) {
            auto mutated = body;
            mutated.at(at + offset) = std::byte(bad);
            reject(mutated);
        }
        for (std::size_t n = 0; n < 32; ++n) reject(protocol::Bytes(body.begin(), body.begin() + at + n));
        auto bad = board.image();
        bad.capacity = 0;
        c.state.scores = ScoreSnapshot(bad);
        require(!saving_format(c), "reject zero capacity with a live holder");
        bad = board.image();
        bad.holders.clear();
        c.state.scores = ScoreSnapshot(bad);
        require(!saving_format(c), "reject retained capacity with no holders");
        c.state.scores = ScoreSnapshot(board.image());
        c.rules_id = player_rules;
        require(!saving_format(c), "reject v14 write");
        reject(body);
        auto& level = c.state.level(DimensionId::overworld);
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded});
        auto bytes = encode_column(level, 55);
        bytes.insert(bytes.begin() + 8, {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{67}});
        require(!decode_column(bytes, {DimensionId::overworld, {}}, 55), "global markers cannot enter columns");
    }
}

CIRCUIT_TEST("score WAL recovers between generations and refuses old rules before append") {
    for (auto id : versions) {
        const Path path = "/scores";
        auto base = snapshot(id);
        MemoryFilesystem fs;
        const auto owner = [&](MemoryFilesystem& disk) {
            return storage::WorldDirectory(disk, path, id, base.rules_id, base.state.entity_namespace);
        };
        TickInput input{1, {{1, M{M::Create{"A", "A"}}}, {2, M{M::Set{{"x", "A"}, 0}}}}};
        {
            auto current = owner(fs);
            require(current.checkpoint_columns(base) && current.append(input, true), "durable WAL");
        }
        auto disk = fs.crashed();
        {
            auto current = owner(disk);
            const auto pending = current.recover().value().value();
            require(pending.checkpoint == base && pending.inputs == std::vector{input} && pending.notes.empty(),
                    "recover the original commands");
            Scoreboard board;
            for (const auto& command : pending.inputs.front().commands)
                require(board.apply(circuit::contracts::get<M>(command.body)).has_value(), "apply recovered score");
            base.state.scores = ScoreSnapshot(board.image());
            ++base.state.time;
            require(current.checkpoint_columns(base).has_value(), "commit score image");
        }
        auto next = disk.crashed();
        const auto recovery = owner(next).recover().value().value();
        require(recovery.checkpoint == base && recovery.inputs.empty() && recovery.notes.empty(), "new image supersedes log");
        base = snapshot(id);
        base.rules_id = player_rules;
        MemoryFilesystem old;
        auto before = owner(old);
        require(before.checkpoint_columns(base).has_value(), "v14 history");
        const auto writes = old.writes();
        require(!before.append(input, true) && writes == old.writes(), "no unsupported record written");
    }
}
CIRCUIT_TEST("sealed scoreboard generations reject invalid new state while physical damage uses the previous log") {
    for (auto id : versions) for (bool split : {false, true}) {
        const Path root = "/score";
        const auto first = snapshot(id);
        auto current = first;
        const TickInput write{1, {{1, M{M::Create{"A", "A"}}},
                                  {2, M{M::Operate{{"target", "A"}, ScoreOperation::divide, {"source", "A"}}}}}};
        const TickInput later{2, {{3, M{M::Set{{"target", "A"}, 5}}}}};
        MemoryFilesystem original;
        const auto owner = [&](MemoryFilesystem& disk) {
            return storage::WorldDirectory(disk, root, id, first.rules_id, first.state.entity_namespace);
        };
        {
            auto writer = owner(original);
            const auto save = [&] { return split ? writer.checkpoint_columns(current) : writer.checkpoint(current); };
            require(save() && writer.append(write, true), "prior world and its score inputs");
            Scoreboard board;
            require(board.apply(circuit::contracts::get<M>(write.commands[0].body)) &&
                    board.apply(circuit::contracts::get<M>(write.commands[1].body)) == std::unexpected(ScoreError::division_by_zero) &&
                    board.size() == 2, "failed operation created both records");
            current.state.scores = ScoreSnapshot(board.image());
            current.state.time = 1;
            require(save() && writer.append(later, true), "new image and its durable tail");
        }
        auto clean = original.crashed();
        const auto read = owner(clean).recover().value().value();
        require(read.checkpoint == current && read.inputs == std::vector{later} && read.notes.empty(),
                "both implicit zeroes recovered in the original order");
        const auto file = root / (split ? "gen-00000000000000000001-0000000002.bin" :
                                         "ckpt-00000000000000000001-0000000002.bin");
        auto changed = original.crashed();
        require(changed.bytes(file) && changed.bytes(root / "manifest"), "latest generation exists");
        auto& bytes = *changed.bytes(file);
        auto& manifest = *changed.bytes(root / "manifest");
        const auto digest = storage::sha256_hex(bytes);
        const auto target = std::ranges::search(manifest, protocol::as_bytes(digest));
        require(!target.empty(), "original manifest digest");
        auto malformed = storage::checkpoint_body(current);
        require(malformed.at(19) == std::byte{1}, "single objective after scalar fields");
        malformed[19] = std::byte{};
        const auto header = sealed(current, malformed);
        if (split) {
            protocol::Reader reader(bytes);
            const auto prefix = reader.raw(16).value();
            const auto size = reader.length(bytes.size()).value();
            const auto old = reader.raw(size).value();
            require(old[11] == std::byte{67}, "generation carries the marked header");
            bytes = protocol::Writer().raw(prefix).prefixed_bytes(header).raw(reader.rest()).take();
        } else {
            bytes = header;
        }
        std::ranges::copy(protocol::as_bytes(storage::sha256_hex(bytes)), target.begin());
        auto refused = owner(changed);
        const auto bad = refused.recover();
        require(!bad && bad.error().contains("malformed global scoreboard") && !refused.append({3, {}}, true) &&
                changed.writes().empty(), "unrepresentable state does not authorize fallback or a new writer");
        auto damaged = original.crashed();
        damaged.bytes(file)->back() ^= std::byte{1};
        const auto fallback = owner(damaged).recover().value().value();
        require(fallback.checkpoint == first && fallback.inputs == std::vector{write, later} && !fallback.notes.empty(),
                "ordinary damage can still recover both segments from the previous checkpoint");
    }
}

} // namespace

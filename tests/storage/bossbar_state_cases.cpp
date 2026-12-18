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

storage::Checkpoint snapshot(const char* id) {
    storage::Checkpoint c{id, std::string(portal_rules), 51, {}, {}};
    c.state.entity_namespace = circuit::entity::Uuid{17, 9};
    c.state.next_entity_id = 1;
    return c;
}

CIRCUIT_TEST("global boss bars survive full and split storage without rewriting independent columns") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        auto c = snapshot(id);
        auto& level = c.state.level(DimensionId::overworld);
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded});
        level.ticks.push_back({TickList::block, {{1, 2, 3}, BlockType::other, 3, 1, 0,
                                                 registry_tick_target(registry_block("oak_leaves"))}});
        level.next_suborder = 1;
        const auto blank = storage::encode_checkpoint(c);
        require(blank.at(11) == std::byte{66}, "no global metadata");
        Scoreboard board;
        require(board.create("count") && board.set({"x", "count"}, 0), "adjacent score image");
        c.state.scores = ScoreSnapshot(board.image());
        const auto scores = storage::encode_checkpoint(c);
        require(scores.at(11) == std::byte{67}, "preserve preexisting score data");
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none;
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            const auto saved = stage_columns(fs, "/bars", 1, c, old, dirty, damaged, storage::FlatColumns{}).value();
            ColumnIndex index;
            bool unsupported{};
            const auto loaded = load_columns(fs, "/bars", 1, saved.bytes, 55, index, unsupported, damaged);
            require(loaded && *loaded == c && !unsupported && index == saved.columns && damaged.empty(), "split recovery");
            return saved;
        };
        const auto start = stage({}, nullptr);
        require(start.columns.size() == 1, "nonempty column");
        BossBar hidden{{"x", "red", 31, 4}, INT32_MAX, 1, BossColor::yellow, BossOverlay::notched_6,
                       false, true, false, true, {{0, 1}, {1, 0}, {UINT64_MAX, UINT64_MAX}}};
        BossBar shown;
        shown.name = {"雪", "#CABDEF", 9, 8};
        shown.play_music = true;
        c.state.bossbars = BossSnapshot({{{"a:hidden", hidden}, {"other:shown", shown}}});
        const auto saved = storage::encode_checkpoint(c);
        require(saved.at(11) == std::byte{68} && saved.at(15) == std::byte{67} &&
                saved.at(19) == std::byte{66} && saved.at(23) == std::byte{55} &&
                storage::decode_checkpoint(saved) == c, "ordered outer markers and two preserved images");
        std::vector<std::vector<storage::ColumnSections>> sections(1);
        sections.front().resize(1);
        require(storage::encode_checkpoint(c, sections, bundle, nullptr) == saved, "identical section output");
        const auto header = stage(start.columns, &none);
        require(header.columns == start.columns && header.bytes != start.bytes, "entry metadata only");
        c.state.bossbars = {};
        require(stage(header.columns, &none).bytes == start.bytes && storage::encode_checkpoint(c) == scores,
                "removing all bars restores the old generation and checkpoint bytes");
        c.state.scores = {};
        require(storage::encode_checkpoint(c) == blank, "restore old format 66");
    }
}

protocol::Bytes seal(const storage::Checkpoint& c, const protocol::Bytes& body) {
    const auto compressed = protocol::deflate_bytes(body);
    protocol::Writer w;
    w.raw(protocol::as_bytes(std::string_view("CIRCKPT", 8))).i32(68).i32(55);
    w.string(c.bundle_id, 64).string(c.rules_id, 128).string(registry::id(), 64);
    w.i64(c.seed).i64(c.state.time).i64(body.size()).i64(compressed.size()).raw(compressed);
    const auto digest = storage::sha256_hex(w.bytes());
    for (std::size_t i = 0; i < digest.size(); i += 2)
        w.u8(static_cast<std::uint8_t>(std::stoi(digest.substr(i, 2), nullptr, 16)));
    return w.take();
}

CIRCUIT_TEST("boss bar format rejects invisible losses, invalid styles and malformed membership before fallback") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(id);
        BossBar bar;
        bar.name.text = "T";
        bar.players = {{1, 1}, {2, 2}};
        c.state.bossbars = BossSnapshot({{{"x:a", bar}}});
        const auto body = storage::checkpoint_body(c);
        require(storage::decode_checkpoint(seal(c, body)) == c, "independent sealed positive");
        const auto reject = [&](const auto& payload) {
            bool unsupported{};
            require(!decode_header(seal(c, payload), {}, true, &unsupported) && unsupported,
                    "a sealed invalid image cannot authorize fallback");
        };
        constexpr std::size_t at = 19; // One-byte clocks and next id around the namespace.
        require(body.at(at) == std::byte{1} && body.at(at + 8) == std::byte{'T'} &&
                body.at(at + 25) == std::byte{2}, "pinned bar layout");
        for (auto [offset, bad] : std::initializer_list<std::pair<std::size_t, int>>{
                 {0, 0}, {0, 129}, {1, 2}, {3, 65}, {6, 5}, {8, 255}, {10, 13},
                 {11, 32}, {12, 1}, {13, 128}, {20, 0}, {21, 7}, {22, 5}, {23, 16}, {24, 5}}) {
            auto corrupted = body;
            corrupted[at + offset] = std::byte(bad);
            reject(corrupted);
        }
        auto duplicate = body;
        std::copy_n(duplicate.begin() + at + 26, 16, duplicate.begin() + at + 42);
        reject(duplicate);
        auto short_id = body;
        short_id.resize(at + 57);
        reject(short_id);
        c.state.bossbars = BossSnapshot({{{"x:b", bar}, {"x:a", bar}}});
        require(!saving_format(c), "out of order ids cannot be written");
        c.state.bossbars = BossSnapshot({{{"x:a", bar}}});
        c.rules_id = player_rules;
        require(!saving_format(c), "historical writing refused");
        reject(body);
        auto& level = c.state.level(DimensionId::overworld);
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded});
        auto column = encode_column(level, 55);
        column.insert(column.begin() + 8, {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{68}});
        require(!decode_column(column, {DimensionId::overworld, {}}, 55), "a column cannot claim global state");
    }
}
} // namespace

// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/storage/world_directory.hpp>
#include <array>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using namespace storage::detail;
using M = BossMutation;

storage::Checkpoint snapshot(const char* id) {
    storage::Checkpoint c{id, std::string(portal_rules), 41, {}, {}};
    c.state.entity_namespace = circuit::entity::Uuid{3, 8};
    c.state.next_entity_id = 1;
    return c;
}

BossSnapshot tied() {
    BossBars bars;
    require(bars.apply({"circuit:c1", M::Create{{"A"}}}) && bars.apply({"circuit:ao", M::Create{{"B"}}}),
            "two distinct keys with the same hash");
    return BossSnapshot(bars.image());
}

protocol::Bytes seal(const storage::Checkpoint& c, std::span<const std::int32_t> markers, const protocol::Bytes& body) {
    const auto compressed = protocol::deflate_bytes(body);
    protocol::Writer w;
    w.raw(protocol::as_bytes(std::string_view("CIRCKPT", 8)));
    for (auto marker : markers) w.i32(marker);
    w.string(c.bundle_id, 64).string(c.rules_id, 128).string(registry::id(), 64);
    w.i64(c.seed).i64(c.state.time).i64(body.size()).i64(compressed.size()).raw(compressed);
    const auto digest = storage::sha256_hex(w.bytes());
    for (std::size_t i = 0; i < digest.size(); i += 2)
        w.u8(static_cast<std::uint8_t>(std::stoi(digest.substr(i, 2), nullptr, 16)));
    return w.take();
}

CIRCUIT_TEST("boss order marker preserves ties and empty capacity without dirtying columns or recoding legacy images") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(id);
        auto& level = c.state.level(DimensionId::overworld);
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded});
        level.chunks.push_back({{1, 0}, 2, ChunkLevel::unloaded});
        level.blocks.emplace_back(BlockPos{19, -59, 7}, blocks::stone().raw());
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none;
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            const auto plan = stage_columns(fs, "/order", 1, c, old, dirty, damaged, storage::FlatColumns{}).value();
            ColumnIndex index;
            bool unsupported{};
            const auto back = load_columns(fs, "/order", 1, plan.bytes, 55, index, unsupported, damaged);
            require(back == c && !unsupported && index == plan.columns && damaged.empty(), "restore split header");
            return plan;
        };
        const auto blank = storage::encode_checkpoint(c);
        const auto initial = stage({}, nullptr);
        require(initial.columns.size() == 1 && initial.columns.contains({DimensionId::overworld, {1, 0}}),
                "only the edited column has a physical payload");
        c.state.bossbars = tied();
        const auto ordered = storage::encode_checkpoint(c);
        require(ordered.at(11) == std::byte{70} && ordered.at(15) == std::byte{68} &&
                ordered.at(19) == std::byte{55} && storage::decode_checkpoint(ordered) == c, "tie and sorted entries");
        const auto saved = stage(initial.columns, &none);
        require(saved.columns == initial.columns && saved.bytes != initial.bytes, "metadata-only save");
        BossBars live;
        require(live.restore(storage::decode_checkpoint(ordered)->state.bossbars.image()).has_value() &&
                live.order().ranks == std::vector<std::uint8_t>{1, 0}, "exact display order");
        auto previous = c.state.bossbars.image();
        previous.order.reset();
        c.state.bossbars = BossSnapshot(previous);
        const auto legacy = storage::encode_checkpoint(c);
        require(legacy.at(11) == std::byte{68} && storage::decode_checkpoint(legacy) == c &&
                storage::encode_checkpoint(storage::decode_checkpoint(legacy).value()) == legacy,
                "old image has no synthetic history");
        require(live.restore(previous) && live.order().ranks == std::vector<std::uint8_t>{0, 1},
                "canonical fallback for unrecorded ties");
        BossBars::Image empty;
        empty.order = BossOrder{8, {}};
        c.state.bossbars = BossSnapshot(empty);
        const auto retained = storage::encode_checkpoint(c);
        require(retained.at(11) == std::byte{70} && retained.at(15) == std::byte{55} &&
                storage::decode_checkpoint(retained) == c, "retained capacity does not invent a nonempty image");
        const auto cleared = stage(saved.columns, &none);
        require(cleared.columns == initial.columns && cleared.bytes != initial.bytes, "keep capacity after clearing");
        c.state.bossbars = {};
        require(storage::encode_checkpoint(c) == blank && stage(cleared.columns, &none).bytes == initial.bytes,
                "default empty image needs no extension");
    }
}

CIRCUIT_TEST("sealed boss order requires a minimal bounded permutation and forbids fallback on corruption") {
    constexpr std::array markers{70, 68, 55};
    constexpr std::array retained{70, 55};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(id);
        c.state.bossbars = tied();
        const auto body = storage::checkpoint_body(c);
        // Time, next id, namespace, started, count and two 32-byte entries.
        constexpr std::size_t at = 19 + 1 + 2 * 32;
        require(body.at(at) == std::byte{4} && body.at(at + 1) == std::byte{2} &&
                body.at(at + 2) == std::byte{1} && body.at(at + 3) == std::byte{0} &&
                storage::decode_checkpoint(seal(c, markers, body)) == c, "independent wire layout");
        const auto reject = [&](const auto& versions, const auto& raw) {
            bool unsupported{};
            require(!decode_header(seal(c, versions, raw), {}, true, &unsupported) && unsupported,
                    "never authorize a rollback for unrepresentable history");
        };
        for (auto [offset, value] : std::initializer_list<std::pair<std::size_t, int>>{
                 {0, 3}, {0, 9}, {0, 255}, {1, 0}, {1, 3}, {1, 129}, {2, 0}, {3, 1}, {3, 2}}) {
            auto corrupted = body;
            corrupted[at + offset] = std::byte(value);
            reject(markers, corrupted);
        }
        auto redundant = body;
        std::swap(redundant[at + 2], redundant[at + 3]);
        reject(markers, redundant);
        auto truncated = body;
        truncated.resize(at + 3);
        reject(markers, truncated);
        reject(std::array{70, 70, 68, 55}, body);
        reject(std::array{68, 70, 55}, body);
        reject(std::array{70, 68, 54}, body);
        BossBars::Image empty;
        empty.order = BossOrder{6, {}};
        c.state.bossbars = BossSnapshot(empty);
        auto bare = storage::checkpoint_body(c);
        require(bare.at(19) == std::byte{6} && bare.at(20) == std::byte{0}, "table without entries");
        bare[20] = std::byte{1};
        reject(retained, bare);
        bare[19] = std::byte{4};
        bare[20] = std::byte{0};
        reject(retained, bare);
        empty.order->bucket_bits = 4;
        c.state.bossbars = BossSnapshot(empty);
        require(!saving_format(c), "reject redundant default on write");
        empty.order->bucket_bits = 8;
        c.state.bossbars = BossSnapshot(empty);
        c.rules_id = player_rules;
        require(!saving_format(c), "reject historical rule sets before writing");
        reject(markers, body);
        auto& level = c.state.level(DimensionId::overworld);
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded});
        auto bytes = encode_column(level, 55);
        bytes.insert(bytes.begin() + 8, {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{70}});
        require(!decode_column(bytes, {DimensionId::overworld, {}}, 55), "never attach global history to a column");
    }
}
} // namespace

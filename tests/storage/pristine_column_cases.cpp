// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/flat_columns.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <ranges>
#include <set>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using namespace storage::detail;
using storage::Checkpoint;
using storage::FlatColumns;
using storage::WorldDirectory;
using protocol::Bytes;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr auto ow = DimensionId::overworld;
constexpr auto nether = DimensionId::the_nether;
constexpr circuit::entity::Uuid ns{153, 612};
constexpr ChunkKey left{ow, {-1, 0}}, right{ow, {0, 0}};
const Path root = "/pristine";
const FlatColumns stone{0, {}};

Checkpoint initial(const char* id, const FlatColumns& profile, std::string_view rules = player_rules) {
    const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
    Checkpoint c{id, std::string(rules), 7, {}, {{"test", Bytes{std::byte{19}}}}};
    if (persistent_rules(rules)) c.state.entity_namespace = ns;
    c.state.next_entity_id = 1;
    auto& level = c.state.level(ow);
    level.chunks.push_back({left.pos, 3, ChunkLevel::unloaded, 34, 34, 1, 0});
    level.chunks.push_back({right.pos, 4, ChunkLevel::border, 33, 34, 0, 0});
    level.last_active = 1;
    level.random_tick = 42;
    level.random = 13;
    c.state.time = 4;
    c.state.started = 3;
    std::vector<BlockState> rows;
    if (profile.floor_y) rows.push_back(blocks::stone());
    else if (!profile.layers.empty()) rows = expand_flat_layers(bundle, profile.layers).value();
    for (std::int32_t x = -16; x < 16; ++x) {
        auto y = profile.floor_y.value_or(bundle.world.min_y);
        for (auto row : rows) {
            if (!row.is_air())
                for (std::int32_t z = 0; z < 16; ++z) level.blocks.emplace_back(BlockPos{x, y, z}, row.raw());
            ++y;
        }
    }
    return c;
}

void same(const Checkpoint& actual, const Checkpoint& expected) {
    require(actual == expected && digest(actual.state) == digest(expected.state) &&
            storage::encode_checkpoint(actual) == storage::encode_checkpoint(expected), "complete canonical world and bits");
}

void verify(const MemoryFilesystem& disk, const Checkpoint& c, const storage::detail::Generation& g, int version) {
    require(g.bytes.at(7) == std::byte(version), "generation layout");
    ColumnIndex external;
    std::set<std::string> damaged;
    bool unsupported{};
    const auto base = saving_format(c).value().base;
    const auto loaded = load_columns(disk, root, 1, g.bytes, base, external, unsupported, damaged);
    require(loaded && !unsupported && damaged.empty() && external == g.columns, "only physical files remain indexed");
    same(*loaded, c);
}

CIRCUIT_TEST("flat headers refuse corrupt profiles, duplicate ownership and hidden payloads") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        auto full = initial(id, FlatColumns{});
        std::set<std::string> damaged_files;
        const auto plain = stage_columns(disk, root, 1, full, {}, nullptr, damaged_files).value();
        const auto synthetic = [&](const Checkpoint& c, std::span<const std::byte> profile, bool alias = false) {
            protocol::Writer w;
            w.raw(protocol::as_bytes("CIRCGEN")).u8(3).i64(1).prefixed_bytes(encode_header(c, {55})).raw(profile);
            w.varint(alias ? 1 : 0);
            if (alias) w.u8(static_cast<std::uint8_t>(ow)).i32(-1).i32(0).string(plain.columns.at(left), 64);
            return w.take();
        };
        const auto reject = [&](const Bytes& bytes) {
            bool unsupported{};
            ColumnIndex index;
            std::set<std::string> damaged;
            const auto got = load_columns(disk, root, 1, bytes, 55, index, unsupported, damaged);
            require(!got && unsupported && damaged.empty(), "a sealed bad profile cannot authorize an older generation");
        };
        const auto empty = protocol::Writer{}.u16(0).take();
        verify(disk, full, storage::detail::Generation{{}, synthetic(full, empty)}, 3);
        auto edges = full;
        edges.state.level(ow).chunks.front().pos = {-world_border / 16, world_border / 16 - 1};
        edges.state.level(ow).chunks.back().pos = {world_border / 16 - 1, -world_border / 16};
        verify(disk, edges, storage::detail::Generation{{}, synthetic(edges, empty)}, 3);
        const auto row = protocol::Writer{}.u16(1).i32(static_cast<std::int32_t>(blocks::stone().raw())).take();
        const auto floor = initial(id, FlatColumns{-64, {}});
        verify(disk, floor, storage::detail::Generation{{}, synthetic(full, row)}, 3);
        auto waiting = full;
        auto& drop = waiting.state.level(ow).entities.emplace_back();
        drop.id = {waiting.state.next_entity_id++};
        drop.uuid = {17, 27};
        drop.position = {16.25, 3, 0.5};
        drop.item().stack = {items::stone, 1};
        verify(disk, waiting, storage::detail::Generation{{}, synthetic(waiting, empty)}, 3);
        drop.position.x = 15.75;
        reject(synthetic(waiting, empty));
        reject(synthetic(full, empty, true));
        reject(synthetic(full, protocol::Writer{}.u16(1).i32(0).take()));
        reject(synthetic(full, protocol::Writer{}.u16(1).i32(-1).take()));
        reject(synthetic(full, protocol::Writer{}.u16(1).i32(static_cast<std::int32_t>(blocks::hopper().raw())).take()));
        for (auto name : {"sand", "wheat", "oak_leaves"}) {
            const auto key = registry::find_block((**BundleRegistry::select_for_simulation(id)).schema.content_release, name);
            const auto raw = BlockState::registered(registry::block(*key).default_state).raw();
            reject(synthetic(full, protocol::Writer{}.u16(1).i32(static_cast<std::int32_t>(raw)).take()));
        }
        reject(synthetic(full, protocol::Writer{}.u16(385).take()));
        reject(synthetic(full, protocol::Writer{}.u16(1).take()));
        auto trailing = synthetic(full, empty);
        trailing.push_back(std::byte{});
        reject(trailing);
        reject(synthetic(initial(id, stone), empty));
        auto bad = full;
        bad.state.level(ow).chunks.clear();
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).dimension = nether;
        reject(synthetic(bad, empty));
        bad = full;
        std::ranges::reverse(bad.state.level(ow).chunks);
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.front().pos = right.pos;
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.front().pos.x = -world_border / 16 - 1;
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.front().resumes = 1;
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.front().saved_at = full.state.time + 2;
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.back().saved_at = 1;
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.back().resumes = full.state.time + reload_resume + 1;
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.back().load = 32;
        reject(synthetic(bad, empty));
    }
}

CIRCUIT_TEST("reserved flat write requests fail before acquiring a directory or queuing work") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        const auto c = initial(id, FlatColumns{});
        WorldDirectory writer(disk, root, id, c.rules_id, ns);
        for (const auto& status : {writer.prepare_columns(c, FlatColumns{}),
                                   writer.checkpoint_columns(c, nullptr, FlatColumns{}),
                                   writer.checkpoint_with_prefix(c, {5, {{1, SetDayTime{5}}}}, nullptr, FlatColumns{})})
            require(!status && status.error().contains("flat column writing is not active"), "no implicit downgrade");
        require(!writer.owned() && !disk.operations(), "rejected before I/O");
        writer.checkpoint_columns(c).value();
        require(writer.owned() && disk.exists(root / "manifest"), "ordinary writer still works");
    }
}
} // namespace

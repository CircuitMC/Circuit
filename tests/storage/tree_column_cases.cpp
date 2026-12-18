// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/flat_columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/storage/world_directory.hpp>
#include <array>
#include <set>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using storage::Checkpoint;
using storage::FlatColumns;
using storage::WorldDirectory;
using storage::detail::ColumnIndex;
using storage::detail::FlatRows;
using storage::detail::load_columns;
using storage::detail::stage_columns;
constexpr auto ow = DimensionId::overworld;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid ns{49, 76};
const Path root = "/trees";
const FlatColumns small{{}, {{"minecraft:dirt", 1}}, false,
                        FlatTree{"minecraft:oak_log", "minecraft:oak_leaves", 3, 1, 2}};

BlockState block(const char* id, std::string_view name, std::vector<registry::Property> props = {}) {
    const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
    const auto key = registry::find_block(bundle.schema.content_release, name).value();
    return BlockState::registered(registry::state_of(key, props).value());
}

BlockState leaf(const char* id, const char* distance, const char* persistent = "false", const char* wet = "false") {
    return block(id, "oak_leaves", {{"distance", distance}, {"persistent", persistent}, {"waterlogged", wet}});
}

// An independent small example. Two of the four side leaves come from
// trunks one column away, even in a completely isolated owner.
FlatDecorations example(const char* id) {
    const auto log = block(id, "oak_log", {{"axis", "y"}});
    const auto leaves = leaf(id, "1");
    return {{{0, -63, 0}, log}, {{0, -62, 0}, log}, {{0, -61, 0}, log},
            {{0, -61, 1}, leaves}, {{0, -61, 15}, leaves}, {{0, -60, 0}, leaves},
            {{1, -61, 0}, leaves}, {{15, -61, 0}, leaves}};
}

Checkpoint sample(const char* id, const FlatDecorations& pattern, std::vector<ChunkPos> order) {
    Checkpoint c{id, std::string(player_rules), 41, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 1;
    c.state.time = 5;
    auto& level = c.state.level(ow);
    level.random = 11;
    level.last_active = 4;
    const auto dirt = block(id, "dirt");
    for (auto pos : order) {
        if ((pos.x + pos.z) % 2)
            level.chunks.push_back({pos, 7, ChunkLevel::border, 33, 34});
        else
            level.chunks.push_back({pos, 3, ChunkLevel::unloaded, 34, 34, 2});
        const auto o = chunk_origin(pos);
        for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 16; ++z)
                level.blocks.emplace_back(BlockPos{o.x + x, -64, o.z + z}, dirt.raw());
        for (const auto& [local, state] : pattern)
            level.blocks.emplace_back(BlockPos{o.x + local.x, local.y, o.z + local.z}, state.raw());
    }
    canonicalize(c.state);
    return c;
}

void same(const Checkpoint& a, const Checkpoint& b) {
    require(a == b && digest(a.state) == digest(b.state) &&
            storage::encode_checkpoint(a) == storage::encode_checkpoint(b), "logical state, clocks, identities and exact bytes");
}

auto check(MemoryFilesystem& fs, const Checkpoint& c, std::optional<FlatColumns> policy, int version, std::size_t files) {
    std::set<std::string> damaged;
    auto saved = stage_columns(fs, root, 1, c, {}, nullptr, damaged, policy).value();
    require(saved.bytes.at(7) == std::byte(version) && saved.columns.size() == files, "generation layout and physical count");
    ColumnIndex index;
    bool unsupported{};
    const auto got = load_columns(fs, root, 1, saved.bytes, 55, index, unsupported, damaged);
    require(got && !unsupported && damaged.empty() && index == saved.columns, "indices own only physical files");
    same(*got, c);
    return saved;
}

CIRCUIT_TEST("a periodic tree template reconstructs only the recorded owners regardless of load order") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        const auto pattern = example(id);
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        require(flat_decorations(bundle, small.layers, *small.tree).value() == pattern, "independent small example");
        std::vector<ChunkPos> order{{-1, -1}, {-1, 0}, {0, -1}, {}};
        const auto c = sample(id, pattern, order);
        const auto reference = check(disk, c, small, 5, 0);
        do {
            const auto next = sample(id, pattern, order);
            require(check(disk, next, small, 5, 0).bytes == reference.bytes, "same bytes for every permutation");
        } while (std::ranges::next_permutation(order).found);
        for (const auto owner : order)
            check(disk, sample(id, pattern, {owner}), small, 5, 0);
        require(disk.writes().empty(), "no edited terrain or neighbors");
        auto wide = small;
        wide.tree = FlatTree{"minecraft:birch_log", "minecraft:birch_leaves", 16, 3, 15};
        const auto birch = flat_decorations(bundle, wide.layers, *wide.tree).value();
        const auto large = sample(id, birch, order);
        require(state_at(large.state, {-1, -48, -1}) == block(id, "birch_leaves", {{"distance", "2"}}),
                "a diagonal neighboring crown reaches both negative edges");
        check(disk, large, wide, 5, 0);
        check(disk, large, small, 1, 4);
        auto plain = small;
        plain.tree.reset();
        check(disk, c, plain, 1, 4);
        const auto dirt = sample(id, {}, order);
        check(disk, dirt, plain, 3, 0);
        check(disk, dirt, small, 1, 4);
        require(!FlatRows::resolve(c, FlatColumns{{}, {}, false, small.tree}) &&
                !FlatRows::resolve(c, FlatColumns{0, small.layers, false, small.tree}) &&
                !FlatRows::resolve(c, FlatColumns{{}, small.layers, true, small.tree}), "tree policy needs only the layer stack");
    }
}

CIRCUIT_TEST("an edited leaf or trunk, missing crown and queued work each retain their own column") {
    for (auto id : releases) {
        const auto change = [&](auto mutate) {
            auto c = sample(id, example(id), {{-1, -1}, {-1, 0}, {0, -1}, {}});
            auto& level = c.state.level(ow);
            const auto it = std::ranges::find_if(level.blocks, [](const auto& cell) {
                return cell.first == BlockPos{-1, -61, 0};
            });
            require(it != level.blocks.end(), "folded leaf in cold or active snapshot");
            mutate(it, level);
            MemoryFilesystem disk;
            const auto saved = check(disk, c, small, 5, 1);
            require(saved.columns.contains({ow, {-1, 0}}), "one changed owner");
            const auto plain = check(disk, c, {}, 1, 4);
            require(plain.columns.at({ow, {-1, 0}}) == saved.columns.begin()->second, "unchanged physical bytes");
        };
        change([&](auto it, auto&) { it->second = leaf(id, "2").raw(); });
        change([&](auto it, auto&) { it->second = leaf(id, "1", "true").raw(); });
        change([&](auto it, auto&) { it->second = leaf(id, "1", "false", "true").raw(); });
        change([](auto it, auto& level) { level.blocks.erase(it); });
        change([](auto, auto& level) {
            std::erase_if(level.blocks, [](const auto& cell) { return cell.first == BlockPos{-16, -62, 0}; });
        });
        change([](auto, auto& level) {
            level.ticks.push_back({TickList::block, {{-1, -61, 0}, BlockType::other, 27, 0, level.next_suborder++}});
        });
    }
}

CIRCUIT_TEST("a periodic tree index rejects invalid states, coordinates, repeated cells, counts and truncation") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        const auto cells = example(id);
        const auto c = sample(id, cells, {{-1, 0}});
        const auto bytes = check(disk, c, small, 5, 0).bytes;
        protocol::Reader r(bytes);
        (void)r.raw(16).value();
        (void)r.prefixed_bytes(bytes.size()).value();
        require(r.u16() == 1 && r.i32() == static_cast<std::int32_t>(block(id, "dirt").raw()), "v3 base");
        const auto count = r.position_in_input();
        require(r.u16() == cells.size(), "bounded tree count");
        const auto start = r.position_in_input();
        for (const auto& [p, s] : cells)
            require(r.u8() == p.x && r.i32() == p.y && r.u8() == p.z && r.i32() == static_cast<std::int32_t>(s.raw()),
                    "canonical local cell");
        require(r.varint() == 0 && !r.remaining(), "no external references");
        const auto reject = [&](std::span<const std::byte> bad) {
            ColumnIndex index;
            bool unsupported{};
            std::set<std::string> damaged;
            require(!load_columns(disk, root, 1, bad, 55, index, unsupported, damaged) && unsupported && damaged.empty(),
                    "malformed template cannot fall back to a previous snapshot");
        };
        for (std::size_t n = count; n < bytes.size(); ++n) reject(std::span(bytes).first(n));
        const auto write = [&](std::size_t offset, std::uint32_t value, int width) {
            auto bad = bytes;
            for (int i = width; i; --i) {
                bad.at(offset + i - 1) = std::byte(value & 0xff);
                value >>= 8;
            }
            reject(bad);
        };
        write(7, 3, 1);
        write(7, 4, 1);
        write(count, 0, 2);
        write(count, 1025, 2);
        write(start, 16, 1);
        write(start + 1, static_cast<std::uint32_t>(-64), 4);
        write(start + 6, block(id, "oak_log", {{"axis", "x"}}).raw(), 4);
        write(start + 11, static_cast<std::uint32_t>(-63), 4);
        write(start + 31, 0x7fffffffU, 4);
        write(start + 35, 16, 1);
        write(start + 36, leaf(id, "2").raw(), 4);
        write(start + 36, leaf(id, "7").raw(), 4);
        write(start + 36, leaf(id, "1", "true").raw(), 4);
        write(start + 36, leaf(id, "1", "false", "true").raw(), 4);
        write(start + 36, blocks::stone().raw(), 4);
        auto swapped = bytes;
        std::swap_ranges(swapped.begin() + start, swapped.begin() + start + 10, swapped.begin() + start + 10);
        reject(swapped);
        auto extra = bytes;
        extra.push_back(std::byte{});
        reject(extra);
    }
}

CIRCUIT_TEST("tree saves retain an edited cold crown across preparation, restart and a change to full storage") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        auto c = sample(id, example(id), {{-1, -1}, {-1, 0}, {0, -1}, {}});
        const auto count = [&] {
            return std::ranges::count_if(disk.list(root).value(), [](const auto& path) { return path.starts_with("col-"); });
        };
        WorldDirectory writer(disk, root, id, c.rules_id, ns);
        writer.checkpoint_columns(c, nullptr, small).value();
        require(!count(), "all shared");
        writer.append({++c.state.time, {}}, true).value();
        writer.mark_dirty(c.state.time, {});
        writer.prepare_columns(c, small).value();
        const auto save = [&](std::optional<FlatColumns> policy, bool dirty) {
            writer.append({++c.state.time, {}}, true).value();
            const std::array changed{ChunkKey{ow, {-1, -1}}};
            writer.mark_dirty(c.state.time, dirty ? std::span<const ChunkKey>(changed) : std::span<const ChunkKey>{});
            writer.checkpoint_columns(c, nullptr, policy).value();
            auto copy = disk.crashed();
            const auto current = WorldDirectory(copy, root, id, c.rules_id, ns).recover().value().value();
            same(current.checkpoint, c);
            require(current.notes.empty() && current.inputs.empty(), "restart uses stored cells only");
        };
        for (auto& [pos, state] : c.state.level(ow).blocks)
            if (pos == BlockPos{-1, -61, -16}) state = leaf(id, "2").raw();
        save(small, true);
        require(count() == 1, "cold edited leaf retained");
        save({}, false);
        require(count() == 4, "all original owners materialized");
        save(small, false);
        require(count() == 4, "previous snapshot stays readable");
        save(small, false);
        require(count() == 1, "only the edited column requires a file");
    }
}
} // namespace

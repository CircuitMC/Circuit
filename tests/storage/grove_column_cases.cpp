// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/flat_columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/storage/world_directory.hpp>
#include <algorithm>
#include <map>
#include <array>
#include <bit>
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
const Path root = "/groves";
const FlatColumns landscape{{}, {{"minecraft:stone", 1}, {"minecraft:air", 1}, {"minecraft:dirt", 2}}, false,
                            FlatTree{"minecraft:oak_log", "minecraft:birch_leaves", 4, 2, 3, 11, 0}};

Checkpoint sample(const char* id, const FlatColumns& profile, std::uint64_t seed, std::vector<ChunkPos> order) {
    const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
    const auto rows = expand_flat_layers(bundle, profile.layers).value();
    const auto grove = FlatGrove::compile(bundle, profile.layers, *profile.tree, seed).value();
    Checkpoint c{id, std::string(player_rules), seed, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 1;
    c.state.time = 5;
    auto& level = c.state.level(ow);
    level.random = 11;
    level.last_active = 4;
    for (auto pos : order) {
        if ((pos.x + pos.z) % 2)
            level.chunks.push_back({pos, 7, ChunkLevel::border, 33, 34});
        else
            level.chunks.push_back({pos, 3, ChunkLevel::unloaded, 34, 34, 2});
        const auto o = chunk_origin(pos);
        auto y = bundle.world.min_y;
        for (const auto row : rows) {
            if (!row.is_air())
                for (int x = 0; x < 16; ++x)
                    for (int z = 0; z < 16; ++z) level.blocks.emplace_back(BlockPos{o.x + x, y, o.z + z}, row.raw());
            ++y;
        }
        for (const auto& [local, state] : grove.column(pos))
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

CIRCUIT_TEST("seeded grove saves clip all contributing crowns to their owner before and after reload") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        std::vector<ChunkPos> order{{255, -1}, {255, 0}, {256, -1}, {256, 0}};
        auto c = sample(id, landscape, 41, order);
        const auto ref = check(disk, c, landscape, 6, 0);
        do {
            const auto current = sample(id, landscape, 41, order);
            require(check(disk, current, landscape, 6, 0).bytes == ref.bytes, "one index for every arrival order");
        } while (std::ranges::next_permutation(order).found);
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        const auto birch = registry::find_block(bundle.schema.content_release, "birch_leaves").value();
        const auto leaf = [&](const char* distance) {
            const std::array props{registry::Property{"distance", distance}, registry::Property{"persistent", "false"},
                                   registry::Property{"waterlogged", "false"}};
            return BlockState::registered(registry::state_of(birch, props).value());
        };
        // The four independently observed heights at these origins are
        // 5, 6, 15 and 14. The two outer corners are not direct owners.
        auto isolated = sample(id, landscape, 41, {{255, -1}});
        check(disk, isolated, landscape, 6, 0);
        require(state_at(isolated.state, {4080, -55, -16}) == leaf("1") &&
                state_at(isolated.state, {4080, -54, -1}) == leaf("2") &&
                state_at(isolated.state, {4095, -45, -16}) == leaf("2") &&
                state_at(isolated.state, {4095, -47, -1}) == leaf("2"), "local and three independent neighbour heights");
        require(disk.writes().empty(), "zero files for exact templates");
        auto fixed = landscape;
        fixed.tree->height_rand_a = 0;
        check(disk, sample(id, fixed, 41, order), fixed, 5, 0);
        for (auto& [p, raw] : c.state.level(ow).blocks)
            if (p == BlockPos{4095, -47, -1}) raw = leaf("3").raw();
        const auto edited = check(disk, c, landscape, 6, 1);
        require(edited.columns.contains({ow, {255, -1}}), "a changed diagonal leaf stays with its destination");
        check(disk, c, {}, 1, 4);
    }
}

CIRCUIT_TEST("the grove descriptor binds all seed bits, separate providers, height bounds and the algorithm") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        auto policy = landscape;
        policy.tree->height_rand_a = 0;
        policy.tree->height_rand_b = 9;
        constexpr auto seed = static_cast<std::uint64_t>(-24987);
        const auto c = sample(id, policy, seed, {{-1, -1}, {}});
        const auto bytes = check(disk, c, policy, 6, 0).bytes;
        protocol::Reader r(bytes);
        (void)r.raw(16).value();
        (void)r.prefixed_bytes(bytes.size()).value();
        require(r.u16() == 4, "four base rows");
        (void)r.raw(16).value();
        const auto start = r.position_in_input();
        require(r.u8() == 1 && r.i64() == -24987, "frozen algorithm and big-endian seed");
        for (int field : {0, 1, 4, 2, 3, 0, 9}) require(r.u8() == field, "descriptor field");
        require(!r.varint().value() && !r.remaining(), "no references");
        const auto reject = [&](std::span<const std::byte> bad) {
            ColumnIndex index;
            bool unsupported{};
            std::set<std::string> damaged;
            require(!load_columns(disk, root, 1, bad, 55, index, unsupported, damaged) && unsupported && damaged.empty(),
                    "invalid sealed grove cannot fall back");
        };
        for (std::size_t size = start; size < bytes.size(); ++size) reject(std::span(bytes).first(size));
        const auto mutate = [&](std::size_t offset, std::byte value) {
            auto bad = bytes;
            bad.at(offset) = value;
            reject(bad);
        };
        for (std::size_t i = 1; i <= 8; ++i) mutate(start + i, bytes.at(start + i) ^ std::byte{0x80});
        mutate(7, std::byte{5});
        mutate(7, std::byte{7});
        mutate(start, std::byte{0});
        mutate(start, std::byte{3});
        mutate(start, std::byte{255});
        mutate(start + 9, std::byte{2});
        mutate(start + 10, std::byte{2});
        mutate(start + 11, std::byte{17});
        mutate(start + 12, std::byte{0});
        mutate(start + 13, std::byte{4});
        mutate(start + 14, std::byte{4});
        mutate(start + 15, std::byte{0});
        mutate(start + 15, std::byte{255});
        auto extra = bytes;
        extra.push_back(std::byte{});
        reject(extra);
        policy.tree->height_rand_a = -1;
        require(!FlatRows::resolve(c, policy), "no narrowing of an invalid tree field");
        policy.tree->height_rand_a = 4;
        require(!FlatRows::resolve(c, policy), "invalid combined height");
        policy.tree->height_rand_a = 3;
        check(disk, sample(id, policy, seed, {{-1, -1}}), policy, 6, 0);
    }
}

CIRCUIT_TEST("grove preparation never replaces a later cold edit or a queued local update") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        auto policy = landscape;
        policy.tree = FlatTree{"minecraft:birch_log", "minecraft:oak_leaves", 4, 2, 3, 3, 5};
        auto c = sample(id, policy, 2263498976750ull, {{-1, -1}, {0, -1}, {}});
        WorldDirectory writer(disk, root, id, c.rules_id, ns);
        const auto count = [&] {
            return std::ranges::count_if(disk.list(root).value(), [](const auto& name) { return name.starts_with("col-"); });
        };
        writer.checkpoint_columns(c, nullptr, policy).value();
        require(!count(), "pristine grove has no external files");
        writer.append({++c.state.time, {}}, true).value();
        writer.mark_dirty(c.state.time, {});
        writer.prepare_columns(c, policy).value();
        auto& level = c.state.level(ow);
        std::erase_if(level.blocks, [](const auto& entry) { return entry.first == BlockPos{-16, -60, -16}; });
        level.ticks.push_back({TickList::block, {{0, -64, -16}, BlockType::stone, 27, 0, level.next_suborder++}});
        const auto save = [&](std::optional<FlatColumns> current, bool dirty) {
            writer.append({++c.state.time, {}}, true).value();
            const std::array keys{ChunkKey{ow, {-1, -1}}, ChunkKey{ow, {0, -1}}};
            writer.mark_dirty(c.state.time, dirty ? std::span<const ChunkKey>(keys) : std::span<const ChunkKey>{});
            writer.checkpoint_columns(c, nullptr, current).value();
            auto copy = disk.crashed();
            auto reopened = WorldDirectory(copy, root, id, c.rules_id, ns).recover().value().value();
            same(reopened.checkpoint, c);
            require(reopened.inputs.empty() && reopened.notes.empty(), "recovered without a generator option");
        };
        save(policy, true);
        require(count() == 2, "only the edited and scheduled owners have files");
        save({}, false);
        require(count() == 3, "disabled policy writes every file");
        save(policy, false);
        save(policy, false);
        require(count() == 2, "older files retired after two generations");
    }
}

CIRCUIT_TEST("offset trees round trip through the same seeded layout even with both height draws fixed") {
    constexpr auto edge = circuit::contracts::world_border / 16;
    for (auto id : releases) {
        for (const int extra : {0, 11}) {
            MemoryFilesystem disk;
            auto policy = landscape;
            policy.tree->in_square = true;
            policy.tree->height_rand_a = extra;
            std::vector<ChunkPos> order{{-edge, edge - 1}, {-2, -1}, {-1, -1}, {-1, 0}, {edge - 1, -edge}};
            constexpr auto seed = UINT64_MAX - 9;
            auto c = sample(id, policy, seed, order);
            const auto bytes = check(disk, c, policy, 6, 0).bytes;
            std::ranges::reverse(order);
            require(check(disk, sample(id, policy, seed, order), policy, 6, 0).bytes == bytes,
                    "negative and border columns do not depend on arrival order");

            protocol::Reader r(bytes);
            (void)r.raw(16).value();
            (void)r.prefixed_bytes(bytes.size()).value();
            require(r.u16() == 4, "four saved rows");
            (void)r.raw(16).value();
            const auto start = r.position_in_input();
            require(r.u8() == 2 && r.i64() == -10, "offset algorithm and all seed bits");
            for (int field : {0, 1, 4, 2, 3, extra, 0}) require(r.u8() == field, "offset descriptor field");
            require(!r.varint().value() && !r.remaining(), "no physical owners");

            const auto reject = [&](std::size_t offset, std::byte value) {
                auto bad = bytes;
                bad.at(start + offset) = value;
                ColumnIndex index;
                bool unsupported{};
                std::set<std::string> damaged;
                require(!load_columns(disk, root, 1, bad, 55, index, unsupported, damaged) &&
                        unsupported && damaged.empty(), "corrupt offset geometry cannot fall back");
            };
            for (int code : {0, 3, 255}) reject(0, std::byte(code));
            if (!extra) reject(0, std::byte{1});
            reject(8, std::byte{0});
            reject(12, std::byte{4});
            reject(13, std::byte{4});
            reject(15, std::byte{13});

            auto& cells = c.state.level(ow).blocks;
            const auto tree = std::ranges::find_if(cells, [](const auto& cell) {
                return chunk_of(cell.first) == ChunkPos{-1, -1} && cell.first.y >= -60;
            });
            require(tree != cells.end(), "a tree cell belongs to the receiving column");
            cells.erase(tree);
            require(check(disk, c, policy, 6, 1).columns.contains({ow, {-1, -1}}),
                    "a missing tree cell stays in a physical file");
        }
    }
}

CIRCUIT_TEST("offset trees reserve a geometric expansion bound before visiting unknown columns") {
    constexpr auto edge = circuit::contracts::world_border / 16;
    for (auto id : releases) {
        for (const auto& tree : {FlatTree{"minecraft:birch_log", "minecraft:oak_leaves", 16, 3, 15, 0, 0, true},
                                 FlatTree{"minecraft:oak_log", "minecraft:birch_leaves", 4, 2, 3, 8, 4, true}}) {
            auto policy = landscape;
            policy.tree = tree;
            const auto c = sample(id, policy, 41, {{-1, -1}});
            const auto profile = FlatRows::resolve(c, policy).value();
            const auto cells = tree.radius == 3 ? 2720u : 340u;
            const auto limit = (1u << 25) / (3 * 256 + cells);
            require(profile.matches(c.state.overworld(), limit) && !profile.matches(c.state.overworld(), limit + 1),
                    "charge the maximum local trunk and all possible crown fragments");
            MemoryFilesystem disk;
            check(disk, c, policy, 6, 0);
            for (auto pos : {ChunkPos{-edge - 1, 0}, ChunkPos{0, edge}, ChunkPos{INT32_MAX, INT32_MIN}}) {
                auto record = c.state.overworld().chunks.front();
                record.pos = pos;
                ColumnIndex owners;
                LevelDump target{};
                target.dimension = ow;
                require(!profile.restore(target, {record}, owners) && target.blocks.empty() && owners.empty(),
                        "out-of-world origins are rejected before multiplying or sampling neighbours");
            }
        }
    }
}

CIRCUIT_TEST("pending leaf ticks alone keep a matching offset tree physical until its queue drains") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        auto policy = landscape;
        policy.tree->in_square = true;
        auto c = sample(id, policy, 41, {{-1, -1}, {0, -1}});
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        const auto leaf = registry::find_block(bundle.schema.content_release, policy.tree->leaves).value();
        const std::array dirty{ChunkKey{ow, {-1, -1}}};
        auto& level = c.state.level(ow);
        std::vector<BlockPos> leaves;
        for (const auto& [p, raw] : level.blocks) {
            if (chunk_of(p) != dirty.front().pos) continue;
            const auto state = BlockState::decode(raw).value();
            if (state.is(BlockType::other) && registry::block_of(state.registry_state()) == leaf) leaves.push_back(p);
        }
        require(leaves.size() >= 2, "two real leaf positions in the same cold column");
        const auto terrain = level.blocks;
        // Schedule in reverse spatial order with a gap in the original
        // counter. Neither sorting by position nor renumbering is valid.
        constexpr auto first = (std::uint64_t{1} << 34) + 11;
        level.next_suborder = first;
        WorldDirectory writer(disk, root, id, c.rules_id, ns);
        const auto count = [&] {
            return std::ranges::count_if(disk.list(root).value(), [](const auto& name) { return name.starts_with("col-"); });
        };
        writer.checkpoint_columns(c, nullptr, policy).value();
        require(!count(), "both columns start shared");
        const auto saved = [&](bool changed) {
            writer.append({++c.state.time, {}}, true).value();
            writer.mark_dirty(c.state.time, changed ? std::span<const ChunkKey>(dirty) : std::span<const ChunkKey>{});
            writer.checkpoint_columns(c, nullptr, policy).value();
            auto copy = disk.crashed();
            const auto recovered = WorldDirectory(copy, root, id, c.rules_id, ns).recover().value().value();
            same(recovered.checkpoint, c);
            const auto& after = recovered.checkpoint.state.overworld();
            require(after.blocks == terrain && after.ticks == level.ticks && after.next_suborder == first + 6,
                    "identical terrain, precise pending order and level counter");
        };
        writer.prepare_columns(c, policy).value();
        level.ticks.push_back({TickList::block, {leaves.back(), BlockType::other, 19, 0, first}});
        level.ticks.push_back({TickList::block, {leaves.front(), BlockType::other, 19, 0, first + 5}});
        level.next_suborder = first + 6;
        saved(true);
        require(count() == 1, "only the pending owner has a file");
        level.ticks.clear();
        saved(true);
        require(count() == 1, "the previous generation still owns the queue");
        saved(false);
        require(!count(), "both generations share the terrain once the queue has drained");
    }
}

namespace foliage {
constexpr BlockPos branch{4095, -47, -1};
constexpr BlockPos edge{4080, -55, -16};

BlockState leaf(const char* id, const char* distance, const char* persistent = "false") {
    const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
    const auto block = registry::find_block(bundle.schema.content_release, "birch_leaves").value();
    const std::array props{registry::Property{"distance", distance}, registry::Property{"persistent", persistent},
                           registry::Property{"waterlogged", "false"}};
    return BlockState::registered(registry::state_of(block, props).value());
}

Checkpoint active(const char* id, const std::vector<ChunkPos>& columns) {
    auto c = sample(id, landscape, 41, columns);
    c.rules_id = portal_rules;
    auto& level = c.state.level(ow);
    const auto target = registry_tick_target(leaf(id, "1"));
    level.next_suborder = 2;
    level.ticks = {{TickList::block, {branch, BlockType::other, 5, -1, 1, target}},
                   {TickList::block, {edge, BlockType::other, 11, 1, 0, target}}};
    for (auto& [p, raw] : level.blocks) {
        if (p == branch) raw = leaf(id, "7").raw();
        if (p == BlockPos{4080, -54, -1}) raw = leaf(id, "6").raw();
    }
    canonicalize(c.state);
    return c;
}
} // namespace foliage

CIRCUIT_TEST("pending grove leaves preserve exact distances and tick order without duplicating terrain") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        auto c = foliage::active(id, {{255, -1}, {256, -1}});
        check(disk, c, landscape, 8, 0);
        check(disk, c, {}, 1, 2);
        for (auto& [p, raw] : c.state.level(ow).blocks)
            if (p == BlockPos{4096, -64, -16}) raw = blocks::glass().raw();
        const auto mixed = check(disk, c, landscape, 8, 1);
        require(mixed.columns.contains({ow, {256, -1}}), "only the edited neighbour owns a physical file");
        auto& level = c.state.level(ow);
        level.ticks.clear();
        const auto settled = check(disk, c, landscape, 10, 1);
        require(settled.columns.contains({ow, {256, -1}}), "the glass column remains physical after the queue drains");
    }
}

CIRCUIT_TEST("pending leaves cannot hide an edit, a species change or another scheduled target") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        const auto c = foliage::active(id, {{255, -1}});
        for (auto changed : {blocks::glass(), foliage::leaf(id, "3", "true"), registry_block("oak_leaves")}) {
            auto other = c;
            for (auto& [p, raw] : other.state.level(ow).blocks)
                if (p == foliage::branch) raw = changed.raw();
            check(disk, other, landscape, 1, 1);
        }
        auto other = c;
        other.state.level(ow).ticks[0].tick.registry_target = registry_tick_target(registry_block("oak_leaves"));
        check(disk, other, landscape, 1, 1);
        other = c;
        other.state.level(ow).ticks[0].tick.pos.y = -64;
        check(disk, other, landscape, 1, 1);
    }
}

CIRCUIT_TEST("leaf generations validate the profile and reject orphaned updates or spurious overrides") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        const auto c = foliage::active(id, {{255, -1}});
        const auto saved = check(disk, c, landscape, 8, 0);
        protocol::Reader reader(saved.bytes);
        reader.raw(16).value();
        reader.prefixed_bytes(saved.bytes.size()).value();
        const auto pos = reader.position_in_input();
        require(reader.u8() == 6, "leaf profile wraps the seeded tree algorithm");
        for (unsigned kind : {0, 1, 2, 3, 4, 7, 8, 255}) {
            auto bad = saved.bytes;
            bad.at(pos) = std::byte(kind);
            ColumnIndex index;
            std::set<std::string> damaged;
            bool unsupported{};
            require(!load_columns(disk, root, 1, bad, 55, index, unsupported, damaged) &&
                    unsupported && index.empty(), "no fallback to another generator");
        }
        const auto rows = FlatRows::resolve(c, landscape).value();
        const auto& column = c.state.level(ow);
        storage::detail::LeafOverlay overlay{};
        require(rows.matches(column, 1, nullptr, &overlay) && overlay.blocks.size() == 2 && overlay.ticks.size() == 2,
                "store only changed distances, including one without a tick of its own");
        const auto reject = [&](auto mutate) {
            auto other = overlay;
            mutate(other);
            LevelDump restored{};
            restored.dimension = ow;
            ColumnIndex index;
            require(!rows.restore(restored, column.chunks, index, &other), "invalid leaf overlay");
        };
        reject([](auto& other) { other.ticks.clear(); });
        reject([](auto& other) { other.ticks.front().tick.pos.x += 16; });
        reject([](auto& other) { other.ticks.push_back(other.ticks.front()); });
        reject([](auto& other) { other.blocks.front().first.y = -64; });
        reject([](auto& other) { other.blocks.push_back(other.blocks.front()); });
        reject([](auto& other) { other.blocks.front().second = blocks::stone().raw(); });
        reject([&](auto& other) { other.blocks.front().second = foliage::leaf(id, "2").raw(); });
    }
}

CIRCUIT_TEST("pending leaves record explicit gaps without dropping a floor, a trunk or a scheduled cell") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        constexpr BlockPos first{4080, -54, -1}, second{4095, -45, -16};
        auto c = foliage::active(id, {{255, -1}});
        auto& column = c.state.level(ow);
        require(std::erase_if(column.blocks, [&](const auto& cell) {
            return cell.first == first || cell.first == second;
        }) == 2, "remove two distinct leaves");
        const auto saved = check(disk, c, landscape, 8, 0);
        protocol::Reader reader(saved.bytes);
        reader.raw(16).value();
        reader.prefixed_bytes(saved.bytes.size()).value();
        require(reader.u8() == 6 && reader.varint() == 2, "two gaps in the seeded canopy");
        const auto offset = reader.position_in_input();
        const auto reject = [&](auto bad) {
            ColumnIndex index;
            std::set<std::string> damaged;
            bool unsupported{};
            require(!load_columns(disk, root, 1, bad, 55, index, unsupported, damaged), "reject invalid removal");
        };
        for (BlockPos pos : {second, foliage::edge, foliage::branch, BlockPos{4080, -64, -1},
                             BlockPos{4080, -60, -16}, BlockPos{4064, -54, -1}}) {
            auto bad = saved.bytes;
            protocol::Writer xyz;
            xyz.i32(pos.x).i32(pos.y).i32(pos.z);
            std::ranges::copy(xyz.take(), bad.begin() + static_cast<std::ptrdiff_t>(offset));
            reject(bad);
        }
        auto truncated = saved.bytes;
        truncated.resize(offset + 23);
        reject(truncated);
        const auto rows = FlatRows::resolve(c, landscape).value();
        storage::detail::LeafOverlay overlay;
        for (BlockPos pos : {foliage::branch, BlockPos{4080, -64, -1}, BlockPos{4080, -60, -16}}) {
            auto edited = c;
            auto& level = edited.state.level(ow);
            require(std::erase_if(level.blocks, [&](const auto& cell) { return cell.first == pos; }) == 1,
                    "one additional missing cell");
            check(disk, edited, landscape, 1, 1);
            require(!rows.matches(level, 1, nullptr, &overlay) && overlay.missing.empty() &&
                    overlay.blocks.empty() && overlay.ticks.empty(), "a rejected column cannot leak into the next");
        }
        column.ticks.clear();
        check(disk, c, landscape, 10, 0);
    }
}

CIRCUIT_TEST("canopy differences survive a drained queue, reversed exploration and a restart without neighbors") {
    constexpr ChunkPos west{255, -1}, east{256, -1};
    constexpr auto at = BlockPos{4080, -54, -1};
    for (auto id : releases) {
        std::optional<std::vector<std::byte>> index;
        for (auto order : {std::vector{west, east}, std::vector{east, west}, std::vector{west}}) {
            MemoryFilesystem disk;
            auto c = foliage::active(id, order);
            auto& level = c.state.level(ow);
            level.ticks.clear();
            require(std::erase_if(level.blocks, [](const auto& b) { return b.first == foliage::edge; }) == 1,
                    "one missing leaf beside the region edge");
            const auto saved = check(disk, c, landscape, 10, 0);
            if (order.size() == 2) {
                if (index) require(*index == saved.bytes, "the two arrival orders encode the same canopy");
                else index.emplace(saved.bytes);
            }
            // A version 8 reader must never mistake a missing queue for a
            // complete generation. The legacy policy still uses full files.
            auto legacy = c;
            legacy.rules_id = player_rules;
            check(disk, legacy, landscape, order.size() == 2 ? 6 : 1, 1);
            auto wrong = saved.bytes;
            wrong[7] = std::byte{8};
            ColumnIndex columns;
            std::set<std::string> damaged;
            bool unsupported{};
            require(!load_columns(disk, root, 1, wrong, 55, columns, unsupported, damaged) && unsupported,
                    "refuse a queue-free record presented as an active one");
            WorldDirectory writer(disk, root, id, c.rules_id, ns);
            writer.checkpoint_columns(c, nullptr, landscape).value();
            auto copy = disk.crashed();
            const auto view = WorldDirectory(copy, root, id, c.rules_id, ns).recover().value().value();
            same(view.checkpoint, c);
            require(state_at(view.checkpoint.state, at) == foliage::leaf(id, "6") &&
                    state_at(view.checkpoint.state, foliage::edge).is_air(), "an explicit deletion stays air on restart");
            require(std::ranges::none_of(disk.list(root).value(), [](const auto& name) { return name.starts_with("col-"); }),
                    "neither a generated neighbor nor the compact canopy needs a physical column");
        }
    }
}

CIRCUIT_TEST("settled canopy and scheduled neighbor can share one index without mixing tick ownership") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        auto c = foliage::active(id, {{255, -1}, {256, -1}});
        auto& level = c.state.level(ow);
        const auto species = registry_tick_target(foliage::leaf(id, "1"));
        const auto found = std::ranges::find_if(level.blocks, [&](const auto& cell) {
            if (cell.first.x < 4096) return false;
            const auto b = BlockState::decode(cell.second).value();
            return b.is(BlockType::other) && registry_tick_target(b) == species;
        });
        require(found != level.blocks.end(), "generated leaf across the region boundary");
        level.ticks.clear();
        level.ticks.push_back({TickList::block, {found->first, BlockType::other, 9, 0, 1, species}});
        const auto mixed = check(disk, c, landscape, 10, 0);
        auto wrong = mixed.bytes;
        wrong[7] = std::byte{8};
        const auto refuse = [&](auto bytes) {
            ColumnIndex index;
            std::set<std::string> damaged;
            bool unsupported{};
            require(!load_columns(disk, root, 1, bytes, 55, index, unsupported, damaged) && unsupported,
                    "the version must agree with the affected columns");
        };
        refuse(wrong);
        level.ticks[0].tick.pos = foliage::edge;
        auto active = check(disk, c, landscape, 8, 0);
        active.bytes[7] = std::byte{10};
        refuse(active.bytes);
        level.ticks.clear();
        const auto before = check(disk, c, landscape, 10, 0);
        for (auto changed : {blocks::glass(), foliage::leaf(id, "3", "true"), registry_block("oak_leaves")}) {
            auto other = c;
            for (auto& [p, raw] : other.state.level(ow).blocks)
                if (p == foliage::branch) raw = changed.raw();
            check(disk, other, landscape, 6, 1);
        }
        require(check(disk, c, landscape, 10, 0).bytes == before.bytes, "unchanged after ordinary column saves");
    }
}

CIRCUIT_TEST("settled leaf removals may be the only remaining difference") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        auto c = sample(id, landscape, 41, {{255, -1}});
        c.rules_id = portal_rules;
        check(disk, c, landscape, 6, 0);
        auto& level = c.state.level(ow);
        const auto old = level.blocks;
        require(std::erase_if(level.blocks, [](const auto& b) { return b.first == foliage::branch; }) == 1,
                "one gap without a distance or tick override");
        const auto record = check(disk, c, landscape, 10, 0);
        protocol::Reader reader(record.bytes);
        reader.raw(16).value();
        reader.prefixed_bytes(record.bytes.size()).value();
        require(reader.u8() == 6 && reader.varint() == 1, "one explicit coordinate");
        const auto at = reader.position_in_input();
        for (const auto& pos : {BlockPos{4080, -60, -16}, BlockPos{4080, -64, -1}, BlockPos{4096, -54, -1}}) {
            auto bad = record.bytes;
            protocol::Writer xyz;
            xyz.i32(pos.x).i32(pos.y).i32(pos.z);
            std::ranges::copy(xyz.take(), bad.begin() + static_cast<std::ptrdiff_t>(at));
            ColumnIndex index;
            std::set<std::string> damaged;
            bool unsupported{};
            require(!load_columns(disk, root, 1, bad, 55, index, unsupported, damaged), "gap must own a generated leaf");
        }
        level.blocks = old;
        check(disk, c, landscape, 6, 0);
    }
}

CIRCUIT_TEST("blob grove descriptors retain corners without saving a pristine payload and reject a changed selector") {
    for (auto id : releases) {
        for (bool square : {false, true}) {
            auto policy = landscape;
            policy.tree->blob = true;
            policy.tree->in_square = square;
            policy.tree->height_rand_a = 0;
            MemoryFilesystem disk;
            const auto c = sample(id, policy, 41, {{-2, -2}, {-2, -1}, {256, 0}, {255, -1}});
            const auto bytes = check(disk, c, policy, 6, 0).bytes;
            protocol::Reader r(bytes);
            (void)r.raw(16).value();
            (void)r.prefixed_bytes(bytes.size()).value();
            require(r.u16() == 4, "base rows");
            (void)r.raw(16).value();
            const auto start = r.position_in_input();
            const int algorithm = square ? 4 : 3;
            require(r.u8() == algorithm && r.i64() == 41 && r.u8() == (0xb0 | algorithm), "algorithm and selector");
            for (int offset : {0, 1, 9, 13, 14}) {
                auto invalid = bytes;
                invalid.at(start + offset) ^= std::byte{1};
                ColumnIndex index;
                std::set<std::string> damaged;
                bool unsupported{};
                require(!load_columns(disk, root, 1, invalid, 55, index, unsupported, damaged) && unsupported && damaged.empty(),
                        "a corrupted selector cannot be interpreted as another generator");
            }
        }
    }
}

CIRCUIT_TEST("the tree rarity filter nests one frozen descriptor and rejects invalid chances") {
    for (auto id : releases) {
        for (int i = 0; i < 4; ++i) {
            auto policy = landscape;
            policy.tree->in_square = (i & 1) != 0;
            policy.tree->blob = (i & 2) != 0;
            policy.tree->height_rand_a = 0;
            policy.tree->rarity = 3;
            MemoryFilesystem disk;
            const auto c = sample(id, policy, 41, {{-2, -2}, {-2, -1}, {258, -2}, {257, -2}});
            const auto bytes = check(disk, c, policy, 6, 0).bytes;
            protocol::Reader r(bytes);
            (void)r.raw(16).value();
            (void)r.prefixed_bytes(bytes.size()).value();
            require(r.u16() == 4, "base rows");
            (void)r.raw(16).value();
            const auto start = r.position_in_input();
            require(r.u8() == 5 && r.i64() == 41 && r.u8() == (0xc1 + i) && r.i32() == 3,
                    "the filter precedes the existing tree fields");
            if (policy.tree->blob) require(r.u8() == (0xb1 + i), "the inner crown remains distinct");
            for (int field : {0, 9, 10, 13}) {
                auto bad = bytes;
                bad.at(start + field) = field == 10 ? std::byte{0x80} : field == 9 ? std::byte{0xc5} : std::byte{};
                ColumnIndex index;
                std::set<std::string> damaged;
                bool unsupported{};
                require(!load_columns(disk, root, 1, bad, 55, index, unsupported, damaged) && unsupported && damaged.empty(),
                        "the wrapper must specify one known algorithm and a strictly positive chance");
            }
        }
    }
}

CIRCUIT_TEST("counted trees preserve overlapping trunks, cross-column crowns and edits in any order") {
    for (auto id : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        auto profile = landscape;
        profile.tree = FlatTree{"minecraft:birch_log", "minecraft:birch_leaves", 4, 2, 3, 3, 1, true, true, 0, 7};
        const auto seed = static_cast<std::uint64_t>(-24987);
        const auto grove = FlatGrove::compile(bundle, profile.layers, *profile.tree, seed).value();
        const auto log = registry::find_block(bundle.schema.content_release, "birch_log").value();
        // Two of seven observed attempts coincide at (8,14), with
        // heights four and six. Later draws still reach (4,1) and (4,0).
        std::map<std::pair<int, int>, int> heights;
        const auto cells = grove.column({-1, -1});
        for (const auto& [p, block] : cells)
            if (registry::block_of(block.registry_state()) == log) ++heights[{p.x, p.z}];
        require(heights == decltype(heights){{{3, 2}, 7}, {{8, 14}, 6}, {{13, 5}, 6}, {{0, 4}, 6},
                                             {{4, 1}, 7}, {{4, 0}, 6}}, "all six trunks and no duplicate cells");
        std::vector<ChunkPos> columns{{-2, -1}, {-1, -1}, {-1, 0}, {0, 0}, {255, 2}, {256, 2}};
        auto saved = sample(id, profile, seed, columns);
        MemoryFilesystem disk;
        const auto forward = check(disk, saved, profile, 6, 0);
        std::ranges::reverse(columns);
        const auto reverse = sample(id, profile, seed, columns);
        require(check(disk, reverse, profile, 6, 0).bytes == forward.bytes, "reverse exploration is byte identical");
        auto& blocks = saved.state.level(ow).blocks;
        require(std::erase_if(blocks, [](const auto& entry) { return entry.first == BlockPos{-8, -55, -2}; }) == 1,
                "remove the top log at the shared site");
        const auto changed = check(disk, saved, profile, 6, 1);
        require(changed.columns.contains({ow, {-1, -1}}), "only the edited column needs a physical file");
        require(sample(id, profile, seed, columns) == reverse, "reading the adjacent crown cannot mutate the baseline");
    }
}

CIRCUIT_TEST("the scattered tree count has a unique bounded descriptor and never changes legacy bytes") {
    for (auto id : releases) for (bool blob : {false, true}) {
        auto policy = landscape;
        policy.tree->in_square = true;
        policy.tree->blob = blob;
        policy.tree->height_rand_a = 0;
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        for (int attempts : {0, 1, 4, 256}) {
            policy.tree->attempts = attempts;
            MemoryFilesystem disk;
            const auto c = sample(id, policy, 41, {{-1, 0}, {0, 0}});
            const auto bytes = check(disk, c, policy, 6, 0).bytes;
            protocol::Reader r(bytes);
            (void)r.raw(16).value();
            (void)r.prefixed_bytes(bytes.size()).value();
            require(r.u16() == 4, "base rows");
            (void)r.raw(16).value();
            const auto start = r.position_in_input();
            if (attempts == 1) {
                require(r.u8() == (blob ? 4 : 2) && r.i64() == 41, "original unwrapped algorithm");
                continue;
            }
            require(r.u8() == 6 && r.i64() == 41 && r.u8() == (blob ? 0xd4 : 0xd2) && r.u16() == attempts,
                    "count wrapper selects a horizontal scatter algorithm");
            if (!attempts) require(FlatGrove::compile(bundle, policy.layers, *policy.tree, 41)->column({}).empty(), "no candidates");
            const auto refuse = [&](std::uint8_t tag, unsigned count) {
                auto bad = bytes;
                bad.at(start + 9) = std::byte(tag);
                bad.at(start + 10) = std::byte(count >> 8);
                bad.at(start + 11) = std::byte(count & 255);
                ColumnIndex index;
                std::set<std::string> damaged;
                bool unsupported{};
                require(!load_columns(disk, root, 1, bad, 55, index, unsupported, damaged) && unsupported && damaged.empty(),
                        "invalid count cannot silently change terrain");
            };
            refuse(0xd1, 2);
            refuse(0xd3, 2);
            refuse(blob ? 0xd4 : 0xd2, 1);
            refuse(blob ? 0xd4 : 0xd2, 257);
        }
        for (int attempts : {-1, 257}) {
            policy.tree->attempts = attempts;
            require(!FlatGrove::compile(bundle, policy.layers, *policy.tree, 41), "out of range");
        }
        policy.tree->attempts = 2;
        policy.tree->rarity = 1;
        require(!FlatGrove::compile(bundle, policy.layers, *policy.tree, 41), "two wrappers");
        policy.tree->rarity = 0;
        policy.tree->in_square = false;
        require(!FlatGrove::compile(bundle, policy.layers, *policy.tree, 41), "no scatter");
    }
}

CIRCUIT_TEST("counted grove ticks keep the original leaf target when a later log occupies the same cell") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        auto policy = landscape;
        policy.tree = FlatTree{"minecraft:oak_log", "minecraft:oak_leaves", 4, 2, 3, 4, 2, true, true, 0, 4};
        auto c = sample(id, policy, 41, {{-1, 0}});
        c.rules_id = portal_rules;
        auto& level = c.state.level(ow);
        // The reference chunks contain an oak leaf update at this trunk.
        constexpr BlockPos pos{-4, -54, 6};
        const auto log = state_at(c.state, pos);
        require(log == registry_block("oak_log"), "the observed upper log is already present");
        level.next_suborder = 2;
        const auto target = registry_tick_target(registry_block("oak_leaves"));
        level.ticks = {{TickList::block, {pos, BlockType::other, 4, 0, 1, target}}};
        require(!matches_tick_target(level.ticks.front().tick, log), "this tick no longer targets its current block");
        check(disk, c, policy, 8, 0);
        level.ticks.front().tick.registry_target = registry_tick_target(foliage::leaf(id, "1"));
        check(disk, c, policy, 1, 1);
        level.ticks.front().tick.registry_target = target;
        for (auto& [p, raw] : level.blocks)
            if (p == pos) raw = registry_block("birch_log").raw();
        check(disk, c, policy, 1, 1);
    }
}

CIRCUIT_TEST("weighted grove counts consume a source draw and preserve shared crowns across reload") {
    for (auto id : releases) for (bool blob : {false, true}) {
        auto profile = landscape;
        auto& tree = *profile.tree;
        tree.in_square = true;
        tree.blob = blob;
        tree.attempts = 5;
        tree.choices = {{0, 2}, {5, 3}, {1, 7}};
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        std::vector<ChunkPos> order{{-2, -1}, {-1, -1}, {-1, 0}, {0, 0}, {255, 2}, {256, 2}};
        MemoryFilesystem disk;
        auto c = sample(id, profile, 41, order);
        const auto bytes = check(disk, c, profile, 6, 0).bytes;
        std::ranges::reverse(order);
        const auto reverse = sample(id, profile, 41, order);
        same(c, reverse);
        require(check(disk, reverse, profile, 6, 0).bytes == bytes, "direction cannot change regenerated crowns");
        auto& blocks = c.state.level(ow).blocks;
        const auto log = registry::find_block(bundle.schema.content_release, "oak_log").value();
        const auto split = std::ranges::find_if(blocks, [&](const auto& cell) {
            const auto state = BlockState::decode(cell.second).value();
            return state.is(BlockType::other) && registry::block_of(state.registry_state()) == log;
        });
        require(split != blocks.end(), "the fixture has a trunk");
        blocks.erase(split);
        check(disk, c, profile, 6, 1);
        protocol::Reader r(bytes);
        (void)r.raw(16).value();
        (void)r.prefixed_bytes(bytes.size()).value();
        require(r.u16() == 4, "base rows");
        (void)r.raw(16).value();
        const auto start = r.position_in_input();
        require(r.u8() == 7 && r.i64() == 41 && r.u8() == (blob ? 0xe4 : 0xe2) && r.u16() == 3,
                "scattered ordered distribution");
        for (auto [value, weight] : tree.choices)
            require(r.u16() == value && r.i32() == weight, "preserve count and weight in pack order");
        const auto refuse = [&](std::size_t offset, unsigned value) {
            auto bad = bytes;
            bad.at(start + offset) = std::byte(value);
            ColumnIndex index;
            std::set<std::string> damaged;
            bool unsupported{};
            require(!load_columns(disk, root, 1, bad, 55, index, unsupported, damaged) && unsupported && damaged.empty(),
                    "malformed distribution must never regenerate a different forest");
        };
        refuse(9, 0xe1);
        refuse(11, 0);
        refuse(10, 1);
        refuse(12, 2);
        refuse(17, 0);
        refuse(14, 0xff);
        tree.attempts = 1;
        tree.choices = {{1, 1}};
        const auto sampled = sample(id, profile, 41, order);
        check(disk, sampled, profile, 6, 0);
        tree.choices.clear();
        require(sampled != sample(id, profile, 41, order), "a single weighted choice consumes the first random draw");
        tree.attempts = 0;
        tree.choices = {{0, 1}};
        require(FlatGrove::compile(bundle, profile.layers, tree, 41)->column({}).empty(), "all zero count");
        check(disk, sample(id, profile, 41, order), profile, 6, 0);
    }
}

CIRCUIT_TEST("weighted grove counts reject malformed bounds and overflowing totals") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", player_rules);
    auto tree = *landscape.tree;
    tree.in_square = true;
    auto valid = [&](std::vector<FlatTree::Count> choices) {
        tree.choices = std::move(choices);
        return FlatGrove::compile(bundle, landscape.layers, tree, 41).has_value();
    };
    require(valid({{1, 2147483647}}) && valid(std::vector<FlatTree::Count>(257, {1, 1})), "valid limits");
    require(!valid({{1, 2147483647}, {0, 1}}) && !valid(std::vector<FlatTree::Count>(258, {1, 1})), "reject overflow");
    require(!valid({{1, 0}}) && !valid({{1, -2}}) && !valid({{-1, 1}, {1, 1}}), "reject negative and empty weights");
    require(!valid({{0, 1}}) && !valid({{2, 1}}), "maximum must agree with the descriptor");
    tree.rarity = 1;
    require(!valid({{1, 1}}), "rarity is a separate placement");
    tree.rarity = 0;
    tree.in_square = false;
    require(!valid({{1, 1}}), "count requires horizontal scatter");
}

CIRCUIT_TEST("seeded grove provider indices are independent and the extension requires both markers") {
    struct Providers { const char* log; const char* leaves; int trunk; int foliage; };
    for (auto id : releases) {
        for (const auto pair : {Providers{"minecraft:oak_log", "minecraft:birch_leaves", 0, 1},
                                Providers{"minecraft:birch_log", "minecraft:oak_leaves", 1, 0},
                                Providers{"minecraft:spruce_log", "minecraft:birch_leaves", 2, 1},
                                Providers{"minecraft:jungle_log", "minecraft:spruce_leaves", 3, 2},
                                Providers{"minecraft:acacia_log", "minecraft:jungle_leaves", 4, 3},
                                Providers{"minecraft:dark_oak_log", "minecraft:acacia_leaves", 5, 4},
                                Providers{"minecraft:cherry_log", "minecraft:dark_oak_leaves", 6, 5},
                                Providers{"minecraft:pale_oak_log", "minecraft:cherry_leaves", 7, 6},
                                Providers{"minecraft:mangrove_log", "minecraft:pale_oak_leaves", 8, 7},
                                Providers{"minecraft:oak_log", "minecraft:mangrove_leaves", 0, 8},
                                Providers{"minecraft:oak_log", "minecraft:azalea_leaves", 0, 9},
                                Providers{"minecraft:oak_log", "minecraft:flowering_azalea_leaves", 0, 10}}) {
            MemoryFilesystem disk;
            auto policy = landscape;
            policy.tree->log = pair.log;
            policy.tree->leaves = pair.leaves;
            const auto c = sample(id, policy, 41, {{-1, 0}, {}});
            const auto bytes = check(disk, c, policy, 6, 0).bytes;
            protocol::Reader r(bytes);
            (void)r.raw(16).value();
            (void)r.prefixed_bytes(bytes.size()).value();
            require(r.u16() == 4, "four base rows");
            (void)r.raw(16).value();
            const auto first = r.position_in_input() + 9;
            const int mark = pair.trunk >= 2 || pair.foliage >= 2 ? 128 : 0;
            require(bytes.at(first) == std::byte(mark | pair.trunk) &&
                    bytes.at(first + 1) == std::byte(mark | pair.foliage), "stable provider indices");
            const auto reject = [&](int log, int leaf) {
                auto bad = bytes;
                bad.at(first) = std::byte(log);
                bad.at(first + 1) = std::byte(leaf);
                ColumnIndex index;
                bool unsupported{};
                std::set<std::string> damaged;
                require(!load_columns(disk, root, 1, bad, 55, index, unsupported, damaged) &&
                        unsupported && damaged.empty(), "reject unknown or inconsistent provider codes");
            };
            reject(128 | pair.trunk, pair.foliage);
            reject(pair.trunk, 128 | pair.foliage);
            reject((128 - mark) | pair.trunk, (128 - mark) | pair.foliage);
            reject(137, 128 | pair.foliage);
            reject(128 | pair.trunk, 139);
            if (mark) {
                policy.tree->height_rand_a = 0;
                check(disk, sample(id, policy, 41, {{-1, 0}, {}}), policy, 5, 0);
            }
        }
    }
}
} // namespace

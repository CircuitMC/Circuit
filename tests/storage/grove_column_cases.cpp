// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/flat_columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/storage/world_directory.hpp>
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
        mutate(start, std::byte{2});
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
} // namespace

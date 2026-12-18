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
const Path root = "/platform";
const FlatColumns platform{.void_start_platform = true};

BlockState registered(const char* id, std::string_view name) {
    const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
    const auto key = registry::find_block(bundle.schema.content_release, name).value();
    return BlockState::registered(registry::block(key).default_state);
}

// Independent construction by individual world cell, without consulting
// either terrain generator or the storage template.
Checkpoint sample(const char* id) {
    Checkpoint c{id, std::string(player_rules), 41, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 1;
    c.state.time = 12;
    auto& level = c.state.level(ow);
    level.random = 11;
    level.last_active = 4;
    for (int x = -2; x <= 2; ++x) for (int z = -2; z <= 2; ++z) {
        const ChunkPos pos{x, z};
        if ((x + z) % 2)
            level.chunks.push_back({pos, 7, ChunkLevel::border, 33, 34});
        else
            level.chunks.push_back({pos, 3, ChunkLevel::unloaded, 34, 34, 7});
    }
    const auto center = registered(id, "minecraft:cobblestone");
    for (int x = -8; x <= 24; ++x) for (int z = -8; z <= 24; ++z) {
        const auto block = x == 8 && z == 8 ? center : blocks::stone();
        level.blocks.emplace_back(BlockPos{x, -61, z}, block.raw());
    }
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

CIRCUIT_TEST("a shared start platform recovers all nine footprints and the empty outer ring without populating neighbors") {
    for (auto id : releases) {
        auto c = sample(id);
        c.state.level(ow).chunks.at(1).resumes = c.state.time + reload_resume;
        MemoryFilesystem disk;
        const auto saved = check(disk, c, platform, 4, 0);
        require(disk.writes().empty(), "no physical column needed");
        const auto& cells = c.state.overworld().blocks;
        require(cells.size() == 1089 && state_at(c.state, {8, -61, 8}) != blocks::stone(), "one full square");
        for (const auto& record : c.state.overworld().chunks) {
            auto lone = c;
            auto& level = lone.state.level(ow);
            level.chunks = {record};
            std::erase_if(level.blocks, [&](const auto& cell) { return chunk_of(cell.first) != record.pos; });
            check(disk, lone, platform, 4, 0);
        }
        require(disk.writes().empty(), "each owner can be reconstructed independently");
        const auto plain = check(disk, c, {}, 1, 25);
        const auto empty = check(disk, c, FlatColumns{}, 3, 9);
        for (const auto& [key, hash] : empty.columns)
            require(plain.columns.at(key) == hash, "ordinary and flat encodings of the same nonempty column");
        require(check(disk, c, platform, 4, 0).bytes == saved.bytes, "the current generation policy alone chooses a template");
        require(!FlatRows::resolve(c, FlatColumns{0, {}, true}) &&
                !FlatRows::resolve(c, FlatColumns{{}, {{"minecraft:stone", 1}}, true}), "no generator ambiguity");
    }
}

CIRCUIT_TEST("the start platform never regenerates a mined square or loses a leaf, an entity or pending work") {
    for (auto id : releases) {
        auto c = sample(id);
        auto& level = c.state.level(ow);
        std::erase_if(level.blocks, [](const auto& cell) {
            return chunk_of(cell.first) == ChunkPos{} || cell.first == BlockPos{-8, -61, -8};
        });
        level.blocks.emplace_back(BlockPos{24, -60, 24}, registered(id, "oak_leaves").raw());
        level.blocks.emplace_back(BlockPos{32, -40, 4}, blocks::glass().raw());
        level.ticks.push_back({TickList::block, {{-1, -61, 24}, BlockType::stone, 27, 0, level.next_suborder++}});
        auto& e = level.entities.emplace_back();
        e.id = {c.state.next_entity_id++};
        e.uuid = {21, 86};
        e.position = {7, -60, -2};
        e.item().stack = {items::stone, 1};
        auto& waiting = level.entities.emplace_back();
        waiting.id = {c.state.next_entity_id++};
        waiting.uuid = {21, 87};
        waiting.position = {48.25, -60, 2};
        waiting.item().stack = {items::stone, 1};
        canonicalize(c.state);
        MemoryFilesystem disk;
        const auto edited = check(disk, c, platform, 4, 6);
        for (const auto pos : std::array<ChunkPos, 6>{{{}, {-1, -1}, {1, 1}, {2, 0}, {-1, 1}, {0, -1}}})
            require(edited.columns.contains({ow, pos}), "affected owner remains a physical file");
        check(disk, c, {}, 2, 25);
        auto missing = sample(id);
        auto& center = missing.state.level(ow);
        std::erase_if(center.chunks, [](const auto& record) { return record.pos != ChunkPos{}; });
        center.blocks.clear();
        check(disk, missing, platform, 1, 1);
        center.blocks.emplace_back(BlockPos{8, -61, 8}, blocks::stone().raw());
        check(disk, missing, platform, 1, 1);
        auto changed = sample(id);
        for (auto& [position, state] : changed.state.level(ow).blocks)
            if (position == BlockPos{8, -61, 8}) state = blocks::stone().raw();
        require(check(disk, changed, platform, 4, 1).columns.contains({ow, {}}), "wrong center with identical count");
    }
}

CIRCUIT_TEST("all start platform fields are mandatory, versioned and checked against the release") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        const auto c = sample(id);
        const auto bytes = check(disk, c, platform, 4, 0).bytes;
        protocol::Reader r(bytes);
        (void)r.raw(16).value();
        (void)r.prefixed_bytes(bytes.size()).value();
        const auto table = r.position_in_input();
        const std::array expected{-8, 24, -8, 24, -61, 8, 8, static_cast<std::int32_t>(blocks::stone().raw()),
                                  static_cast<std::int32_t>(registered(id, "minecraft:cobblestone").raw())};
        for (const auto value : expected) require(r.i32() == value, "ordered big-endian template");
        require(r.varint() == 0 && !r.remaining(), "no trailing files or fields");
        const auto reject = [&](std::span<const std::byte> bad) {
            ColumnIndex index;
            bool unsupported{};
            std::set<std::string> damaged;
            require(!load_columns(disk, root, 1, bad, 55, index, unsupported, damaged) &&
                    unsupported && damaged.empty(), "invalid sealed template must not fall back");
        };
        for (std::size_t i = table; i < bytes.size(); ++i) reject(std::span(bytes).first(i));
        for (std::size_t i = 0; i < expected.size(); ++i) {
            auto bad = bytes;
            bad.at(table + 4 * i + 3) ^= std::byte{1};
            reject(bad);
        }
        auto wrong = bytes;
        wrong.at(7) = std::byte{3};
        reject(wrong);
        auto older = check(disk, c, FlatColumns{}, 3, 9).bytes;
        older.at(7) = std::byte{4};
        reject(older);
    }
}

CIRCUIT_TEST("start platform saves keep the previous generation and preserve a mined-out cold column on policy changes") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        auto c = sample(id);
        WorldDirectory writer(disk, root, id, c.rules_id, ns);
        const auto count = [&] {
            return std::ranges::count_if(disk.list(root).value(), [](const auto& path) { return path.starts_with("col-"); });
        };
        writer.checkpoint_columns(c, nullptr, platform).value();
        require(!count(), "fresh platform shared");
        const auto save = [&](std::optional<FlatColumns> policy, bool change) {
            writer.append({++c.state.time, {}}, true).value();
            const std::array dirty{ChunkKey{ow, {}}};
            writer.mark_dirty(c.state.time, change ? std::span<const ChunkKey>(dirty) : std::span<const ChunkKey>{});
            writer.checkpoint_columns(c, nullptr, policy).value();
            auto copy = disk.crashed();
            const auto current = WorldDirectory(copy, root, id, c.rules_id, ns).recover().value().value();
            same(current.checkpoint, c);
            require(current.notes.empty() && current.inputs.empty(), "reopen without a generator option");
        };
        writer.append({++c.state.time, {}}, true).value();
        writer.mark_dirty(c.state.time, {});
        writer.prepare_columns(c, platform).value();
        require(!count(), "earlier snapshot had no edits");
        std::erase_if(c.state.level(ow).blocks, [](const auto& cell) { return chunk_of(cell.first) == ChunkPos{}; });
        save(platform, true); // tick 14
        require(count() == 1, "fully empty center now has real storage");
        auto before = c;
        save({}, false); // tick 15
        require(count() == 25, "disabled policy materialized every previously shared column");
        auto broken = disk.crashed();
        auto* newest = broken.bytes(root / "gen-00000000000000000015-0000000003.bin");
        require(newest && newest->at(7) == std::byte{1}, "full conventional snapshot");
        newest->back() ^= std::byte{1};
        const auto previous = WorldDirectory(broken, root, id, c.rules_id, ns).recover().value().value();
        same(previous.checkpoint, before);
        require(!previous.notes.empty() && previous.inputs == std::vector<TickInput>{{15, {}}}, "v4 fallback and exact log");
        save(platform, false);
        require(count() == 25, "conventional previous files remain pinned");
        save(platform, false);
        require(count() == 1, "only the deleted center survives retirement of the older generation");
    }
}
} // namespace

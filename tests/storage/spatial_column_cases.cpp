// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/flat_columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/terrain.hpp>
#include <circuit/protocol/codec.hpp>
#include <array>

namespace {
using namespace circuit::test;
using namespace circuit::storage;
using namespace circuit::storage::detail;
using circuit::gameplay::Terrain;
constexpr auto primary = DimensionId::overworld;
constexpr circuit::entity::Uuid space_id{45, 922};
const Path root = "/spatial";

Terrain::Handle field(const char* release, std::uint64_t seed = 49, int shift = 0,
                      circuit::gameplay::BiomeField::Handle biomes = {}) {
    const auto& bundle = **BundleRegistry::select_for_replay(release, player_rules);
    const std::array materials{std::string("minecraft:stone"), std::string("minecraft:glass")};
    return Terrain::create(bundle, seed, materials, [shift](ChunkPos p) {
        Terrain::Cells cells(384 * 256);
        for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 16; ++z) {
                const int y = 66 + shift + p.x;
                cells[y * 256 + z * 16 + x] = 1 + ((x + 2 * z) % 5 == 0);
            }
        return cells;
    }, std::move(biomes)).value();
}

Checkpoint sample(const char* release) {
    Checkpoint c{release, std::string(player_rules), 49, {}, {}};
    c.state.entity_namespace = space_id;
    c.state.next_entity_id = 1;
    c.state.time = 4;
    c.state.started = 3;
    auto& level = c.state.level(primary);
    level.chunks.push_back({{-1, 0}, 2, ChunkLevel::unloaded, 34, 34, 1, 0});
    level.chunks.push_back({{0, 0}, 4, ChunkLevel::border, 33, 34, 0, 0});
    for (int x = -16; x < 16; ++x)
        for (int z = 0; z < 16; ++z) {
            const auto block = ((x & 15) + 2 * z) % 5 == 0 ? blocks::glass() : blocks::stone();
            level.blocks.emplace_back(BlockPos{x, x < 0 ? 1 : 2, z}, block.raw());
        }
    return c;
}

CIRCUIT_TEST("spatial policies reject mismatched seeds and conflicting terrain and do not affect ordinary recovery") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto c = sample(id);
        FlatColumns policy;
        policy.terrain = field(id, 50);
        require(!FlatRows::resolve(c, policy), "different seed");
        policy.terrain = field(id);
        policy.floor_y = 1;
        require(!FlatRows::resolve(c, policy), "two terrain sources");
        MemoryFilesystem disk;
        {
            WorldDirectory dir(disk, root, id, c.rules_id, space_id);
            require(!dir.recover().value(), "new world");
            dir.checkpoint_columns(c).value();
        }
        WorldDirectory reader(disk, root, id, c.rules_id, space_id);
        bool used{};
        auto result = reader.recover([&](const Checkpoint&) {
            used = true;
            return field(id);
        });
        require(result && *result && (**result).checkpoint == c && !used, "full files require no terrain loader");
    }
}

CIRCUIT_TEST("spatial columns omit exact matches while a change or scheduled tick owns a file") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        FlatColumns policy;
        policy.terrain = field(id);
        const auto check = [&](auto change, std::size_t files) {
            auto c = sample(id);
            change(c.state.level(primary));
            MemoryFilesystem disk;
            std::set<std::string> damaged;
            const auto saved = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
            require(saved.bytes.at(7) == std::byte{7} && saved.columns.size() == files, "compact spatial generation");
            require(std::ranges::count_if(disk.list(root).value(), [](const auto& f) { return f.starts_with("col-"); }) ==
                        static_cast<std::ptrdiff_t>(files), "only modified columns have files");
            bool unsupported{};
            ColumnIndex refs;
            const auto restored = load_columns(disk, root, 1, saved.bytes, saving_format(c).value().base,
                                               refs, unsupported, damaged, [&](const auto&) { return field(id); });
            require(restored && !unsupported && damaged.empty() && refs == saved.columns && *restored == c &&
                    encode_checkpoint(*restored) == encode_checkpoint(c), "same world, clocks and exact cell order");
        };
        check([](auto&) {}, 0);
        check([](auto& level) { level.blocks.erase(level.blocks.begin()); }, 1);
        check([](auto& level) { level.blocks.front().second = blocks::stone().raw(); }, 1);
        check([](auto& level) { level.blocks.emplace_back(BlockPos{15, 5, 1}, blocks::stone().raw()); }, 1);
        check([](auto& level) {
            level.ticks.push_back({TickList::block, {{-1, 1, 1}, BlockType::stone, 77, 0, level.next_suborder++}});
        }, 1);
    }
}

CIRCUIT_TEST("spatial recovery refuses a missing or changed generator even with an older complete checkpoint") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        MemoryFilesystem disk;
        const auto c = sample(id);
        FlatColumns policy;
        policy.terrain = field(id);
        {
            WorldDirectory dir(disk, root, id, c.rules_id, space_id);
            require(!dir.recover().value(), "first owner");
            dir.checkpoint_columns(c).value();
            dir.checkpoint_columns(c, nullptr, policy).value();
        }
        const auto manifest = disk.read_file(root / "manifest").value();
        const auto refuses = [&](TerrainLoader loader) {
            WorldDirectory dir(disk, root, id, c.rules_id, space_id);
            require(!dir.recover(loader) && !dir.checkpoint_columns(c) &&
                    disk.read_file(root / "manifest").value() == manifest, "never demote a compact generation");
        };
        refuses({});
        refuses([&](const auto&) { return Terrain::Handle{}; });
        refuses([&](const auto&) { return field(id, 50); });
        refuses([&](const auto&) { return field(id, 49, 1); });
        refuses([&](const auto&) { return field(std::string_view(id) == "java-1.21.4" ? "java-1.21.8" : "java-1.21.4"); });
        WorldDirectory dir(disk, root, id, c.rules_id, space_id);
        const auto recovered = dir.recover([&](const auto& header) {
            require(header.seed == c.seed && header.bundle_id == c.bundle_id, "resolve from the saved identity");
            return policy.terrain;
        });
        require(recovered && *recovered && (**recovered).checkpoint == c, "exact pack allows recovery");
        dir.checkpoint_columns(c).value();
        require(dir.recover().value()->checkpoint == c, "a subsequent full save no longer requires a loader");
    }
}

CIRCUIT_TEST("spatial generation rejects digest swaps and unsupported algorithms without accepting a partial column") {
    auto c = sample("java-1.21.4");
    FlatColumns policy;
    policy.terrain = field("java-1.21.4");
    std::set<std::string> damaged;
    MemoryFilesystem disk;
    const auto saved = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
    // The two length-prefixed SHA-256 strings precede the zero file count.
    const auto start = saved.bytes.size() - (3 + 2 * 65 + 1);
    for (int variant = 0; variant < 6; ++variant) {
        auto bytes = saved.bytes;
        switch (variant) {
        case 0: bytes[start] = std::byte{2}; break;
        case 1: bytes[start + 2] = std::byte{1}; break;
        case 2: bytes[start + 4] = std::byte{'Z'}; break;
        case 3: bytes.resize(start + 72); break;
        case 4: bytes[start + 3] = std::byte{63}; break;
        case 5: std::swap_ranges(bytes.begin() + start + 3, bytes.begin() + start + 68, bytes.begin() + start + 68); break;
        }
        bool unsupported{};
        ColumnIndex refs;
        require(!load_columns(disk, root, 1, bytes, saving_format(c).value().base, refs, unsupported, damaged,
                              [&](const auto&) { return policy.terrain; }) && unsupported, "reject this spatial index");
    }
}

CIRCUIT_TEST("spatial biome generations bind names, every quart sample and the generator kind") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        using Biomes = circuit::gameplay::BiomeField;
        const auto terrain = [&](int variant) {
            const std::array names{std::string("minecraft:plains"),
                                   std::string(variant == 1 ? "minecraft:forest" : "minecraft:desert")};
            auto source = Biomes::create(bundle, 49, names, [variant](ChunkPos pos) {
                Biomes::Cells cells(1536);
                cells.front() = pos.x < 0;
                cells.back() = variant == 2;
                if (variant == 3) cells[88] = 2;
                return cells;
            }).value();
            return field(id, 49, 0, source);
        };
        const auto c = sample(id);
        MemoryFilesystem disk;
        std::set<std::string> damaged;
        FlatColumns policy;
        policy.terrain = terrain(0);
        const auto saved = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
        require(saved.bytes[7] == std::byte{9} && saved.columns.empty(), "no physical columns");
        const auto at = saved.bytes.size() - (3 + 2 * 65 + 1);
        require(saved.bytes[at] == std::byte{2}, "separate biome-aware digest");
        const auto read = [&](const auto& bytes, Terrain::Handle generator, bool success) {
            bool unsupported{};
            ColumnIndex refs;
            auto recovered = load_columns(disk, root, 1, bytes, saving_format(c).value().base, refs, unsupported, damaged,
                                          [&](const auto&) { return generator; });
            require(unsupported != success && static_cast<bool>(recovered) == success, "only exact biome reconstruction");
            if (success) require(*recovered == c && refs.empty(), "all original cells and lifecycle records");
        };
        read(saved.bytes, terrain(0), true);
        read(saved.bytes, terrain(1), false);
        read(saved.bytes, terrain(2), false);
        read(saved.bytes, terrain(3), false);
        read(saved.bytes, field(id), false);
        auto forged = saved.bytes;
        forged[at] = std::byte{1};
        read(forged, terrain(0), false);
        forged[7] = std::byte{7};
        read(forged, terrain(0), false);
        read(forged, field(id), false);
        policy.terrain = terrain(3);
        const auto physical = stage_columns(disk, root, 2, c, {}, nullptr, damaged, policy).value();
        require(physical.columns.size() == 2 && physical.bytes[7] == std::byte{1},
                "an invalid sample is never proof that terrain can be omitted");
    }
}

CIRCUIT_TEST("biome-only edits retain one file and restore every index even if all blocks regenerate") {
    using circuit::gameplay::BiomeField;
    using circuit::gameplay::ColumnBiomes;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = sample(id);
        c.rules_id = portal_rules;
        auto& record = c.state.level(primary).chunks.front();
        const auto prior = encode_checkpoint(c);
        const auto original = saving_format(c).value();
        BiomeField::Cells indices(1536);
        for (std::size_t i = 0; i < indices.size(); ++i) indices[i] = (i + i / 64) % 3;
        record.biomes = ColumnBiomes::create(primary, {"minecraft:desert", "minecraft:forest", "minecraft:plains"}, indices).value();
        const auto encoded = encode_checkpoint(c);
        require(encoded.at(11) == std::byte{75} && encoded.at(15) == prior.at(11) && decode_checkpoint(encoded) == c,
                "digest, palette and all indices round trip under the extra marker");
        bool threw{};
        try { (void)encode_header(c, original); }
        catch (const std::invalid_argument&) { threw = true; }
        require(threw, "an explicit older writer cannot drop saved biomes");
        auto legacy = c;
        legacy.rules_id = player_rules;
        require(!saving_format(legacy), "a v15 column cannot be mislabelled");
        MemoryFilesystem disk;
        FlatColumns policy;
        policy.terrain = field(id);
        std::set<std::string> damaged;
        const auto saved = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
        require(saved.columns.size() == 1 && saved.columns.contains({primary, record.pos}), "only the edited column owns bytes");
        bool unsupported{};
        ColumnIndex refs;
        const auto got = load_columns(disk, root, 1, saved.bytes, original.base, refs, unsupported, damaged,
                                      [&](const auto&) { return field(id); });
        require(got && *got == c && !unsupported && refs == saved.columns, "mixed reference and generated columns");
        record.biomes = {};
        require(encode_checkpoint(c) == prior, "the last override restores identical legacy bytes");
        auto unused = original;
        unused.column_biomes = true;
        require(!decode_checkpoint(encode_header(c, unused)), "a redundant marker is refused");
    }
}

CIRCUIT_TEST("per-column biome palettes reject the wrong dimension, truncated indices and unused names") {
    using circuit::gameplay::BiomeField;
    using circuit::gameplay::ColumnBiomes;
    for (auto dim : circuit::contracts::level_order) {
        auto c = sample("java-1.21.8");
        auto& l = c.state.level(primary);
        l.dimension = dim;
        l.chunks.resize(1);
        l.blocks.clear();
        BiomeField::Cells indices(ColumnBiomes::cell_count(dim));
        indices.back() = 1;
        l.chunks.front().biomes = ColumnBiomes::create(dim, {"minecraft:desert", "minecraft:plains"}, indices).value();
        const ChunkKey key{dim, l.chunks.front().pos};
        const auto good = encode_column(l, 55);
        require(decode_column(good, key, 55) == l, "stored palette and exact volume");
        auto wrong = good;
        const auto last = std::ranges::search(wrong, circuit::protocol::as_bytes("minecraft:plains"));
        require(!last.empty() && static_cast<std::size_t>(wrong.end() - last.end()) > indices.size(), "complete biome field");
        auto& slot = last.end()[indices.size() - 1];
        for (unsigned value : {0u, 2u}) {
            slot = static_cast<std::byte>(value);
            require(!decode_column(wrong, key, 55), "unused palette entry or invalid index");
        }
        wrong = good;
        wrong.erase(wrong.begin() + 8, wrong.begin() + 12);
        require(!decode_column(wrong, key, 55), "a marked payload is not legacy data");
        wrong = good;
        wrong.resize(wrong.size() / 2);
        require(!decode_column(wrong, key, 55), "truncated indices");
        l.dimension = dim == primary ? DimensionId::the_nether : primary;
        bool threw = false;
        try { (void)encode_column(l, 55); }
        catch (const std::invalid_argument&) { threw = true; }
        require(threw, "a volume carries its dimension");
    }
}

CIRCUIT_TEST("spatial forests omit original terrain, retain a single seam edit and authenticate the canopy on restart") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto make = [&](std::string leaves = "minecraft:oak_leaves") {
            return Terrain::with_trees(b, field(id), {"minecraft:birch_log", std::move(leaves), 5, 2, 3}).value();
        };
        const auto wooded = make();
        FlatColumns policy;
        policy.terrain = wooded;
        auto c = sample(id);
        c.rules_id = portal_rules;
        auto& level = c.state.level(primary);
        level.blocks.clear();
        for (const auto& chunk : level.chunks) {
            const auto cells = wooded->column(chunk.pos);
            const auto origin = chunk_origin(chunk.pos, -64);
            for (int i = 0; i < 384 * 256; ++i) {
                if (!cells[i]) continue;
                const BlockPos p{origin.x + i % 16, origin.y + i / 256, origin.z + i / 16 % 16};
                level.blocks.emplace_back(p, wooded->palette()[cells[i]].raw());
            }
        }
        canonicalize(c.state);
        MemoryFilesystem disk;
        std::set<std::string> damaged;
        const auto initial = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
        require(initial.columns.empty() && initial.bytes.at(7) == std::byte{7}, "all original terrain regenerates");
        constexpr BlockPos edit{-1, 8, 0};
        require(!state_at(c.state, edit).is_air(), "a crown from the other side of zero");
        for (auto& [p, raw] : level.blocks)
            if (p == edit) raw = blocks::glass().raw();
        const auto mixed = stage_columns(disk, root, 2, c, {}, nullptr, damaged, policy).value();
        require(mixed.columns.size() == 1 && mixed.columns.contains({primary, {-1, 0}}), "one edited column");
        const auto restore = [&](Terrain::Handle current) {
            bool unsupported{};
            ColumnIndex index;
            return load_columns(disk, root, 2, mixed.bytes, saving_format(c).value().base, index, unsupported,
                                damaged, [&](const auto&) { return current; });
        };
        require(!restore(field(id)) && !restore(make("minecraft:birch_leaves")), "wrong vegetation cannot reopen compact terrain");
        const auto restored = restore(make()).value();
        require(restored == c && state_at(restored.state, edit) == blocks::glass() && damaged.empty(),
                "independent generation and storage agree on the seam");
    }
}
} // namespace

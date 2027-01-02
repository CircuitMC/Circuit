// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/flat_columns.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/tree_selector.hpp>
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/nbt.hpp>
#include <array>
#include <circuit/gameplay/block_registry.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::storage;
using namespace circuit::storage::detail;
using circuit::gameplay::Terrain;
constexpr auto primary = DimensionId::overworld;

const StructureLoader no_structure_reload = [](const Checkpoint&) ->
    std::expected<StructureProgram::Handle, std::string> {
    return std::unexpected("a pre-19 image cannot require a structure pack");
};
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
        require(!indices.empty(), "every dimension has at least one biome cell");
        indices.at(indices.size() - 1) = 1;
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

Checkpoint forest_sample(const char* id, const Terrain::Handle& wooded) {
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
    return c;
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
        auto c = forest_sample(id, wooded);
        auto& level = c.state.level(primary);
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

CIRCUIT_TEST("spatial tree recovery authenticates the original canopy before restoring distances, gaps and pending ticks") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto plant = [&](const char* leaves = "minecraft:oak_leaves") {
            return Terrain::with_trees(b, field(id), {"minecraft:birch_log", leaves, 5, 2, 3}).value();
        };
        FlatColumns policy;
        policy.terrain = plant();
        auto c = forest_sample(id, policy.terrain);
        auto& level = c.state.level(primary);
        const auto changed = registry_block("oak_leaves", {{"distance", "7"}});
        constexpr BlockPos edge{-1, 8, 0}, gap{-1, 7, 0}, other{1, 8, 0};
        const auto target = registry_tick_target(changed);
        for (const auto p : {edge, gap, other})
            require(registry_tick_target(state_at(c.state, p)) == target && state_at(c.state, p) != changed,
                    "three generated leaves straddling the seam");
        for (auto& [p, raw] : level.blocks)
            if (p == edge) raw = changed.raw();
        std::erase_if(level.blocks, [](const auto& cell) { return cell.first == BlockPos{-1, 7, 0}; });
        MemoryFilesystem disk;
        const auto verify = [&](std::uint8_t flag) {
            std::set<std::string> damaged;
            const auto saved = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
            require(saved.columns.empty() && saved.bytes.at(7) == std::byte{11}, "spatial tree generation");
            const auto restore = [&](auto bytes, Terrain::Handle source) {
                bool unsupported{};
                ColumnIndex references;
                return load_columns(disk, root, 1, bytes, saving_format(c).value().base, references, unsupported,
                                    damaged, [&](const auto&) { return source; });
            };
            const auto restored = restore(saved.bytes, plant()).value();
            require(restored == c && encode_checkpoint(restored) == encode_checkpoint(c), "exact queue and canopy");
            require(!restore(saved.bytes, plant("minecraft:birch_leaves")) && !restore(saved.bytes, field(id)),
                    "changes cannot hide a new generator");
            circuit::protocol::Reader reader(saved.bytes);
            reader.raw(16).value();
            reader.prefixed_bytes(saved.bytes.size()).value();
            const auto pos = reader.position_in_input();
            require(reader.u8() == 7 && reader.u8() == flag && reader.varint() == 1, "one gap and a spatial digest");
            for (int value : {1 - flag, 2, 255}) {
                auto bad = saved.bytes;
                bad.at(pos + 1) = std::byte(value);
                require(!restore(bad, plant()), "settled flag agrees with the exact tick owners");
            }
            auto bad = saved.bytes;
            bad.at(pos) = std::byte{6};
            require(!restore(bad, plant()), "reject flat tree substitution");
            for (BlockPos p : {edge, BlockPos{0, 3, 0}, BlockPos{-17, 8, 0}}) {
                auto bytes = saved.bytes;
                circuit::protocol::Writer w;
                w.i32(p.x).i32(p.y).i32(p.z);
                std::ranges::copy(w.take(), bytes.begin() + static_cast<std::ptrdiff_t>(reader.position_in_input()));
                require(!restore(bytes, plant()), "illegal gap");
            }
        };
        verify(1);
        level.next_suborder = 4;
        level.ticks = {{TickList::block, {other, BlockType::other, 12, 0, 1, target}}};
        verify(1);
        level.ticks.push_back({TickList::block, {edge, BlockType::other, 9, 1, 3, target}});
        canonicalize(c.state);
        verify(0);
        std::set<std::string> damaged;
        for (auto& [p, raw] : c.state.level(primary).blocks)
            if (p == other) raw = blocks::glass().raw();
        const auto mixed = stage_columns(disk, root, 2, c, {}, nullptr, damaged, policy).value();
        require(mixed.columns.size() == 1 && mixed.columns.contains({primary, {0, 0}}), "physical pending cell");
        ColumnIndex refs;
        bool unsupported{};
        const auto actual = load_columns(disk, root, 2, mixed.bytes, saving_format(c).value().base, refs, unsupported,
                                         damaged, [&](const auto&) { return plant(); });
        require(actual && *actual == c && refs == mixed.columns, "split tick ownership on load");
    }
}

CIRCUIT_TEST("woodland recovery checks the placement mask and biome cells before restoring a cross-column edit") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        using circuit::gameplay::BiomeField;
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto make = [&](bool grow = true, bool different = false) {
            const std::array names{std::string("minecraft:plains"), std::string("minecraft:desert")};
            auto biome = BiomeField::create(b, 49, names, [different](ChunkPos pos) {
                BiomeField::Cells at(1536, pos.x < 0);
                if (different) at.back() ^= 1;
                return at;
            }).value();
            const auto allow = [grow](ChunkPos pos, std::span<const std::uint16_t, 256>) {
                std::bitset<256> result;
                if (grow && pos.x >= 0) result.set();
                return result;
            };
            return Terrain::with_trees(b, field(id, 49, 0, std::move(biome)),
                                       {"minecraft:birch_log", "minecraft:oak_leaves", 5, 2, 3}, allow).value();
        };
        FlatColumns policy;
        policy.terrain = make();
        auto c = forest_sample(id, policy.terrain);
        MemoryFilesystem disk;
        std::set<std::string> damaged;
        const auto first = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
        require(first.columns.empty() && first.bytes.at(7) == std::byte{9}, "regenerate trees and both biomes");
        constexpr BlockPos edit{-1, 8, 0};
        require(!state_at(c.state, edit).is_air(), "western leaf from an eastern trunk");
        for (auto& [p, raw] : c.state.level(primary).blocks)
            if (p == edit) raw = blocks::glass().raw();
        const auto next = stage_columns(disk, root, 2, c, {}, nullptr, damaged, policy).value();
        require(next.columns.size() == 1 && next.columns.contains({primary, {-1, 0}}), "single physical edit");
        const auto load = [&](Terrain::Handle source) {
            bool unsupported{};
            ColumnIndex index;
            return load_columns(disk, root, 2, next.bytes, saving_format(c).value().base, index, unsupported,
                                damaged, [&](const auto&) { return source; });
        };
        require(!load(make(false)) && !load(make(true, true)), "missing root or changed biome is not the same source");
        const auto restored = load(make()).value();
        require(restored == c && state_at(restored.state, edit) == blocks::glass() && damaged.empty(),
                "an independently regenerated neighbour cannot repaint the glass");
    }
}

CIRCUIT_TEST("counted woodland keeps a stale leaf tick under a later trunk and rejects a different target") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto plant = [&](const char* leaves, bool counted) {
            FlatTree tree{"minecraft:birch_log", leaves, 5, 2, 3, 0, 0, true};
            tree.attempts = counted ? 5 : 1;
            return Terrain::with_trees(b, field(id), tree).value();
        };
        const auto target = registry_tick_target(registry_block("oak_leaves"));
        const auto birch = registry_tick_target(registry_block("birch_leaves"));
        FlatColumns policy;
        policy.terrain = plant("minecraft:oak_leaves", true);
        require(target && birch && target != birch && policy.terrain->covered_leaf_target() == target &&
                plant("minecraft:birch_leaves", true)->covered_leaf_target() == birch &&
                !plant("minecraft:oak_leaves", false)->covered_leaf_target(), "exact provider and attempt limit");
        auto c = forest_sample(id, policy.terrain);
        auto& level = c.state.level(primary);
        const auto trunk = registry_tick_target(registry_block("birch_log"));
        const auto find = std::ranges::find_if(level.blocks, [&](const auto& cell) {
            return registry_tick_target(BlockState::decode(cell.second).value()) == trunk;
        });
        require(find != level.blocks.end(), "a generated trunk");
        const auto pos = find->first;
        level.next_suborder = 2;
        level.ticks = {{TickList::block, {pos, BlockType::other, 12, 0, 1, target}}};
        std::set<std::string> damaged;
        MemoryFilesystem disk;
        const auto saved = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
        require(saved.columns.empty() && saved.bytes.at(7) == std::byte{11}, "the trunk is part of the original terrain");
        ColumnIndex index;
        bool unsupported{};
        const auto restored = load_columns(disk, root, 1, saved.bytes, saving_format(c).value().base, index, unsupported,
                                            damaged, [&](const auto&) { return plant("minecraft:oak_leaves", true); });
        require(restored && *restored == c && index.empty() && !unsupported &&
                !matches_tick_target(restored->state.level(primary).ticks.front().tick, state_at(restored->state, pos)),
                "round trip must not retarget the pending update");
        level.ticks.front().tick.registry_target = birch;
        const auto other = stage_columns(disk, root, 2, c, {}, nullptr, damaged, policy).value();
        require(other.columns.size() == 1 && other.columns.contains({primary, chunk_of(pos)}),
                "a different target needs its own column");
        level.ticks.front().tick.registry_target = target;
        find->second = blocks::glass().raw();
        const auto edit = stage_columns(disk, root, 3, c, {}, nullptr, damaged, policy).value();
        require(edit.columns.size() == 1 && edit.columns.contains({primary, chunk_of(pos)}), "an edited trunk stays edited");
    }
}

CIRCUIT_TEST("woodland depth compares source surfaces with motion blocking ground before selecting a root") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        for (auto fluid : {"minecraft:water", "minecraft:lava"}) {
            const std::array materials{std::string("minecraft:stone"), std::string(fluid)};
            const auto terrain = Terrain::create(b, 49, materials, [&](ChunkPos chunk) {
                Terrain::Cells cells(b.world.height * 256);
                const int depth = chunk.x & 3;
                std::fill_n(cells.begin(), (128 - depth) * 256, 1);
                std::fill_n(cells.begin() + (128 - depth) * 256, depth * 256, 2);
                return cells;
            }).value();
            const circuit::gameplay::FlatTree tree{"minecraft:birch_log", "minecraft:oak_leaves", 5, 2, 3};
            require(!Terrain::with_trees(b, terrain, tree, {}, -1), "negative limits cannot disable the check");
            const auto select = [](ChunkPos p, std::span<const std::uint16_t, 256> heights) {
                require(heights[0] == 128, "the biome test still uses world surface");
                std::bitset<256> allowed;
                allowed.set(0, p.z != -1);
                return allowed;
            };
            for (int depth = 0; depth < 4; ++depth) {
                const auto shore = Terrain::with_trees(b, terrain, tree, select, depth).value();
                for (int x = -4; x <= 3; ++x) {
                    for (int z : {0, -1}) {
                        const auto cells = shore->column({x, z});
                        const bool grows = (x & 3) <= depth && z == 0;
                        require((cells[128 * 256] != 0) == grows, "the depth cap is inclusive and combines with the mask");
                        if (!grows)
                            require(cells[127 * 256] == ((x & 3) ? 2 : 1), "skipped roots do not replace the substrate");
                    }
                }
            }
        }
    }
}

CIRCUIT_TEST("spatial source fluid ticks share verified terrain while edits and mismatched jobs own a file") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        for (bool wooded : {false, true}) {
            const auto field_with_sources = [&](bool swap = false) {
                const std::array materials{std::string("minecraft:stone"), std::string("minecraft:water"),
                                           std::string("minecraft:lava")};
                auto plain = Terrain::create(b, 49, materials, [swap](ChunkPos) {
                    Terrain::Cells cells(384 * 256);
                    std::fill_n(cells.begin() + 64 * 256, 256, 1);
                    cells[65 * 256 + 255] = swap ? 3 : 2;
                    cells[65 * 256 + 254] = swap ? 2 : 3;
                    return cells;
                }).value();
                if (!wooded) return plain;
                return Terrain::with_trees(b, plain, {"minecraft:birch_log", "minecraft:oak_leaves", 5, 2, 3}).value();
            };
            FlatColumns policy;
            policy.terrain = field_with_sources();
            auto c = forest_sample(id, policy.terrain);
            auto& level = c.state.level(primary);
            level.chunks.front().inhabited_time = 1853;
            level.chunks.back().inhabited_time = 208;
            constexpr BlockPos water{-1, 1, 15}, lava{14, 1, 15};
            require(state_at(c.state, water) == blocks::water_source() && circuit::gameplay::is_lava_source(state_at(c.state, lava)),
                    "a source in each column");
            level.ticks = {{TickList::fluid, {water, BlockType::water, 7, -2, 3}},
                           {TickList::fluid, {lava, BlockType::other, 35, 1, 2}}};
            level.next_suborder = 4;
            if (wooded) {
                const auto target = registry_tick_target(registry_block("oak_leaves"));
                const auto leaf = std::ranges::find_if(level.blocks, [&](const auto& cell) {
                    return registry_tick_target(BlockState::decode(cell.second).value()) == target;
                });
                require(leaf != level.blocks.end(), "a scheduled leaf in the same generation");
                level.ticks.push_back({TickList::block, {leaf->first, BlockType::other, 8, 0, 1, target}});
            }
            canonicalize(c.state);
            MemoryFilesystem disk;
            std::set<std::string> damaged;
            const auto save = [&](const Checkpoint& value) {
                return stage_columns(disk, root, 1, value, {}, nullptr, damaged, policy).value();
            };
            const auto saved = save(c);
            require(saved.columns.empty() && saved.bytes.at(7) == std::byte{13}, "no redundant cell files");
            const auto restore = [&](const auto& bytes, bool swap = false) {
                bool unsupported{};
                ColumnIndex refs;
                return load_columns(disk, root, 1, bytes, saving_format(c).value().base, refs, unsupported, damaged,
                                    [&](const auto&) { return field_with_sources(swap); });
            };
            const auto recovered = restore(saved.bytes);
            require(recovered && *recovered == c && encode_checkpoint(*recovered) == encode_checkpoint(c),
                    "loaded and unloaded sources retain priorities, suborders and deadlines");
            require(!restore(saved.bytes, true), "source permutation is not a valid generator");
            auto old = saved.bytes;
            old.at(7) = std::byte{11};
            require(!restore(old), "an older spatial overlay cannot carry fluid ticks");

            auto edited = c;
            auto& cells = edited.state.level(primary).blocks;
            for (auto& [p, raw] : cells) if (p == water) raw = blocks::glass().raw();
            const auto mixed = save(edited);
            require(mixed.columns.size() == 1 && mixed.columns.contains({primary, {-1, 0}}) &&
                    restore(mixed.bytes).value() == edited, "the other column still regenerates independently");
            auto stale = c;
            for (auto& job : stale.state.level(primary).ticks)
                if (job.tick.pos == water) job.tick.block = BlockType::other;
            const auto retained = save(stale);
            require(retained.columns.size() == 1 && retained.columns.contains({primary, {-1, 0}}) &&
                    restore(retained.bytes).value() == stale, "wrong kind is retained, never silently rescheduled");
            std::erase_if(level.ticks, [](const auto& t) { return t.list == TickList::fluid; });
            auto dry = save(c);
            require(dry.bytes.at(7) == (wooded ? std::byte{11} : std::byte{7}), "old bytes after the last fluid tick");
            dry.bytes.at(7) = std::byte{13};
            require(!restore(dry.bytes), "generation 13 requires at least one pending fluid");
        }
    }
}

CIRCUIT_TEST("spatial waterlogged foliage keeps both update lists at the same position") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const std::array materials{std::string("minecraft:stone"), std::string("minecraft:water")};
        const auto plain = Terrain::create(b, 49, materials, [](ChunkPos) {
            Terrain::Cells cells(384 * 256);
            std::fill_n(cells.begin() + 64 * 256, 256, 1);
            std::fill_n(cells.begin() + 65 * 256, 8 * 256, 2);
            return cells;
        }).value();
        FlatColumns policy;
        policy.terrain = Terrain::with_trees(b, plain, {"minecraft:birch_log", "minecraft:oak_leaves", 5, 2, 3},
                                             {}, 8, true).value();
        auto c = forest_sample(id, policy.terrain);
        auto& level = c.state.level(primary);
        const auto leaf = std::ranges::find_if(level.blocks, [](const auto& cell) {
            return waterlogged_block(BlockState::decode(cell.second).value());
        });
        require(leaf != level.blocks.end(), "wet foliage found");
        const auto pos = leaf->first;
        const auto target = registry_tick_target(registry_block("oak_leaves"));
        level.ticks = {{TickList::block, {pos, BlockType::other, 8, 0, 1, target}},
                       {TickList::fluid, {pos, BlockType::other, 7, -2, 2}}};
        level.next_suborder = 3;
        canonicalize(c.state);
        MemoryFilesystem disk;
        std::set<std::string> damaged;
        const auto saved = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
        require(saved.columns.empty() && saved.bytes.at(7) == std::byte{13}, "one cell can be shared by both queues");
        ColumnIndex refs;
        bool unsupported{};
        const auto loaded = load_columns(disk, root, 1, saved.bytes, saving_format(c).value().base, refs,
                                          unsupported, damaged, [&](const auto&) { return policy.terrain; });
        require(!unsupported && refs.empty() && loaded && *loaded == c && encode_checkpoint(*loaded) == encode_checkpoint(c),
                "two distinct tick keys, targets, priorities, deadlines and suborders survive recovery");
        for (auto& job : level.ticks)
            if (job.list == TickList::block) job.tick.registry_target = registry_tick_target(registry_block("birch_leaves"));
        const auto wrong = stage_columns(disk, root, 2, c, {}, nullptr, damaged, policy).value();
        require(wrong.columns.size() == 1 && wrong.columns.contains({primary, chunk_of(pos)}),
                "a valid water tick cannot hide the wrong leaf target");
    }
}

CIRCUIT_TEST("woodland displaced sources retain their original water updates only on verified replacement cells") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const std::array materials{std::string("minecraft:stone"), std::string("minecraft:water")};
        const auto ground = Terrain::create(b, 49, materials, [](ChunkPos) {
            Terrain::Cells cells(384 * 256);
            std::fill_n(cells.begin() + 64 * 256, 256, 1);
            std::fill_n(cells.begin() + 65 * 256, 3 * 256, 2);
            return cells;
        }).value();
        for (bool ocean_floor : {false, true}) {
            FlatColumns policy;
            policy.terrain = Terrain::with_trees(b, ground, {"minecraft:birch_log", "minecraft:oak_leaves", 5, 2, 3},
                                                 {}, 3, ocean_floor).value();
            auto c = forest_sample(id, policy.terrain);
            const BlockPos submerged{0, ocean_floor ? 1 : 3, 0}, dry{0, 4, 0};
            const auto replacement = state_at(c.state, submerged);
            require(replacement != blocks::water_source() && policy.terrain->displaced_water(submerged, replacement) &&
                    !policy.terrain->displaced_water(dry, state_at(c.state, dry)) &&
                    !policy.terrain->displaced_water(submerged, blocks::glass()),
                    "exact soil or trunk on an original water source");
            auto& level = c.state.level(primary);
            level.ticks = {{TickList::fluid, {submerged, BlockType::water, 8, -1, 1}}};
            level.next_suborder = 2;
            canonicalize(c.state);
            MemoryFilesystem disk;
            std::set<std::string> damaged;
            const auto saved = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
            require(saved.columns.empty() && saved.bytes.at(7) == std::byte{13}, "no file for a displaced source");
            ColumnIndex refs;
            bool unsupported{};
            const auto loaded = load_columns(disk, root, 1, saved.bytes, saving_format(c).value().base, refs, unsupported,
                                              damaged, [&](const auto&) { return policy.terrain; });
            require(loaded && *loaded == c && encode_checkpoint(*loaded) == encode_checkpoint(c),
                    "the water update remains a water update under the replacement");
            level.ticks.front().tick.pos = dry;
            const auto stale = stage_columns(disk, root, 2, c, {}, nullptr, damaged, policy).value();
            require(stale.columns.size() == 1 && stale.columns.contains({primary, chunk_of(dry)}),
                    "a water update on a dry trunk still requires a file");
        }
    }
}

CIRCUIT_TEST("terrain cache preserves sparse bytes and detects a later edit or a changed cold generator") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        FlatColumns cold;
        cold.terrain = field(id);
        FlatColumns warm;
        warm.terrain = Terrain::cache_columns(cold.terrain);
        for (unsigned turn = 0; turn < 4; ++turn) {
            auto c = sample(id);
            auto& level = c.state.level(primary);
            if (turn == 1) level.blocks.erase(level.blocks.begin());
            if (turn == 2) level.ticks.push_back({TickList::block, {{-1, 1, 1}, BlockType::stone, 77, 0, level.next_suborder++}});
            MemoryFilesystem disk, other;
            std::set<std::string> damaged;
            const auto actual = stage_columns(disk, root, 1, c, {}, nullptr, damaged, warm).value();
            const auto direct = stage_columns(other, root, 1, c, {}, nullptr, damaged, cold).value();
            require(actual.bytes == direct.bytes && actual.columns == direct.columns &&
                    actual.columns.size() == (turn == 1 || turn == 2 ? 1U : 0U), "warm and cold storage agree");
            for (int shift : {0, 1}) {
                bool unsupported{};
                ColumnIndex refs;
                const auto restored = load_columns(disk, root, 1, actual.bytes, saving_format(c).value().base,
                    refs, unsupported, damaged, [&](const auto&) { return Terrain::cache_columns(field(id, 49, shift)); });
                if (shift) require(!restored, "independent cold generator must authenticate its field");
                else require(restored && !unsupported && damaged.empty() && refs == actual.columns &&
                             *restored == c, "full current record including the edited cell or tick");
            }
        }
    }
}

CIRCUIT_TEST("wide generated palettes keep slot 256 distinct from air through cache, sparse storage and cold recovery") {
    namespace registry = circuit::gameplay::registry;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, player_rules);
        const auto wall = registry::block(*registry::find_block(b.schema.content_release, "cobblestone_wall"));
        require(wall.state_count >= 256, "wall connections supply enough distinct cells");
        const auto profile = [&](bool changed) {
            const auto base = field(id);
            std::vector<BlockState> colors(base->palette().begin(), base->palette().end());
            for (unsigned i = 0; i < 256; ++i) colors.push_back(BlockState::registered(wall.first_state + i));
            return Terrain::with_features(b, base, std::move(colors), [changed](ChunkPos p) {
                Terrain::Cells cells(256 * 384);
                auto* row = cells.data() + 256 * (p.x < 0 ? 65 : 66);
                std::fill_n(row, 256, 256);
                if (p.x == 0) row[255] = changed ? 1 : 257;
                return cells;
            });
        };
        FlatColumns policy;
        policy.terrain = Terrain::cache_columns(profile(false));
        const auto& terrain = policy.terrain;
        const auto c0 = terrain->column({0, 0});
        const auto c1 = terrain->column({-1, 0});
        require(c0 == terrain->column({0, 0}) && c0[66 * 256] == 256 && c0[67 * 256 - 1] == 257 &&
                c1 == terrain->column({-1, 0}) && c1[65 * 256 + 255] == 256, "uniform and literal planes");
        auto c = sample(id);
        auto& blocks = c.state.level(primary).blocks;
        for (auto& [p, value] : blocks) value = terrain->palette()[p.x == 15 && p.z == 15 ? 257 : 256].raw();
        for (int pass = 0; pass < 3; ++pass) {
            if (pass == 1) blocks.front().second = circuit::gameplay::blocks::stone().raw();
            if (pass == 2) blocks.front().second = terrain->palette()[256].raw();
            MemoryFilesystem disk;
            std::set<std::string> damaged;
            const auto written = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
            require(written.columns.size() == (pass == 1 ? 1u : 0u), "only the changed column needs a file");
            for (bool changed : {false, true}) {
                bool unsupported{};
                ColumnIndex refs;
                const auto read = load_columns(disk, root, 1, written.bytes, saving_format(c).value().base,
                    refs, unsupported, damaged, [&](const auto&) { return profile(changed); });
                if (changed) require(!read, "the high byte of the very last palette index is authenticated");
                else require(read && *read == c && !unsupported && damaged.empty(), "round trip the exact wide states");
            }
        }
    }
}

CIRCUIT_TEST("tree selectors preserve crossing canopies, reject substituted providers and drop a reverted edit") {
    using Selector = circuit::gameplay::TreeSelector;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const FlatTree oak{"minecraft:oak_log", "minecraft:azalea_leaves", 5, 2, 3};
        const FlatTree cherry{"minecraft:cherry_log", "minecraft:cherry_leaves", 5, 2, 3};
        const auto make = [&](bool replace = false) {
            Selector s{Selector::Kind::uniform, {{oak, {}, 0.f}, {cherry, {}, 0.f}}};
            if (replace) s.entries.back().tree.leaves = "minecraft:birch_leaves";
            return Terrain::with_trees(b, field(id), oak, {}, {}, false, {}, &s).value();
        };
        FlatColumns policy;
        policy.terrain = Terrain::cache_columns(make());
        auto c = forest_sample(id, policy.terrain);
        MemoryFilesystem disk;
        std::set<std::string> damaged;
        const auto save = [&](std::size_t generation) {
            return stage_columns(disk, root, generation, c, {}, nullptr, damaged, policy).value();
        };
        const auto initial = save(1);
        require(initial.columns.empty(), "no separate file for a deterministically mixed canopy");
        const auto restore = [&](bool substitute) {
            bool unsupported{};
            ColumnIndex index;
            return load_columns(disk, root, 1, initial.bytes, saving_format(c).value().base, index, unsupported,
                                damaged, [&](const auto&) { return make(substitute); });
        };
        require(restore(false).value() == c && !restore(true), "recovery authenticates the full selector palette");
        auto& cells = c.state.level(primary).blocks;
        const auto it = std::ranges::find_if(cells, [](const auto& cell) { return cell.first == BlockPos{-1, 8, 0}; });
        require(it != cells.end(), "the neighboring crown reaches this column");
        const auto original = it->second;
        it->second = blocks::glass().raw();
        const auto changed = save(2);
        require(changed.columns.size() == 1 && changed.columns.contains({primary, {-1, 0}}),
                "only the column owning the changed leaf needs a file");
        it->second = original;
        require(save(3).columns.empty() && save(1).bytes == initial.bytes,
                "restoring the leaf restores the compact index at the same generation number");
    }
}

CIRCUIT_TEST("compact residents and pending leaf updates survive an independent spatial reconstruction") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto make = [&] {
            return Terrain::with_trees(b, field(id), {"minecraft:birch_log", "minecraft:oak_leaves", 5, 2, 3}).value();
        };
        FlatColumns policy;
        policy.terrain = Terrain::cache_columns(make());
        auto c = forest_sample(id, policy.terrain);
        auto& level = c.state.level(primary);
        auto& actor = level.entities.emplace_back();
        actor.id = {c.state.next_entity_id++};
        actor.uuid = {126, 39};
        actor.position = {-0.5, 10, .5};
        actor.item().stack = {items::stone, 3};
        const auto leaf = registry_block("oak_leaves", {{"distance", "7"}});
        constexpr BlockPos edge{-1, 8, 0};
        require(registry_tick_target(state_at(c.state, edge)) == registry_tick_target(leaf),
                "the other side of the seam contributes a leaf");
        for (auto& [p, value] : level.blocks)
            if (p == edge) value = leaf.raw();
        level.next_suborder = 2;
        level.ticks.push_back({TickList::block, {edge, BlockType::other, 12, 0, 1, registry_tick_target(leaf)}});
        canonicalize(c.state);
        MemoryFilesystem disk;
        std::set<std::string> damaged;
        const auto staged = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
        require(staged.columns.empty() && staged.bytes.at(7) == std::byte{14}, "terrain and actor share only the index");
        ColumnIndex index;
        bool unsupported{};
        const auto restored = load_columns(disk, root, 1, staged.bytes, saving_format(c).value().base,
                                          index, unsupported, damaged, [&](const auto&) { return make(); },
                                          no_structure_reload);
        require(restored && *restored == c && !unsupported && damaged.empty() && index.empty() &&
                encode_checkpoint(*restored) == encode_checkpoint(c), "full identity, leaf distance and queue survive");
    }
}

CIRCUIT_TEST("mixed canopy overlays authenticate the restored leaf and tick after competing placements") {
    using Selector = circuit::gameplay::TreeSelector;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const FlatTree oak{"minecraft:oak_log", "minecraft:oak_leaves", 5, 2, 3};
        const FlatTree birch{"minecraft:birch_log", "minecraft:birch_leaves", 5, 2, 3};
        const auto make = [&] {
            Selector s{Selector::Kind::ordered, {{birch, {}, .5f}, {oak, {}, 0.f}}};
            return Terrain::with_trees(b, field(id), oak, {}, {}, false, {}, &s).value();
        };
        FlatColumns policy;
        policy.terrain = make();
        auto c = forest_sample(id, policy.terrain);
        auto& level = c.state.level(primary);
        const auto at = std::ranges::find_if(level.blocks, [](const auto& cell) { return cell.first == BlockPos{-1, 8, 0}; });
        require(at != level.blocks.end(), "a generated leaf at the seam");
        const auto original = BlockState::decode(at->second).value();
        const auto other = registry_tick_target(original) == registry_tick_target(registry_block("birch_leaves"))
            ? "oak_leaves" : "birch_leaves";
        const auto leaf = registry_block(other, {{"distance", "6"}});
        at->second = leaf.raw();
        level.next_suborder = 2;
        level.ticks.push_back({TickList::block, {at->first, BlockType::other, 12, 0, 1, registry_tick_target(leaf)}});
        MemoryFilesystem disk;
        std::set<std::string> damaged;
        const auto stage = [&] { return stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value(); };
        const auto saved = stage();
        require(saved.columns.empty(), "the alternate leaf and its own update fit the overlay");
        ColumnIndex columns;
        bool unsupported{};
        const auto restored = load_columns(disk, root, 1, saved.bytes, saving_format(c).value().base,
                                          columns, unsupported, damaged, [&](const auto&) { return make(); });
        require(restored && *restored == c && !unsupported && columns.empty() && damaged.empty(),
                "validate the tick against the saved species after authenticating the source");
        level.ticks.front().tick.registry_target = registry_tick_target(original);
        require(stage().columns.size() == 1, "a stale target on a different leaf retains the file");
        level.ticks.clear();
        for (auto material : {registry_block("cherry_leaves"), registry_block(other, {{"persistent", "true"}}),
                              registry_block(other, {{"waterlogged", "true"}})}) {
            at->second = material.raw();
            require(stage().columns.size() == 1, "unlisted, persistent or water-altered leaves retain a file");
        }
    }
}

CIRCUIT_TEST("a save generates only changed columns again to compare them, and writes the same files") {
    constexpr auto end = DimensionId::the_end;
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        std::vector<ChunkKey> asked;
        const auto ground = [&](DimensionId level, std::string rock, std::string biome) {
            auto layout = b;
            layout.world = b.shape(level);
            const std::array materials{std::move(rock)};
            const std::array names{std::move(biome)};
            const auto map = circuit::gameplay::BiomeField::create(layout, 49, names, [height = static_cast<std::size_t>(layout.world.height)](ChunkPos) {
                return circuit::gameplay::BiomeField::Cells(height * 4);
            }).value();
            return Terrain::create(layout, 49, materials, [&asked, level, height = static_cast<std::size_t>(layout.world.height)](ChunkPos at) {
                asked.push_back({level, at});
                Terrain::Cells cells(height * 256);
                std::fill_n(cells.begin() + 70 * 256, 256, 1);
                return cells;
            }, map).value();
        };
        FlatColumns policy;
        policy.terrain = Terrain::with_dimension(b, ground(primary, "minecraft:stone", "minecraft:plains"), end,
                                                ground(end, "minecraft:end_stone", "minecraft:the_end")).value();
        circuit::runtime::EngineOptions options;
        options.terrain = policy.terrain;
        circuit::gameplay::WorldDump fresh;
        fresh.entity_namespace = space_id;
        fresh.next_entity_id = 1;
        auto engine = circuit::runtime::strict_engine_factory()(b, 49, options, &fresh);
        // The second one is never told what changed.
        MemoryFilesystem one, two;
        const std::string rules(portal_rules);
        WorldDirectory told(one, root, id, rules, space_id, WalMode::prefixes), untold(two, root, id, rules, space_id, WalMode::prefixes);
        Admissions admit;
        const auto state = [&](bool packed) {
            if (!packed) return Checkpoint{id, rules, 49, engine->dump(), {}};
            auto taken = circuit::runtime::packed_snapshot(*engine);
            return Checkpoint{id, rules, 49, taken.state(), {}, std::move(taken.blocks)};
        };
        const auto same = [&] {
            const auto names = two.list(root).value();
            require(one.list(root).value() == names, "the same files");
            for (const auto& name : names)
                require(one.read_file(root / name).value() == two.read_file(root / name).value(), "the bytes of " + name);
        };
        const auto save = [&](bool packed) {
            untold.checkpoint_columns(state(false), nullptr, policy).value();
            asked.clear();
            told.checkpoint_columns(state(packed), nullptr, policy).value();
            same();
            return asked;
        };
        const auto advance = [&](std::vector<Command> commands) {
            const TickInput in{engine->time() + 1, std::move(commands)};
            told.append(in, true).value();
            untold.append(in, true).value();
            engine->advance(in.commands);
            told.mark_dirty(in.tick, engine->persistence().columns);
        };
        (void)save(false);
        auto commands = admit({ticket(1, {}, 1), ticket(2, {4, 4}, 0)});
        commands.back().dimension = end;
        advance(commands);
        require(save(true).size() == 49 + 25, "every new column once");
        for (const bool packed : {true, false}) {
            advance(admit({place({1, 50, 1}, packed ? blocks::stone() : blocks::glass())}));
            const auto columns = save(packed);
            require(columns.size() <= 1 && std::ranges::all_of(columns, [](const auto& key) { return key == ChunkKey{primary, {}}; }),
                    "only the column with the new block, not " + std::to_string(columns.size()));
        }
        // An edit that is taken back leaves the terrain.
        advance(admit({place({1, 50, 1}, blocks::air())}));
        (void)save(true);
        advance({});
        require(save(true).empty(), "nothing changed");

        // The first command group of a world follows a save, even of its own tick.
        const TickInput group{engine->time() + 1, admit({SetDayTime{4}})};
        untold.checkpoint_with_prefix(state(false), group, nullptr, policy).value();
        asked.clear();
        told.checkpoint_with_prefix(state(true), group, nullptr, policy).value();
        require(asked.empty(), "the switch of the log format generates nothing");
        same();
        auto image = one.crashed();
        WorldDirectory reader(image, root, id, rules, space_id, WalMode::prefixes);
        const auto read = reader.recover([&](const auto&) { return policy.terrain; }).value().value();
        require(read.checkpoint == state(false), "what was saved opens again");
    }
}

CIRCUIT_TEST("spatial columns share secondary terrain only after matching every block and biome") {
    using Field = circuit::gameplay::BiomeField;
    constexpr auto nether = DimensionId::the_nether, end = DimensionId::the_end;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto make = [&](bool shift, bool rename) {
            const auto profile = [&](DimensionId level, std::string rock, std::string biome) {
                auto layout = b;
                layout.world = b.shape(level);
                const auto height = static_cast<std::size_t>(layout.world.height);
                const std::array names{std::move(biome)};
                const auto map = Field::create(layout, 49, names, [height](ChunkPos) {
                    return Field::Cells(height * 4);
                }).value();
                const std::array palette{std::move(rock)};
                return Terrain::create(layout, 49, palette, [height, level, shift](ChunkPos) {
                    Terrain::Cells values(height * 256);
                    values[level == nether && shift ? 1 : 0] = 1;
                    return values;
                }, map).value();
            };
            auto home = profile(primary, "minecraft:stone", "minecraft:plains");
            auto lower = profile(nether, "minecraft:glass", rename ? "minecraft:crimson_forest" : "minecraft:nether_wastes");
            auto outer = profile(end, "minecraft:obsidian", "minecraft:the_end");
            home = Terrain::with_dimension(b, home, end, outer).value();
            return Terrain::with_dimension(b, home, nether, lower).value();
        };
        Checkpoint c{id, std::string(portal_rules), 49, {}, {}};
        c.state.entity_namespace = space_id;
        c.state.next_entity_id = 1;
        for (const auto level : circuit::contracts::level_order) {
            auto& data = c.state.level(level);
            const auto rock = level == primary ? blocks::stone() : level == nether ? blocks::glass() : blocks::obsidian();
            for (int x : {-1, 0}) {
                data.chunks.push_back({.pos = {x, 0}, .generation = 1, .inhabited_time = 5});
                data.blocks.emplace_back(BlockPos{x * 16, b.shape(level).min_y, 0}, rock.raw());
            }
        }
        FlatColumns policy;
        policy.terrain = make(false, false);
        const auto loader = [&](const Checkpoint&) { return policy.terrain; };
        MemoryFilesystem disk;
        std::set<std::string> damaged;
        const auto save = [&](std::size_t expected, const ColumnIndex& previous = {},
                              const std::set<ChunkKey>* dirty = nullptr) {
            const auto generation = stage_columns(disk, root, 1, c, previous, dirty, damaged, policy).value();
            require(generation.bytes.at(7) == std::byte{15} && generation.columns.size() == expected,
                    "only edited columns need files");
            bool unsupported{};
            ColumnIndex index;
            auto read = load_columns(disk, root, 1, generation.bytes, 55, index, unsupported, damaged, loader);
            require(read && *read == c && !unsupported && damaged.empty() && index == generation.columns &&
                    encode_checkpoint(*read) == encode_checkpoint(c), "all levels and metadata round-trip");
            const auto reject = [&](const TerrainLoader& wrong, const auto& bytes) {
                ColumnIndex unused;
                bool incompatible{};
                require(!load_columns(disk, root, 1, bytes, 55, unused, incompatible, damaged, wrong) && incompatible,
                        "do not substitute an older generation for a changed source");
            };
            reject({}, generation.bytes);
            reject([&](const auto&) { return make(true, false); }, generation.bytes);
            reject([&](const auto&) { return make(false, true); }, generation.bytes);
            return generation;
        };
        const auto base = save(0);
        require(disk.list(root).value().empty(), "initial terrain needs no column files");
        auto& under = c.state.level(nether);
        under.blocks.erase(under.blocks.begin()); // A literal empty snapshot must not refill.
        c.state.level(end).blocks.back().second = blocks::stone().raw();
        const std::set<ChunkKey> dirty{{nether, {-1, 0}}, {end, {0, 0}}};
        const auto partial = save(1, base.columns, &dirty);
        require(partial.columns.contains({end, {0, 0}}), "only the edited island has a payload");
        c.state.level(primary).blocks.clear();
        c.state.level(end).chunks.front().biomes =
            circuit::gameplay::ColumnBiomes::create(end, {"minecraft:plains"}, {}).value();
        const auto isolated = save(4);
        require(!isolated.columns.contains({nether, {0, 0}}), "recover terrain without any compact overworld column");
        c.state.level(nether).ticks.push_back({TickList::block,
            {{0, 0, 0}, BlockType::glass, 77, 0, c.state.level(nether).next_suborder++}});
        const auto separate = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
        require(separate.bytes.at(7) == std::byte{12} && separate.columns.size() == 5,
                "a pending tick requires a file and the old empty-dimension format still suffices");
    }
}

CIRCUIT_TEST("woodland layers reconstruct a shared seam and keep only a player's edit") {
    using Layer = circuit::gameplay::TreeLayer;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto make = [&](bool invert) {
            const auto side = [invert](bool east) -> Terrain::TreeMask {
                return [=](ChunkPos pos, auto) {
                    std::bitset<256> available;
                    if (((pos.x >= 0) == east) != invert) available.set();
                    return available;
                };
            };
            const std::array layers{
                Layer{{"minecraft:oak_log", "minecraft:oak_leaves", 5, 2, 3}, side(false), {}, false, {}, {}},
                Layer{{"minecraft:cherry_log", "minecraft:cherry_leaves", 5, 2, 3}, side(true), {}, false, {}, {}}};
            return Terrain::with_forest(b, field(id), layers).value();
        };
        FlatColumns policy;
        policy.terrain = Terrain::cache_columns(make(false));
        auto c = forest_sample(id, policy.terrain);
        MemoryFilesystem disk;
        std::set<std::string> damaged;
        const auto save = [&](std::size_t generation) {
            return stage_columns(disk, root, generation, c, {}, nullptr, damaged, policy).value();
        };
        const auto pristine = save(1);
        require(pristine.columns.empty(), "leave every pristine column in the index");
        const auto restore = [&](bool invert) {
            bool unsupported{};
            ColumnIndex index;
            return load_columns(disk, root, 1, pristine.bytes, saving_format(c).value().base, index, unsupported,
                                damaged, [&](const auto&) {
                                    auto fresh = make(invert);
                                    (void)fresh->column({0, 0});
                                    (void)fresh->column({-1, 0});
                                    return fresh;
                                });
        };
        require(restore(false).value() == c && !restore(true), "the same palette with swapped masks cannot restore");
        auto& cells = c.state.level(primary).blocks;
        const auto leaf = std::ranges::find_if(cells, [](const auto& v) { return v.first == BlockPos{-1, 8, 0}; });
        require(leaf != cells.end(), "east-side crown reaches the west column");
        const auto original = leaf->second;
        leaf->second = blocks::glass().raw();
        const auto saved = save(2);
        require(saved.columns.size() == 1 && saved.columns.contains({primary, {-1, 0}}), "one changed owner");
        leaf->second = original;
        require(save(3).columns.empty() && save(1).bytes == pristine.bytes, "undo restores the compact representation");
    }
}


CIRCUIT_TEST("compact generated hives keep creation order and only deviating payloads require a full column") {
    using circuit::gameplay::BlockEntity;
    using circuit::protocol::nbt::Tag;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto key = circuit::gameplay::registry::find_block(b.schema.content_release, "minecraft:bee_nest").value();
        const auto state = BlockState::registered(circuit::gameplay::registry::block(key).default_state);
        const auto payload = [](int ticks) {
            auto data = Tag::compound();
            data.set("id", Tag::string("minecraft:beehive"));
            auto bees = Tag::list(circuit::protocol::nbt::TagType::compound);
            auto bee = Tag::compound(), occupant = Tag::compound();
            bee.set("id", Tag::string("minecraft:bee"));
            occupant.set("entity_data", std::move(bee));
            occupant.set("ticks_in_hive", Tag::int_(ticks));
            occupant.set("min_ticks_in_hive", Tag::int_(600));
            bees.push(std::move(occupant));
            data.set("bees", std::move(bees));
            circuit::protocol::Writer w;
            circuit::protocol::nbt::write_network(w, data);
            return circuit::contracts::Blob(w.take());
        };
        const auto make = [&](int ticks) {
            const auto source = field(id);
            std::vector<BlockState> palette(source->palette().begin(), source->palette().end());
            palette.push_back(state);
            return Terrain::with_features(b, source, std::move(palette), [source](ChunkPos pos) {
                auto cells = source->column(pos);
                cells[70 * 256 + 11] = 3;
                return cells;
            }, {}, [saved = payload(ticks)](ChunkPos pos, Terrain::BlockEntities& boxes) {
                BlockEntity hive{};
                hive.kind = BlockType::other;
                hive.saved = saved;
                boxes.emplace(BlockPos{pos.x * 16 + 11, 6, pos.z * 16}, std::move(hive));
            });
        };
        FlatColumns policy;
        policy.terrain = Terrain::cache_columns(make(213));
        auto c = forest_sample(id, policy.terrain);
        auto& level = c.state.level(primary);
        level.next_block_entity_order = 12;
        for (auto pos : {ChunkPos{-1, 0}, ChunkPos{0, 0}}) {
            auto objects = policy.terrain->initial_blocks(pos, policy.terrain->column(pos));
            for (auto& [p, box] : objects) {
                box.order = pos.x < 0 ? 8 : 2;
                level.block_entities.emplace_back(p, box);
            }
        }
        MemoryFilesystem disk;
        std::set<std::string> damaged;
        for (int change = 0; change < 3; ++change) {
            level.block_entities.front().second.saved = payload(change == 1 ? 214 : 213);
            const auto generation = stage_columns(disk, root, 1, c, {}, nullptr, damaged, policy).value();
            require(generation.columns.size() == std::size_t(change == 1) &&
                    generation.bytes.at(7) == std::byte{18}, "exact unchanged object compaction");
            const auto reopen = [&](int ticks) {
                bool unsupported{};
                ColumnIndex index;
                return load_columns(disk, root, 1, generation.bytes, saving_format(c).value().base, index,
                                    unsupported, damaged, [&](const auto&) { return make(ticks); },
                                    no_structure_reload);
            };
            require(!reopen(215), "a generator with different residents cannot replace saved occupants");
            const auto restored = reopen(213);
            require(restored && *restored == c, "orders and altered occupants survive restart");
        }
    }
}
} // namespace

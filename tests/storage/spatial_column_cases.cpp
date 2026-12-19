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
} // namespace

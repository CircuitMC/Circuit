// SPDX-License-Identifier: AGPL-3.0-only
#include "flat_columns.hpp"
#include <algorithm>
#include <bit>
#include <map>
#include <set>
#include <stdexcept>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/tree_providers.hpp>

namespace circuit::storage::detail {
namespace {
using contracts::DimensionId;
using gameplay::BlockState;
using gameplay::LevelDump;
using gameplay::tree_providers::leaf_names;
using gameplay::tree_providers::log_names;

// Cap amplification independently of the compressed header size. A writer
// beyond either bound keeps using ordinary files for the remaining columns.
constexpr std::size_t max_cells = std::size_t{1} << 25;

constexpr std::uint8_t spatial_algorithm = 1, biome_algorithm = 2;

// Bind absolute position, every raw palette entry and every cell, including
// air. Reordered materials cannot reinterpret old indices on recovery.
std::string spatial_digest(const gameplay::Terrain& terrain, const gameplay::Terrain::Cells& cells,
                           contracts::ChunkPos pos, DimensionId level,
                           const gameplay::Terrain::BlockEntities& objects) {
    protocol::Writer w;
    if (level != DimensionId::overworld) w.u8(3).u8(static_cast<std::uint8_t>(level));
    const auto& field = terrain.biomes();
    w.u8(field ? biome_algorithm : spatial_algorithm).i32(pos.x).i32(pos.z).u16(static_cast<std::uint16_t>(terrain.palette().size()));
    for (const auto block : terrain.palette()) w.i32(std::bit_cast<std::int32_t>(block.raw()));
    // The palette length above also identifies the cell encoding. Keep
    // the historical byte stream intact for all original generation IDs.
    if (terrain.palette().size() <= 256) {
        for (auto slot : cells) w.u8(static_cast<std::uint8_t>(slot));
    } else {
        for (auto slot : cells) w.u16(slot);
    }
    if (field) {
        w.u16(static_cast<std::uint16_t>(field->palette().size()));
        for (const auto& name : field->palette()) w.string(name, 64);
        const auto biomes = field->column(pos);
        w.raw(std::as_bytes(std::span(biomes)));
    }
    // Keep the pre-18 digest byte stream for columns without objects.
    if (!objects.empty()) {
        w.u8(18).varint(static_cast<std::int32_t>(objects.size()));
        for (const auto& [p, be] : objects) {
            w.i32(p.x).i32(p.y).i32(p.z).i64(std::bit_cast<std::int64_t>(be.order))
             .u8(static_cast<std::uint8_t>(be.kind));
            if (be.spawner) {
                if (!be.valid_spawner() || be.plan) throw std::invalid_argument("invalid generated spawner");
                const auto& cage = *be.spawner;
                w.u8(1).u8(cage.code()).i16(cage.delay).i16(cage.min_delay).i16(cage.max_delay)
                 .i16(cage.count).i16(cage.nearby).i16(cage.activation_range).i16(cage.spawn_range);
            } else if (be.loot) {
                if (!be.components.empty() || !be.valid_loot())
                    throw std::invalid_argument("non-canonical generated loot");
                w.u8(2).string(be.loot.id(), 32767).i64(be.loot.seed);
            } else {
                gameplay::BlockEntity canonical{};
                canonical.kind = gameplay::BlockType::other;
                canonical.order = be.order;
                canonical.saved = be.saved;
                if (canonical != be) throw std::invalid_argument("unsupported generated inventory");
                w.u8(3).prefixed_bytes(be.saved.bytes());
            }
        }
    }
    return sha256_hex(w.bytes());
}

// The generator uses Y,Z,X order. A serialized level uses X,Y,Z order.
// Visit just the non-air cells without building a second block list.
template<class Visit>
bool visit_spatial(const gameplay::Terrain& terrain, const gameplay::Terrain::Cells& cells, contracts::ChunkPos pos,
                   std::int32_t min_y, Visit emit) {
    const auto origin = contracts::chunk_origin(pos, min_y);
    const auto palette = terrain.palette();
    const auto height = static_cast<int>(cells.size() / 256);
    for (int x = 0; x < 16; ++x)
        for (int y = 0; y < height; ++y)
            for (int z = 0; z < 16; ++z) {
                const auto material = cells[y * 256 + z * 16 + x];
                if (material && !emit(contracts::BlockPos{origin.x + x, min_y + y, origin.z + z}, palette[material].raw()))
                    return false;
            }
    return true;
}

bool valid_record(const LevelDump::Chunk& c, contracts::Tick now) {
    constexpr auto bound = contracts::world_border / 16;
    if (c.pos.x < -bound || c.pos.x >= bound || c.pos.z < -bound || c.pos.z >= bound ||
        c.generation > INT32_MAX || gameplay::status_of(c.load) != c.level ||
        c.load > c.simulation || c.simulation > contracts::unloaded_level) return false;
    // The legacy lifecycle records the next tick on unload. A live
    // directory records the current tick, including a save at time zero.
    if (c.level == gameplay::ChunkLevel::unloaded)
        return !c.resumes && (c.saved_at <= now || c.saved_at - now == 1);
    return !c.saved_at && (!c.resumes || (c.resumes > now && c.resumes - now <= gameplay::reload_resume));
}

// A feature-aware generation may keep the actual distance of a
// nonpersistent leaf. Its species and original water content must match.
bool same_leaf(BlockState generated, std::uint32_t value, const gameplay::Terrain* spatial = nullptr) {
    namespace registry = gameplay::registry;
    const auto observed = BlockState::decode(value);
    if (!observed || !observed->is(gameplay::BlockType::other) || !generated.is(gameplay::BlockType::other))
        return false;
    const auto block = registry::block_of(generated.registry_state());
    const auto other = registry::block_of(observed->registry_state());
    if (!block || !other || !gameplay::tree_providers::accepts_path(leaf_names, registry::game_name(*block))) return false;
    if (other != block) {
        // Two crowns can claim the same cell in either order. Only a
        // material in the authenticated palette can replace a species.
        if (!spatial || !spatial->has_trees() ||
            !gameplay::tree_providers::accepts_path(leaf_names, registry::game_name(*other)) ||
            std::ranges::find(spatial->palette(), *observed) == spatial->palette().end()) return false;
    }
    const auto expected = registry::properties(generated.registry_state());
    auto actual = registry::properties(observed->registry_state());
    for (auto& [key, field] : actual) {
        if (key == "persistent" && field != "false") return false;
        if (key == "distance") {
            const auto distance = std::ranges::find(expected, key, &registry::Property::first);
            if (distance == expected.end()) return false;
            field = distance->second;
        }
    }
    return expected == actual;
}

// Keep the queues bounded independently of the much larger upper bound
// for reconstructed blocks. A writer can always fall back to full columns.
constexpr auto max_leaf_entries = LeafOverlay::limit;
using LeafCells = decltype(LevelDump::blocks);

bool leaf_tick(const LevelDump::PendingTick& job, BlockState state, std::uint32_t covered) {
    if (job.list != contracts::TickList::block || !job.tick.registry_target ||
        job.tick.block != gameplay::BlockType::other) return false;
    if (same_leaf(state, state.raw())) return gameplay::matches_tick_target(job.tick, state);
    // In a counted grove a later trunk can displace a leaf after its
    // update has been scheduled. Keep the original target, including
    // for a stale tick. The trunk itself must match the template exactly.
    if (job.tick.registry_target != covered || !state.is(gameplay::BlockType::other)) return false;
    const auto block = gameplay::registry::block_of(state.registry_state());
    if (!block) return false;
    const auto name = gameplay::registry::game_name(*block);
    return gameplay::tree_providers::accepts_path(log_names, name);
}

// Preserve the original target even when tree placement displaced a
// source. Verify both the original water and the exact replacement.
// A waterlogged leaf uses its own block type for the water update.
bool overlay_tick(const LevelDump::PendingTick& job, BlockState state, std::uint32_t covered,
                  const gameplay::Terrain* spatial, bool& flowing) {
    if (job.list != contracts::TickList::fluid) return leaf_tick(job, state, covered);
    if (!spatial) return false;
    const auto key = job.tick.registry_target;
    if (job.tick.block == gameplay::BlockType::water) {
        if (key == gameplay::fluid_ticks::flowing_water) {
            if (state == gameplay::blocks::water_falling()) return true;
            if (state.level() < 1 || state.level() > 7 || state != gameplay::blocks::water_flowing(state.level()))
                return false;
            flowing = true;
            return true;
        }
        if (key && key != gameplay::fluid_ticks::water) return false;
        if (state == gameplay::blocks::water_source() ||
            (key && gameplay::waterlogged_block(state) && same_leaf(state, state.raw()))) return true;
        try {
            return spatial->displaced_water(job.tick.pos, state);
        } catch (const std::logic_error&) {
            return false;
        }
    }
    if (key == gameplay::fluid_ticks::flowing_lava) {
        if (job.tick.block != gameplay::BlockType::other || !gameplay::is_lava(state) || gameplay::is_lava_source(state))
            return false;
        flowing = true;
        return true;
    }
    if (key) return key == gameplay::fluid_ticks::lava && job.tick.block == gameplay::BlockType::other &&
                    gameplay::is_lava_source(state);
    return job.tick.block == gameplay::BlockType::other &&
           (gameplay::is_lava_source(state) || (gameplay::waterlogged_block(state) && same_leaf(state, state.raw())));
}

bool overlay_ticks(const LevelDump& column, int base, std::uint32_t covered, const gameplay::Terrain* spatial,
                   bool& flowing) {
    std::set<std::pair<contracts::TickList, contracts::BlockPos>> scheduled;
    for (const auto& job : column.ticks) {
        // A full column may keep different targets at the same position.
        // The compact overlay has one slot per list and position.
        if (job.tick.pos.y < base || !scheduled.emplace(job.list, job.tick.pos).second) return false;
        const auto found = std::ranges::lower_bound(column.blocks, job.tick.pos, {}, &LeafCells::value_type::first);
        if (found == column.blocks.end() || found->first != job.tick.pos) return false;
        const auto state = BlockState::decode(found->second);
        if (!state || !overlay_tick(job, *state, covered, spatial, flowing)) return false;
    }
    return true;
}

bool add_leaves(LeafOverlay* leaves, const LevelDump& column, int base,
                const LeafCells& changed, const std::vector<contracts::BlockPos>& missing,
                std::uint32_t covered = 0, const gameplay::Terrain* spatial = nullptr) {
    const bool pending = !column.ticks.empty();
    // Only commit the overlay after the entire column has matched.
    if (pending || !changed.empty() || !missing.empty()) {
        bool flowing{};
        if (!leaves || leaves->blocks.size() > max_leaf_entries || changed.size() > max_leaf_entries - leaves->blocks.size() ||
            leaves->missing.size() > max_leaf_entries || missing.size() > max_leaf_entries - leaves->missing.size() ||
            !overlay_ticks(column, base, covered, spatial, flowing)) return false;
        leaves->flowing |= flowing;
        leaves->settled |= !pending;
        leaves->missing.insert(leaves->missing.end(), missing.begin(), missing.end());
        leaves->blocks.insert(leaves->blocks.end(), changed.begin(), changed.end());
        leaves->ticks.insert(leaves->ticks.end(), column.ticks.begin(), column.ticks.end());
    }
    return true;
}

// A sparse checkpoint in the generation header is only an overlay.
// Its ticks cannot target a file-backed column or an ungenerated cell.
Status restore_leaves(LevelDump& level, std::size_t first, int base, const LeafOverlay& overlay,
                      std::uint32_t covered = 0, const gameplay::Terrain* spatial = nullptr) {
    if ((!overlay.settled && overlay.ticks.empty()) || overlay.ticks.size() > max_leaf_entries ||
        overlay.blocks.size() > max_leaf_entries || overlay.missing.size() > max_leaf_entries)
        return std::unexpected("invalid leaf overlay size");
    struct Change {
        const LevelDump::PendingTick* block{};
        const LevelDump::PendingTick* fluid{};
        std::uint32_t raw{};
        bool missing{};
    };
    std::map<contracts::BlockPos, Change> pending;
    std::set<contracts::ChunkPos> owners;
    for (const auto& job : overlay.ticks) {
        const auto pos = job.tick.pos;
        // Waterlogged foliage can have a distance update and a water
        // update at the same time. Each list owns its own position key.
        auto& change = pending[pos];
        auto& slot = job.list == contracts::TickList::fluid ? change.fluid : change.block;
        if (slot) return std::unexpected("duplicate leaf update");
        slot = &job;
        owners.insert(contracts::chunk_of(pos));
    }
    // The version identifies whether any change lies outside the set
    // of columns that own a tick. Validate all positions against the
    // reconstructed cells below, including those with no tick owner.
    bool settled = false;
    bool flowing{};
    for (const auto& [pos, raw] : overlay.blocks) {
        settled |= !owners.contains(contracts::chunk_of(pos));
        if (!raw || pending[pos].raw)
            return std::unexpected("invalid leaf distance entry");
        pending[pos].raw = raw;
    }
    for (const auto& pos : overlay.missing) {
        settled |= !owners.contains(contracts::chunk_of(pos));
        if (!pending.emplace(pos, Change{nullptr, nullptr, 0, true}).second)
            return std::unexpected("invalid or conflicting leaf removal");
    }
    if (settled != overlay.settled) return std::unexpected("leaf overlay disagrees with scheduled columns");
    for (std::size_t i = first; i < level.blocks.size() && !pending.empty(); ++i) {
        auto& [pos, raw] = level.blocks[i];
        if (pos.y < base) continue;
        const auto at = pending.find(pos);
        if (at == pending.end()) continue;
        const auto [block, fluid, saved, missing] = at->second;
        const auto generated = BlockState::decode(raw);
        const auto restored = saved ? BlockState::decode(saved) : generated;
        if (!generated || !restored || (missing && !same_leaf(*generated, raw)) ||
            (saved && (raw == saved || !same_leaf(*generated, saved, spatial))) ||
            (block && !overlay_tick(*block, *restored, covered, spatial, flowing)) ||
            (fluid && !overlay_tick(*fluid, *restored, covered, spatial, flowing)))
            return std::unexpected("leaf overlay disagrees with generated canopy");
        if (saved || missing) raw = saved;
        pending.erase(at);
    }
    if (!pending.empty()) return std::unexpected("leaf update without a generated cell");
    if (level.dimension == DimensionId::overworld && flowing != overlay.flowing)
        return std::unexpected("flowing fluid target disagrees with generation");
    if (!overlay.missing.empty()) {
        auto tail = std::remove_if(level.blocks.begin() + static_cast<std::ptrdiff_t>(first), level.blocks.end(),
                                   [](const auto& cell) { return cell.second == 0; });
        level.blocks.erase(tail, level.blocks.end());
    }
    level.ticks.insert(level.ticks.end(), overlay.ticks.begin(), overlay.ticks.end());
    return {};
}

std::string resource(BlockState s) {
    using namespace gameplay;
    if (s == blocks::air()) return "minecraft:air";
    if (s == blocks::stone()) return "minecraft:stone";
    if (s == blocks::glass()) return "minecraft:glass";
    if (s == blocks::obsidian()) return "minecraft:obsidian";
    if (s.is(BlockType::other))
        if (const auto block = registry::block_of(s.registry_state()))
            return "minecraft:" + std::string(registry::game_name(*block));
    return {};
}

bool supported(const std::vector<BlockState>& rows, const contracts::VersionBundle& bundle) {
    if (rows.empty()) return true;
    if (rows.back().is_air()) return false;
    // Legacy single stone floors do not require two rows of spawn clearance.
    if (rows.back() == gameplay::blocks::stone() &&
        std::ranges::count(rows, gameplay::blocks::air()) == static_cast<std::ptrdiff_t>(rows.size() - 1)) return true;
    gameplay::FlatLayers layers;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (i && rows[i - 1] == rows[i]) {
            ++layers.back().height;
        } else {
            auto name = resource(rows[i]);
            if (name.empty()) return false;
            layers.push_back({std::move(name), 1});
        }
    }
    // Check exact defaults in this release, including non-solid exclusions.
    // Never silently reinterpret a stored row after a registry change.
    const auto expanded = gameplay::expand_flat_layers(bundle, layers);
    return expanded && *expanded == rows;
}

// The v5 index stores the resolved per-column halo. Validate the stored
// cells against the release and a bounded set of states, independently of
// the pack reader and any current or future placement algorithm.
constexpr std::size_t max_tree_cells = 1024;

bool valid_tree(const contracts::VersionBundle& bundle, const std::vector<BlockState>& rows,
                const gameplay::FlatDecorations& cells) {
    namespace registry = gameplay::registry;
    if (cells.empty() || cells.size() > max_tree_cells || rows.empty() || resource(rows.back()) != "minecraft:dirt")
        return false;
    const auto base = bundle.world.min_y + static_cast<std::int32_t>(rows.size());
    const auto release = bundle.schema.content_release;
    const auto log_name = resource(cells.front().second);
    if (!gameplay::tree_providers::accepts(log_names, log_name)) return false;
    const auto trunk = registry::find_block(release, log_name);
    const std::array axis{registry::Property{"axis", "y"}};
    if (!trunk) return false;
    const auto log = registry::state_of(*trunk, axis);
    if (!log) return false;
    const auto upright = BlockState::registered(*log);
    std::int32_t height{};
    std::optional<contracts::BlockPos> previous;
    std::optional<BlockState> cap;
    for (const auto& [p, state] : cells) {
        if ((previous && p <= *previous) || p.x < 0 || p.x > 15 || p.z < 0 || p.z > 15 ||
            p.y < base || !bundle.world.contains_y(p.y)) return false;
        previous = p;
        if (p.x || p.z) continue;
        if (cap || p.y != base + height) return false;
        if (state == upright) {
            if (++height > 16) return false;
        } else {
            cap = state;
        }
    }
    if (!cap || height < 3 || !bundle.world.contains_y(base + height + 1)) return false;
    const auto name = resource(*cap);
    if (!gameplay::tree_providers::accepts(leaf_names, name)) return false;
    const auto leaves = registry::find_block(release, name);
    if (!leaves) return false;
    std::array<BlockState, 7> palette{};
    for (int d = 1; d <= 6; ++d) {
        const std::array fields{registry::Property{"distance", std::to_string(d)},
                                registry::Property{"persistent", "false"}, registry::Property{"waterlogged", "false"}};
        const auto leaf = registry::state_of(*leaves, fields);
        if (!leaf) return false;
        palette[d] = BlockState::registered(*leaf);
    }
    for (const auto& [p, state] : cells) {
        if (p.x == 0 && p.z == 0 && p.y < base + height) continue;
        if (p.y <= base || p.y > base + height) return false;
        // Each origin is 16 cells from the next one, including at the
        // negative edges. Distance to the closest upright log is local.
        const auto d = std::min(p.x, 16 - p.x) + std::min(p.z, 16 - p.z) + (p.y == base + height);
        if (d < 1 || d > 6 || state != palette[d]) return false;
    }
    return true;
}

// Version 6 fixes both the selection algorithm and the set of providers.
// Its repeated seed is checked against the sealed world header.
static_assert(gameplay::FlatGrove::algorithm == 1 && gameplay::FlatGrove::square_algorithm == 2);
static_assert(gameplay::FlatGrove::blob_algorithm == 3 && gameplay::FlatGrove::square_blob_algorithm == 4);
constexpr bool blob_grove(std::uint8_t id) {
    return id == gameplay::FlatGrove::blob_algorithm || id == gameplay::FlatGrove::square_blob_algorithm;
}
// Keep both bytes of every original provider pair unchanged. A wider
// pair must mark both fields so a single damaged legacy index cannot
// select another material family.
constexpr std::uint8_t wide_provider = 0x80;
static_assert(log_names.size() <= wide_provider && leaf_names.size() <= wide_provider);

bool extended_pair(std::size_t log, std::size_t leaves) { return log >= 2 || leaves >= 2; }

std::expected<gameplay::FlatTree, std::string> read_tree(protocol::Reader& r, std::uint64_t seed) {
    auto algorithm = r.u8();
    if (!algorithm || r.i64() != std::bit_cast<std::int64_t>(seed))
        return std::unexpected("missing grove algorithm or seed mismatch");
    std::int32_t rarity{}, attempts{1};
    std::vector<gameplay::FlatTree::Count> choices;
    if (algorithm == gameplay::FlatGrove::weighted_algorithm) {
        const auto tag = r.u8();
        const auto size = r.u16();
        if (!tag || (*tag != 0xe2 && *tag != 0xe4) || !size || !*size || *size > gameplay::FlatTree::max_choices)
            return std::unexpected("invalid grove distribution");
        algorithm = static_cast<std::uint8_t>(*tag - 0xe0);
        attempts = 0;
        choices.reserve(*size);
        for (std::uint16_t i = 0; i < *size; ++i) {
            const auto count = r.u16();
            const auto weight = r.i32();
            if (!count || *count > gameplay::FlatTree::max_attempts || !weight || *weight < 1)
                return std::unexpected("invalid grove distribution entry");
            attempts = std::max(attempts, static_cast<std::int32_t>(*count));
            choices.push_back({*count, *weight});
        }
    } else if (algorithm == gameplay::FlatGrove::count_algorithm) {
        const auto tag = r.u8();
        const auto count = r.u16();
        // Only the two in-square descriptors can carry a count.
        // One is represented by the original algorithm, without a wrapper.
        if (!tag || (*tag != 0xd2 && *tag != 0xd4) || !count || *count == 1 || *count > gameplay::FlatTree::max_attempts)
            return std::unexpected("invalid grove count");
        algorithm = static_cast<std::uint8_t>(*tag - 0xd0);
        attempts = *count;
    } else if (algorithm == gameplay::FlatGrove::rarity_algorithm) {
        const auto tag = r.u8();
        const auto chance = r.i32();
        if (!tag || *tag < 0xc1 || *tag > 0xc4 || !chance || *chance < 1)
            return std::unexpected("invalid grove rarity filter");
        algorithm = static_cast<std::uint8_t>(*tag - 0xc0);
        rarity = *chance;
    }
    if (!blob_grove(*algorithm) && algorithm != gameplay::FlatGrove::algorithm &&
        algorithm != gameplay::FlatGrove::square_algorithm)
        return std::unexpected("unsupported grove algorithm");
    // The extra byte cannot be a legacy log index. Corrupting the
    // algorithm of an older descriptor cannot turn it into a blob.
    if (blob_grove(*algorithm) && r.u8() != (0xb0 | *algorithm))
        return std::unexpected("invalid blob crown descriptor");
    const auto trunk_byte = r.u8(), leaf_byte = r.u8();
    if (!trunk_byte || !leaf_byte) return std::unexpected("missing grove provider pair");
    const auto log = static_cast<std::size_t>(*trunk_byte & 0x7f);
    const auto leaves = static_cast<std::size_t>(*leaf_byte & 0x7f);
    const bool wide = extended_pair(log, leaves);
    if (wide != bool(*trunk_byte & wide_provider) || wide != bool(*leaf_byte & wide_provider))
        return std::unexpected("noncanonical grove provider pair");
    const auto height = r.u8(), radius = r.u8(), crown = r.u8(), a = r.u8(), b = r.u8();
    if (log >= log_names.size() || leaves >= leaf_names.size() ||
        !height || !radius || !crown || !a || !b)
        return std::unexpected("invalid grove descriptor");
    return gameplay::FlatTree{log_names[log], leaf_names[leaves], *height, *radius, *crown, *a, *b,
                              algorithm == gameplay::FlatGrove::square_algorithm ||
                              algorithm == gameplay::FlatGrove::square_blob_algorithm, blob_grove(*algorithm), rarity, attempts, std::move(choices)};
}

std::size_t cell_count(const std::vector<BlockState>& rows) {
    return 256 * static_cast<std::size_t>(std::ranges::count_if(rows, [](BlockState s) { return !s.is_air(); }));
}
} // namespace

// Generation format 4 fixes this geometry independently of any live
// generator. Store every bound and both exact states in the index so
// a future reader cannot silently substitute another platform.
std::optional<FlatRows::Platform> FlatRows::Platform::resolve(const contracts::VersionBundle& bundle) {
    const auto key = gameplay::registry::find_block(bundle.schema.content_release, "minecraft:cobblestone");
    if (!key || bundle.world.height < 4) return {};
    const auto special = BlockState::registered(gameplay::registry::block(*key).default_state);
    return Platform{bundle.world.min_y + 3, gameplay::blocks::stone().raw(), special.raw()};
}

std::array<std::int32_t, 9> FlatRows::Platform::fields() const {
    return {first, last, first, last, y, center, center,
            static_cast<std::int32_t>(stone), static_cast<std::int32_t>(cobblestone)};
}

template<class Visit>
bool FlatRows::Platform::visit(contracts::ChunkPos chunk, Visit emit) const {
    // Caller already checked world bounds before multiplying by 16.
    const auto origin = contracts::chunk_origin(chunk);
    for (auto x = std::max(origin.x, first); x <= std::min(origin.x + 15, last); ++x)
        for (auto z = std::max(origin.z, first); z <= std::min(origin.z + 15, last); ++z) {
            const auto raw = x == center && z == center ? cobblestone : stone;
            if (!emit(contracts::BlockPos{x, y, z}, raw)) return false;
        }
    return true;
}

Status FlatRows::compile_grove(const contracts::VersionBundle& bundle, const gameplay::FlatTree& tree, std::uint64_t seed) {
    if (!tree.varies() || rows_.empty() || resource(rows_.back()) != "minecraft:dirt")
        return std::unexpected("seeded trees require flat dirt and variable growth or placement");
    const auto log = std::ranges::find(log_names, tree.log);
    const auto leaves = std::ranges::find(leaf_names, tree.leaves);
    if (log == log_names.end() || leaves == leaf_names.end()) return std::unexpected("unsupported grove providers");

    // The base is already validated, including any interior air. Only
    // its total height and top material affect the decoration algorithm.
    const gameplay::FlatLayers base{{"minecraft:dirt", static_cast<std::int32_t>(rows_.size())}};
    auto compiled = gameplay::FlatGrove::compile(bundle, base, tree, seed);
    if (!compiled) return std::unexpected(compiled.error());
    const auto height = tree.height + tree.height_rand_a + tree.height_rand_b;
    std::size_t bound;
    if (tree.in_square || tree.blob || tree.rarity) {
        // Per attempt, the widest crown reaches at most r cells
        // from its anchor. Along each axis the three candidate columns
        // contribute at most r, 2r + 1 and r cells per crown layer.
        const auto span = 4 * tree.radius + 1;
        bound = static_cast<std::size_t>(height + span * span * (tree.crown_height + 1));
        if (bound > 16 + 13 * 13 * 16) return std::unexpected("scattered grove cell limit exceeded");
        if (tree.attempts != 1) {
            // Repeated proposals overlap. Each cell from the root through
            // the topmost cap can still be present only once.
            const auto volume = static_cast<std::size_t>(height + 1) * 256;
            bound = std::min(volume, bound * static_cast<std::size_t>(tree.attempts));
        }
    } else {
        // In algorithm 1 only the local trunk length can change the count.
        // Neighbouring crowns move vertically but retain their footprints.
        const auto extra = height - compiled->height({});
        bound = compiled->column({}).size() + static_cast<std::size_t>(extra);
        if (bound > max_tree_cells) return std::unexpected("grove cell limit exceeded");
    }
    const auto algorithm = tree.blob
        ? (tree.in_square ? gameplay::FlatGrove::square_blob_algorithm : gameplay::FlatGrove::blob_algorithm)
        : (tree.in_square ? gameplay::FlatGrove::square_algorithm : gameplay::FlatGrove::algorithm);
    const auto trunk_index = static_cast<std::uint8_t>(log - log_names.begin());
    const auto leaf_index = static_cast<std::uint8_t>(leaves - leaf_names.begin());
    const auto mark = extended_pair(trunk_index, leaf_index) ? wide_provider : 0;
    const std::array fields{static_cast<std::uint8_t>(trunk_index | mark),
                            static_cast<std::uint8_t>(leaf_index | mark),
                            static_cast<std::uint8_t>(tree.height), static_cast<std::uint8_t>(tree.radius),
                            static_cast<std::uint8_t>(tree.crown_height), static_cast<std::uint8_t>(tree.height_rand_a),
                            static_cast<std::uint8_t>(tree.height_rand_b)};
    std::uint32_t covered{};
    if (tree.attempts > 1) {
        const auto name = std::string_view(tree.leaves).substr(std::string_view("minecraft:").size());
        const auto provider = gameplay::registry::find_block(bundle.schema.content_release, name);
        if (!provider) return std::unexpected("invalid counted leaf provider");
        covered = gameplay::registry::block(*provider).default_state;
    }
    grove_.emplace(Grove{seed, algorithm, tree.rarity, tree.attempts, tree.choices,
                         fields, bound, std::move(*compiled), covered});
    return {};
}

std::expected<FlatRows, std::string> FlatRows::resolve(const Checkpoint& c, const FlatColumns& flat) {
    const auto bundle = contracts::BundleRegistry::select_for_replay(c.bundle_id, c.rules_id);
    if (!bundle) return std::unexpected("unknown flat terrain bundle");
    std::optional<DimensionId> previous;
    for (const auto& level : c.state.levels) {
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(level.dimension)) ||
            (previous && *previous >= level.dimension)) return std::unexpected("invalid or unsorted flat dimension");
        previous = level.dimension;
    }
    const auto& shape = (*bundle)->world;
    FlatRows result;
    result.min_y_ = shape.min_y;
    result.now_ = c.state.time;
    if (flat.terrain) {
        if (flat.tree || flat.floor_y || flat.void_start_platform || !flat.layers.empty() ||
            !flat.terrain->matches(**bundle, c.seed))
            return std::unexpected("conflicting spatial terrain source");
        result.terrain_ = flat.terrain;
        // Charge the whole sampling volume, including air.
        result.cells_ = 256 * static_cast<std::size_t>(shape.height);
        return result;
    }
    if (flat.tree && (flat.void_start_platform || flat.floor_y || flat.layers.empty()))
        return std::unexpected("tree requires an explicit layer stack");
    if (flat.void_start_platform) {
        if (flat.floor_y || !flat.layers.empty()) return std::unexpected("conflicting flat terrain profiles");
        result.platform_ = Platform::resolve(**bundle);
        if (!result.platform_) return std::unexpected("unsupported void platform");
        return result;
    }
    if (flat.floor_y) {
        if (!flat.layers.empty() || !shape.contains_y(*flat.floor_y)) return std::unexpected("invalid flat stone floor");
        result.rows_.resize(static_cast<std::size_t>(*flat.floor_y - shape.min_y), gameplay::blocks::air());
        result.rows_.push_back(gameplay::blocks::stone());
    } else if (!flat.layers.empty()) {
        auto rows = gameplay::expand_flat_layers(**bundle, flat.layers);
        if (!rows) return std::unexpected(rows.error());
        result.rows_ = std::move(*rows);
    }
    if (result.rows_.size() > UINT16_MAX || !supported(result.rows_, **bundle))
        return std::unexpected("unsupported flat terrain profile");
    result.cells_ = cell_count(result.rows_);
    if (flat.tree && flat.tree->varies()) {
        if (auto ok = result.compile_grove(**bundle, *flat.tree, c.seed); !ok) return std::unexpected(ok.error());
    } else if (flat.tree) {
        auto cells = gameplay::flat_decorations(**bundle, flat.layers, *flat.tree);
        if (!cells) return std::unexpected(cells.error());
        if (!valid_tree(**bundle, result.rows_, *cells)) return std::unexpected("unsupported flat tree");
        result.tree_ = std::move(*cells);
        result.cells_ += result.tree_.size();
    }
    return result;
}

std::expected<FlatRows, std::string> FlatRows::read(protocol::Reader& r, const Checkpoint& c, Kind kind,
                                                   const TerrainLoader& terrain) {
    const auto bundle = contracts::BundleRegistry::select_for_replay(c.bundle_id, c.rules_id);
    if (!bundle) return std::unexpected("unknown flat terrain bundle");
    if (kind == Kind::spatial || kind == Kind::biomes) {
        const auto expected = kind == Kind::biomes ? biome_algorithm : spatial_algorithm;
        const auto algorithm = r.u8();
        const auto count = r.u16();
        if (algorithm != expected || !count || !*count || *count != c.state.overworld().chunks.size() ||
            *count > max_cells / (256 * (*bundle)->world.height) || r.remaining() / 65 < *count)
            return std::unexpected("invalid spatial generator header");
        if (!terrain) return std::unexpected("spatial terrain requires the original generator");
        auto source = terrain(c);
        if (!source) return std::unexpected(source.error());
        if (!*source || (kind == Kind::biomes) != static_cast<bool>((*source)->biomes()))
            return std::unexpected("spatial generator and biome profile disagree");
        FlatColumns policy;
        policy.terrain = std::move(*source);
        auto result = resolve(c, policy);
        if (!result) return result;
        for (std::size_t i = 0; i < *count; ++i) {
            auto hash = r.string(64);
            if (!hash || hash->size() != 64 || hash->find_first_not_of("0123456789abcdef") != std::string::npos)
                return std::unexpected("invalid spatial terrain digest");
            result->digests_.push_back(std::move(*hash));
        }
        return result;
    }
    if (kind == Kind::platform) {
        FlatRows result;
        result.now_ = c.state.time;
        result.platform_ = Platform::resolve(**bundle);
        if (!result.platform_) return std::unexpected("unsupported void platform");
        for (const auto value : result.platform_->fields())
            if (r.i32() != value) return std::unexpected("invalid void platform template");
        return result;
    }
    if (kind != Kind::tree && kind != Kind::rows && kind != Kind::grove)
        return std::unexpected("unknown terrain template");
    const auto size = r.u16();
    if (!size || *size > (*bundle)->world.height) return std::unexpected("invalid flat terrain height");
    FlatRows result;
    result.min_y_ = (*bundle)->world.min_y;
    result.now_ = c.state.time;
    result.rows_.reserve(*size);
    for (std::size_t i = 0; i < *size; ++i) {
        const auto raw = r.i32();
        if (!raw) return std::unexpected("missing flat terrain row");
        const auto state = BlockState::decode(static_cast<std::uint32_t>(*raw));
        if (!state || state->is_unloaded()) return std::unexpected("invalid flat terrain row");
        result.rows_.push_back(*state);
    }
    if (!supported(result.rows_, **bundle)) return std::unexpected("unsupported flat terrain rows");
    result.cells_ = cell_count(result.rows_);
    if (kind == Kind::grove) {
        auto tree = read_tree(r, c.seed);
        if (!tree) return std::unexpected(tree.error());
        if (auto ok = result.compile_grove(**bundle, *tree, c.seed); !ok) return std::unexpected(ok.error());
    } else if (kind == Kind::tree) {
        const auto count = r.u16();
        if (!count || !*count || *count > max_tree_cells || r.remaining() / 10 < *count)
            return std::unexpected("invalid flat tree count");
        result.tree_.reserve(*count);
        for (std::size_t i = 0; i < *count; ++i) {
            const auto x = r.u8();
            const auto y = r.i32();
            const auto z = r.u8();
            const auto raw = r.i32();
            if (!x || !y || !z || !raw) return std::unexpected("truncated flat tree");
            const auto state = BlockState::decode(static_cast<std::uint32_t>(*raw));
            if (!state) return std::unexpected("invalid flat tree state");
            result.tree_.emplace_back(contracts::BlockPos{*x, *y, *z}, *state);
        }
        if (!valid_tree(**bundle, result.rows_, result.tree_)) return std::unexpected("invalid flat tree template");
        result.cells_ += result.tree_.size();
    }
    return result;
}

void FlatRows::write(protocol::Writer& w, std::span<const std::string> digests) const {
    if (terrain_) {
        if (digests.empty() || digests.size() > UINT16_MAX || !fits(digests.size()))
            throw std::logic_error("missing spatial digests");
        w.u8(terrain_->biomes() ? biome_algorithm : spatial_algorithm).u16(static_cast<std::uint16_t>(digests.size()));
        for (const auto& digest : digests) w.string(digest, 64);
        return;
    }
    if (platform_) {
        for (const auto value : platform_->fields()) w.i32(value);
        return;
    }
    w.u16(static_cast<std::uint16_t>(rows_.size()));
    for (const auto row : rows_) w.i32(static_cast<std::int32_t>(row.raw()));
    if (grove_) {
        const auto outer = !grove_->choices.empty() ? gameplay::FlatGrove::weighted_algorithm :
                           grove_->attempts != 1 ? gameplay::FlatGrove::count_algorithm :
                           grove_->rarity ? gameplay::FlatGrove::rarity_algorithm : grove_->algorithm;
        w.u8(outer).i64(std::bit_cast<std::int64_t>(grove_->seed));
        if (!grove_->choices.empty()) {
            w.u8(static_cast<std::uint8_t>(0xe0 | grove_->algorithm)).u16(static_cast<std::uint16_t>(grove_->choices.size()));
            for (const auto [value, weight] : grove_->choices) w.u16(static_cast<std::uint16_t>(value)).i32(weight);
        } else if (grove_->attempts != 1) {
            w.u8(static_cast<std::uint8_t>(0xd0 | grove_->algorithm)).u16(static_cast<std::uint16_t>(grove_->attempts));
        }
        if (grove_->rarity)
            w.u8(static_cast<std::uint8_t>(0xc0 | grove_->algorithm)).i32(grove_->rarity);
        if (blob_grove(grove_->algorithm)) w.u8(static_cast<std::uint8_t>(0xb0 | grove_->algorithm));
        for (const auto field : grove_->fields) w.u8(field);
    } else if (!tree_.empty()) {
        w.u16(static_cast<std::uint16_t>(tree_.size()));
        for (const auto& [p, state] : tree_) {
            w.u8(static_cast<std::uint8_t>(p.x));
            w.i32(p.y);
            w.u8(static_cast<std::uint8_t>(p.z));
            w.i32(static_cast<std::int32_t>(state.raw()));
        }
    }
}

std::optional<FlatRows> FlatRows::secondary(DimensionId dimension, std::vector<std::string> digests) const {
    if (!terrain_ || dimension_ != DimensionId::overworld || dimension == DimensionId::overworld) return {};
    const auto* profile = terrain_->select(dimension);
    if (!profile || !profile->biomes()) return {};
    FlatRows rows;
    rows.terrain_ = gameplay::Terrain::Handle(terrain_, profile);
    rows.dimension_ = dimension;
    rows.now_ = now_;
    rows.min_y_ = profile->shape().min_y;
    rows.cells_ = 256 * static_cast<std::size_t>(profile->shape().height);
    rows.digests_ = std::move(digests);
    return rows;
}

bool FlatRows::fits(std::size_t count, std::size_t extra_cells) const {
    const auto bound = cells_ + (grove_ ? grove_->bound : 0);
    return count <= max_records && extra_cells <= max_cells &&
           (!bound || count <= (max_cells - extra_cells) / bound);
}

bool FlatRows::assembled(const LevelDump& column, const gameplay::StructureBirth& birth) const {
    if (kind() != Kind::rows || dimension_ != DimensionId::overworld || rows_.empty() ||
        column.dimension != dimension_ || column.chunks.size() != 1 || !birth.index ||
        column.block_entities.size() != birth.objects.size() || !column.turn_offs.empty() || !column.ticks.empty()) return false;
    auto device = birth.objects.begin();
    for (const auto& [p,actual] : column.block_entities) {
        if (device->first != p) return false;
        auto expected = device->second.initial();
        expected.order = actual.order;
        if (actual != expected) return false;
        ++device;
    }
    const auto& record = column.chunks.front();
    if (record.biomes || record.inhabited_time < 0 || !valid_record(record, now_) ||
        record.structures != birth.index) return false;

    const auto base = [&](contracts::BlockPos pos) {
        const auto offset = static_cast<std::int64_t>(pos.y) - min_y_;
        return offset >= 0 && static_cast<std::size_t>(offset) < rows_.size()
            ? rows_[static_cast<std::size_t>(offset)] : gameplay::blocks::air();
    };
    auto expected = cells_;
    for (const auto& [pos, state] : birth.writes) {
        const auto original = base(pos);
        if (original.is_air() && !state.is_air()) ++expected;
        if (!original.is_air() && state.is_air()) --expected;
    }
    if (column.blocks.size() != expected) return false;

    // Consume both ordered lists in one pass. Counting occupied cells
    // makes missing rows or an extra hole distinguishable from a match.
    auto edit = birth.writes.begin();
    std::optional<contracts::BlockPos> last;
    for (const auto& [pos, value] : column.blocks) {
        if (!value || contracts::chunk_of(pos) != record.pos || (last && pos <= *last)) return false;
        last = pos;
        while (edit != birth.writes.end() && edit->first < pos) ++edit;
        const auto block = edit != birth.writes.end() && edit->first == pos ? edit->second : base(pos);
        if (block.is_air() || block.raw() != value) return false;
    }
    return true;
}

bool FlatRows::valid_empty(const LevelDump::Chunk& chunk, contracts::Tick now) {
    // The inline lifecycle record carries the complete inhabited time.
    return !chunk.biomes && chunk.inhabited_time >= 0 && valid_record(chunk, now);
}

bool FlatRows::ordered(const LevelDump& level) const {
    std::optional<contracts::ChunkPos> previous;
    for (const auto& chunk : level.chunks) {
        if (!valid_record(chunk, now_) || (previous && *previous >= chunk.pos)) return false;
        previous = chunk.pos;
    }
    const auto& cells = level.blocks;
    return std::adjacent_find(cells.begin(), cells.end(),
                              [](const auto& a, const auto& b) { return a.first >= b.first; }) == cells.end();
}

bool FlatRows::matches(const LevelDump& column, std::size_t count, std::string* digest, LeafOverlay* leaves,
                       bool store_residents, std::vector<std::uint64_t>* orders) const {
    if (column.dimension != dimension_ || column.chunks.size() != 1 || !valid_record(column.chunks.front(), now_) ||
        !fits(count) || (!column.block_entities.empty() && (!orders || !terrain_)) || (!store_residents && !column.entities.empty()) ||
        !column.turn_offs.empty()) return false;
    // Inhabited time stays in the column record. A custom biome field
    // still needs a full column.
    const auto& record = column.chunks.front();
    if (record.biomes || record.inhabited_time < 0) return false;
    const bool pending = !column.ticks.empty();
    // Secondary profiles require exact terrain. Only their independent
    // fluid queues and resident entities can accompany the digest.
    const bool wooded = dimension_ == DimensionId::overworld && terrain_ && terrain_->has_trees();
    if (pending && (!leaves || (!grove_ && tree_.empty() && !terrain_) ||
                    leaves->ticks.size() > max_leaf_entries ||
                    column.ticks.size() > max_leaf_entries - leaves->ticks.size())) return false;
    if (terrain_) {
        if (!wooded && std::ranges::any_of(column.ticks, [](const auto& e) { return e.list != contracts::TickList::fluid; }))
            return false;
        const auto pos = column.chunks.front().pos;
        auto current = column.blocks.begin();
        try {
            const auto cells = terrain_->column(pos);
            auto boxes = terrain_->initial_blocks(pos, cells);
            if (boxes.size() != column.block_entities.size()) return false;
            auto next = boxes.begin();
            for (const auto& [p, actual] : column.block_entities) {
                if (next->first != p) return false;
                next->second.order = actual.order;
                if (next->second != actual) return false;
                ++next;
            }
            LeafCells changed;
            std::vector<contracts::BlockPos> missing;
            const bool same = visit_spatial(*terrain_, cells, pos, min_y_, [&](contracts::BlockPos p, std::uint32_t raw) {
                const bool absent = current == column.blocks.end() || p < current->first;
                if (!absent && current->first != p) return false;
                if (absent || current->second != raw) {
                    if (!leaves || !wooded) return false;
                    const auto state = BlockState::decode(raw);
                    if (!state || !same_leaf(*state, absent ? raw : current->second, terrain_.get())) return false;
                    if (absent) {
                        missing.push_back(p);
                        return true;
                    }
                    changed.push_back(*current);
                }
                ++current;
                return true;
            });
            if (!same || current != column.blocks.end()) return false;
            // Authenticate the entire original field, even the cells
            // replaced or removed by the observed leaf data.
            if (digest) *digest = spatial_digest(*terrain_, cells, pos, dimension_, boxes);
            if (!add_leaves(leaves, column, min_y_, changed, missing, terrain_->covered_leaf_target(), terrain_.get())) return false;
            if (orders)
                for (const auto& [p, box] : boxes) orders->push_back(box.order);
            return true;
        } catch (const std::logic_error&) {
            // An invalid sample is never proof that a column is pristine.
            return false;
        }
    }
    if (platform_) {
        // Compare against the full intersection even if the saved column
        // has no cells. An emptied platform column is a real edit.
        auto current = column.blocks.begin();
        const bool same = platform_->visit(column.chunks.front().pos, [&](contracts::BlockPos pos, std::uint32_t raw) {
            if (current == column.blocks.end() || current->first != pos || current->second != raw) return false;
            ++current;
            return true;
        });
        return same && current == column.blocks.end();
    }
    const auto local_tree = grove_ ? grove_->generator.column(column.chunks.front().pos) : gameplay::FlatDecorations{};
    if (grove_ && local_tree.size() > grove_->bound) return false;
    const auto total = cells_ + local_tree.size();
    if (column.blocks.size() > total || (!leaves && column.blocks.size() != total)) return false;
    const auto& pattern = grove_ ? local_tree : tree_;
    // Only an explicitly recorded leaf removal may compensate for a
    // missing cell. Holes in a row or trunk always require a full column.
    const auto chunk = column.chunks.front().pos;
    std::optional<contracts::BlockPos> previous;
    auto decoration = pattern.begin();
    LeafCells changed;
    std::vector<contracts::BlockPos> missing;
    const auto origin = contracts::chunk_origin(chunk);
    const auto gap = [&] {
        const auto& [local, state] = *decoration;
        if (!leaves || !same_leaf(state, state.raw())) return false;
        missing.push_back({origin.x + local.x, local.y, origin.z + local.z});
        ++decoration;
        return true;
    };
    for (const auto& [pos, raw] : column.blocks) {
        if (!raw || contracts::chunk_of(pos) != chunk || (previous && *previous >= pos)) return false;
        const auto y = static_cast<std::int64_t>(pos.y) - min_y_;
        if (y < 0) return false;
        if (static_cast<std::size_t>(y) < rows_.size()) {
            if (rows_[static_cast<std::size_t>(y)].raw() != raw) return false;
        } else {
            const contracts::BlockPos local{pos.x - origin.x, pos.y, pos.z - origin.z};
            while (decoration != pattern.end() && decoration->first < local)
                if (!gap()) return false;
            if (decoration == pattern.end() || decoration->first != local) return false;
            if (decoration->second.raw() != raw) {
                if (!leaves || !same_leaf(decoration->second, raw)) return false;
                changed.emplace_back(pos, raw);
            }
            ++decoration;
        }
        previous = pos;
    }
    while (decoration != pattern.end())
        if (!gap()) return false;
    if (missing.size() != total - column.blocks.size()) return false;
    return add_leaves(leaves, column, min_y_ + static_cast<int>(rows_.size()), changed, missing,
                      grove_ ? grove_->covered_leaf_target : 0);
}

Status FlatRows::restore(LevelDump& level, const std::vector<LevelDump::Chunk>& records, ColumnIndex& owners,
                         const LeafOverlay* leaves, GeneratedOrders* orders, const StructureCells* structures,
                         const std::atomic<bool>* stop) const {
    if (structures && (dimension_ != DimensionId::overworld || kind() != Kind::rows || rows_.empty() || leaves))
        return std::unexpected("incompatible structure baseline");
    if (leaves && (dimension_ != DimensionId::overworld || (!grove_ && tree_.empty() && (!terrain_ || !terrain_->has_trees())))) {
        if (!terrain_ || !leaves->blocks.empty() || !leaves->missing.empty() ||
            std::ranges::any_of(leaves->ticks, [](const auto& e) { return e.list != contracts::TickList::fluid; }))
            return std::unexpected("leaf updates require a tree profile");
    }
    const auto first = level.blocks.size();
    if (level.dimension != dimension_ || records.empty() || !fits(records.size()))
        return std::unexpected("invalid flat column count");
    std::optional<contracts::ChunkPos> previous;
    for (const auto& record : records) {
        if (record.biomes || record.inhabited_time < 0 || !valid_record(record, now_) || (previous && *previous >= record.pos))
            return std::unexpected("invalid or unsorted flat column");
        // Reserve ownership for checking waiting entities. No external
        // reference is borrowed or retained for an inline record.
        if (!owners.try_emplace(contracts::ChunkKey{level.dimension, record.pos}).second)
            return std::unexpected("duplicate flat column");
        previous = record.pos;
    }
    const auto extra = records.size() * (cells_ + (grove_ ? grove_->bound : 0));
    if (extra > level.blocks.max_size() - level.blocks.size()) return std::unexpected("too many flat terrain cells");
    level.chunks.insert(level.chunks.end(), records.begin(), records.end());
    if (terrain_) {
        if (digests_.size() != records.size()) return std::unexpected("incomplete spatial terrain index");
        for (std::size_t i = 0; i < records.size(); ++i) {
            const auto pos = records[i].pos;
            if (stop && *stop) return std::unexpected("interrupted");
            try {
                const auto cells = terrain_->column(pos);
                auto boxes = terrain_->initial_blocks(pos, cells);
                if (!boxes.empty()) {
                    if (!orders) return std::unexpected("missing generated object index");
                    const auto entry = orders->find({dimension_, pos});
                    if (entry == orders->end() || entry->second.size() != boxes.size())
                        return std::unexpected("generated object count changed");
                    std::size_t j{};
                    for (auto& [p, box] : boxes) {
                        box.order = entry->second[j++];
                        if (box.order >= level.next_block_entity_order)
                            return std::unexpected("invalid generated object order");
                    }
                    orders->erase(entry);
                }
                if (spatial_digest(*terrain_, cells, pos, dimension_, boxes) != digests_[i])
                    return std::unexpected("regenerated spatial column changed");
                for (auto& [p, be] : boxes) level.block_entities.emplace_back(p, std::move(be));
                visit_spatial(*terrain_, cells, pos, min_y_, [&](contracts::BlockPos p, std::uint32_t raw) {
                    level.blocks.emplace_back(p, raw);
                    return true;
                });
            } catch (const std::logic_error&) {
                return std::unexpected("invalid regenerated spatial column");
            }
        }
        if (leaves) return restore_leaves(level, first, min_y_, *leaves, terrain_->covered_leaf_target(), terrain_.get());
        return {};
    }
    if (platform_) {
        // Only the nine distinct columns intersecting the square can
        // contribute cells, at most 33 * 33 for the entire snapshot.
        for (const auto& record : records)
            platform_->visit(record.pos, [&](contracts::BlockPos p, std::uint32_t raw) {
                level.blocks.emplace_back(p, raw);
                return true;
            });
        return {};
    }
    if (!extra && !structures) return {};
    // Skip interior air once, even when a single floor is near max Y.
    std::vector<std::pair<std::int32_t, std::uint32_t>> solid;
    for (std::size_t i = 0; i < rows_.size(); ++i)
        if (!rows_[i].is_air()) solid.emplace_back(min_y_ + static_cast<std::int32_t>(i), rows_[i].raw());
    level.blocks.reserve(level.blocks.size() + extra);
    for (const auto& record : records) {
        const auto origin = contracts::chunk_origin(record.pos);
        if (structures) {
            if (const auto at = structures->find(record.pos); at != structures->end()) {
                const auto& devices = at->second.objects;
                if (!devices.empty()) {
                    if (!orders) return std::unexpected("missing structure device order");
                    const auto group = orders->find({dimension_,record.pos});
                    if (group == orders->end() || group->second.size() != devices.size())
                        return std::unexpected("different regenerated structure devices");
                    std::size_t i{};
                    for (const auto& [p,device] : devices) {
                        auto box = device.initial();
                        box.order = group->second[i++];
                        if (box.order >= level.next_block_entity_order)
                            return std::unexpected("invalid structure device order");
                        level.block_entities.emplace_back(p,std::move(box));
                    }
                    orders->erase(group);
                }
                const auto& edits = at->second.cells;
                auto next = edits.begin();
                const auto emit = [&] {
                    if (!next->second.is_air()) level.blocks.emplace_back(next->first, next->second.raw());
                    ++next;
                };
                for (std::int32_t x = 0; x < 16; ++x) for (const auto& [y, raw] : solid)
                    for (std::int32_t z = 0; z < 16; ++z) {
                        const contracts::BlockPos pos{origin.x + x, y, origin.z + z};
                        while (next != edits.end() && next->first < pos) emit();
                        if (next != edits.end() && next->first == pos) emit();
                        else level.blocks.emplace_back(pos, raw);
                    }
                while (next != edits.end()) emit();
                continue;
            }
        }
        const auto local_tree = grove_ ? grove_->generator.column(record.pos) : gameplay::FlatDecorations{};
        if (grove_ && local_tree.size() > grove_->bound) return std::unexpected("inconsistent grove bound");
        const auto& pattern = grove_ ? local_tree : tree_;
        auto decoration = pattern.begin();
        for (std::int32_t x = 0; x < 16; ++x) {
            for (const auto& [y, raw] : solid)
                for (std::int32_t z = 0; z < 16; ++z)
                    level.blocks.emplace_back(contracts::BlockPos{origin.x + x, y, origin.z + z}, raw);
            // Decorations follow the solid rows at each local X. The
            // resulting (X,Y,Z) order is identical to ordinary terrain.
            while (decoration != pattern.end() && decoration->first.x == x) {
                const auto& [p, block] = *decoration++;
                level.blocks.emplace_back(contracts::BlockPos{origin.x + p.x, p.y, origin.z + p.z}, block.raw());
            }
        }
    }
    if (leaves)
        return restore_leaves(level, first, min_y_ + static_cast<int>(rows_.size()), *leaves,
                              grove_ ? grove_->covered_leaf_target : 0);
    return {};
}

} // namespace circuit::storage::detail

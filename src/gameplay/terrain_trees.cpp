// SPDX-License-Identifier: AGPL-3.0-only
#include "flat_tree.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/decoration_random.hpp>
#include <circuit/gameplay/tree_selector.hpp>
#include <circuit/gameplay/random_sequence.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <array>
#include <mutex>
#include <optional>
#include <utility>

namespace circuit::gameplay {

// A feature samples only the original ground, never the simulation. A
// column owns its clipped result even if its neighbors have not loaded.
class TerrainTrees {
    using Cells = Terrain::Cells;
    using Chunk = contracts::ChunkPos;
    using Heights = std::array<std::uint16_t, 256>;
    struct Surface {
        Cells cells;
        Heights top{}, floor{};
        Terrain::MaterialId cave_air{};
        bool empty(Terrain::MaterialId id) const { return !id || id == cave_air; }
        std::vector<std::bitset<256>> allowed;
        int start(int xz) const {
            int y = static_cast<int>(cells.size() / 256);
            while (y && empty(cells[(y - 1) * 256 + xz])) --y;
            return y;
        }
    };
    using Tile = std::shared_ptr<const Surface>;
    struct CacheEntry {
        Chunk pos{};
        Tile cells;
    };
    Terrain::Handle ground_;
    using Kind = TreeSelector::Kind;
public:
    struct Species {
        FlatGrove grove;
        std::array<Terrain::MaterialId, 8> slots, wet;
        BlockState log;
        TreeSoil soil;
        float chance;
        bool ocean_floor;
    };
    struct Placement {
        std::size_t first, count;
        std::optional<Kind> selector;
        Terrain::TreeMask mask;
        std::optional<std::int32_t> max_water_depth;
        bool ocean_floor, require_sapling, filter_children;

        std::size_t choose(RandomSequence& sequence, const std::vector<Species>& species) const {
            if (!selector) return first;
            if (*selector == Kind::uniform)
                return first + decoration::draw(sequence, static_cast<std::uint32_t>(count));
            if (*selector == Kind::either) return first + (decoration::draw(sequence, 2) ? 0 : 1);
            for (auto i = first; i + 1 < first + count; ++i)
                if (sequence.next_float() < species[i].chance) return i;
            return first + count - 1;
        }
    };
private:
    std::vector<Species> species_;
    std::vector<Placement> placements_;
    bool sample_roots_{}, sample_floor_{}, check_depth_{};
    std::bitset<Terrain::material_limit> fluids_, water_, plantable_, retain_;
    int height_, base_;
    Terrain::MaterialId dirt_, cave_air_{};
    std::size_t attempts_{};

    // Nearby roots repeatedly inspect the same noise columns. Keep one
    // 4x4 window of immutable *undecorated* samples shared with checkpoint
    // preparation. A cache miss never holds a lock while evaluating noise.
    mutable std::array<CacheEntry, 16> cache_{};
    mutable std::mutex mutex_;

    static bool inside(Chunk pos) {
        constexpr auto limit = contracts::world_border / 16;
        return pos.x >= -limit && pos.x < limit && pos.z >= -limit && pos.z < limit;
    }
    Tile terrain(Chunk pos) const {
        auto& entry = cache_[(pos.z & 3) * 4 + (pos.x & 3)];
        {
            const std::lock_guard lock(mutex_);
            if (entry.cells && entry.pos == pos) return entry.cells;
        }
        auto cells = std::make_shared<Surface>();
        cells->cells = ground_->column(pos);
        cells->cave_air = cave_air_;
        if (sample_roots_) {
            for (int i = 0; i < 256; ++i) {
                const int h = cells->start(i);
                if (!h || h == height_) continue;
                cells->top[i] = static_cast<std::uint16_t>(h);
                if (!sample_floor_) continue;
                // Source fluids are the only nonempty nonsolid materials
                // in an undecorated terrain palette.
                int floor = h;
                while (floor) {
                    const auto block = cells->cells[(floor - 1) * 256 + i];
                    if (!cells->empty(block) && !fluids_[block]) break;
                    --floor;
                }
                cells->floor[i] = static_cast<std::uint16_t>(floor);
            }
            cells->allowed.reserve(placements_.size());
            for (const auto& placement : placements_) {
                const auto& roots = placement.ocean_floor ? cells->floor : cells->top;
                auto& mask = cells->allowed.emplace_back();
                for (int i = 0; i < 256; ++i) {
                    const int y = roots[i];
                    mask.set(i, y && (!placement.require_sapling || plantable_[cells->cells[(y - 1) * 256 + i]]));
                }
                if (placement.mask) mask &= placement.mask(pos, roots);
            }
        }
        const std::lock_guard lock(mutex_);
        entry = {pos, cells};
        return cells;
    }

    // An earlier crown can raise the floor for later water-depth filters
    // in this source column. The placement heightmaps remain unchanged.
    void cover(const Surface& origin, const Species& species, const FlatGrove::Site& site,
               int y, Heights& raised) const {
        const auto& grove = species.grove;
        for (const auto& part : grove.variants_[site.variant]) {
            for (const auto& [cell, state] : part) {
                const int x = site.x + (cell.x < 8 ? cell.x : cell.x - 16);
                const int z = site.z + (cell.z < 8 ? cell.z : cell.z - 16);
                if (x < 0 || z < 0 || x >= 16 || z >= 16 || !grove.keeps(site, cell)) continue;
                const int index = z * 16 + x;
                const int py = y + cell.y - base_;
                if (py < raised[index]) continue;
                const auto block = origin.cells[py * 256 + index];
                if (origin.empty(block) || (species.ocean_floor && water_[block]))
                    raised[index] = static_cast<std::uint16_t>(py + 1);
            }
        }
    }

    // One neighbor in each direction covers the widest crown, its
    // clearance checks and every route shorter than seven leaf steps.
    struct Ground {
        const TerrainTrees& forest;
        Chunk center;
        std::array<Tile, 9> tiles{};

        const Surface* get(int dx, int dz) {
            auto& slot = tiles[(dz + 1) * 3 + dx + 1];
            if (!slot) {
                const Chunk pos{center.x + dx, center.z + dz};
                if (!inside(pos)) return nullptr;
                slot = forest.terrain(pos);
            }
            return slot.get();
        }
        bool solid(int x, int y, int z, bool ocean_floor) {
            const auto* tile = get((x + 16) / 16 - 1, (z + 16) / 16 - 1);
            if (!tile) return false;
            const auto id = tile->cells[y * 256 + (z & 15) * 16 + (x & 15)];
            return !tile->empty(id) && (!ocean_floor || !forest.water_[id]);
        }
        std::optional<int> root(int x, int z, int height, bool ocean_floor) {
            const auto* tile = get((x + 16) / 16 - 1, (z + 16) / 16 - 1);
            if (!tile) return {};
            const int index = (z & 15) * 16 + (x & 15);
            const int start = ocean_floor ? tile->floor[index] : tile->start(index);
            if (!start || start + height + 1 >= forest.height_ || solid(x, start, z, ocean_floor)) return {};
            // The supported two-layer clearance uses just the trunk at
            // the first block and a one-block margin on each higher row.
            for (int y = start + 1; y <= start + height + 1; ++y)
                for (int dz = -1; dz <= 1; ++dz)
                    for (int dx = -1; dx <= 1; ++dx)
                        if (solid(x + dx, y, z + dz, ocean_floor)) return {};
            return start;
        }
    };

public:
    TerrainTrees(Terrain::Handle ground, std::vector<Species> species, std::vector<Placement> placements,
                 contracts::WorldShape shape, Terrain::MaterialId dirt)
        : ground_(std::move(ground)), species_(std::move(species)), placements_(std::move(placements)),
          height_(shape.height), base_(shape.min_y + 1), dirt_(dirt) {
        for (const auto& p : placements_) {
            attempts_ += static_cast<std::size_t>(species_[p.first].grove.attempts_);
            check_depth_ |= p.max_water_depth.has_value();
            sample_floor_ |= p.ocean_floor || check_depth_;
            sample_roots_ |= p.mask || sample_floor_ || p.require_sapling || p.filter_children;
        }
        const auto palette = ground_->palette();
        for (std::size_t i = 0; i < palette.size(); ++i) {
            if (palette[i] == blocks::cave_air()) cave_air_ = static_cast<Terrain::MaterialId>(i);
            fluids_.set(i, palette[i].is(BlockType::water) || is_lava(palette[i]));
            water_.set(i, palette[i] == blocks::water_source());
            if (!palette[i].is(BlockType::other)) continue;
            const auto id = registry::block_of(palette[i].registry_state());
            if (!id) continue;
            const auto name = registry::game_name(*id);
            // Dirt-like blocks support saplings, but grass and mycelium
            // still turn into dirt under a trunk without force_dirt.
            const bool covered = name == "grass_block" || name == "mycelium";
            const bool keep = name == "dirt" || name == "coarse_dirt" || name == "rooted_dirt" ||
                              name == "podzol" || name == "moss_block" || name == "pale_moss_block" ||
                              name == "mud" || name == "muddy_mangrove_roots";
            plantable_.set(i, covered || keep || name == "farmland");
            retain_.set(i, keep);
        }
    }

    bool displaces_water(BlockState state) const {
        return std::ranges::any_of(species_, [state](const auto& s) { return s.log == state; });
    }

    bool was_water(contracts::BlockPos pos) const {
        if (!contracts::within_border(pos) || pos.y < base_ - 1 || pos.y >= base_ - 1 + height_) return false;
        const auto original = terrain(contracts::chunk_of(pos));
        const auto index = (pos.y - (base_ - 1)) * 256 + (pos.z & 15) * 16 + (pos.x & 15);
        return ground_->palette()[original->cells[index]] == blocks::water_source();
    }

    Cells column(Chunk pos) const {
        Ground ground{*this, pos};
        auto result = ground.get(0, 0)->cells;
        struct Root { int x, y, z; FlatGrove::Site site; std::uint8_t type; };
        if (!attempts_) return result;
        std::vector<Root> roots;
        roots.reserve(9 * attempts_);
        int low = height_, high = 0;
        constexpr int radius = 3, reach = 6;
        constexpr auto near = [](int n) { return n >= -radius - reach && n < 16 + radius + reach; };
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const Chunk source{pos.x + dx, pos.z + dz};
                if (!inside(source)) continue;
                const Surface* origin = nullptr;
                Heights raised{};
                Ground local{*this, source};
                for (unsigned n = 0; n < placements_.size(); ++n) {
                    const auto& p = placements_[n];
                    const auto& placement = species_[p.first].grove;
                    auto sequence = placement.stream(source.x, source.z, n);
                    const auto count = placement.draw_count(sequence);
                    if (!count) continue;
                    if (sample_roots_ && !origin) origin = ground.get(dx, dz);
                    if (origin && origin->allowed[n].none()) continue;
                    for (int attempt = 0; attempt < count; ++attempt) {
                        auto site = placement.draw_position(sequence);
                        if (site.absent) continue;
                        // A failed placement consumes no selector, height or crown draws.
                        const auto index = site.z * 16 + site.x;
                        if (origin && !origin->allowed[n][index]) continue;
                        if (p.max_water_depth && origin->top[index] - std::max(origin->floor[index], raised[index]) >
                            *p.max_water_depth) continue;
                        const auto type = static_cast<std::uint8_t>(p.choose(sequence, species_));
                        const auto& species = species_[type];
                        if (p.filter_children && species.soil.require_sapling) {
                            const auto root = p.ocean_floor ? origin->floor[index] : origin->top[index];
                            if (!root || !plantable_[origin->cells[(root - 1) * 256 + index]]) continue;
                        }
                        const auto& grove = species.grove;
                        grove.draw_shape(sequence, site);
                        const int x = 16 * dx + site.x, z = 16 * dz + site.z;
                        const bool clipped = !near(x) || !near(z);
                        const bool affects_next = check_depth_ && (attempt + 1 < count || n + 1 < placements_.size());
                        if (clipped && !affects_next) continue;
                        const int height = grove.base_ + static_cast<int>(site.variant);
                        // Replay off-screen crowns if a later depth test can see them.
                        const auto y = clipped ? local.root(site.x, site.z, height, p.ocean_floor)
                                               : ground.root(x, z, height, p.ocean_floor);
                        if (!y) continue;
                        if (affects_next) cover(*origin, species, site, *y, raised);
                        if (clipped) continue;
                        roots.push_back({x, *y, z, site, type});
                        low = std::min(low, *y);
                        high = std::max(high, *y + height);
                        if (!dx && !dz) {
                            auto& below = result[(*y - 1) * 256 + z * 16 + x];
                            if (species.soil.force_dirt || !retain_[below]) below = dirt_;
                        }
                    }
                }
            }
        }
        if (roots.empty()) return result;

        constexpr int margin = reach + 1, width = 16 + margin * 2, layer = width * width;
        constexpr std::uint8_t leaf = 7, air = 255;
        std::vector<std::uint8_t> grid((high - low + 3) * layer, air);
        std::vector<int> queue;
        queue.reserve(256);
        // Distance propagates through leaves of all species. Keep the
        // material at each cell separate from the walk's distance label.
        std::vector<std::uint8_t> owner;
        if (species_.size() > 1) owner.resize(grid.size());
        for (const auto& [x, y, z, site, type] : roots) {
            const auto& species = species_[type];
            const auto& grove = species.grove;
            for (const auto& part : grove.variants_[site.variant]) {
                for (const auto& [cell, state] : part) {
                    if (!grove.keeps(site, cell)) continue;
                    const int px = x + (cell.x < 8 ? cell.x : cell.x - 16);
                    const int pz = z + (cell.z < 8 ? cell.z : cell.z - 16);
                    const int py = y + cell.y - base_;
                    if (px < -reach || px >= 16 + reach || pz < -reach || pz >= 16 + reach ||
                        ground.solid(px, py, pz, species.ocean_floor)) continue;
                    const int at = (py - low + 1) * layer + (pz + margin) * width + px + margin;
                    // The first trunk wins a shared cell. Later crowns
                    // replace earlier foliage but never overwrite a log.
                    if (!grid[at]) continue;
                    if (state == species.log) {
                        grid[at] = 0;
                        queue.push_back(at);
                    } else grid[at] = leaf;
                    if (!owner.empty()) owner[at] = type;
                }
            }
        }
        for (std::size_t head = 0; head < queue.size(); ++head) {
            const int at = queue[head];
            const auto next = grid[at] + 1;
            if (next >= leaf) continue;
            for (int delta : {-layer, layer, -width, width, -1, 1}) {
                auto& distance = grid[at + delta];
                if (distance != leaf) continue;
                distance = static_cast<std::uint8_t>(next);
                queue.push_back(at + delta);
            }
        }
        for (int y = low; y <= high; ++y) {
            for (int z = 0; z < 16; ++z) {
                const int first = (y - low + 1) * layer + (z + margin) * width + margin;
                for (int x = 0; x < 16; ++x) {
                    const auto distance = grid[first + x];
                    if (distance == air) continue;
                    auto& material = result[y * 256 + z * 16 + x];
                    const auto& tree = species_[owner.empty() ? 0 : owner[first + x]];
                    material = water_[material] ? tree.wet[distance] : tree.slots[distance];
                }
            }
        }
        return result;
    }
};

std::expected<Terrain::Handle, std::string> Terrain::with_trees(
    const contracts::VersionBundle& bundle, Handle ground, const FlatTree& tree, TreeMask mask,
    std::optional<std::int32_t> max_water_depth, bool ocean_floor, TreeSoil soil_rules,
    const TreeSelector* selection) {
    const TreeLayer layer{tree, std::move(mask), max_water_depth, ocean_floor, soil_rules,
                          selection ? std::optional{*selection} : std::nullopt};
    return with_forest(bundle, std::move(ground), std::span{&layer, 1});
}

std::expected<Terrain::Handle, std::string> Terrain::with_forest(
    const contracts::VersionBundle& bundle, Handle ground, std::span<const TreeLayer> layers) {
    if (!ground || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        !ground->matches(bundle, ground->seed_) || ground->trees_ || ground->structures_)
        return std::unexpected("tree features require an undecorated v15 terrain source");
    if (layers.empty() || layers.size() > 64) return std::unexpected("invalid vegetation list length");
    const std::array soil{FlatLayer{"minecraft:dirt", 1}};
    using Kind = TreeSelector::Kind;
    const auto dirt = expand_flat_layers(bundle, soil);
    if (!dirt) return std::unexpected("unavailable tree soil");

    std::shared_ptr<Terrain> result(new Terrain);
    result->version_ = ground->version_;
    result->seed_ = ground->seed_;
    result->shape_ = ground->shape_;
    result->sea_level_ = ground->sea_level_;
    result->palette_ = ground->palette_;
    result->biomes_ = ground->biomes_;
    result->initial_spawn_chunk_ = ground->initial_spawn_chunk_;
    result->weather_ = ground->weather_;
    result->population_ = ground->population_;
    result->has_spawn_costs_ = ground->has_spawn_costs_;
    result->initial_fluids_ = ground->initial_fluids_;
    result->entity_slots_ = ground->entity_slots_;
    result->initial_blocks_ = ground->initial_blocks_;
    result->initial_entities_ = ground->initial_entities_;
    result->others_ = ground->others_;
    result->trees_ = true;
    const auto slot = [&](BlockState state) -> std::optional<MaterialId> {
        auto& palette = result->palette_;
        const auto found = std::ranges::find(palette, state);
        if (found != palette.end()) return static_cast<MaterialId>(found - palette.begin());
        if (palette.size() >= material_limit) return {};
        palette.push_back(state);
        return static_cast<MaterialId>(palette.size() - 1);
    };
    const auto base = slot(dirt->front());
    if (!base) return std::unexpected("tree palette exceeds the terrain limit");
    const bool sources = std::ranges::find(ground->palette_, gameplay::blocks::water_source()) != ground->palette_.end();
    std::vector<TerrainTrees::Species> species;
    std::vector<TerrainTrees::Placement> placements;
    placements.reserve(layers.size());
    int attempts = 0;
    const bool counted = layers.size() > 1 || layers.front().tree.attempts > 1;
    std::uint32_t covered{};
    for (const auto& layer : layers) {
        const auto& [tree, mask, max_water_depth, ocean_floor, soil_rules, selection] = layer;
        if (tree.attempts < 0 || tree.attempts > FlatTree::max_attempts - attempts)
            return std::unexpected("invalid vegetation attempt budget");
        attempts += tree.attempts;
        if (max_water_depth && *max_water_depth < 0)
            return std::unexpected("negative tree placement depth");
        const auto choices = selection ? selection->entries.size() : 1;
        if (!choices || choices > TreeSelector::max_entries || species.size() + choices > 256)
            return std::unexpected("invalid tree selector length");
        if (selection && selection->kind != Kind::ordered && selection->kind != Kind::uniform &&
            (selection->kind != Kind::either || choices != 2))
            return std::unexpected("invalid tree selector");
        const bool filtered = selection && std::ranges::any_of(selection->entries, [](const auto& s) {
            return s.soil.require_sapling;
        });
        placements.push_back({species.size(), choices, selection ? std::optional{selection->kind} : std::nullopt,
                              mask, max_water_depth, ocean_floor, soil_rules.require_sapling, filtered});
        for (std::size_t i = 0; i < choices; ++i) {
            const auto* option = selection ? &selection->entries[i] : nullptr;
            const auto& shape = option ? option->tree : tree;
            auto placed = shape;
            if (option) {
                if (!(option->chance >= 0.f && option->chance <= 1.f) ||
                    ((selection->kind != Kind::ordered || i + 1 == choices) && option->chance != 0.f))
                    return std::unexpected("invalid tree chance");
                if (shape.in_square || shape.rarity || shape.attempts != 1 || !shape.choices.empty())
                    return std::unexpected("nested tree placement modifiers");
                // Only the parent draws a count, rarity and horizontal offset.
                placed.in_square = tree.in_square;
                placed.attempts = tree.attempts;
                placed.rarity = tree.rarity;
                placed.choices = tree.choices;
            }
            auto grove = FlatGrove::compile(bundle, soil, placed, ground->seed_);
            if (!grove) return std::unexpected(grove.error());
            const auto blocks = flat_detail::tree_palette(bundle, shape);
            if (!blocks) return std::unexpected(blocks.error());
            if (counted) {
                const auto target = registry_tick_target((*blocks)[1]);
                if (!target) return std::unexpected("unknown counted leaf target");
                // A compact tick on a log does not name its former canopy.
                // Fall back to full columns when species could disagree.
                if (species.empty()) covered = target;
                else if (covered != target) covered = 0;
            }
            std::array<Terrain::MaterialId, 8> slots{};
            for (std::size_t i = 0; i < slots.size(); ++i) {
                const auto at = slot((*blocks)[i]);
                if (!at) return std::unexpected("tree palette exceeds the terrain limit");
                slots[i] = *at;
            }
            // Preserve the complete dry palette when the placement cannot
            // reach water. Spatial generation checks include its exact order.
            auto wet = slots;
            if (ocean_floor && sources) {
                const auto foliage = registry::block_of((*blocks)[1].registry_state());
                if (!foliage) return std::unexpected("missing foliage material");
                for (std::size_t i = 1; i < wet.size(); ++i) {
                    const std::array fields{registry::Property{"distance", std::to_string(i)},
                                            registry::Property{"persistent", "false"}, registry::Property{"waterlogged", "true"}};
                    const auto leaf = registry::state_of(*foliage, fields);
                    if (!leaf) return std::unexpected("tree foliage cannot retain water");
                    const auto at = slot(BlockState::registered(*leaf));
                    if (!at) return std::unexpected("waterlogged foliage exceeds the terrain limit");
                    wet[i] = *at;
                }
            }
            species.push_back({std::move(*grove), slots, wet, blocks->front(),
                               option ? option->soil : soil_rules, option ? option->chance : 0.f, ocean_floor});
        }
    }
    result->covered_leaf_target_ = covered;
    auto forest = std::make_shared<TerrainTrees>(
        std::move(ground), std::move(species), std::move(placements), bundle.world, *base);
    result->unchanged_ = {};
    result->sample_ = [forest](contracts::ChunkPos pos) { return forest->column(pos); };
    if (sources) {
        result->displaced_water_ = [forest, soil = dirt->front()](contracts::BlockPos pos, BlockState state) {
            return (state == soil || forest->displaces_water(state)) && forest->was_water(pos);
        };
    }
    return result;
}

} // namespace circuit::gameplay

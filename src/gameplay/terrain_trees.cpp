// SPDX-License-Identifier: AGPL-3.0-only
#include "flat_tree.hpp"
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
    struct Surface {
        Cells cells;
        std::bitset<256> allowed;
        int start(int xz) const {
            int y = static_cast<int>(cells.size() / 256);
            while (y && !cells[(y - 1) * 256 + xz]) --y;
            return y;
        }
    };
    using Tile = std::shared_ptr<const Surface>;
    struct CacheEntry {
        Chunk pos{};
        Tile cells;
    };
    Terrain::Handle ground_;
    FlatGrove grove_;
    Terrain::TreeMask mask_;
    int height_, base_;
    std::array<std::uint8_t, 8> slots_;
    std::uint8_t dirt_;
    BlockState log_;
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
        if (mask_) {
            std::array<std::uint16_t, 256> heights{};
            for (int i = 0; i < 256; ++i) {
                const auto h = cells->start(i);
                if (h < height_) heights[i] = static_cast<std::uint16_t>(h);
            }
            cells->allowed = mask_(pos, heights);
        }
        const std::lock_guard lock(mutex_);
        entry = {pos, cells};
        return cells;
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
        bool solid(int x, int y, int z) {
            const auto* tile = get((x + 16) / 16 - 1, (z + 16) / 16 - 1);
            return tile && tile->cells[y * 256 + (z & 15) * 16 + (x & 15)] != 0;
        }
        std::optional<int> root(int x, int z, int height) {
            const auto* tile = get((x + 16) / 16 - 1, (z + 16) / 16 - 1);
            if (!tile) return {};
            const int index = (z & 15) * 16 + (x & 15);
            const int start = tile->start(index);
            if (!start || start + height + 1 >= forest.height_) return {};
            // The supported two-layer clearance uses just the trunk at
            // the first block and a one-block margin on each higher row.
            for (int y = start + 1; y <= start + height + 1; ++y)
                for (int dz = -1; dz <= 1; ++dz)
                    for (int dx = -1; dx <= 1; ++dx)
                        if (solid(x + dx, y, z + dz)) return {};
            return start;
        }
    };

public:
    TerrainTrees(Terrain::Handle ground, FlatGrove grove, contracts::WorldShape shape,
                 std::array<std::uint8_t, 8> slots, std::uint8_t dirt, BlockState log, Terrain::TreeMask mask)
        : ground_(std::move(ground)), grove_(std::move(grove)), mask_(std::move(mask)), height_(shape.height),
          base_(shape.min_y + 1), slots_(slots), dirt_(dirt), log_(log) {}

    Cells column(Chunk pos) const {
        Ground ground{*this, pos};
        auto result = ground.get(0, 0)->cells;
        struct Root { int x, y, z; FlatGrove::Site site; };
        if (!grove_.attempts_) return result;
        std::vector<Root> roots;
        roots.reserve(9 * static_cast<std::size_t>(grove_.attempts_));
        int low = height_, high = 0;
        constexpr int radius = 3, reach = 6;
        constexpr auto near = [](int n) { return n >= -radius - reach && n < 16 + radius + reach; };
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                auto sequence = grove_.stream(pos.x + dx, pos.z + dz);
                const auto count = grove_.draw_count(sequence);
                for (int attempt = 0; attempt < count; ++attempt) {
                    auto site = grove_.draw_position(sequence);
                    if (site.absent) continue;
                    // The biome check is a placement modifier. A failed
                    // attempt never draws trunk height or crown corners.
                    // A valid tree draws both even if this column clips it.
                    if (mask_) {
                        const auto* origin = ground.get(dx, dz);
                        if (!origin || !origin->allowed[site.z * 16 + site.x]) continue;
                    }
                    grove_.draw_shape(sequence, site);
                    const int x = 16 * dx + site.x, z = 16 * dz + site.z;
                    if (!near(x) || !near(z)) continue;
                    const int height = grove_.base_ + static_cast<int>(site.variant);
                    const auto y = ground.root(x, z, height);
                    if (!y) continue;
                    roots.push_back({x, *y, z, site});
                    low = std::min(low, *y);
                    high = std::max(high, *y + height);
                    if (!dx && !dz) result[(*y - 1) * 256 + z * 16 + x] = dirt_;
                }
            }
        }
        if (roots.empty()) return result;

        constexpr int margin = reach + 1, width = 16 + margin * 2, layer = width * width;
        constexpr std::uint8_t leaf = 7, air = 255;
        std::vector<std::uint8_t> grid((high - low + 3) * layer, air);
        std::vector<int> queue;
        queue.reserve(256);
        for (const auto& [x, y, z, site] : roots) {
            for (const auto& part : grove_.variants_[site.variant]) {
                for (const auto& [cell, state] : part) {
                    if (!grove_.keeps(site, cell)) continue;
                    const int px = x + (cell.x < 8 ? cell.x : cell.x - 16);
                    const int pz = z + (cell.z < 8 ? cell.z : cell.z - 16);
                    const int py = y + cell.y - base_;
                    if (px < -reach || px >= 16 + reach || pz < -reach || pz >= 16 + reach ||
                        ground.solid(px, py, pz)) continue;
                    const int at = (py - low + 1) * layer + (pz + margin) * width + px + margin;
                    // Competing crowns agree on the species. A trunk
                    // wins over foliage whichever root was visited first.
                    if (state == log_ && grid[at] != 0) {
                        grid[at] = 0;
                        queue.push_back(at);
                    } else if (grid[at] == air) grid[at] = leaf;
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
                    if (distance != air) result[y * 256 + z * 16 + x] = slots_[distance];
                }
            }
        }
        return result;
    }
};

std::expected<Terrain::Handle, std::string> Terrain::with_trees(
    const contracts::VersionBundle& bundle, Handle ground, const FlatTree& tree, TreeMask mask) {
    if (!ground || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        !ground->matches(bundle, ground->seed_) || ground->trees_)
        return std::unexpected("tree features require an undecorated v15 terrain source");
    for (auto block : ground->palette())
        if (block.is(BlockType::water) || is_lava(block))
            return std::unexpected("tree features require dry terrain");

    const std::array soil{FlatLayer{"minecraft:dirt", 1}};
    auto grove = FlatGrove::compile(bundle, soil, tree, ground->seed_);
    if (!grove) return std::unexpected(grove.error());
    const auto blocks = flat_detail::tree_palette(bundle, tree);
    const auto dirt = expand_flat_layers(bundle, soil);
    if (!blocks || !dirt) return std::unexpected("unavailable tree palette");

    std::shared_ptr<Terrain> result(new Terrain);
    result->version_ = ground->version_;
    result->seed_ = ground->seed_;
    result->shape_ = ground->shape_;
    result->palette_ = ground->palette_;
    result->biomes_ = ground->biomes_;
    result->trees_ = true;
    if (tree.attempts > 1) {
        result->covered_leaf_target_ = registry_tick_target((*blocks)[1]);
        if (!result->covered_leaf_target_) return std::unexpected("unknown counted leaf target");
    }
    const auto slot = [&](BlockState state) -> std::optional<std::uint8_t> {
        auto& palette = result->palette_;
        const auto found = std::ranges::find(palette, state);
        if (found != palette.end()) return static_cast<std::uint8_t>(found - palette.begin());
        if (palette.size() >= 256) return {};
        palette.push_back(state);
        return static_cast<std::uint8_t>(palette.size() - 1);
    };
    const auto base = slot(dirt->front());
    if (!base) return std::unexpected("tree palette exceeds the terrain limit");
    std::array<std::uint8_t, 8> slots{};
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const auto at = slot((*blocks)[i]);
        if (!at) return std::unexpected("tree palette exceeds the terrain limit");
        slots[i] = *at;
    }
    result->sample_ = [forest = std::make_shared<TerrainTrees>(
        std::move(ground), std::move(*grove), bundle.world, slots, *base, blocks->front(), std::move(mask))](contracts::ChunkPos pos) {
        return forest->column(pos);
    };
    return result;
}

} // namespace circuit::gameplay

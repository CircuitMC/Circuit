// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_overlay.hpp"
#include "generation_guard.hpp"
#include "structure_hut.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <mutex>
#include <set>
#include <stdexcept>

namespace circuit::server {
namespace {
using contracts::ChunkPos;
using gameplay::BlockState;
using gameplay::Terrain;

struct Edit {
    int cell;
    Terrain::MaterialId index;
};
using Row = std::vector<Edit>;

// A feature window can query the same column through its cell and object
// projections. Share only small immutable rows, never a loaded-world view.
class Projection {
    struct Slot {
        ChunkPos key{};
        std::shared_ptr<const Row> edits;
    };
    std::map<std::uint32_t, Terrain::MaterialId> slots_;
    StructureEdits render_;
    int bottom_;
    mutable std::mutex lock_;
    mutable std::array<Slot, 1024> memo_{};
public:
    Projection(std::span<const BlockState> palette, StructureEdits render, int bottom)
        : render_(std::move(render)), bottom_(bottom) {
        for (std::size_t i = 0; i < palette.size(); ++i)
            slots_.emplace(palette[i].raw(), static_cast<Terrain::MaterialId>(i));
    }
    std::shared_ptr<const Row> row(ChunkPos pos) const {
        auto& slot = memo_[static_cast<std::size_t>((pos.x & 31) + (pos.z & 31) * 32)];
        {
            const std::lock_guard lock(lock_);
            if (slot.edits && slot.key == pos) return slot.edits;
        }
        auto result = render_(pos);
        if (!result) throw std::invalid_argument(result.error());
        auto edits = std::make_shared<Row>();
        edits->reserve(result->writes.size());
        for (const auto& [p, value] : result->writes) {
            const auto it = slots_.find(value.raw());
            if (it == slots_.end()) throw std::invalid_argument("unregistered structure material");
            edits->push_back({(p.y - bottom_) * 256 + (p.z & 15) * 16 + (p.x & 15), it->second});
        }
        if (edits->capacity() <= 4096) {
            const std::lock_guard lock(lock_);
            slot = {pos, edits};
        }
        return edits;
    }
};
} // namespace

std::vector<BlockState> structure_palette(const Terrain& ground, const jigsaw::Catalog& catalog) {
    std::vector<BlockState> result(ground.palette().begin(), ground.palette().end());
    std::set<std::uint32_t> seen;
    for (const auto& block : result) seen.insert(block.raw());
    const auto add = [&](std::uint32_t raw) {
        if (!seen.insert(raw).second) return;
        auto state = BlockState::decode(raw);
        if (!state || state->is_unloaded() || has_block_entity(state->type()) ||
            result.size() >= Terrain::material_limit)
            throw std::invalid_argument("structure palette exceeds supported materials");
        result.push_back(*state);
    };
    // Visit in resource name and pool order. Sharing geometry cannot
    // affect palette numbers, even when addresses differ after restart.
    std::set<const PreparedTemplate*> known;
    const auto pool = [&](const jigsaw::Pool& source) {
        for (const auto& entry : source.entries) {
            if (entry.underground) continue; // Collected with its block entities in step three.
            if (entry.geometry && known.insert(entry.geometry.get()).second) entry.geometry->visit_states(add);
            if (entry.hut) for (const auto& tiles : entry.hut->tiles)
                for (const auto& tile : tiles) add(tile.state.raw());
        }
    };
    for (const auto& [id, script] : catalog.scripts) pool(*script.pool);
    for (const auto& [id, child] : catalog.pools) pool(*child);
    return result;
}

Terrain::Handle overlay_structures(const contracts::VersionBundle& version, Terrain::Handle ground,
                                    std::vector<BlockState> palette, StructureEdits render, Terrain::InitialEntities residents) {
    const auto bottom = ground->shape().min_y;
    auto projection = std::make_shared<Projection>(palette, std::move(render), bottom);
    Terrain::Sample sample = [ground, projection](ChunkPos pos) {
        auto result = ground->column(pos);
        const auto edits = projection->row(pos);
        for (const auto change : *edits) result.at(change.cell) = change.index;
        return result;
    };
    Terrain::InitialBlocks replace;
    if (ground->has_initial_blocks()) replace = [projection, bottom](ChunkPos pos, Terrain::BlockEntities& objects) {
        if (objects.empty()) return;
        const auto origin = contracts::chunk_origin(pos, bottom);
        const auto edits = projection->row(pos);
        for (const auto change : *edits)
            objects.erase(contracts::BlockPos{origin.x + change.cell % 16, origin.y + change.cell / 256,
                                              origin.z + change.cell / 16 % 16});
    };
    return guarded_features(version, std::move(ground), std::move(palette), std::move(sample),
                                  {}, std::move(replace), std::move(residents));
}
} // namespace circuit::server

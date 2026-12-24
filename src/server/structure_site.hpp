// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_program.hpp"
#include <circuit/gameplay/terrain.hpp>
#include <algorithm>
#include <mutex>
#include <stdexcept>

namespace circuit::server::jigsaw {

// Keep biome and surface samples separate. A ring search never paints a
// surface. Both small caches are private to one immutable generator.
class Sites {
    using ChunkPos = contracts::ChunkPos;
    using Terrain = gameplay::Terrain;
    template <typename Value> struct Slot {
        std::optional<ChunkPos> pos;
        Value values{};
        int asked{};
    };
    Terrain::Handle root_;
    const Terrain* ground_;
    std::string plains_{"minecraft:plains"};
    mutable std::mutex lock_;
    mutable std::array<Slot<gameplay::BiomeField::Cells>, 256> climates_{};
    mutable std::array<Slot<Terrain::StructureHeights>, 256> heights_{};

    static std::size_t index(ChunkPos pos) noexcept {
        return static_cast<unsigned>((pos.z & 15) * 16 + (pos.x & 15));
    }

public:
    Sites(Terrain::Handle root, contracts::DimensionId level, bool standalone = false)
        : root_(std::move(root)), ground_(standalone ? root_.get() : root_ ? root_->select(level) : nullptr) {
        if (!ground_ || (!ground_->biomes() && level != contracts::DimensionId::overworld))
            throw std::invalid_argument("missing spatial structure dimension or biome source");
    }
    const Terrain* terrain() const noexcept { return ground_; }
    std::span<const std::string> palette() const noexcept {
        const auto& field = ground_->biomes();
        return field ? field->palette() : std::span{&plains_, 1};
    }
    [[nodiscard]] bool fixed() const noexcept { return palette().size() == 1; }
    std::string_view biome(int qx, int qy, int qz) const {
        const auto& source = ground_->biomes();
        if (!source) return plains_;
        if (source->palette().size() == 1) return source->palette().front();
        const ChunkPos pos{qx >> 2, qz >> 2};
        constexpr auto limit = contracts::world_border / 16;
        if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
            throw std::invalid_argument("structure biome outside world");
        const auto shape = ground_->shape();
        const auto y = std::clamp(qy - (shape.min_y >> 2), 0, (shape.height >> 2) - 1);
        const auto offset = static_cast<std::size_t>(y * 16 + (qz & 3) * 4 + (qx & 3));
        const std::lock_guard guard(lock_);
        auto& slot = climates_[index(pos)];
        if (slot.pos != pos) slot = {pos, {}, 0};
        // A search over a wide area reads a cell or two of each column.
        if (slot.values.empty() && ++slot.asked <= 32) return source->palette()[source->cell(pos, offset)];
        if (slot.values.empty()) slot.values = source->column(pos);
        return source->palette()[slot.values[offset]];
    }
    // Whether any height above this point can have a biome of the structure. A
    // search visits thousands of sites, and a surface costs far more than this.
    bool possible(const gameplay::StructureSet::Member& entry, int x, int z) const {
        const auto names = palette();
        constexpr auto limit = (contracts::world_border / 16) * 16;
        if (names.size() == 1) return entry.allows(names.front());
        if (x < -limit || x >= limit || z < -limit || z >= limit) return true;
        const auto found = ground_->biomes()->tower(x & ~3, z & ~3);
        if (!found) return true;
        for (std::size_t i = 0; i < names.size(); ++i) if (found->test(i) && entry.allows(names[i])) return true;
        return false;
    }
    int surface(int x, int z) const {
        const ChunkPos pos{x >> 4, z >> 4};
        const std::lock_guard guard(lock_);
        auto& slot = heights_[index(pos)];
        if (slot.pos != pos) {
            slot.values = ground_->structure_survey()(pos);
            slot.pos = pos;
        }
        return slot.values[(z & 15) * 16 + (x & 15)];
    }
    std::optional<int> origin(const gameplay::StructureSet::Member& entry, const Root& root, int x, int z) const {
        constexpr auto limit = (contracts::world_border / 16) * 16;
        if (x < -limit || x >= limit || z < -limit || z >= limit) return {};
        if (root.projected && !possible(entry, x, z)) return {};
        const auto y = root.height + (root.projected ? surface(x, z) : 0);
        if (!entry.allows(biome(x >> 2, (y + 1) >> 2, z >> 2))) return {};
        return y;
    }
};

} // namespace circuit::server::jigsaw

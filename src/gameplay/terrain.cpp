// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/flat.hpp>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

namespace circuit::gameplay {

std::expected<Terrain::Handle, std::string> Terrain::create(
    const contracts::VersionBundle& bundle, std::uint64_t seed,
    std::span<const std::string> materials, Sample sample, BiomeField::Handle biomes) {
    if (biomes && !biomes->matches(bundle, seed))
        return std::unexpected("biome source differs from the terrain seed or release");
    if (!sample || materials.empty() || materials.size() > 255 ||
        bundle.world.height <= 0 || bundle.world.height > 384 ||
        bundle.world.height % 16 || bundle.world.min_y % 16)
        return std::unexpected("invalid overworld terrain definition");
    std::shared_ptr<Terrain> result(new Terrain);
    result->version_ = bundle.id;
    result->seed_ = seed;
    result->shape_ = bundle.world;
    result->palette_.push_back(blocks::air());
    for (const auto& name : materials) {
        // A noise generator can supply source fluids directly. Its solid
        // materials still follow the more restrictive flat layer contract.
        BlockState state;
        if (name == "minecraft:water") state = blocks::water_source();
        else if (name == "minecraft:lava") state = lava_source();
        else {
            const std::array layer{FlatLayer{name, 1}};
            const auto expanded = expand_flat_layers(bundle, layer);
            if (!expanded || expanded->size() != 1)
                return std::unexpected("invalid terrain material");
            state = expanded->front();
        }
        if (state.is_air() || std::ranges::find(result->palette_, state) != result->palette_.end())
            return std::unexpected("invalid or repeated terrain material");
        result->palette_.push_back(state);
    }
    result->sample_ = std::move(sample);
    result->biomes_ = std::move(biomes);
    return result;
}

bool Terrain::matches(const contracts::VersionBundle& bundle, std::uint64_t seed) const noexcept {
    return seed == seed_ && version_ == bundle.id &&
           shape_.min_y == bundle.world.min_y && shape_.height == bundle.world.height;
}

Terrain::Cells Terrain::column(contracts::ChunkPos pos, FluidUpdates* pending) const {
    constexpr auto limit = contracts::world_border / 16;
    if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
        throw std::out_of_range("terrain outside the overworld border");
    if (pending) pending->clear();
    auto cells = contacts_ ? contacts_(pos, pending) : sample_(pos);
    if (cells.size() != static_cast<std::size_t>(shape_.height) * 256 ||
        std::ranges::max(cells) >= palette_.size())
        throw std::invalid_argument("invalid terrain column");
    return cells;
}

} // namespace circuit::gameplay

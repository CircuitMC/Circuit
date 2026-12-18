// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/biomes.hpp>
#include <algorithm>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace circuit::gameplay {

std::expected<BiomeField::Handle, std::string> BiomeField::create(
    const contracts::VersionBundle& bundle, std::uint64_t seed, std::span<const std::string> names, Sample sample) {
    if (!sample || names.empty() || names.size() > 256 ||
        bundle.world.height <= 0 || bundle.world.height > 384 ||
        bundle.world.height % 16 || bundle.world.min_y % 16)
        return std::unexpected("invalid overworld biome source");
    std::shared_ptr<BiomeField> field(new BiomeField);
    field->version_ = bundle.id;
    field->seed_ = seed;
    field->shape_ = bundle.world;
    constexpr std::string_view prefix = "minecraft:";
    for (const auto& name : names) {
        if (!name.starts_with(prefix) || name.size() <= prefix.size() || name.size() > 64 ||
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_", prefix.size()) != name.npos ||
            std::ranges::find(field->names_, name) != field->names_.end())
            return std::unexpected("invalid or repeated biome name");
        field->names_.push_back(name);
    }
    field->sample_ = std::move(sample);
    return field;
}

bool BiomeField::matches(const contracts::VersionBundle& bundle, std::uint64_t seed) const noexcept {
    return seed == seed_ && version_ == bundle.id &&
           shape_.height == bundle.world.height && shape_.min_y == bundle.world.min_y;
}

BiomeField::Cells BiomeField::column(contracts::ChunkPos pos) const {
    constexpr auto limit = contracts::world_border / 16;
    if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
        throw std::out_of_range("biome column outside the overworld border");
    auto cells = sample_(pos);
    if (cells.size() != static_cast<std::size_t>(shape_.height) * 4 || std::ranges::max(cells) >= names_.size())
        throw std::invalid_argument("invalid biome column");
    return cells;
}

} // namespace circuit::gameplay

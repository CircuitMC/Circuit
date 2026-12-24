// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/biomes.hpp>
#include <algorithm>
#include <map>
#include <array>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace circuit::gameplay {

std::expected<BiomeField::Handle, std::string> BiomeField::create(
    const contracts::VersionBundle& bundle, std::uint64_t seed, std::span<const std::string> names, Sample sample,
    ClimateTies ties, Point point, Tower tower) {
    if ((ties != ClimateTies::declaration && ties != ClimateTies::column) ||
        !sample || names.empty() || names.size() > 256 ||
        bundle.world.height <= 0 || bundle.world.height > 384 ||
        bundle.world.height % 16 || bundle.world.min_y % 16)
        return std::unexpected("invalid overworld biome source");
    std::shared_ptr<BiomeField> field(new BiomeField);
    field->version_ = bundle.id;
    field->seed_ = seed;
    field->ties_ = ties;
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
    field->point_ = std::move(point);
    field->tower_ = std::move(tower);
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

std::uint8_t BiomeField::cell(contracts::ChunkPos pos, std::size_t index) const {
    constexpr auto edge = contracts::world_border / 16;
    if (pos.x < -edge || pos.x >= edge || pos.z < -edge || pos.z >= edge ||
        index >= static_cast<std::size_t>(shape_.height) * 4)
        throw std::out_of_range("biome cell outside its field");
    if (point_) {
        const auto i = static_cast<int>(index);
        const contracts::BlockPos at{pos.x * 16 + 4 * (i % 4), shape_.min_y + 4 * (i / 16),
                                      pos.z * 16 + 4 * (i / 4 % 4)};
        if (const auto slot = point_(at)) {
            if (*slot >= names_.size()) throw std::invalid_argument("invalid biome cell");
            return *slot;
        }
    }
    return column(pos)[index];
}

std::size_t ColumnBiomes::cell_count(contracts::DimensionId dimension) noexcept {
    // Both supported editions have 24 overworld sections and 16
    // sections in the Nether and End, each with 64 quart cells.
    return (dimension == contracts::DimensionId::overworld ? 24u : 16u) * 64u;
}

std::expected<ColumnBiomes, std::string> ColumnBiomes::create(
    contracts::DimensionId dimension, std::vector<std::string> palette, BiomeField::Cells cells) {
    if (!contracts::valid_dimension(static_cast<std::uint8_t>(dimension)) ||
        palette.empty() || palette.size() > 256 || !std::ranges::is_sorted(palette) ||
        std::ranges::adjacent_find(palette) != palette.end() ||
        cells.size() != (palette.size() == 1 ? 0 : cell_count(dimension)))
        return std::unexpected("invalid saved biome column");
    constexpr std::string_view prefix = "minecraft:";
    for (const auto& name : palette)
        if (!name.starts_with(prefix) || name.size() <= prefix.size() || name.size() > 64 ||
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_", prefix.size()) != name.npos)
            return std::unexpected("invalid saved biome name");
    if (!cells.empty()) {
        std::array<bool, 256> used{};
        for (const auto index : cells) {
            if (index >= palette.size()) return std::unexpected("invalid saved biome index");
            used[index] = true;
        }
        if (std::ranges::count(used, true) != static_cast<std::ptrdiff_t>(palette.size()))
            return std::unexpected("unused saved biome");
    }
    ColumnBiomes result;
    result.data_ = std::make_shared<const Data>(dimension, std::move(palette), std::move(cells));
    return result;
}

std::expected<ColumnBiomes, std::string> ColumnBiomes::collect(
    contracts::DimensionId dimension, std::span<const std::string> names, std::span<const std::uint8_t> cells) {
    if (names.empty()) return std::unexpected("invalid saved biome column");
    if (cells.empty()) return create(dimension, {names.front()}, {});
    std::map<std::string_view, std::uint8_t> order;
    for (const auto cell : cells) {
        if (cell >= names.size()) return std::unexpected("invalid saved biome index");
        order.emplace(names[cell], std::uint8_t{});
    }
    std::vector<std::string> palette;
    for (auto& [name, index] : order) {
        index = static_cast<std::uint8_t>(palette.size());
        palette.emplace_back(name);
    }
    if (palette.size() == 1) return create(dimension, std::move(palette), {});
    std::vector<std::uint8_t> remap(names.size());
    for (std::size_t i = 0; i < names.size(); ++i)
        if (const auto found = order.find(names[i]); found != order.end()) remap[i] = found->second;
    BiomeField::Cells packed(cells.size());
    std::ranges::transform(cells, packed.begin(), [&](auto cell) { return remap[cell]; });
    return create(dimension, std::move(palette), std::move(packed));
}

bool ColumnBiomes::accepts(contracts::DimensionId dimension) const noexcept {
    return !data_ || dimension == data_->dimension;
}

std::span<const std::string> ColumnBiomes::palette() const noexcept {
    if (!data_) return {};
    return data_->names;
}

std::span<const std::uint8_t> ColumnBiomes::cells() const noexcept {
    if (!data_) return {};
    return data_->indices;
}

bool ColumnBiomes::operator==(const ColumnBiomes& other) const noexcept {
    return data_ == other.data_ || (data_ && other.data_ && *data_ == *other.data_);
}

} // namespace circuit::gameplay

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/version.hpp>
#include <array>
#include <bitset>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay {

// An older world resolves all equal-distance climate samples in declaration
// order. A column-local preference must never leak across chunk boundaries.
enum class ClimateTies : std::uint8_t { declaration, column };

// Immutable biome source for one dimension. Entries are local palette indices, not
// network identifiers. One cell covers 4 by 4 by 4 blocks. Each section
// holds 64 cells in Y, Z, X order, from the bottom of the column upwards.
class BiomeField {
public:
    using Cells = std::vector<std::uint8_t>;
    using Sample = std::function<Cells(contracts::ChunkPos)>;
    // A point query may decline when a tied cell needs column history.
    using Point = std::function<std::optional<std::uint8_t>(contracts::BlockPos)>;
    // A bound on the biomes at any height of one column of cells. It may name
    // too many and declines when the source cannot tell without the cells.
    using Slots = std::bitset<256>;
    using Tower = std::function<std::optional<Slots>(int x, int z)>;
    using Handle = std::shared_ptr<const BiomeField>;

    // The caller resolves every name against the selected release.
    [[nodiscard]] static std::expected<Handle, std::string> create(
        const contracts::VersionBundle& bundle, std::uint64_t seed, std::span<const std::string> names, Sample sample,
        ClimateTies ties = ClimateTies::declaration, Point point = {}, Tower tower = {});
    [[nodiscard]] bool matches(const contracts::VersionBundle& bundle, std::uint64_t seed) const noexcept;
    [[nodiscard]] std::span<const std::string> palette() const noexcept { return names_; }
    [[nodiscard]] std::string_view release() const noexcept { return version_; }
    [[nodiscard]] ClimateTies climate_ties() const noexcept { return ties_; }
    [[nodiscard]] Cells column(contracts::ChunkPos pos) const;
    [[nodiscard]] std::uint8_t cell(contracts::ChunkPos pos, std::size_t index) const;
    [[nodiscard]] std::optional<Slots> tower(int x, int z) const { return tower_ ? tower_(x, z) : std::nullopt; }
    // A missing dimension keeps its own vanilla fallback. Do not use the
    // primary field at the same coordinates in a different dimension.
    [[nodiscard]] static Handle select(const Handle& root, contracts::DimensionId level) noexcept {
        if (!root || !contracts::valid_dimension(static_cast<std::uint8_t>(level))) return {};
        if (level == contracts::DimensionId::overworld) return root;
        return root->others_[static_cast<std::size_t>(level) - 1];
    }

private:
    friend class Terrain;
    std::array<Handle, contracts::dimension_count - 1> others_;
    BiomeField() = default;
    std::string version_;
    std::uint64_t seed_{};
    contracts::WorldShape shape_{};
    std::vector<std::string> names_;
    Sample sample_;
    Point point_;
    Tower tower_;
    ClimateTies ties_{};
};

// An imported column may differ from the configured source. Share its
// immutable palette across snapshots and lifecycle changes. An empty
// handle means the column can use the configured biome source. A
// one-entry palette needs no array of zeros.
class ColumnBiomes {
public:
    [[nodiscard]] static std::expected<ColumnBiomes, std::string> create(
        contracts::DimensionId dimension, std::vector<std::string> palette, BiomeField::Cells cells);
    // The same image from any palette: names in any order, repeated or
    // unused. No cells means the first name fills the column.
    [[nodiscard]] static std::expected<ColumnBiomes, std::string> collect(
        contracts::DimensionId dimension, std::span<const std::string> names, std::span<const std::uint8_t> cells);
    [[nodiscard]] static std::size_t cell_count(contracts::DimensionId dimension) noexcept;
    [[nodiscard]] explicit operator bool() const noexcept { return bool(data_); }
    [[nodiscard]] bool accepts(contracts::DimensionId dimension) const noexcept;
    [[nodiscard]] std::span<const std::string> palette() const noexcept;
    [[nodiscard]] std::span<const std::uint8_t> cells() const noexcept;
    [[nodiscard]] bool operator==(const ColumnBiomes& other) const noexcept;

private:
    struct Data {
        contracts::DimensionId dimension;
        std::vector<std::string> names;
        BiomeField::Cells indices;
        bool operator==(const Data&) const = default;
    };
    std::shared_ptr<const Data> data_;
};

} // namespace circuit::gameplay

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "columns.hpp"
#include <algorithm>
#include <array>
#include <circuit/protocol/codec.hpp>

namespace circuit::storage::detail {

// Versions 8, 10 and 11 supplement a tree profile with the observed canopy
// and pending block updates. Absent leaves are explicit air, never inferred.
// Version 13 also preserves the exact pending source fluid queue of a
// spatial generator, with or without trees. A fluid tick never edits a cell.
struct LeafOverlay {
    static constexpr std::size_t limit = std::size_t{1} << 18;
    decltype(gameplay::LevelDump::blocks) blocks;
    decltype(gameplay::LevelDump::ticks) ticks;
    std::vector<contracts::BlockPos> missing;
    // At least one change is in a column with no scheduled jobs.
    bool settled{};

    [[nodiscard]] bool has_fluids() const {
        return std::ranges::any_of(ticks, [](const auto& e) { return e.list == contracts::TickList::fluid; });
    }
};

// Generations 3 through 6 are self-contained. Version 7 additionally
// requires the original pack, and authenticates each reconstructed field
// against the column digest stored in the index. Version 9 also binds
// the biome palette and all 64 quart samples in each section.
class FlatRows {
public:
    static std::expected<FlatRows, std::string> resolve(const Checkpoint&, const FlatColumns&);
    enum class Kind : std::uint8_t { rows = 3, platform = 4, tree = 5, grove = 6, spatial = 7, biomes = 9 };
    static std::expected<FlatRows, std::string> read(protocol::Reader&, const Checkpoint&, Kind kind = Kind::rows,
                                                     const TerrainLoader& terrain = {});
    [[nodiscard]] Kind kind() const noexcept {
        if (terrain_) return terrain_->biomes() ? Kind::biomes : Kind::spatial;
        if (platform_) return Kind::platform;
        if (grove_) return Kind::grove;
        return tree_.empty() ? Kind::rows : Kind::tree;
    }
    void write(protocol::Writer&, std::span<const std::string> digests = {}) const;

    static constexpr std::size_t max_records = std::size_t{1} << 18;
    [[nodiscard]] static bool valid_empty(const gameplay::LevelDump::Chunk&, contracts::Tick now);
    [[nodiscard]] bool ordered(const gameplay::LevelDump& level) const;
    [[nodiscard]] bool matches(const gameplay::LevelDump& column, std::size_t count,
                               std::string* digest = nullptr, LeafOverlay* leaves = nullptr) const;
    Status restore(gameplay::LevelDump& level, const std::vector<gameplay::LevelDump::Chunk>& records,
                   ColumnIndex& owners, const LeafOverlay* leaves = nullptr) const;

private:
    struct Platform {
        static constexpr std::int32_t first = -8, last = 24, center = 8;
        std::int32_t y;
        std::uint32_t stone, cobblestone;

        static std::optional<Platform> resolve(const contracts::VersionBundle& bundle);
        [[nodiscard]] std::array<std::int32_t, 9> fields() const;
        template<class Visit> bool visit(contracts::ChunkPos chunk, Visit emit) const;
    };
    struct Grove {
        std::uint64_t seed;
        std::uint8_t algorithm;
        std::int32_t rarity, attempts;
        std::vector<gameplay::FlatTree::Count> choices;
        std::array<std::uint8_t, 7> fields;
        std::size_t bound;
        gameplay::FlatGrove generator;
        std::uint32_t covered_leaf_target{};
    };
    Status compile_grove(const contracts::VersionBundle&, const gameplay::FlatTree&, std::uint64_t seed);
    gameplay::Terrain::Handle terrain_;
    std::vector<std::string> digests_;
    std::optional<Grove> grove_;
    std::optional<Platform> platform_;
    [[nodiscard]] bool fits(std::size_t count) const;
    contracts::Tick now_{};
    std::int32_t min_y_{};
    std::vector<gameplay::BlockState> rows_;
    gameplay::FlatDecorations tree_;
    std::size_t cells_{};
};

} // namespace circuit::storage::detail

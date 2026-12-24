// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/structure_settings.hpp>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay {

// A placement selects candidate chunks. Biome, height and piece checks
// still have to succeed before any entry becomes a saved structure start.
struct StructureSet {
    using ChunkPos = contracts::ChunkPos;
    struct Member {
        std::string name;
        std::uint32_t weight{1};
        std::vector<std::string> biomes;
        [[nodiscard]] bool allows(std::string_view biome) const;
    };
    enum class Pattern : std::uint8_t { linear, triangular, concentric };
    enum class Frequency : std::uint8_t { standard, outpost, treasure, mineshaft };

    std::string name;
    std::vector<Member> members;
    Pattern pattern{};
    Frequency reduction{};
    float frequency{1};
    std::uint32_t salt{};
    contracts::BlockPos locate_offset{};
    std::uint16_t spacing{}, separation{};
    std::uint16_t distance{}, spread{}, count{};
    std::vector<std::string> preferred;
    std::string exclude;
    std::uint8_t exclusion_radius{};
    // Retain excluded sets for placement predicates, without generating
    // them when a flat source selected only their dependents.
    bool active{true};

    [[nodiscard]] std::optional<ChunkPos> candidate(std::uint64_t seed, ChunkPos region_member) const;
    [[nodiscard]] contracts::BlockPos locate(ChunkPos start) const;
};

class StructureLayout {
public:
    using Handle = std::shared_ptr<const StructureLayout>;
    using ChunkPos = contracts::ChunkPos;
    // Generator quart coordinates, before the fuzzy presentation zoom.
    using BiomeAt = std::function<std::string_view(std::int32_t, std::int32_t, std::int32_t)>;
    // How a world places concentric rings. A flat world always uses seed
    // zero. A source with one fixed biome draws the site from the search
    // square directly, instead of sampling the biomes in it.
    struct Rings {
        std::optional<std::uint64_t> seed{};
        bool fixed_biome{};
    };
    // The layout keeps the source and asks it when a ring's biomes are first
    // needed, from any thread.
    static std::expected<Handle, std::string> compile(std::uint64_t seed, contracts::DimensionId dimension,
                                                     std::vector<StructureSet> sets, const BiomeAt& source,
                                                     const Rings& rings);
    static std::expected<Handle, std::string> compile(std::uint64_t seed, contracts::DimensionId dimension,
                                                     std::vector<StructureSet> sets, const BiomeAt& source) {
        return compile(seed, dimension, std::move(sets), source, Rings{});
    }
    [[nodiscard]] std::span<const StructureSet> sets() const noexcept { return sets_; }
    [[nodiscard]] std::uint64_t seed() const noexcept { return seed_; }
    [[nodiscard]] contracts::DimensionId dimension() const noexcept { return dimension_; }
    // All sites of a set of concentric rings. This resolves every one.
    [[nodiscard]] std::vector<ChunkPos> ring_positions(std::size_t set) const;
    // Visits those sites by the distance of their located position from a
    // block, the nearest first, until the visitor returns true. It resolves
    // no more sites than that order requires.
    void nearest_rings(std::size_t set, contracts::BlockPos at,
                       const std::function<bool(ChunkPos)>& visit) const;
    [[nodiscard]] bool selected(std::size_t set, ChunkPos pos) const;
    // Try these member indices in order until the first successful start.
    [[nodiscard]] std::vector<std::size_t> attempts(std::size_t set, ChunkPos pos) const;
    [[nodiscard]] static LevelRandom start_random(std::uint64_t seed, ChunkPos pos) noexcept;

private:
    struct Ring {
        ChunkPos center;
        LevelRandom random;
        mutable std::once_flag once{};
        mutable std::optional<ChunkPos> site{};
        Ring(ChunkPos center, LevelRandom random) : center(center), random(random) {}
    };
    struct Precomputed {
        std::deque<Ring> rings;
        std::vector<const Ring*> sorted; // by the center's x
        std::optional<std::size_t> exclude;
    };
    StructureLayout() = default;
    [[nodiscard]] const std::optional<ChunkPos>& site(std::size_t set, const Ring& ring) const;
    [[nodiscard]] bool matches(std::size_t set, ChunkPos pos) const;
    std::uint64_t seed_{};
    contracts::DimensionId dimension_{};
    std::vector<StructureSet> sets_;
    std::vector<Precomputed> cache_;
    BiomeAt source_;
    bool fixed_{};
};

} // namespace circuit::gameplay

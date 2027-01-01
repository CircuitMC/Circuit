// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "terrain_noise.hpp"
#include <array>
#include <circuit/auth/json.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/biomes.hpp>
#include <compare>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::server {

// Each occurrence in a checkerboard or climate table has its own slot.
// Several occurrences can select the same palette entry.
struct BiomeSource {
    struct Interval {
        float lo, hi;
        auto operator<=>(const Interval&) const = default;
    };
    struct Parameters {
        std::array<Interval, 6> axes;
        float offset;
        auto operator<=>(const Parameters&) const = default;
    };
    enum class Kind { fixed, checkerboard, climate, end };
    Kind kind{Kind::fixed};
    int scale{2};
    std::vector<std::string> names;
    std::vector<std::uint8_t> slots;
    std::vector<Parameters> parameters;
    // A named report retains its ID on disk. Its regions are resolved
    // against the operator's verified release for sampling only.
    std::string preset;

    static constexpr std::array<std::string_view, 6> axes{
        "temperature", "humidity", "continentalness", "erosion", "depth", "weirdness"};

    [[nodiscard]] static std::expected<BiomeSource, std::string> parse(
        const contracts::VersionBundle& bundle, const auth::Json& source,
        const data::DataPacks* packs = nullptr);
    auto operator<=>(const BiomeSource&) const = default;
};

// Both views close over one immutable sampler. The second view includes
// a one-cell border for queries between cell centres, with 36 cells per Y.
struct BiomeMap {
    gameplay::BiomeField::Handle field;
    gameplay::BiomeField::Sample window;
    std::optional<contracts::ChunkPos> initial_spawn_chunk{};
    bool official{}; // selects the decoration, see GeneratorRevision
    bool revised{};  // the same
    bool vegetation{};
    bool placement{};
};

// The caller checks each biome definition and the rest of the noise settings.
[[nodiscard]] std::expected<BiomeMap, std::string> compile_biomes(
    const contracts::VersionBundle& bundle, const data::DataPacks& packs, const auth::Json& source,
    const auth::Json& router, std::uint64_t seed, int cell_width, int cell_height,
    gameplay::ClimateTies ties = gameplay::ClimateTies::column, NoiseRandom mode = NoiseRandom::modern,
    bool builtin_settings = false, const auth::Json* spawn_targets = nullptr);

} // namespace circuit::server

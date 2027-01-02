// SPDX-License-Identifier: AGPL-3.0-only
#include "ore_veins.hpp"
#include "density_json.hpp"
#include "aquifer.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace circuit::server {

OreVeins::OreVeins(const auth::Json& router, const Definitions& functions, const Definitions& noises,
                   std::int64_t seed, contracts::WorldShape shape, int width, int height,
                   std::vector<std::string>& materials, NoiseRandom mode)
    : source_(seed, "minecraft:ore", mode), shape_(shape), window_(shape) {
    using namespace density_json;
    // The ore bands all fit within eight sections. Restrict the density
    // graphs only if their original interpolation lattice stays aligned.
    if (shape.min_y <= -64 && shape.min_y + shape.height >= 64 && (height == 4 || height == 8 || height == 16))
        window_ = {-64, 128};
    const auto load = [&](std::string_view key) -> Channel {
        const auto& value = field(router, key);
        auto graph = SpatialDensity::compile(value, functions, noises, seed, window_, width, height, mode);
        if (!graph) throw std::invalid_argument(graph.error());
        if (value.kind() == Kind::number) return {{}, value.as_number()};
        return {std::move(*graph), 0.};
    };
    channels_ = {load("vein_toggle"), load("vein_ridged"), load("vein_gap")};
    const auto reserve = [&](std::string_view key) {
        const auto index = std::ranges::find(materials, key) - materials.begin();
        if (static_cast<std::size_t>(index) == materials.size()) {
            if (materials.size() >= 255) unsupported("vein palette size");
            materials.emplace_back(key);
        }
        return static_cast<std::uint8_t>(index + 1);
    };
    copper_ = {reserve("minecraft:granite"), reserve("minecraft:copper_ore"), reserve("minecraft:raw_copper_block")};
    iron_ = {reserve("minecraft:tuff"), reserve("minecraft:deepslate_iron_ore"), reserve("minecraft:raw_iron_block")};
}

void OreVeins::apply(contracts::ChunkPos pos, std::span<const std::uint8_t> ground, std::span<const AquiferCell> local,
                     std::span<gameplay::Terrain::MaterialId> result) const {
    if (ground.size() != static_cast<std::size_t>(shape_.height) * 256 || result.size() != ground.size() ||
        (!local.empty() && local.size() != ground.size()))
        throw std::invalid_argument("incorrect vein column size");
    const auto origin = contracts::chunk_origin(pos, shape_.min_y);
    if ((!channels_[0].field && std::abs(channels_[0].constant) < .4) ||
        (!channels_[1].field && channels_[1].constant >= 0.)) return;
    struct Band { int low, high; const Materials& palette; bool positive; };
    const std::array bands{Band{-60, -8, iron_, false}, Band{0, 50, copper_, true}};
    // A cell that stays in the race, with the state of its own stream.
    struct Candidate {
        int target, offset;
        const Materials* palette;
        double strength;
        PositionalRandom::Stream stream;
    };
    std::vector<Candidate> candidates;
    const auto keep_if = [&](auto&& test) { std::erase_if(candidates, [&](auto& c) { return !test(c); }); };
    const auto solid = [&](int target) {
        // Aquifer pressure can close a cavity. The wall participates
        // in vein placement even where the original density was negative.
        const auto at = static_cast<std::size_t>(target);
        return local.empty() ? ground[at] != 0 : local[at] == AquiferCell::solid;
    };
    // Evaluate each field only where the ones before it leave a choice, and
    // not where all values of a noise cell lie from `low` to `high`.
    using Samples = std::unique_ptr<double[]>;
    const auto sample = [&](int key, const BlockLevels& wanted, double low, double high) {
        const auto& field = channels_[static_cast<std::size_t>(key)].field;
        return field ? field->sparse(pos, wanted, low, high) : Samples{};
    };
    const auto value = [&](int key, const Samples& samples, int offset) {
        return !samples ? channels_[static_cast<std::size_t>(key)].constant : samples[static_cast<std::size_t>(offset)];
    };
    const auto left = [&] {
        BlockLevels levels;
        for (const auto& c : candidates) levels[static_cast<std::size_t>(c.offset % 256)].set(c.offset / 256);
        return levels;
    };
    const int base = window_.min_y - shape_.min_y;

    BlockLevels rock;
    for (const auto& band : bands)
        for (int y = std::max(band.low, window_.min_y); y < std::min(band.high + 1, window_.min_y + window_.height); ++y)
            for (int i = 0; i < 256; ++i)
                if (solid((y - shape_.min_y) * 256 + i)) rock[static_cast<std::size_t>(i)].set(y - window_.min_y);
    const auto toggles = sample(0, rock, -.4, .4);
    for (const auto& [low, high, palette, positive] : bands)
        for (int y = std::max(low, window_.min_y); y < std::min(high + 1, window_.min_y + window_.height); ++y) {
            // The band limits and gap are single-precision cutoffs.
            // Compare the original double field against the widened value.
            const int edge = std::min(y - low, high - y);
            const double taper = edge < 20 ? -.2 + (edge / 20.) * .2 : 0.;
            for (int i = 0; i < 256; ++i) {
                if (!rock[static_cast<std::size_t>(i)].test(y - window_.min_y)) continue;
                const int offset = (y - window_.min_y) * 256 + i;
                const double toggle = value(0, toggles, offset);
                const double strength = std::abs(toggle);
                if (strength + taper < .4f || (toggle > 0.) != positive) continue;
                auto stream = source_.sequence(origin.x + i % 16, y, origin.z + i / 16);
                if (stream.next_float() > .7f) continue;
                candidates.push_back({offset + base * 256, offset, &palette, strength, std::move(stream)});
            }
        }
    if (candidates.empty()) return;
    const auto ridges = sample(1, left(), 0., std::numeric_limits<double>::infinity());
    keep_if([&](const Candidate& c) { return value(1, ridges, c.offset) < 0.; });
    // A surface rule can repaint only the default block. All
    // six vein products are solid and preserve run depths.
    const auto put = [&](const Candidate& c, std::uint8_t material) {
        if (material != 1) result[static_cast<std::size_t>(c.target)] = material;
    };
    keep_if([&](Candidate& c) {
        const double share = std::clamp((c.strength - .4) / (.6 - .4), 0., 1.);
        const double richness = .1 + share * (.3 - .1);
        if (c.stream.next_float() < richness) return true;
        put(c, c.palette->rock);
        return false;
    });
    if (candidates.empty()) return;
    const auto gaps = sample(2, left(), 0., -1.);
    for (auto& c : candidates) {
        const bool rich = value(2, gaps, c.offset) > -.3f;
        put(c, !rich ? c.palette->rock : c.stream.next_float() < .02f ? c.palette->raw : c.palette->ore);
    }
}

} // namespace circuit::server

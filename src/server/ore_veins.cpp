// SPDX-License-Identifier: AGPL-3.0-only
#include "ore_veins.hpp"
#include "density_json.hpp"
#include "aquifer.hpp"
#include <algorithm>
#include <cmath>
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

void OreVeins::apply(contracts::ChunkPos pos, std::span<const double> density, std::span<const AquiferCell> local,
                     std::span<gameplay::Terrain::MaterialId> result) const {
    if (density.size() != static_cast<std::size_t>(shape_.height) * 256 || result.size() != density.size() ||
        (!local.empty() && local.size() != density.size()))
        throw std::invalid_argument("incorrect vein column size");
    const auto origin = contracts::chunk_origin(pos, shape_.min_y);
    if ((!channels_[0].field && std::abs(channels_[0].constant) < .4) ||
        (!channels_[1].field && channels_[1].constant >= 0.)) return;
    // A gap field is needed only at candidate ore cells. In empty columns
    // the ridged field can also remain unevaluated.
    std::array<std::vector<double>, 3> sampled;
    const auto at = [&](int key, int offset) {
        const auto& channel = channels_[key];
        if (!channel.field) return channel.constant;
        if (sampled[key].empty()) sampled[key] = channel.field->column(pos);
        return sampled[key][offset];
    };
    const auto band = [&](int low, int high, const Materials& palette, bool positive) {
        const int first = std::max(low, window_.min_y);
        const int end = std::min(high + 1, window_.min_y + window_.height);
        for (int y = first; y < end; ++y) {
            // The band limits and gap are single-precision cutoffs.
            // Compare the original double field against the widened value.
            const int edge = std::min(y - low, high - y);
            const double taper = edge < 20 ? -.2 + (edge / 20.) * .2 : 0.;
            for (int i = 0; i < 256; ++i) {
                const int target = (y - shape_.min_y) * 256 + i;
                // Aquifer pressure can close a cavity. The wall participates
                // in vein placement even where the original density was negative.
                if (local.empty() ? density[target] <= 0. : local[target] != AquiferCell::solid) continue;
                const int offset = (y - window_.min_y) * 256 + i;
                const double toggle = at(0, offset);
                const double strength = std::abs(toggle);
                if ((toggle > 0.) != positive || strength + taper < .4f) continue;
                auto r = source_.sequence(origin.x + i % 16, y, origin.z + i / 16);
                if (r.next_float() > .7f || at(1, offset) >= 0.) continue;
                const double share = std::clamp((strength - .4) / (.6 - .4), 0., 1.);
                const double richness = .1 + share * (.3 - .1);
                auto material = palette.rock;
                if (r.next_float() < richness && at(2, offset) > -.3f)
                    material = r.next_float() < .02f ? palette.raw : palette.ore;
                // A surface rule can repaint only the default block. All
                // six vein products are solid and preserve run depths.
                if (material != 1) result[target] = material;
            }
        }
    };
    band(-60, -8, iron_, false);
    band(0, 50, copper_, true);
}

} // namespace circuit::server

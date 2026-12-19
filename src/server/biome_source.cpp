// SPDX-License-Identifier: AGPL-3.0-only
#include "biome_source.hpp"
#include "density_json.hpp"
#include "registries.hpp"
#include "spatial_density.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

namespace circuit::server {
namespace {
using namespace density_json;
using Field = gameplay::BiomeField;
constexpr std::array<std::string_view, 6> channels{
    "temperature", "vegetation", "continents", "erosion", "depth", "ridges"};

const SpatialDensity::Definitions& definitions(const data::DataPacks& packs, std::string_view kind) {
    static const SpatialDensity::Definitions empty;
    const auto* values = packs.resources(kind);
    return values ? *values : empty;
}

float endpoint(const Json& t) {
    if (t.kind() != Json::Kind::number || !(t.as_number() >= -2 && t.as_number() <= 2)) unsupported("climate coordinate");
    return static_cast<float>(t.as_number());
}

BiomeSource::Interval range(const Json& a) {
    if (a.kind() == Json::Kind::number) {
        const auto v = endpoint(a);
        return {v, v};
    }
    if (a.kind() != Json::Kind::array || a.items().size() != 2) unsupported("climate interval");
    const auto lo = endpoint(a.items()[0]), hi = endpoint(a.items()[1]);
    if (lo > hi) unsupported("reversed climate interval");
    return {lo, hi};
}

auto checkerboard(BiomeSource source, int height) {
    const auto shift = (source.scale + 2) % 32;
    return [shift, height, slots = std::move(source.slots)](contracts::ChunkPos pos, bool window) {
        const int margin = window ? 1 : 0;
        const int side = 4 + 2 * margin;
        const std::size_t plane = side * side;
        Field::Cells values(plane * (height / 4));
        const auto n = static_cast<int>(slots.size());
        // Use the signed coordinates of each 4-block cell. Division
        // towards zero would put the negative side in the wrong square.
        for (int z = 0; z < side; ++z) for (int x = 0; x < side; ++x) {
            const int row = (pos.z * 4 + z - margin) >> shift;
            const int col = (pos.x * 4 + x - margin) >> shift;
            values[side * z + x] = slots[((row + col) % n + n) % n];
        }
        for (std::size_t i = plane; i < values.size(); i += plane)
            std::copy_n(values.begin(), plane, values.begin() + static_cast<std::ptrdiff_t>(i));
        return values;
    };
}

// Express the squared distance in units of the climate grid. Compute
// distances in double after quantization so very large finite inputs do
// not overflow a signed sum of squares.
double coordinate(float v) {
    const auto scaled = v * 10000.f;
    if (!std::isfinite(scaled)) unsupported("nonfinite climate sample");
    return std::trunc(static_cast<double>(scaled));
}

struct Region {
    std::array<double, 6> low, high;
    double cost;
    std::uint8_t slot;
};

struct Climate {
    struct Axis {
        double value{};
        std::optional<SpatialDensity> function;
    };
    std::array<Axis, 6> axes;
    std::vector<Region> regions;
    int height;

    gameplay::ClimateTies ties;

    // Distances are exact on the quantized grid for ordinary climate
    // samples. Keep the winning region, not just its palette entry.
    const Region* nearest(const std::array<double, 6>& point, const Region* previous, bool& tied) const {
        auto best = std::numeric_limits<double>::infinity();
        const Region* winner = nullptr;
        tied = false;
        for (const auto& r : regions) {
            if (r.cost > best) continue;
            auto d = r.cost;
            for (std::size_t a = 0; a < point.size(); ++a) {
                const double delta = point[a] - std::clamp(point[a], r.low[a], r.high[a]);
                d += delta * delta;
                if (d > best) break;
            }
            if (d < best) {
                best = d;
                winner = &r;
                tied = false;
            } else if (d == best) {
                tied = true;
                if (&r == previous) winner = &r;
            }
        }
        return winner;
    }

    Field::Cells operator()(contracts::ChunkPos pos, bool window) const {
        std::array<std::vector<double>, 6> fields;
        for (std::size_t a = 0; a < axes.size(); ++a)
            if (const auto& axis = axes[a].function)
                fields[a] = window ? axis->quart_window(pos) : axis->quart_column(pos);
        const auto sample = [&](int i, const Region* previous, bool& tied) {
            std::array<double, 6> point;
            for (std::size_t a = 0; a < axes.size(); ++a)
                point[a] = axes[a].function ? coordinate(static_cast<float>(fields[a][i])) : axes[a].value;
            return nearest(point, previous, tied);
        };
        const int side = window ? 6 : 4, margin = window ? 1 : 0;
        Field::Cells result(height / 4 * side * side);
        bool tied;
        if (ties == gameplay::ClimateTies::declaration) {
            for (std::size_t i = 0; i < result.size(); ++i) result[i] = sample(i, nullptr, tied)->slot;
            return result;
        }

        // Walk each section in X, Y, Z order. Start every column from
        // the same state, even when the first sample is equidistant.
        const Region* previous = nullptr;
        for (int base = 0; base < height / 4; base += 4)
            for (int x = margin; x < margin + 4; ++x)
                for (int y = base; y < base + 4; ++y)
                    for (int z = margin; z < margin + 4; ++z) {
                        const int i = (y * side + z) * side + x;
                        previous = sample(i, previous, tied);
                        result[i] = previous->slot;
                    }
        if (!window) return result;

        // A border cell belongs to a different column. Unique minima are
        // local, but a tie needs the history of its own column. Evaluate
        // each such neighbour at most once and only when necessary.
        std::array<Field::Cells, 9> neighbours;
        constexpr int edge = contracts::world_border / 16;
        for (int z = 0; z < 6; ++z) for (int x = 0; x < 6; ++x) {
            const int dx = (x == 5) - (x == 0), dz = (z == 5) - (z == 0);
            if (!dx && !dz) continue;
            const contracts::ChunkPos owner{pos.x + dx, pos.z + dz};
            auto& column = neighbours[(dz + 1) * 3 + dx + 1];
            for (int y = 0; y < height / 4; ++y) {
                const int i = (y * 6 + z) * 6 + x;
                result[i] = sample(i, nullptr, tied)->slot;
                if (!tied || owner.x < -edge || owner.x >= edge || owner.z < -edge || owner.z >= edge) continue;
                if (column.empty()) column = (*this)(owner, false);
                result[i] = column[y * 16 + (z + 3) % 4 * 4 + (x + 3) % 4];
            }
        }
        return result;
    }
};
} // namespace

std::expected<BiomeSource, std::string> BiomeSource::parse(
    const contracts::VersionBundle& bundle, const auth::Json& source) {
    try {
        BiomeSource result;
        const auto* registries = synced_registries(bundle.schema.registries);
        if (!registries || source.kind() != Json::Kind::object) unsupported("biome source");
        const auto add = [&](const std::string& name) {
            const auto found = std::ranges::find(result.names, name);
            if (found != result.names.end()) {
                result.slots.push_back(static_cast<std::uint8_t>(found - result.names.begin()));
                return;
            }
            if (result.names.size() == 256 || !name.starts_with("minecraft:") ||
                !registry_index(*registries, "minecraft:worldgen/biome", name)) unsupported("unknown biome");
            result.slots.push_back(static_cast<std::uint8_t>(result.names.size()));
            result.names.push_back(name);
        };
        const auto& type = text(source, "type");
        if (type == "minecraft:fixed") {
            if (source.members().size() != 2) unsupported("fixed biome source");
            add(text(source, "biome"));
            return result;
        }
        const auto& list = field(source, "biomes");
        if (list.kind() != Json::Kind::array || list.items().empty() || list.items().size() > 512)
            unsupported("biome list");
        if (type == "minecraft:checkerboard") {
            result.kind = Kind::checkerboard;
            if (source.members().size() == 3) result.scale = integer(source, "scale", 0, 62);
            else if (source.members().size() != 2) unsupported("checkerboard fields");
            for (const auto& item : list.items()) {
                if (item.kind() != Json::Kind::string) unsupported("checkerboard entry");
                add(item.as_string());
            }
        } else if (type == "minecraft:multi_noise") {
            if (source.members().size() != 2) unsupported("multi-noise fields");
            result.kind = Kind::climate;
            for (const auto& item : list.items()) {
                if (item.kind() != Json::Kind::object || item.members().size() != 2) unsupported("climate entry");
                add(text(item, "biome"));
                const auto& point = object(item, "parameters", 7);
                Parameters region;
                for (std::size_t i = 0; i < axes.size(); ++i) region.axes[i] = range(field(point, axes[i]));
                region.offset = static_cast<float>(number(point, "offset", 0, 1));
                result.parameters.push_back(region);
            }
        } else unsupported("biome source type");
        return result;
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }
}

std::expected<BiomeMap, std::string> compile_biomes(
    const contracts::VersionBundle& bundle, const data::DataPacks& packs, const auth::Json& source,
    const auth::Json& router, std::uint64_t seed, int cell_width, int cell_height,
    gameplay::ClimateTies ties) {
    try {
        auto profile = BiomeSource::parse(bundle, source);
        if (!profile) return std::unexpected(profile.error());
        const auto make_map = [&](auto sample) -> std::expected<BiomeMap, std::string> {
            const auto shared = std::make_shared<const decltype(sample)>(std::move(sample));
            auto field = Field::create(bundle, seed, profile->names,
                [shared](contracts::ChunkPos pos) { return (*shared)(pos, false); },
                profile->kind == BiomeSource::Kind::climate ? ties : gameplay::ClimateTies::declaration);
            if (!field) return std::unexpected(field.error());
            return BiomeMap{std::move(*field), [shared](contracts::ChunkPos pos) {
                constexpr auto edge = contracts::world_border / 16;
                if (pos.x < -edge || pos.x >= edge || pos.z < -edge || pos.z >= edge)
                    throw std::out_of_range("biome window outside the overworld border");
                return (*shared)(pos, true);
            }};
        };
        if (profile->kind != BiomeSource::Kind::climate) {
            for (const auto key : channels) integer(router, key, 0, 0);
            return make_map(checkerboard(*profile, bundle.world.height));
        }
        Climate sampler{};
        sampler.ties = ties;
        sampler.height = bundle.world.height;
        for (std::size_t i = 0; i < profile->parameters.size(); ++i) {
            const auto& p = profile->parameters[i];
            auto& r = sampler.regions.emplace_back();
            r.slot = profile->slots[i];
            const double penalty = coordinate(p.offset);
            r.cost = penalty * penalty;
            for (std::size_t a = 0; a < p.axes.size(); ++a) {
                r.low[a] = coordinate(p.axes[a].lo);
                r.high[a] = coordinate(p.axes[a].hi);
            }
        }
        const auto& functions = definitions(packs, "worldgen/density_function");
        const auto& noises = definitions(packs, "worldgen/noise");
        for (std::size_t i = 0; i < channels.size(); ++i) {
            const auto& expr = field(router, channels[i]);
            auto graph = SpatialDensity::compile(expr, functions, noises, std::bit_cast<std::int64_t>(seed),
                                                  bundle.world, cell_width, cell_height);
            if (!graph) return std::unexpected(graph.error());
            if (expr.kind() == Json::Kind::number)
                sampler.axes[i].value = coordinate(static_cast<float>(expr.as_number()));
            else sampler.axes[i].function.emplace(std::move(*graph));
        }
        return make_map(std::move(sampler));
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }
}

} // namespace circuit::server

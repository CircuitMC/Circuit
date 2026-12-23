// SPDX-License-Identifier: AGPL-3.0-only
#include "density_preset.hpp"
#include "aquifer.hpp"
#include "biome_source.hpp"
#include "biome_zoom.hpp"
#include "density.hpp"
#include "density_json.hpp"
#include "flat_tree.hpp"
#include "ore_deposits.hpp"
#include "ore_veins.hpp"
#include "surface_column.hpp"
#include "spatial_density.hpp"
#include <bit>
#include <circuit/protocol/codec.hpp>
#include <algorithm>

namespace circuit::server {
namespace {
using namespace density_json;

Json resource(const data::DataPacks& packs, std::string_view kind, std::string_view name, std::size_t count) {
    const auto* files = packs.resources(kind);
    if (!files) unsupported(kind);
    const auto it = files->find(std::string(name));
    if (it == files->end() || it->second.size() > 256 * 1024) unsupported(name);
    auto entry = Json::parse(it->second);
    if (!entry || entry->kind() != Kind::object || entry->members().size() != count) unsupported(name);
    return std::move(*entry);
}

struct Decoration {
    std::optional<TreePlacement> trees;
    std::vector<std::string> ores;
    std::vector<float> temperatures;
    bool seen{};
};

bool check_biome(const data::DataPacks& packs, std::string_view name, Decoration* decoration) {
    const auto biome = resource(packs, "worldgen/biome", name, 8);
    const auto temperature = check_dry_plains(biome);
    if (decoration) decoration->temperatures.push_back(temperature);
    const auto& steps = array(biome, "features", 11);
    std::vector<std::string> ores;
    for (std::size_t i = 0; i < steps.size(); ++i) {
        if (steps[i].kind() != Kind::array) unsupported("biome feature");
        if (steps[i].items().empty()) continue;
        if (!decoration || (i != 6 && i != 9)) unsupported("biome feature");
        if (i != 6) continue;
        if (steps[i].items().size() > 64) unsupported("ore feature count");
        for (const auto& item : steps[i].items()) {
            if (item.kind() != Kind::string) unsupported("placed ore identifier");
            ores.push_back(item.as_string());
        }
    }
    if (!decoration) return false;
    if (decoration->seen && decoration->ores != ores) unsupported("biome-specific ore order");
    decoration->seen = true;
    decoration->ores = std::move(ores);
    if (steps[9].items().empty()) return false;
    auto feature = read_tree_placement(packs, name, true);
    if (!feature) unsupported(feature.error());
    if (decoration->trees && decoration->trees->id != feature->id) unsupported("multiple vegetation placements");
    decoration->trees = std::move(*feature);
    return true;
}

gameplay::Terrain::TreeMask tree_mask(const contracts::VersionBundle& bundle, const BiomeMap& map,
                                      std::uint64_t seed, std::bitset<256> eligible) {
    if (!map.window || !map.field) unsupported("missing woodland biome window");
    return [sample = map.window, shape = bundle.world, hash = hashed_world_seed(seed), eligible,
            count = map.field->palette().size()](contracts::ChunkPos pos, std::span<const std::uint16_t, 256> heights) {
        const auto at = height_biomes(pos, shape, hash, sample(pos), heights);
        std::bitset<256> mask;
        for (std::size_t i = 0; i < at.size(); ++i) {
            if (at[i] >= count) unsupported("unknown woodland biome");
            mask.set(i, heights[i] && eligible[at[i]]);
        }
        return mask;
    };
}

// Without a biome modifier, the decoration step can introduce a feature
// anywhere in its origin column. Look at every quart of the surrounding
// columns, including diagonals. A repeated biome still selects one feature.
gameplay::Terrain::TreeMask woodland_origins(const BiomeMap& map, std::bitset<256> eligible) {
    return [field = map.field, eligible](contracts::ChunkPos pos, std::span<const std::uint16_t, 256>) {
        constexpr auto limit = contracts::world_border / 16;
        const auto selected = [&](int dx, int dz) {
            const contracts::ChunkPos q{pos.x + dx, pos.z + dz};
            if (q.x < -limit || q.x >= limit || q.z < -limit || q.z >= limit) return false;
            return std::ranges::any_of(field->column(q), [&](auto biome) { return eligible.test(biome); });
        };
        std::bitset<256> mask;
        if (selected(0, 0)) return mask.set();
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx)
                if ((dx || dz) && selected(dx, dz)) return mask.set();
        return mask;
    };
}

struct NoiseShape {
    int cell;
    SpatialSurface::Sea sea;
    bool veins;
};

NoiseShape check_noise(const Json& settings, contracts::WorldShape shape) {
    flag(settings, "disable_mob_generation", true);
    const auto& local = field(settings, "aquifers_enabled");
    if (local.kind() != Kind::boolean) unsupported("aquifers_enabled");
    const auto& veins = field(settings, "ore_veins_enabled");
    if (veins.kind() != Kind::boolean) unsupported("ore_veins_enabled");
    flag(settings, "legacy_random_source", false);
    const auto level = integer(settings, "sea_level", shape.min_y, shape.min_y + shape.height);
    const auto& noise = object(settings, "noise", 4);
    integer(noise, "min_y", shape.min_y, shape.min_y);
    integer(noise, "height", shape.height, shape.height);
    integer(noise, "size_horizontal", 1, 4);
    const auto size = integer(noise, "size_vertical", 1, 4);
    const auto& fluid = object(settings, "default_fluid", 2);
    const auto& name = text(fluid, "Name");
    if (name != "minecraft:water" && name != "minecraft:lava") unsupported("global fluid");
    expect(object(fluid, "Properties", 1), "level", "0");
    array(settings, "spawn_target", 0);
    return {size * 4, {level, name == "minecraft:lava", local.as_bool()}, veins.as_bool()};
}

const Json& expression(const Json& settings, bool climate = false, bool preliminary = false, bool veins = false, bool local = false) {
    const auto& router = object(settings, "noise_router", 15);
    if (!climate) {
        for (auto k : {"temperature", "vegetation", "continents", "erosion", "depth", "ridges"})
            integer(router, k, 0, 0);
    }
    if (!preliminary) integer(router, "initial_density_without_jaggedness", 0, 0);
    if (!local)
        for (auto k : {"barrier", "fluid_level_floodedness", "fluid_level_spread", "lava"})
            integer(router, k, 0, 0);
    if (!veins)
        for (auto k : {"vein_toggle", "vein_ridged", "vein_gap"}) integer(router, k, 0, 0);
    return field(router, "final_density");
}

Json read_settings(const data::DataPacks& packs, std::string_view preset, Json* biomes = nullptr,
                   Decoration* decoration = nullptr) {
    if (!density_preset_name(preset) || !packs.builtin_experiment().empty()) unsupported("world preset name or experiment");
    const auto definition = resource(packs, "worldgen/world_preset", preset, 1);
    const auto& world = object(object(definition, "dimensions", 1), "minecraft:overworld", 2);
    expect(world, "type", "minecraft:overworld");
    const auto& gen = object(world, "generator", 3);
    expect(gen, "type", "minecraft:noise");
    const auto& source = field(gen, "biome_source");
    if (source.kind() != Kind::object) unsupported("biome source");
    if (text(source, "type") == "minecraft:fixed" && text(source, "biome") == "minecraft:plains") {
        if (source.members().size() != 2) unsupported("fixed plains source");
        check_biome(packs, "minecraft:plains", decoration);
    } else if (biomes) {
        *biomes = source;
    } else unsupported("biome source requires a spatial biome reader");

    const auto& name = text(gen, "settings");
    if (!density_preset_name(name)) unsupported("noise settings identifier");
    auto settings = resource(packs, "worldgen/noise_settings", name, 11);
    const auto& block = text(object(settings, "default_block", 1), "Name");
    if (!block.starts_with("minecraft:") || block == "minecraft:air") unsupported("default block");
    return settings;
}

const SpatialDensity::Definitions& definitions(const data::DataPacks& packs, std::string_view kind) {
    static const SpatialDensity::Definitions empty;
    if (const auto* values = packs.resources(kind)) return *values;
    return empty;
}
} // namespace

bool density_preset_name(std::string_view name) {
    if (name.size() > 256 || !protocol::valid_identifier(name) || name.starts_with("minecraft:")) return false;
    const auto colon = name.find(':');
    if (colon == name.npos || !colon) return false;
    auto path = name.substr(colon + 1);
    while (true) {
        const auto end = path.find('/');
        const auto part = path.substr(0, end);
        if (part.empty() || part == "." || part == "..") return false;
        if (end == path.npos) return true;
        path.remove_prefix(end + 1);
    }
}

std::expected<gameplay::FlatLayers, std::string> read_density_preset(
    const contracts::VersionBundle& bundle, const data::DataPacks& packs, std::string_view preset) {
    try {
        const auto settings = read_settings(packs, preset);
        const auto [cell, sea, veins] = check_noise(settings, bundle.world);
        if (veins) unsupported("ore veins require spatial terrain");
        if (sea.level != bundle.world.min_y || sea.lava || sea.local) unsupported("a fluid profile requires spatial terrain");
        const auto& block = text(field(settings, "default_block"), "Name");
        auto samples = vertical_density(expression(settings), definitions(packs, "worldgen/density_function"),
                                        bundle.world, cell);
        if (!samples) return std::unexpected(samples.error());

        return surface_column(bundle, field(settings, "surface_rule"), block, *samples);
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

std::expected<gameplay::Terrain::Handle, std::string> read_spatial_preset(
    const contracts::VersionBundle& bundle, const data::DataPacks& packs, std::string_view preset, std::uint64_t seed,
    bool allow_biomes, gameplay::ClimateTies ties) {
    try {
        Json source;
        Decoration decoration;
        const auto settings = read_settings(packs, preset, allow_biomes ? &source : nullptr, &decoration);
        const auto& trees = decoration.trees;
        const auto [height, sea, enable_veins] = check_noise(settings, bundle.world);
        const auto width = 4 * integer(field(settings, "noise"), "size_horizontal", 1, 4);
        const auto& functions = definitions(packs, "worldgen/density_function");
        const auto& noises = definitions(packs, "worldgen/noise");
        BiomeMap biomes;
        gameplay::Terrain::TreeMask mask;
        if (source.kind() != Kind::null) {
            auto field = compile_biomes(bundle, packs, source, object(settings, "noise_router", 15), seed, width, height, ties);
            if (!field) return std::unexpected(field.error());
            biomes = std::move(*field);
            const auto names = biomes.field->palette();
            std::bitset<256> eligible;
            for (std::size_t i = 0; i < names.size(); ++i)
                eligible.set(i, check_biome(packs, names[i], &decoration));
            if (trees && eligible.count() < names.size())
                mask = trees->biome_filter ? tree_mask(bundle, biomes, seed, eligible)
                                           : woodland_origins(biomes, eligible);
        }
        const auto& fill = text(field(settings, "default_block"), "Name");
        auto paints = SpatialSurface::compile(bundle, field(settings, "surface_rule"), fill,
                                               std::bit_cast<std::int64_t>(seed), noises,
                                               biomes.field ? &biomes : nullptr, sea, decoration.temperatures);
        if (!paints) return std::unexpected(paints.error());
        const auto& density = expression(settings, static_cast<bool>(biomes.field), paints->needs_preliminary_surface() || sea.local,
                                         enable_veins, sea.local);
        auto graph = SpatialDensity::compile(density, functions, noises, std::bit_cast<std::int64_t>(seed),
                                             bundle.world, width, height);
        if (!graph) return std::unexpected(graph.error());
        std::optional<SpatialDensity> initial;
        if (paints->needs_preliminary_surface()) {
            const auto& router = field(settings, "noise_router");
            auto estimate = SpatialDensity::compile(field(router, "initial_density_without_jaggedness"),
                                                    functions, noises, std::bit_cast<std::int64_t>(seed),
                                                    bundle.world, width, height);
            if (!estimate) return std::unexpected(estimate.error());
            initial.emplace(std::move(*estimate));
        }
        std::optional<Aquifer> aquifer;
        if (sea.local)
            aquifer.emplace(field(settings, "noise_router"), functions, noises, std::bit_cast<std::int64_t>(seed),
                            bundle.world, width, height, sea.level, sea.lava);
        if (!sea.local && !enable_veins && !trees && decoration.ores.empty() && sea.level == bundle.world.min_y && !biomes.field &&
            !graph->uses_noise() && !paints->uses_noise())
            unsupported("height-only graph for a spatial preset");
        const auto palette = paints->materials();
        std::vector<std::string> materials(palette.begin(), palette.end());
        std::optional<OreVeins> veins;
        if (enable_veins)
            veins.emplace(field(settings, "noise_router"), functions, noises, std::bit_cast<std::int64_t>(seed),
                          bundle.world, width, height, materials);
        auto deposits = read_ores(bundle, packs, decoration.ores, materials);
        auto sample = [field = std::move(*graph), surface = *paints, initial = std::move(initial),
             aquifer, veins = std::move(veins)](contracts::ChunkPos pos) {
                const auto samples = field.column(pos);
                const auto corners = initial ? std::optional(initial->preliminary_surface(pos)) : std::nullopt;
                const auto local = aquifer ? aquifer->fill(pos, samples) : Aquifer::Cells{};
                auto result = surface.paint(pos, samples, corners, local);
                if (veins) veins->apply(pos, samples, result);
                return result;
            };
        auto ground = gameplay::Terrain::create(bundle, seed, materials,
            place_ores(std::move(sample), bundle.world, seed, std::move(deposits)), std::move(biomes.field));
        if (trees && ground) {
            // A previous crown can satisfy even a zero-depth filter above
            // water. Keep the requested heightmap independent of that test.
            ground = gameplay::Terrain::with_trees(bundle, std::move(*ground), trees->tree, std::move(mask),
                                                   trees->max_water_depth, trees->ocean_floor && sea.level != bundle.world.min_y);
        }
        if (!aquifer || !ground) return ground;
        return gameplay::Terrain::with_fluid_contacts(std::move(*ground),
            [field = std::move(*aquifer)](contracts::ChunkPos pos) { return field.contact_probe(pos); });
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

} // namespace circuit::server

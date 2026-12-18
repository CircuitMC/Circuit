// SPDX-License-Identifier: AGPL-3.0-only
#include "density_preset.hpp"
#include "biome_source.hpp"
#include "density.hpp"
#include "density_json.hpp"
#include "flat_tree.hpp"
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

void check_biome(const data::DataPacks& packs, std::string_view name,
                 std::optional<gameplay::FlatTree>* trees = nullptr) {
    const auto biome = resource(packs, "worldgen/biome", name, 8);
    check_dry_plains(biome);
    for (const auto& step : array(biome, "features", 11)) {
        if (step.kind() != Kind::array) unsupported("biome feature");
        if (step.items().empty()) continue;
        if (!trees) unsupported("biome feature");
        // This reader checks the complete stack and the named providers,
        // including the placement step and the prescribed height map.
        auto feature = read_flat_tree(packs, name);
        if (!feature) unsupported(feature.error());
        *trees = std::move(*feature);
        return;
    }
}

struct NoiseShape {
    int cell;
    SpatialSurface::Sea sea;
};

NoiseShape check_noise(const Json& settings, contracts::WorldShape shape) {
    flag(settings, "disable_mob_generation", true);
    flag(settings, "aquifers_enabled", false);
    flag(settings, "ore_veins_enabled", false);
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
    return {size * 4, {level, name == "minecraft:lava"}};
}

const Json& expression(const Json& settings, bool climate = false) {
    const auto& router = object(settings, "noise_router", 15);
    if (!climate) {
        for (auto k : {"temperature", "vegetation", "continents", "erosion", "depth", "ridges"})
            integer(router, k, 0, 0);
    }
    for (auto k : {"barrier", "fluid_level_floodedness", "fluid_level_spread", "lava", "initial_density_without_jaggedness",
                   "vein_toggle", "vein_ridged", "vein_gap"})
        integer(router, k, 0, 0);
    return field(router, "final_density");
}

Json read_settings(const data::DataPacks& packs, std::string_view preset, Json* biomes = nullptr,
                   std::optional<gameplay::FlatTree>* trees = nullptr) {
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
        check_biome(packs, "minecraft:plains", trees);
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
        const auto [cell, sea] = check_noise(settings, bundle.world);
        if (sea.level != bundle.world.min_y || sea.lava) unsupported("a fluid profile requires spatial terrain");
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
    bool allow_biomes) {
    try {
        Json source;
        std::optional<gameplay::FlatTree> trees;
        const auto settings = read_settings(packs, preset, allow_biomes ? &source : nullptr, &trees);
        const auto [height, sea] = check_noise(settings, bundle.world);
        const auto width = 4 * integer(field(settings, "noise"), "size_horizontal", 1, 4);
        const auto& functions = definitions(packs, "worldgen/density_function");
        const auto& noises = definitions(packs, "worldgen/noise");
        BiomeMap biomes;
        if (source.kind() != Kind::null) {
            auto field = compile_biomes(bundle, packs, source, object(settings, "noise_router", 15), seed, width, height);
            if (!field) return std::unexpected(field.error());
            biomes = std::move(*field);
            for (const auto& name : biomes.field->palette()) check_biome(packs, name);
        }
        const auto& density = expression(settings, static_cast<bool>(biomes.field));
        auto graph = SpatialDensity::compile(density, functions, noises, std::bit_cast<std::int64_t>(seed),
                                             bundle.world, width, height);
        if (!graph) return std::unexpected(graph.error());
        const auto& fill = text(field(settings, "default_block"), "Name");
        auto paints = SpatialSurface::compile(bundle, field(settings, "surface_rule"), fill,
                                               std::bit_cast<std::int64_t>(seed), noises,
                                               biomes.field ? &biomes : nullptr, sea);
        if (!paints) return std::unexpected(paints.error());
        if (trees && sea.level != bundle.world.min_y) unsupported("trees with a global fluid");
        if (!trees && sea.level == bundle.world.min_y && !biomes.field && !graph->uses_noise() && !paints->uses_noise())
            unsupported("height-only graph for a spatial preset");
        auto ground = gameplay::Terrain::create(bundle, seed, paints->materials(),
            [field = std::move(*graph), surface = *paints](contracts::ChunkPos pos) {
                return surface.paint(pos, field.column(pos));
            }, std::move(biomes.field));
        if (!trees || !ground) return ground;
        return gameplay::Terrain::with_trees(bundle, std::move(*ground), *trees);
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

} // namespace circuit::server

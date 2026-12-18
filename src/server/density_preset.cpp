// SPDX-License-Identifier: AGPL-3.0-only
#include "density_preset.hpp"
#include "density.hpp"
#include "density_json.hpp"
#include "surface_column.hpp"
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

void check_biome(const data::DataPacks& packs) {
    const auto biome = resource(packs, "worldgen/biome", "minecraft:plains", 8);
    flag(biome, "has_precipitation", false);
    number(biome, "temperature", 0.2, 1.);
    number(biome, "downfall", 0., 1.);
    const auto& effects = object(biome, "effects", 4);
    for (auto color : {"fog_color", "sky_color", "water_color", "water_fog_color"})
        integer(effects, color, 0, 0xffffff);
    array(biome, "carvers", 0);
    object(biome, "spawners", 0);
    object(biome, "spawn_costs", 0);
    for (const auto& step : array(biome, "features", 11))
        if (step.kind() != Kind::array || !step.items().empty()) unsupported("biome feature");
}

int check_noise(const Json& settings, contracts::WorldShape shape) {
    flag(settings, "disable_mob_generation", true);
    flag(settings, "aquifers_enabled", false);
    flag(settings, "ore_veins_enabled", false);
    flag(settings, "legacy_random_source", false);
    integer(settings, "sea_level", shape.min_y, shape.min_y);
    const auto& noise = object(settings, "noise", 4);
    integer(noise, "min_y", shape.min_y, shape.min_y);
    integer(noise, "height", shape.height, shape.height);
    integer(noise, "size_horizontal", 1, 4);
    const auto size = integer(noise, "size_vertical", 1, 4);
    const auto& fluid = object(settings, "default_fluid", 2);
    expect(fluid, "Name", "minecraft:water");
    expect(object(fluid, "Properties", 1), "level", "0");
    array(settings, "spawn_target", 0);
    return size * 4;
}

const Json& expression(const Json& settings) {
    // No other channel may introduce spatial or random dependencies.
    const auto& router = object(settings, "noise_router", 15);
    for (auto k : {"barrier", "fluid_level_floodedness", "fluid_level_spread", "lava", "temperature", "vegetation",
                   "continents", "erosion", "depth", "ridges", "initial_density_without_jaggedness",
                   "vein_toggle", "vein_ridged", "vein_gap"})
        integer(router, k, 0, 0);
    return field(router, "final_density");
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
        if (!density_preset_name(preset) || !packs.builtin_experiment().empty()) unsupported("world preset name or experiment");
        const auto definition = resource(packs, "worldgen/world_preset", preset, 1);
        const auto& world = object(object(definition, "dimensions", 1), "minecraft:overworld", 2);
        expect(world, "type", "minecraft:overworld");
        const auto& gen = object(world, "generator", 3);
        expect(gen, "type", "minecraft:noise");
        const auto& source = object(gen, "biome_source", 2);
        expect(source, "type", "minecraft:fixed");
        expect(source, "biome", "minecraft:plains");
        check_biome(packs);

        const auto& name = text(gen, "settings");
        if (!density_preset_name(name)) unsupported("noise settings identifier");
        const auto settings = resource(packs, "worldgen/noise_settings", name, 11);
        const auto cell = check_noise(settings, bundle.world);
        const auto& block = text(object(settings, "default_block", 1), "Name");
        if (!block.starts_with("minecraft:") || block == "minecraft:air") unsupported("default block");
        const auto* graph = packs.resources("worldgen/density_function");
        const std::map<std::string, std::string> empty;
        auto samples = vertical_density(expression(settings), graph ? *graph : empty, bundle.world, cell);
        if (!samples) return std::unexpected(samples.error());

        return surface_column(bundle, field(settings, "surface_rule"), block, *samples);
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

} // namespace circuit::server

// SPDX-License-Identifier: AGPL-3.0-only
#include "density_preset.hpp"
#include "generation_guard.hpp"
#include "aquifer.hpp"
#include "carvers.hpp"
#include "biome_source.hpp"
#include "biome_population.hpp"
#include "registry_projection.hpp"
#include "biome_zoom.hpp"
#include "density.hpp"
#include "density_json.hpp"
#include "feature_order.hpp"
#include "feature_program.hpp"
#include "flat_tree.hpp"
#include "ore_deposits.hpp"
#include "ore_veins.hpp"
#include "surface_column.hpp"
#include "structure_floor.hpp"
#include "spatial_density.hpp"
#include <bit>
#include <circuit/gameplay/generation_meter.hpp>
#include <circuit/protocol/codec.hpp>
#include <algorithm>

namespace circuit::server {
namespace {
using namespace density_json;
using Meter = gameplay::GenerationMeter::Scope;

Json resource(const data::DataPacks& packs, std::string_view kind, std::string_view name, std::size_t count) {
    const auto* files = packs.resources(kind);
    if (!files) unsupported(kind);
    const auto it = files->find(std::string(name));
    if (it == files->end() || it->second.size() > 256 * 1024) unsupported(name);
    auto entry = Json::parse(it->second);
    if (!entry || entry->kind() != Kind::object || (count && entry->members().size() != count)) unsupported(name);
    return std::move(*entry);
}

struct Decoration {
    FeatureSchedule trees, ores, carvers;
    features::Schedule extra;
    [[nodiscard]] bool pending(unsigned first, unsigned last) const {
        for (unsigned i = first; i < last; ++i)
            for (const auto& entries : extra[i]) if (!entries.empty()) return true;
        return false;
    }
    std::vector<float> temperatures;
    std::bitset<256> frozen;
    gameplay::Terrain::WeatherTable weather;
    gameplay::Terrain::PopulationTable populations;
    bool spatial_climate{};
    bool builtin{}; // some noise settings are the original ones
    bool official{}; // see GeneratorRevision
};

void check_biome(const contracts::VersionBundle& bundle, const data::DataPacks& packs, std::string_view name,
                 Decoration* decoration) {
    const auto biome = resource(packs, "worldgen/biome", name, 0);
    if (decoration && decoration->spatial_climate) {
        const auto weather = read_climate(biome, true);
        // Client-facing colors, sounds and particles follow exactly the
        // selected release's registry schema. Server-only tables are
        // parsed independently, including references to absent actors.
        const auto& json = packs.resources("worldgen/biome")->at(std::string(name));
        const auto projected = project_registry_entry(bundle.protocol, "minecraft:worldgen/biome", name, json);
        if (!projected) unsupported(projected.error());
        decoration->populations.emplace(name, read_population(bundle, biome));
        decoration->carvers.push_back(carving::references(field(biome, "carvers")));
        const auto index = decoration->temperatures.size();
        if (index >= decoration->frozen.size()) unsupported("biome climate palette");
        decoration->frozen.set(index, weather.frozen);
        decoration->weather.emplace(name, weather);
        decoration->temperatures.push_back(weather.temperature);
    } else {
        const auto temperature = check_dry_plains(biome);
        if (decoration) decoration->temperatures.push_back(temperature);
    }
    const auto& features = field(biome, "features");
    if (features.kind() != Kind::array || features.items().size() > 11 ||
        ((!decoration || !decoration->spatial_climate) && features.items().size() != 11))
        unsupported("biome feature steps");
    const auto& steps = features.items();
    std::array<std::vector<std::string>, 11> per_step;
    for (std::size_t i = 0; i < steps.size(); ++i) {
        if (steps[i].kind() != Kind::array) unsupported("biome feature");
        if (steps[i].items().empty()) continue;
        if (!decoration || (!decoration->spatial_climate && i != 6 && i != 9)) unsupported("biome feature");
        if (steps[i].items().size() > 64) unsupported("feature count");
        auto& names = per_step[i];
        for (const auto& item : steps[i].items()) {
            if (item.kind() != Kind::string) unsupported("placed feature identifier");
            names.push_back(item.as_string());
        }
    }
    if (!decoration) return;
    decoration->ores.push_back(std::move(per_step[6]));
    decoration->trees.push_back(std::move(per_step[9]));
    for (std::size_t i = 0; i < per_step.size(); ++i)
        if (i != 6 && i != 9) decoration->extra[i].push_back(std::move(per_step[i]));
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
    NoiseRandom random;
};

NoiseShape check_noise(const Json& settings, contracts::WorldShape shape, bool builtin = false,
                       bool search = false) {
    // Natural spawning uses the live biome tables. This switch controls
    // the independent initial population of a newly generated column.
    if (builtin) {
        if (field(settings, "disable_mob_generation").kind() != Kind::boolean) unsupported("mob generation flag");
    } else flag(settings, "disable_mob_generation", true);
    const auto& local = field(settings, "aquifers_enabled");
    if (local.kind() != Kind::boolean) unsupported("aquifers_enabled");
    const auto& veins = field(settings, "ore_veins_enabled");
    if (veins.kind() != Kind::boolean) unsupported("ore_veins_enabled");
    const auto& legacy = field(settings, "legacy_random_source");
    if (legacy.kind() != Kind::boolean) unsupported("legacy_random_source");
    const auto level = integer(settings, "sea_level", shape.min_y, shape.min_y + shape.height);
    const auto& noise = object(settings, "noise", 4);
    integer(noise, "min_y", shape.min_y, shape.min_y);
    integer(noise, "height", shape.height, shape.height);
    integer(noise, "size_horizontal", 1, 4);
    const auto size = integer(noise, "size_vertical", 1, 4);
    const auto& fluid = field(settings, "default_fluid");
    const auto& name = text(fluid, "Name");
    if (builtin && name == "minecraft:air") {
        if (fluid.members().size() != 1 || level != shape.min_y || local.as_bool()) unsupported("dry noise field");
    } else {
        if (fluid.members().size() != 2 || (name != "minecraft:water" && name != "minecraft:lava"))
            unsupported("global fluid");
        expect(object(fluid, "Properties", 1), "level", "0");
    }
    // Spawn targets belong to the world spawn search. They do not
    // participate in the density, aquifer or surface program.
    if (!builtin && !search) array(settings, "spawn_target", 0);
    return {size * 4, {level, name == "minecraft:lava", local.as_bool()}, veins.as_bool(),
            legacy.as_bool() ? NoiseRandom::legacy : NoiseRandom::modern};
}

const Json& expression(const Json& settings, bool climate = false, bool preliminary = false, bool veins = false, bool local = false) {
    const auto& router = object(settings, "noise_router", 15);
    if (!climate) {
        for (auto k : {"temperature", "vegetation", "continents", "erosion", "depth", "ridges"})
            integer(router, k, 0, 0);
    }
    // A surface without the preliminary height test and without local
    // aquifers may still provide a valid, unused density constant.
    if (!preliminary) number(router, "initial_density_without_jaggedness", -1e6, 1e6);
    if (!local)
        for (auto k : {"barrier", "fluid_level_floodedness", "fluid_level_spread", "lava"})
            integer(router, k, 0, 0);
    if (!veins)
        for (auto k : {"vein_toggle", "vein_ridged", "vein_gap"}) integer(router, k, 0, 0);
    return field(router, "final_density");
}

// Match the selected release before reading any built-in definitions.
// A pack layered over vanilla may have replaced a referenced biome or
// density function even when the top-level preset itself is unchanged.
Json read_dimensions(const contracts::VersionBundle& bundle, const data::DataPacks& packs, std::string_view preset) {
    if (!world_preset_name(preset) || (!builtin_world_preset(preset) && !packs.builtin_experiment().empty()))
        unsupported("world preset name or experiment");
    if (builtin_world_preset(preset)) {
        if (!bundle.rules || bundle.rules->id != contracts::portal_rules || !layered_world_packs(bundle, packs))
            unsupported("built-in world preset requires v15, the matching vanilla pack and its biome reports");
    }
    const auto definition = resource(packs, "worldgen/world_preset", preset, 1);
    const auto& dimensions = field(definition, "dimensions");
    if (dimensions.kind() != Kind::object || !dimensions.find("minecraft:overworld") ||
        dimensions.members().size() > contracts::dimension_count) unsupported("world preset dimensions");
    for (const auto& [id, value] : dimensions.members())
        if (!contracts::dimension_by_name(id)) unsupported("dimension identifier");
    if (builtin_world_preset(preset)) {
        for (const auto level : contracts::level_order) {
            const auto id = contracts::dimension_name(level);
            const auto& dim = object(dimensions, id, 2);
            expect(dim, "type", id);
            const auto& gen = object(dim, "generator", 3);
            expect(gen, "type", "minecraft:noise");
            const bool end = level == contracts::DimensionId::the_end;
            const bool nether = level == contracts::DimensionId::the_nether;
            const std::string_view name = end ? "minecraft:end" : nether ? "minecraft:nether" :
                preset == "minecraft:normal" ? "minecraft:overworld" : preset;
            expect(gen, "settings", name);
            if (!packs.builtin_noise_settings(bundle, name)) unsupported("built-in world preset noise settings");
            const auto& biomes = object(gen, "biome_source", end ? 1 : 2);
            expect(biomes, "type", end ? "minecraft:the_end" : "minecraft:multi_noise");
            if (!end) expect(biomes, "preset", nether ? "minecraft:nether" : "minecraft:overworld");
        }
    }
    return dimensions;
}

Json read_settings(const contracts::VersionBundle& bundle, const data::DataPacks& packs,
                   const Json& dimensions, contracts::DimensionId level,
                   Json* biomes = nullptr, Decoration* decoration = nullptr) {
    const auto id = contracts::dimension_name(level);
    const auto& world = object(dimensions, id, 2);
    expect(world, "type", id);
    const auto& gen = object(world, "generator", 3);
    expect(gen, "type", "minecraft:noise");
    const auto& source = field(gen, "biome_source");
    if (source.kind() != Kind::object) unsupported("biome source");
    if (dimensions.members().size() == 1 && text(source, "type") == "minecraft:fixed" &&
        text(source, "biome") == "minecraft:plains") {
        if (source.members().size() != 2) unsupported("fixed plains source");
        check_biome(bundle, packs, "minecraft:plains", decoration);
    } else if (biomes) {
        *biomes = source;
    } else unsupported("biome source requires a spatial biome reader");

    const auto& name = text(gen, "settings");
    if (!density_preset_name(name)) {
        if (!decoration || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
            !packs.builtin_noise_settings(bundle, name))
            unsupported("noise settings identifier");
        const auto& kind = text(source, "type");
        using contracts::DimensionId;
        if (level == DimensionId::overworld) {
            if (name != "minecraft:overworld" && name != "minecraft:amplified" && name != "minecraft:large_biomes")
                unsupported("Overworld noise settings");
            const bool fixed = kind == "minecraft:fixed" && text(source, "biome") == "minecraft:plains";
            const bool named = kind == "minecraft:multi_noise" && source.find("preset") &&
                               text(source, "preset") == "minecraft:overworld";
            if (!fixed && !named) unsupported("Overworld noise source");
        } else if (level == DimensionId::the_nether) {
            if (name != "minecraft:nether" || kind != "minecraft:multi_noise" ||
                (source.find("preset") && text(source, "preset") != "minecraft:nether"))
                unsupported("Nether noise source");
        } else if (name != "minecraft:end" || kind != "minecraft:the_end")
            unsupported("End noise source");
        decoration->builtin = true;
    }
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
        const auto dimensions = read_dimensions(bundle, packs, preset);
        if (dimensions.members().size() != 1) unsupported("multiple dimensions require spatial terrain");
        const auto settings = read_settings(bundle, packs, dimensions, contracts::DimensionId::overworld);
        const auto [cell, sea, veins, random] = check_noise(settings, bundle.world);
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

namespace {
std::expected<gameplay::Terrain::Handle, std::string> read_profile(
    const contracts::VersionBundle& bundle, const data::DataPacks& packs, const Json& dimensions,
    contracts::DimensionId level, std::uint64_t seed, bool allow_biomes, gameplay::ClimateTies ties, bool structures,
    GeneratorRevision revision, const gameplay::Terrain::Pool& pool) {
    try {
        Json source;
        Decoration decoration;
        decoration.official = revision >= GeneratorRevision::official;
        decoration.spatial_climate = allow_biomes && bundle.rules && bundle.rules->id == contracts::portal_rules;
        const auto settings = read_settings(bundle, packs, dimensions, level, allow_biomes ? &source : nullptr, &decoration);
        // The Nether and End can use a shorter noise column than their
        // dimension's build height. Biome sampling still spans all sections.
        auto noise_shape = bundle.world;
        if (level != contracts::DimensionId::overworld) {
            noise_shape.height = integer(field(settings, "noise"), "height", 16, bundle.world.height);
            if (noise_shape.height % 16) unsupported("noise height must be a multiple of 16");
        }
        const bool search = level == contracts::DimensionId::overworld && decoration.spatial_climate;
        const auto [height, sea, enable_veins, random] = check_noise(settings, noise_shape, decoration.builtin, search);
        if (noise_shape.height != bundle.world.height && (sea.local || enable_veins))
            unsupported("local aquifers or veins in a partial-height density column");
        const auto width = 4 * integer(field(settings, "noise"), "size_horizontal", 1, 4);
        const auto& functions = definitions(packs, "worldgen/density_function");
        const auto& noises = definitions(packs, "worldgen/noise");
        BiomeMap biomes;
        const bool fixed = source.kind() == Kind::null;
        if (search || !fixed) {
            // A single fixed plains source has already been validated. It
            // still participates in spawn sampling, but retaining its grid
            // would change the saved generator profile of existing worlds.
            const auto& origin = fixed ? field(field(field(dimensions, contracts::dimension_name(level)),
                                                     "generator"), "biome_source") : source;
            auto map = compile_biomes(bundle, packs, origin, object(settings, "noise_router", 15), seed, width, height,
                                      ties, random, decoration.builtin, search ? &field(settings, "spawn_target") : nullptr);
            if (!map) return std::unexpected(map.error());
            if (fixed) biomes.initial_spawn_chunk = map->initial_spawn_chunk;
            else {
                biomes = std::move(*map);
                for (const auto& name : biomes.field->palette()) check_biome(bundle, packs, name, &decoration);
            }
        }
        biomes.official = decoration.official;
        biomes.revised = revision >= GeneratorRevision::revised;
        biomes.vegetation = revision >= GeneratorRevision::vegetation;
        biomes.placement = revision >= GeneratorRevision::placement;
        std::vector<gameplay::TreeLayer> trees;
        for (const auto& placement : feature_order(decoration.trees)) {
            auto feature = read_tree_placement(packs, placement.id);
            if (!feature) {
                if (!decoration.spatial_climate) unsupported(feature.error());
                // A mixed vegetation stage shares one ordinal space. Moving
                // just its non-tree members would renumber subsequent seeds.
                decoration.extra[9] = std::move(decoration.trees);
                trees.clear();
                break;
            }
            gameplay::Terrain::TreeMask mask;
            if (placement.biomes.count() != decoration.trees.size())
                mask = feature->biome_filter ? tree_mask(bundle, biomes, seed, placement.biomes)
                                             : woodland_origins(biomes, placement.biomes);
            trees.push_back({std::move(feature->tree), std::move(mask), feature->max_water_depth,
                             feature->ocean_floor && sea.level != bundle.world.min_y,
                             feature->soil, std::move(feature->selector)});
        }
        const auto& fill = text(field(settings, "default_block"), "Name");
        auto paints = SpatialSurface::compile(bundle, field(settings, "surface_rule"), fill,
                                               std::bit_cast<std::int64_t>(seed), noises,
                                               biomes.field ? &biomes : nullptr, sea, decoration.temperatures, random,
                                               decoration.builtin ? std::optional(noise_shape) : std::nullopt, decoration.frozen);
        if (!paints) return std::unexpected(paints.error());
        const auto& density = expression(settings, decoration.builtin || biomes.field || search,
                                         decoration.builtin || paints->needs_preliminary_surface() || sea.local,
                                         enable_veins, sea.local);
        auto graph = SpatialDensity::compile(density, functions, noises, std::bit_cast<std::int64_t>(seed),
                                             noise_shape, width, height, random);
        if (!graph) return std::unexpected(graph.error());
        std::optional<SpatialDensity> initial;
        if (paints->needs_preliminary_surface()) {
            const auto& router = field(settings, "noise_router");
            auto estimate = SpatialDensity::compile(field(router, "initial_density_without_jaggedness"),
                                                    functions, noises, std::bit_cast<std::int64_t>(seed),
                                                    noise_shape, width, height, random);
            if (!estimate) return std::unexpected(estimate.error());
            initial.emplace(std::move(*estimate));
        }
        std::optional<Aquifer> aquifer;
        if (sea.local)
            aquifer.emplace(field(settings, "noise_router"), functions, noises, std::bit_cast<std::int64_t>(seed),
                            bundle.world, width, height, sea.level, sea.lava, random);
        const bool ores = std::ranges::any_of(decoration.ores, [](const auto& names) { return !names.empty(); });
        const bool tunnels = std::ranges::any_of(decoration.carvers, [](const auto& list) { return !list.empty(); });
        if (!sea.local && !enable_veins && trees.empty() && !ores && !tunnels && !decoration.pending(0, 11) &&
            sea.level == bundle.world.min_y && !biomes.field && !search &&
            !graph->uses_noise() && !paints->uses_noise())
            unsupported("height-only graph for a spatial preset");
        const auto palette = paints->materials();
        std::vector<std::string> materials(palette.begin(), palette.end());
        std::optional<OreVeins> veins;
        if (enable_veins)
            veins.emplace(field(settings, "noise_router"), functions, noises, std::bit_cast<std::int64_t>(seed),
                          bundle.world, width, height, materials, random);
        auto carvers = carving::compile(bundle, packs, decoration.carvers, seed, noise_shape, sea.level, sea.lava,
                                        biomes.field, aquifer, materials);
        carvers.dry_cover = biomes.placement;
        const auto cave_air = carvers.cave_air;
        std::vector<OreDeposit> deposits;
        if (ores && decoration.official) decoration.extra[6] = std::move(decoration.ores);
        else if (ores) {
            auto candidate = materials;
            try {
                deposits = read_ores(bundle, packs, decoration.ores, candidate);
                materials = std::move(candidate);
            } catch (const std::invalid_argument&) {
                if (!decoration.spatial_climate) throw;
                decoration.extra[6] = std::move(decoration.ores);
            }
        }
        gameplay::Terrain::StructureSurvey survey;
        // Noise veins and carvers finish before the piece writes. The
        // projection still sees the unpainted and uncarved density field.
        const bool direct = !sea.local && !ores && trees.empty() && !decoration.pending(0, 11) &&
                            sea.level == bundle.world.min_y;
        const bool staged = structures && (!direct || needs_structure_stages(packs));
        StructureFloor floor;
        if (staged) floor = structure_floor(*graph, noise_shape, sea.level, aquifer);
        if (direct || staged) {
            survey = [field = *graph, extent = bundle.world, sea, aquifer](contracts::ChunkPos pos) {
                const Meter scope("survey", nullptr, pos);
                auto [samples, local] = survey_ground(field, aquifer, pos);
                samples.solid.resize(static_cast<std::size_t>(extent.height) * 256);
                const auto top = density_heights(extent, sea.level, samples.solid, local);
                gameplay::Terrain::StructureHeights heights;
                for (std::size_t i = 0; i < heights.size(); ++i)
                    heights[i] = static_cast<std::int16_t>(extent.min_y + top[i]);
                return heights;
            };
        }
        auto generate = [field = std::move(*graph), surface = *paints, initial = std::move(initial),
             aquifer, veins = std::move(veins), carvers = std::move(carvers), extent = bundle.world](
                contracts::ChunkPos pos, const StructureRelief& adjustment) {
                const Meter scope("plain column", nullptr, pos);
                const auto stage = [&](std::string_view name, auto work) {
                    const Meter inner(name, nullptr, pos);
                    return work();
                };
                // Few columns have a structure that bends the ground. The
                // others need to know only which cells are solid, and the
                // density itself where an aquifer presses on a wall.
                std::vector<double> bent;
                if (adjustment) stage("relief of structures", [&] {
                    adjustment(pos, [&]() -> std::span<double> {
                        if (bent.empty()) bent = stage("density", [&] { return field.column(pos); });
                        return bent;
                    });
                });
                Solids samples;
                if (!bent.empty()) samples = bent;
                else {
                    const auto exact = stage("aquifer", [&] { return aquifer ? aquifer->pressure(pos) : TileLevels{}; });
                    samples = stage("density", [&] { return field.ground(pos, exact); });
                }
                samples.solid.resize(static_cast<std::size_t>(extent.height) * 256);
                const auto corners = stage("preliminary surface", [&] {
                    return initial ? std::optional(initial->preliminary_surface(pos)) : std::nullopt; });
                const auto local = stage("aquifer", [&] { return aquifer ? aquifer->fill(pos, samples) : Aquifer::Cells{}; });
                auto result = stage("surface", [&] { return surface.paint(pos, samples, corners, local); });
                if (veins) stage("veins", [&] { veins->apply(pos, samples.solid, local, result); });
                stage("carvers", [&] { carvers.apply(pos, result); });
                return result;
            };
        using Terrain = gameplay::Terrain;
        using Materials = Terrain::Materials;
        Terrain::Sample substrate = [generate](contracts::ChunkPos pos) { return generate(pos, {}); };
        if (!staged && !decoration.pending(0, 6) && !deposits.empty()) {
            substrate = place_ores(std::move(substrate), bundle.world, seed, std::move(deposits), biomes, cave_air);
            deposits.clear();
        }
        auto ground = Terrain::create(bundle, seed, materials, std::move(substrate), biomes.field,
                                      sea.level, Materials::natural,
                                      std::move(decoration.weather), std::move(decoration.populations),
                                      biomes.initial_spawn_chunk, std::move(survey));
        if (!ground) return ground;
        ground = Terrain::with_pool(std::move(*ground), pool);
        StructureStages phases{};
        if (staged) {
            // Count every possible feature read window on each side of a
            // structure stage. The source may have no active starts here.
            int reach = (aquifer ? 1 : 0) + (deposits.empty() ? 0 : 3) + (trees.empty() ? 0 : 4);
            unsigned first = 0;
            for (const unsigned end : {3u, 4u, 6u, 7u, 9u, 11u}) {
                if (decoration.pending(first, end)) reach += 4;
                first = end;
            }
            auto plan = structure_stages(bundle, seed, packs, level, *ground, noise_shape, std::move(floor), reach,
                                         revision, biomes);
            if (!plan) return std::unexpected(plan.error());
            phases = std::move(*plan);
            if (phases.relief) {
                const auto palette = (*ground)->palette();
                *ground = guarded_features(bundle, *ground, {palette.begin(), palette.end()},
                    [generate = std::move(generate), relief = std::move(phases.relief)](contracts::ChunkPos pos) {
                        return generate(pos, relief);
                    });
            }
        }
        // Each decoration stage sees all previous features and structures.
        // A structure scheduled at this stage precedes its placed features.
        const auto bare = features::undecorated(*ground);
        const auto apply = [&](unsigned first, unsigned last) {
            const auto run = [&](unsigned a, unsigned b) {
                if (decoration.pending(a, b))
                    *ground = features::decorate(bundle, packs, *ground, bare, biomes, decoration.extra, a, b, seed, noise_shape);
            };
            for (unsigned step = first; step < last; ++step) if (phases.before[step]) {
                run(first, step);
                *ground = phases.before[step](*ground, phases.index, packs, biomes);
                first = step;
            }
            run(first, last);
        };
        unsigned first = 0;
        if (deposits.empty() && trees.empty()) {
            apply(first, 11);
        } else {
            if (!deposits.empty()) {
                apply(first, 6);
                auto underlying = place_ores([source = *ground](contracts::ChunkPos p) { return source->column(p); },
                                             bundle.world, seed, std::move(deposits), biomes, cave_air);
                const auto palette = (*ground)->palette();
                *ground = guarded_features(bundle, *ground, {palette.begin(), palette.end()}, std::move(underlying));
                first = 7;
            }
            if (trees.empty()) apply(first, 11);
            else {
                apply(first, 9);
                ground = Terrain::with_forest(bundle, std::move(*ground), trees);
                if (!ground) return ground;
                apply(10, 11);
            }
        }
        if (aquifer && ground)
            ground = gameplay::Terrain::with_fluid_contacts(std::move(*ground),
                [field = std::move(*aquifer)](contracts::ChunkPos pos) { return field.contact_probe(pos); }, width);
        if (phases.index && ground) *ground = Terrain::with_structures(std::move(*ground), std::move(phases.index));
        return ground;
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

} // namespace

std::expected<gameplay::Terrain::Handle, std::string> read_spatial_preset(
    const contracts::VersionBundle& bundle, const data::DataPacks& packs, std::string_view preset, std::uint64_t seed,
    bool allow_biomes, gameplay::ClimateTies ties, bool structures, GeneratorRevision revision) {
    try {
        if (builtin_world_preset(preset)) revision = std::max(revision, GeneratorRevision::official);
        if (structures && (!allow_biomes || !bundle.rules || bundle.rules->id != contracts::portal_rules))
            unsupported("a structure stage needs v15 spatial biomes");
        const auto dimensions = read_dimensions(bundle, packs, preset);
        if (dimensions.members().size() > 1 &&
            (!allow_biomes || !bundle.rules || bundle.rules->id != contracts::portal_rules))
            unsupported("multiple dimensions require spatial biomes and dimension rules");
        using contracts::DimensionId;
        const auto pool = features::proposal_pool();
        auto root = read_profile(bundle, packs, dimensions, DimensionId::overworld, seed, allow_biomes, ties, structures,
                                 revision, pool);
        if (!root) return root;
        for (const auto level : {DimensionId::the_nether, DimensionId::the_end}) {
            if (!dimensions.find(contracts::dimension_name(level))) continue;
            auto projected = bundle;
            projected.world = bundle.shape(level);
            auto other = read_profile(projected, packs, dimensions, level, seed, true, ties, structures, revision, pool);
            if (!other) return std::unexpected(other.error());
            root = gameplay::Terrain::with_dimension(bundle, std::move(*root), level, std::move(*other));
            if (!root) return root;
        }
        return root;
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

} // namespace circuit::server

// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/density_preset.hpp"
#include "../support/density_pack.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace {
using namespace circuit;
using test::DensityPack;
using test::require;

std::vector<gameplay::BlockState> states(const gameplay::Terrain& source, const gameplay::Terrain::Cells& cells) {
    std::vector<gameplay::BlockState> result;
    for (auto cell : cells) result.push_back(source.palette()[cell]);
    return result;
}

data::DataPacks read(const contracts::VersionBundle& version, const DensityPack& pack) {
    pack.save();
    auto loaded = data::DataPacks::load(version, {{}, {pack.root}}, {});
    if (!loaded) throw std::invalid_argument(loaded.error());
    return std::move(*loaded);
}

CIRCUIT_TEST("density presets compile two independent profiles at negative and positive heights") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(version);
        DensityPack pack;
        auto profile = server::read_density_preset(bundle, read(bundle, pack), "lab:hollow");
        const gameplay::FlatLayers hollow{{"minecraft:stone", 41}, {"minecraft:air", 16}, {"minecraft:stone", 19},
                                          {"minecraft:air", 9}, {"minecraft:stone", 27}};
        require(profile && *profile == hollow, "both gaps include zero density and stop before the next solid layer");
        pack.replace(pack.settings, "minecraft:stone", "minecraft:sandstone");
        pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
        pack.files[pack.shape] = R"({"type":"squeeze","argument":{"type":"min",
            "argument1":{"type":"add","argument1":-9,"argument2":{"type":"mul","argument1":-1,"argument2":"lab:y"}},
            "argument2":{"type":"half_negative","argument":{"type":"add","argument2":-6,
                "argument1":{"type":"abs","argument":{"type":"add","argument1":"lab:y","argument2":36}}}}}})";
        profile = server::read_density_preset(bundle, read(bundle, pack), "lab:hollow");
        const gameplay::FlatLayers ledge{{"minecraft:sandstone", 22}, {"minecraft:air", 13}, {"minecraft:sandstone", 20}};
        require(profile && *profile == ledge, "retained both negative layers and trimmed only the top air");
    }
}

CIRCUIT_TEST("density presets require a closed column without structures, decoration or spatial inputs") {
    const auto& b = **contracts::BundleRegistry::select_for_simulation("java-1.21.8");
    DensityPack original;
    const auto stack = read(b, original);
    for (auto id : {"hollow", "minecraft:normal", "lab:./hollow", ":hollow", "lab:missing", "lab://hollow"})
        require(!server::read_density_preset(b, stack, id), id);
    const auto reject = [&](const char* path, std::string_view from, std::string_view to) {
        DensityPack pack;
        pack.replace(path, from, to);
        require(!server::read_density_preset(b, read(b, pack), "lab:hollow"), from);
    };
    reject(original.plains, R"("carvers":[])", R"("carvers":["lab:cave"])");
    reject(original.plains, "[],[]", R"([],["lab:tree"])");
    reject(original.plains, R"("spawners":{})", R"("spawners":{"creature":[]})");
    reject(original.preset, "minecraft:fixed", "minecraft:multi_noise");
    reject(original.preset, "lab:hollow", "lab:absent");
    reject(original.preset, R"("dimensions":{)", R"("dimensions":{"lab:extra":{},)");
    reject(original.settings, R"("aquifers_enabled":false)", R"("aquifers_enabled":true)");
    reject(original.settings, R"("sea_level":-64)", R"("sea_level":-63)");
    reject(original.settings, R"("ore_veins_enabled":false)", R"("ore_veins_enabled":true)");
    reject(original.settings, R"("height":384)", R"("height":256)");
    reject(original.settings, R"("size_vertical":2)", R"("size_vertical":1.5)");
    reject(original.settings, R"("size_horizontal":1)", R"("size_vertical":2)");
    reject(original.settings, R"("temperature":0)", R"("temperature":"lab:y")");
    reject(original.settings, "minecraft:stone", "minecraft:sand");
    reject(original.settings, R"("lab:shape")", "0");
    reject(original.settings, R"("lab:shape")", "1");
    reject(original.settings, R"("sequence":[])", R"("sequence":[{}])");
    reject(original.shape, "lab:y", "lab:shape");
    reject(original.gradient, "minecraft:y_clamped_gradient", "minecraft:noise");
}

CIRCUIT_TEST("density presets use the global fluid below sea level only on the spatial path") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(version);
        DensityPack pack;
        pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":35)");
        const auto make = [&] {
            const auto data = read(bundle, pack);
            require(!server::read_density_preset(bundle, data, "lab:hollow"), "do not lose fluids in a layer preset");
            return server::read_spatial_preset(bundle, data, "lab:hollow", 5);
        };
        const auto wet = make().value();
        const auto cells = wet->column({-3, 1});
        require(wet->sea_level() == 35, "the generator retains the selected level for monster spawning");
        const auto palette = wet->palette();
        require(palette[cells[48 * 256]] == gameplay::blocks::water_source() &&
                palette[cells[80 * 256]] == gameplay::blocks::water_source() &&
                palette[cells[99 * 256]] == gameplay::blocks::stone(), "fill both flooded cavities");
        pack.replace(pack.settings, "minecraft:water", "minecraft:lava");
        const auto hot = make().value();
        const auto other = hot->column({12, -32});
        require(gameplay::is_lava_source(hot->palette()[other[48 * 256]]), "select lava for the same cavity");
        pack.replace(pack.settings, R"("level":"0")", R"("level":"4")");
        require(!make(), "flowing defaults are unsupported");
        pack.replace(pack.settings, R"("level":"4")", R"("level":"0")");
        pack.replace(pack.settings, "minecraft:lava", "minecraft:glass");
        require(!make(), "a solid is not a default fluid");
        pack.replace(pack.settings, "minecraft:glass", "minecraft:water");
        pack.replace(pack.settings, R"("aquifers_enabled":false)", R"("aquifers_enabled":true)");
        const auto local = make().value();
        const auto filled = local->column({-3, 1});
        require(local->palette()[filled[48 * 256]] == gameplay::blocks::water_source(),
                "below the global line with no preliminary land surface");
        pack.replace(pack.settings, R"("aquifers_enabled":true)", R"("aquifers_enabled":1)");
        require(!make(), "a non-boolean is not an aquifer mode");
    }
}

CIRCUIT_TEST("a dry fixed biome can carry the same complete tree feature on shaped and level surfaces") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        for (bool spatial : {false, true}) {
            DensityPack pack;
            if (spatial) pack.spatial();
            pack.forest();
            const auto data = read(b, pack);
            require(!server::read_density_preset(b, data, "lab:hollow"), "no silent conversion to bare layers");
            const auto trees = server::read_spatial_preset(b, data, "lab:hollow", 41, true).value();
            const auto ground = server::read_spatial_preset(b, data, "lab:hollow", 42, true).value();
            require(trees->matches(b, 41) && !trees->biomes(), "fixed plains retain standard synchronization");
            const auto cells = trees->column({-1,-1});
            require(cells != ground->column({-1,-1}) && trees->column({-1,-1}) == cells, "seeded coverage");
            const auto& old = **contracts::BundleRegistry::select_for_replay(id, contracts::player_rules);
            require(!server::read_spatial_preset(old, read(old, pack), "lab:hollow", 41, true), "requires portal rules");
        }
        for (int which : {0, 1, 2, 3, 4}) {
            DensityPack pack;
            pack.spatial();
            pack.forest();
            switch (which) {
            case 0: pack.files.erase(pack.tree); break;
            case 1: pack.replace(pack.placement, "WORLD_SURFACE_WG", "BROKEN_SURFACE"); break;
            case 2: pack.replace(pack.plains, R"(["lab:canopy"])", R"(["lab:canopy","lab:canopy"])"); break;
            case 3:
                pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":-63)");
                pack.replace(pack.placement, "WORLD_SURFACE_WG", "OCEAN_FLOOR_WG");
                break;
            case 4: pack.replace(pack.tree, R"("upper_size":1)", R"("upper_size":17)"); break;
            }
            const auto result = server::read_spatial_preset(b, read(b, pack), "lab:hollow", 41, true);
            if (which == 3) {
                require(result.has_value(), "the first source layer permits ocean floor placement");
                const auto first = (*result)->column({0, 0});
                (void)(*result)->column({4, 4});
                require((*result)->column({0, 0}) == first, "the same surface after cache eviction");
            } else {
                require(!result, "invalid tree or placement");
            }
        }
    }
}

CIRCUIT_TEST("woodland membership belongs to the selected placement at the root height") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        DensityPack pack;
        pack.files["data/minecraft/worldgen/biome/desert.json"] = pack.files[pack.plains];
        pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})",
                     R"({"type":"minecraft:checkerboard","scale":0,"biomes":["minecraft:plains","minecraft:desert"]})");
        pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":63,"to_y":64,"from_value":1,"to_value":-1})";
        const auto compile = [&] {
            return server::read_spatial_preset(b, read(b, pack), "lab:hollow", 41, true);
        };
        const auto bare = compile().value();
        pack.forest();
        pack.replace(pack.placement, R"([{"type":"minecraft:in_square"})",
                     R"([{"type":"minecraft:count","count":16},{"type":"minecraft:in_square"})");
        const auto unfiltered = compile().value();
        pack.replace(pack.placement, R"("WORLD_SURFACE_WG"}])", R"("WORLD_SURFACE_WG"},{"type":"minecraft:biome"}])");
        const auto woods = compile().value();
        require(woods->biomes() && woods->has_trees(), "the mask does not replace the biome source");
        const auto repeated = compile().value();
        int planted = 0;
        for (auto pos : {contracts::ChunkPos{0, 0}, contracts::ChunkPos{-1, 0}, contracts::ChunkPos{0, -1},
                         contracts::ChunkPos{-1, -1}}) {
            const auto original = bare->column(pos);
            const auto grown = woods->column(pos);
            const auto cells = woods->biomes()->column(pos);
            require(cells == bare->biomes()->column(pos) && cells.size() == 1536, "keep the volume");
            for (int z = 4; z < 12; ++z) for (int x = 4; x < 12; ++x) {
                const auto i = 128 * 256 + 16 * z + x;
                require(!original[i], "first free block");
                if (grown[i]) {
                    ++planted;
                    require(cells[32 * 16 + (z / 4) * 4 + (x / 4)] == 0, "no trunk deep inside the bare biome");
                }
            }
        }
        require(unfiltered->column({-1, 0}) != woods->column({-1, 0}), "filter changes the placement stream");
        require(planted > 0 && woods->column({-1,-1}) == repeated->column({-1,-1}) &&
                repeated->column({0,0}) == woods->column({0,0}), "independent of column traversal");

        const auto saved = pack.files[pack.placement];
        pack.replace(pack.placement, R"("type":"minecraft:biome")", R"("type":"minecraft:biome","extra":1)");
        require(!compile(), "unrecognised filter fields");
        pack.files[pack.placement] = saved;
        pack.replace(pack.placement, R"({"type":"minecraft:biome"})",
                     R"({"type":"minecraft:biome"},{"type":"minecraft:biome"})");
        // A filter draws nothing, so naming it twice keeps every tree.
        const auto twice = compile().value();
        for (const contracts::ChunkPos pos : {contracts::ChunkPos{-1, 0}, contracts::ChunkPos{0, 0}})
            require(states(*twice, twice->column(pos)) == states(*woods, woods->column(pos)),
                "a repeated biome filter");
        pack.files[pack.placement] = saved;
        auto& other = pack.files["data/minecraft/worldgen/biome/desert.json"];
        other = pack.files[pack.plains];
        require(compile().has_value(), "two biomes can reference one shared feature");
        other.replace(other.find("lab:canopy"), 10, "lab:second");
        pack.files["data/lab/worldgen/placed_feature/second.json"] = saved;
        const auto split = compile().value();
        require(split->column({0, 0}) != woods->column({0, 0}), "distinct identities have distinct streams");
        pack.replace(pack.plains, R"(["lab:canopy"])", R"(["lab:canopy","lab:second"])");
        require(compile().has_value(), "one biome can use both placements");
        pack.replace("data/minecraft/worldgen/biome/desert.json", R"(["lab:second"])", R"(["lab:second","lab:canopy"])");
        require(!compile(), "a cycle between the two lists is invalid");
        pack.replace("data/minecraft/worldgen/biome/desert.json", R"(["lab:second","lab:canopy"])", R"(["lab:missing"])");
        require(!compile(), "every named placement must resolve");
    }
}

CIRCUIT_TEST("unfiltered woodland placements include diagonal origins once and stop at the next column") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        DensityPack pack;
        constexpr auto fixed = R"({"type":"minecraft:fixed","biome":"minecraft:plains"})";
        constexpr auto grid = R"({"type":"minecraft:checkerboard","scale":2,
            "biomes":["minecraft:plains","minecraft:desert","minecraft:desert"]})";
        constexpr auto other = "data/minecraft/worldgen/biome/desert.json";
        pack.files[other] = pack.files[pack.plains];
        pack.replace(pack.preset, fixed, grid);
        pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":63,"to_y":64,"from_value":1,"to_value":-1})";
        const auto compile = [&] {
            return server::read_spatial_preset(b, read(b, pack), "lab:hollow", 41, true).value();
        };
        const auto bare = compile();
        pack.forest();
        pack.replace(pack.placement, R"([{"type":"minecraft:in_square"})",
                     R"([{"type":"minecraft:count","count":8},{"type":"minecraft:in_square"})");
        const auto woods = compile();
        pack.files[other] = pack.files[pack.plains];
        const auto everywhere = compile();
        const auto roots = [](const auto& generator, contracts::ChunkPos pos) {
            const auto column = generator->column(pos);
            std::bitset<256> used;
            for (int i = 0; i < 256; ++i) used.set(i, column[128 * 256 + i] != 0);
            return used;
        };
        const auto check = [&](contracts::ChunkPos pos, bool allowed) {
            const auto empty = roots(bare, pos);
            const auto full = roots(everywhere, pos);
            require(empty.none() && full.any(), "controls for seeded planting");
            require(roots(woods, pos) == (allowed ? full : empty), "one source stream per eligible column");
        };
        check({4, 4}, true);
        check({5, 4}, false);
        check({-1, -1}, true);
        check({-2, -1}, false);
        check({0, 0}, true);
        check({4, 4}, true);
        constexpr auto edge = contracts::world_border / 16;
        require(!woods->column({-edge, edge - 1}).empty(), "clip the neighbourhood at the border");
    }
}

CIRCUIT_TEST("unfiltered woodland can use a buried climate band while a biome modifier tests the root") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        DensityPack pack;
        pack.files["data/minecraft/worldgen/biome/desert.json"] = pack.files[pack.plains];
        pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})",
                     R"({"type":"minecraft:multi_noise","biomes":[
            {"biome":"minecraft:plains","parameters":{"temperature":0,"humidity":0,"continentalness":0,
                "erosion":0,"depth":-1,"weirdness":0,"offset":0}},
            {"biome":"minecraft:desert","parameters":{"temperature":0,"humidity":0,"continentalness":0,
                "erosion":0,"depth":1,"weirdness":0,"offset":0}}]})");
        pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":63,"to_y":64,"from_value":1,"to_value":-1})";
        pack.replace(pack.settings, R"("depth":0)", R"("depth":"lab:y")");
        const auto compile = [&] {
            return server::read_spatial_preset(b, read(b, pack), "lab:hollow", 41, true).value();
        };
        const auto bare = compile();
        pack.forest();
        const auto spread = compile();
        pack.replace(pack.placement, R"("WORLD_SURFACE_WG"}])", R"("WORLD_SURFACE_WG"},{"type":"minecraft:biome"}])");
        const auto masked = compile();
        for (auto pos : {contracts::ChunkPos{4, -5}, contracts::ChunkPos{-1, 2}}) {
            const auto cells = masked->biomes()->column(pos);
            require(cells.front() == 0 && cells.back() == 1, "climate crosses the ground");
            const auto plain = bare->column(pos);
            require(spread->column(pos) != plain && masked->column(pos) == plain, "only the unfiltered tree can grow");
        }
    }
}

CIRCUIT_TEST("woodland placement applies surface water depth between horizontal scatter and the heightmap") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        DensityPack pack;
        pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":63,"to_y":64,"from_value":1,"to_value":-1})";
        pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":66)");
        const auto compile = [&] {
            return server::read_spatial_preset(b, read(b, pack), "lab:hollow", 41, true);
        };
        const auto bare = compile().value()->column({0, 0});
        pack.forest();
        pack.replace(pack.placement, R"([{"type":"minecraft:in_square"})",
                     R"([{"type":"minecraft:count","count":8},{"type":"minecraft:in_square"})");
        const auto wet = compile().value()->column({0, 0});
        require(wet != bare, "world surface includes the two-block sea");
        constexpr auto height = R"({"type":"minecraft:heightmap")";
        constexpr auto depth = R"({"type":"minecraft:surface_water_depth_filter","max_water_depth":2})";
        pack.replace(pack.placement, height, std::string(depth) + "," + height);
        require(compile().value()->column({0, 0}) == wet, "exact depth retains the source stream");
        pack.replace(pack.placement, R"("max_water_depth":2)", R"("max_water_depth":1)");
        require(compile().value()->column({0, 0}) == bare, "deep roots are excluded");
        pack.replace(pack.placement, R"("max_water_depth":1)", R"("max_water_depth":0)");
        pack.replace(pack.placement, "WORLD_SURFACE_WG", "OCEAN_FLOOR_WG");
        require(compile().value()->column({0, 0}) == bare, "ocean floor with a dry-site restriction");
        pack.replace(pack.settings, R"("sea_level":66)", R"("sea_level":64)");
        require(compile().value()->column({0, 0}) != bare, "the dry ground still grows trees");
        const auto dry = compile().value()->column({0, 0});
        pack.replace(pack.placement, "OCEAN_FLOOR_WG", "WORLD_SURFACE_WG");
        require(compile().value()->column({0, 0}) == dry, "dry heightmaps agree");
        const auto valid = pack.files[pack.placement];
        for (auto bad : {"-1", "1.5", "2147483648", "true", "0,\"x\":0"}) {
            pack.files[pack.placement] = valid;
            pack.replace(pack.placement, R"("max_water_depth":0)", std::string(R"("max_water_depth":)") + bad);
            require(!compile(), "an invalid limit cannot turn off filtering");
        }
        pack.files[pack.placement] = valid;
        pack.replace(pack.placement, height, std::string(depth) + "," + height);
        // Modifiers form a pipeline, so passing the same check twice changes
        // nothing. This also runs the general program, whose generation
        // heightmap must not see the trees planted earlier in the column.
        // The two programs number their palettes differently.
        const auto twice = compile().value();
        pack.files[pack.placement] = valid;
        require(states(*twice, twice->column({0, 0})) == states(*compile().value(), dry), "repeated depth modifiers");
    }
}

CIRCUIT_TEST("woodland ocean floor roots displace only water and keep wet leaves at their original heights") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        DensityPack pack;
        pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":63,"to_y":64,"from_value":1,"to_value":-1})";
        pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":72)");
        const auto compile = [&] {
            return server::read_spatial_preset(b, read(b, pack), "lab:hollow", 41, true).value();
        };
        const auto base = compile();
        const auto bare = base->column({0, 0});
        pack.forest();
        pack.replace(pack.placement, "WORLD_SURFACE_WG", "OCEAN_FLOOR_WG");
        pack.replace(pack.placement, R"([{"type":"minecraft:in_square"})",
                     R"([{"type":"minecraft:count","count":8},{"type":"minecraft:in_square"})");
        const auto forest = compile();
        const auto cells = forest->column({0, 0});
        unsigned roots{}, wet{}, water{};
        for (std::size_t i = 0; i < cells.size(); ++i) {
            const auto block = forest->palette()[cells[i]];
            const auto original = base->palette()[bare[i]];
            const int y = static_cast<int>(i / 256) + b.world.min_y;
            if (block == original) {
                if (block == gameplay::blocks::water_source()) ++water;
                continue;
            }
            require(y >= 63, "no edit below the support");
            if (y == 63) ++roots;
            if (y == 64)
                require(original == gameplay::blocks::water_source() && !gameplay::waterlogged_block(block),
                        "the first log displaces a source");
            if (gameplay::waterlogged_block(block)) {
                ++wet;
                require(y < 72 && original == gameplay::blocks::water_source(), "leaves only retain existing water");
            }
        }
        require(roots && wet && water, "underwater trunks, waterlogged foliage and intact sources");
        constexpr auto height = R"({"type":"minecraft:heightmap")";
        constexpr auto depth = R"({"type":"minecraft:surface_water_depth_filter","max_water_depth":8})";
        pack.replace(pack.placement, height, std::string(depth) + "," + height);
        require(compile()->column({0, 0}) == cells, "a source exactly at the depth limit is included");
        pack.replace(pack.placement, R"("max_water_depth":8)", R"("max_water_depth":7)");
        require(compile()->column({0, 0}) == bare, "deeper placements stop before site preparation");
        for (int x = -7; x <= 7; ++x) (void)forest->column({x, -1});
        require(forest->column({0, 0}) == cells, "the submerged canopy is independent of cache history");
    }
}

void configure_veins(DensityPack& pack, bool margins) {
    pack.replace(pack.settings, R"("ore_veins_enabled":false)", R"("ore_veins_enabled":true)");
    pack.files[pack.gradient] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":319,"from_value":-64,"to_value":319})";
    pack.files[pack.shape] = R"({"type":"minecraft:range_choice","input":"lab:y","min_inclusive":-1000,
        "max_exclusive":90,"when_in_range":1,"when_out_of_range":-1})";
    if (margins) {
        pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
        pack.replace(pack.settings, R"("vein_toggle":0,"vein_ridged":0,"vein_gap":0)", R"(
            "vein_toggle":{"type":"range_choice","input":"lab:y","min_inclusive":-1000,"max_exclusive":0,
                "when_in_range":-0.5,"when_out_of_range":0.5},
            "vein_ridged":{"type":"range_choice","input":"lab:y","min_inclusive":17,"max_exclusive":21,
                "when_in_range":0,"when_out_of_range":-0.25},
            "vein_gap":{"type":"range_choice","input":"lab:y","min_inclusive":-1000,"max_exclusive":0,
                "when_in_range":-0.3,"when_out_of_range":-0.299})");
    } else {
        pack.replace(pack.settings, R"("vein_toggle":0,"vein_ridged":0)", R"(
            "vein_toggle":{"type":"range_choice","input":"lab:y","min_inclusive":-1000,"max_exclusive":0,
                "when_in_range":-0.8,"when_out_of_range":0.8},"vein_ridged":-1)");
    }
}

CIRCUIT_TEST("ore veins retain every iron and copper material in reversed column orders") {
    constexpr std::array<contracts::ChunkPos, 10> positions{{
        {-1,-1},{-1,0},{0,-1},{0,0},{1,0},{255,0},{256,0},{256,-1},{-515,457},{-514,457}}};
    const std::array materials{
        "minecraft:air","minecraft:stone","minecraft:granite","minecraft:copper_ore",
        "minecraft:raw_copper_block","minecraft:tuff","minecraft:deepslate_iron_ore","minecraft:raw_iron_block"};
    using Totals = std::array<unsigned, 8>;
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(release, contracts::portal_rules);
        for (bool margins : {false, true}) {
            DensityPack pack;
            configure_veins(pack, margins);
            const auto data = read(b, pack);
            const auto seed = margins ? static_cast<std::uint64_t>(-7294161942382654731LL) : 835017ULL;
            require(!server::read_density_preset(b, data, "lab:hollow"), "veins require a spatial reader");
            const auto land = server::read_spatial_preset(b, data, "lab:hollow", seed, true).value();
            const auto other = server::read_spatial_preset(b, data, "lab:hollow", seed, true).value();
            require(land->palette().size() == materials.size(), "six vein products and original rock");
            require(land->palette().front() == gameplay::blocks::air(), "zero remains air");
            for (std::size_t i = 1; i < materials.size(); ++i) {
                const std::array rows{gameplay::FlatLayer{materials[i], 1}};
                require(gameplay::expand_flat_layers(b, rows).value().front() == land->palette()[i], materials[i]);
            }
            const auto first = land->column(positions.back());
            Totals total{};
            for (auto pos : positions) {
                const auto cells = land->column(pos);
                for (std::size_t i = 0; i < cells.size(); ++i) {
                    ++total.at(cells[i]);
                    if (cells[i] < 2) continue;
                    const int y = static_cast<int>(i / 256) - 64;
                    const int edge = margins ? 11 : 0;
                    if (cells[i] <= 4)
                        require(y >= edge && y <= 50 - edge && (!margins || y < 17 || y >= 21), "copper envelope");
                    else require(y >= -60 + edge && y <= -8 - edge, "iron envelope");
                }
            }
            for (std::size_t i = positions.size(); i > 0; --i) {
                const auto pos = positions[i - 1];
                require(other->column(pos) == land->column(pos), "a column has no external random cursor");
            }
            const Totals expected = margins ? Totals{588800,293882,35636,8868,190,44476,10951,237}
                                            : Totals{588800,206803,64694,26915,531,66700,28026,571};
            require(total == expected && land->column(positions.back()) == first, "ten columns per observed preset");
        }
    }
}

CIRCUIT_TEST("ore veins reject malformed router settings and preserve open cavities and painted defaults") {
    const auto& b = **contracts::BundleRegistry::select_for_replay("java-1.21.8", contracts::portal_rules);
    for (int which : {0, 1, 2, 3, 4}) {
        DensityPack pack;
        configure_veins(pack, false);
        switch (which) {
        case 0: pack.replace(pack.settings, R"("ore_veins_enabled":true)", R"("ore_veins_enabled":1)"); break;
        case 1: pack.replace(pack.settings, R"("vein_gap":0)", R"("vein_gap":"lab:missing")"); break;
        case 2: pack.replace(pack.settings, R"("vein_ridged":-1)", R"("vein_ridged":{"type":"unknown"})"); break;
        case 3: pack.replace(pack.settings, R"("ore_veins_enabled":true)", R"("ore_veins_enabled":false)"); break;
        case 4: pack.replace(pack.settings, R"("when_out_of_range":0.8)", R"("when_out_of_range":"lab:bad")"); break;
        }
        require(!server::read_spatial_preset(b, read(b, pack), "lab:hollow", 41, true), "bad vein graph");
    }
    DensityPack pack;
    configure_veins(pack, false);
    pack.replace(pack.settings, R"("vein_gap":0)", R"("vein_gap":-1)");
    pack.replace(pack.settings, R"("sequence":[])", R"("sequence":[{"type":"minecraft:block",
        "result_state":{"Name":"minecraft:diorite"}}])");
    pack.files[pack.shape] = R"({"type":"range_choice","input":"lab:y","min_inclusive":-16.5,"max_exclusive":14.5,
        "when_in_range":-1,"when_out_of_range":1})";
    const auto land = server::read_spatial_preset(b, read(b, pack), "lab:hollow", 41, true).value();
    const auto cells = land->column({0,0});
    bool iron{}, copper{}, surface{};
    for (std::size_t i = 0; i < cells.size(); ++i) {
        const auto id = cells[i];
        const int y = static_cast<int>(i / 256) - 64;
        if (y >= -16 && y < 15) require(!id, "empty space takes precedence");
        else if (id == 2) surface = true;
        else if (id == 3 && y >= 15 && y <= 50) copper = true;
        else if (id == 6 && y >= -60 && y < -16) iron = true;
        else require(false, "only paint and filler can remain with a closed gap");
    }
    require(iron && copper && surface, "the surface cannot overwrite existing vein stone");
}

CIRCUIT_TEST("surface temperature tracks the first cold block across signed columns and custom sea levels") {
    struct Point { int cx, cz, xz, alpine, low, garden; };
    // First cold Y, measured on both releases with all solid blocks up to Y=294.
    constexpr Point samples[]{
        {-515, 457, 8 * 16, 121, 89, 159}, {-1, 0, 15, 117, 86, 155},
        {0, 0, 0, 121, 89, 159}, {0, 0, 1, 124, 93, 162}, {255, 0, 15, 123, 92, 161}, {256, 0, 0, 121, 90, 159}};
    constexpr auto rule = R"({"type":"minecraft:condition","if_true":{"type":"minecraft:temperature"},
        "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:dirt"}}})";
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        for (int profile : {0, 1, 2}) {
            DensityPack pack;
            pack.replace(pack.plains, "0.55", profile == 0 ? "0.2" : profile == 1 ? "0.32" : "0.27");
            if (profile != 1)
                pack.replace(pack.settings, R"("sea_level":-64)", profile == 0 ? R"("sea_level":63)" : R"("sea_level":45)");
            pack.replace(pack.settings, R"({"type":"minecraft:sequence","sequence":[]})", rule);
            pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":294,"to_y":295,"from_value":1,"to_value":-1})";
            const auto data = read(b, pack);
            require(!server::read_density_preset(b, data, "lab:hollow"), "a uniform layer cannot discard temperature noise");
            const auto terrain = server::read_spatial_preset(b, data, "lab:hollow", 41, true).value();
            for (const auto& pt : samples) {
                const auto column = terrain->column({pt.cx, pt.cz});
                const int first = profile == 0 ? pt.alpine : profile == 1 ? pt.low : pt.garden;
                for (int y = -64; y < 320; ++y) {
                    const auto cell = column[(y + 64) * 256 + pt.xz];
                    require(cell == (y > 294 ? 0 : y < first ? 1 : 2), "rock, cold dirt, then air");
                }
            }
            pack.replace(pack.settings, R"("type":"minecraft:temperature")", R"("type":"minecraft:temperature","extra":1)");
            require(!server::read_spatial_preset(b, read(b, pack), "lab:hollow", 41, true), "no temperature rule fields");
        }
    }
}

CIRCUIT_TEST("surface temperature selects the local biome even when no rule mentions a biome id") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        DensityPack pack;
        pack.files["data/minecraft/worldgen/biome/desert.json"] = pack.files[pack.plains];
        pack.replace(pack.plains, "0.55", "0.2");
        pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})",
                     R"({"type":"minecraft:checkerboard","scale":0,"biomes":["minecraft:plains","minecraft:desert"]})");
        pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":120,"to_y":121,"from_value":1,"to_value":-1})";
        pack.replace(pack.settings, R"({"type":"minecraft:sequence","sequence":[]})",
                     R"({"type":"minecraft:condition","if_true":{"type":"minecraft:not","invert":{"type":"minecraft:temperature"}},
                         "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:dirt"}}})");
        const auto terrain = server::read_spatial_preset(b, read(b, pack), "lab:hollow", 41, true).value();
        const auto a = terrain->column({0, 0});
        const auto b1 = terrain->column({1, 0});
        constexpr auto sample = (120 + 64) * 256 + 8 * 16 + 8;
        require(a[sample] == 1 && b1[sample] == 2 && a == terrain->column({0, 0}),
                "adjacent column interiors select different temperatures regardless of query order");
        pack.replace(pack.plains, R"("temperature":0.2)", R"("temperature":-0.5)");
        pack.replace("data/minecraft/worldgen/biome/desert.json", "0.55", "2.0");
        const auto extremes = server::read_spatial_preset(b, read(b, pack), "lab:hollow", 41, true).value();
        const auto cold = extremes->column({0, 0});
        const auto warm = extremes->column({1, 0});
        for (int y = 0; y <= 184; ++y)
            require(cold[y * 256 + 136] == 1 && warm[y * 256 + 136] == 2,
                    "the biome determines the base temperature at and below the lapse boundary");
    }
}

CIRCUIT_TEST("local aquifers preserve dry caverns, layered pools and shallow basins in either request order") {
    // Independent block fingerprints from the initial, eight-tick and
    // stopped columns on each release, Y first in each vertical stack.
    constexpr std::array<contracts::ChunkPos, 10> chunks{{
        {-515, 457}, {-514, 457}, {-1, -1}, {-1, 0}, {0, -1}, {0, 0}, {1, 0}, {255, 0}, {256, -1}, {256, 0}
    }};
    struct Profile {
        std::int64_t seed;
        const char* amount;
        std::uint64_t fingerprint;
        int sea;
        bool short_cells;
        bool basin{};
        bool heated{};
    };
    constexpr Profile profiles[]{
        {98123071921, "-1", 0xb4617f3ac2caff25ULL, 63, false},
        {98123071921, "0.5", 0x54c30f77aaf254eaULL, 63, false},
        {-72635, "0", 0x0a29b3976827c6caULL, 63, true, true},
        {683997, "-1", 0xb4617f3ac2caff25ULL, -24, true},
        {98123071921, R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":96,"from_value":-1,"to_value":1})",
         0xccf92de0493d749dULL, 63, false, false, true},
        {33187293, "1", 0x2770a073678b472cULL, -61, true}
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(version);
        for (const auto profile : profiles) {
            DensityPack pack;
            pack.replace(pack.settings, R"("aquifers_enabled":false)", R"("aquifers_enabled":true)");
            pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":)" + std::to_string(profile.sea));
            pack.replace(pack.settings, R"("fluid_level_floodedness":0)",
                         std::string(R"("fluid_level_floodedness":)") + profile.amount);
            pack.replace(pack.settings, R"("initial_density_without_jaggedness":0)",
                         R"("initial_density_without_jaggedness":"lab:roof")");
            if (profile.short_cells) pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
            if (profile.heated) pack.replace(pack.settings, R"("lava":0)", R"("lava":-0.45)");
            if (profile.basin) pack.replace(pack.settings, R"("fluid_level_spread":0)", R"("fluid_level_spread":-0.5)");
            pack.files["data/lab/worldgen/density_function/roof.json"] = profile.basin ?
                R"({"type":"minecraft:y_clamped_gradient","from_y":-16,"to_y":48,"from_value":1,"to_value":-1})" :
                R"({"type":"minecraft:y_clamped_gradient","from_y":64,"to_y":144,"from_value":1,"to_value":-1})";
            pack.files[pack.gradient] =
                R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":319,"from_value":-64,"to_value":319})";
            pack.files[pack.shape] = R"({"type":"minecraft:range_choice","input":"lab:y",
                "min_inclusive":-63,"max_exclusive":80,"when_in_range":-0.05,
                "when_out_of_range":{"type":"minecraft:y_clamped_gradient","from_y":110,"to_y":111,"from_value":1,"to_value":-1}})";
            const auto data = read(bundle, pack);
            require(!server::read_density_preset(bundle, data, "lab:hollow"), "no vertical approximation for aquifers");
            const auto terrain = server::read_spatial_preset(bundle, data, "lab:hollow", profile.seed).value();
            const auto palette = terrain->palette();
            std::array<std::uint8_t, 256> code{};
            for (std::size_t i = 0; i < palette.size(); ++i) {
                if (palette[i].is_air()) code[i] = 0;
                else if (palette[i] == gameplay::blocks::stone()) code[i] = 1;
                else if (palette[i] == gameplay::blocks::water_source()) code[i] = 2;
                else if (palette[i] == gameplay::blocks::obsidian()) code[i] = 4;
                else if (palette[i] == gameplay::blocks::water_falling()) code[i] = 5;
                else if (palette[i] == gameplay::blocks::water_flowing(1)) code[i] = 6;
                else {
                    require(gameplay::is_lava_source(palette[i]), "known raw fluid");
                    code[i] = 3;
                }
            }
            std::uint64_t fingerprint = 14695981039346656037ULL;
            std::array<gameplay::Terrain::Cells, chunks.size()> saved;
            for (std::size_t n = 0; n < chunks.size(); ++n) {
                auto& cells = saved[n];
                cells = terrain->column(chunks[n]);
                for (int xz = 0; xz < 256; ++xz)
                    for (int y = 0; y < bundle.world.height; ++y)
                        fingerprint = (fingerprint ^ code[cells[y * 256 + xz]]) * 1099511628211ULL;
            }
            require(fingerprint == profile.fingerprint, "every material in all ten observed columns");
            for (std::size_t n = chunks.size(); n-- > 0;)
                require(terrain->column(chunks[n]) == saved[n], "reversed aquifer requests");
        }
    }
}

CIRCUIT_TEST("local aquifers require valid site and pressure expressions even in solid terrain") {
    const auto& b = **contracts::BundleRegistry::select_for_simulation("java-1.21.8");
    for (const auto field : {"barrier", "fluid_level_floodedness", "fluid_level_spread", "lava",
                             "initial_density_without_jaggedness"}) {
        DensityPack pack;
        pack.replace(pack.settings, R"("aquifers_enabled":false)", R"("aquifers_enabled":true)");
        const auto key = std::string("\"") + field + "\":";
        pack.replace(pack.settings, key + "0", key + R"("lab:absent")");
        pack.files[pack.shape] = "1";
        require(!server::read_spatial_preset(b, read(b, pack), "lab:hollow", 123), field);
    }
}

CIRCUIT_TEST("island density preserves the central falloff and outer sites across signed axes") {
    // Each height is the first air block over a calibrated Y ramp. Hash
    // the first-free offsets in sorted column order, local X first.
    constexpr std::array<contracts::ChunkPos, 24> meadow{{
        {-78, -1}, {-77, 0}, {-75, 1}, {-71, 0}, {-65, 1}, {-12, 3}, {-6, -6}, {-3, 3},
        {-1, -1}, {0, 0}, {4, -4}, {6, 0}, {10, 0}, {61, 0}, {64, 0}, {65, 0},
        {69, 0}, {74, 0}, {80, 0}, {102, -3}, {103, -3}, {104, -3}, {105, -3}, {107, -3}
    }};
    constexpr std::array<contracts::ChunkPos, 26> distant{{
        {-518, 457}, {-517, 457}, {-516, 457}, {-515, 457}, {-514, 457}, {-513, 457}, {-512, 457}, {-511, 457},
        {252, -3}, {252, -2}, {252, -1}, {253, -3}, {253, -2}, {253, -1}, {254, -3}, {254, -2}, {254, -1},
        {255, -3}, {255, -2}, {255, -1}, {256, -3}, {256, -2}, {256, -1}, {257, -3}, {257, -2}, {257, -1}
    }};
    constexpr std::array<contracts::ChunkPos, 20> horizon{{
        {-21231, -5720}, {0, 0}, {40, 0}, {62, 0}, {64, 0}, {68, 0}, {70, 0}, {72, 0}, {73, 0}, {74, 0},
        {75, 0}, {76, 0}, {77, 0}, {78, 0}, {79, 0}, {80, 0}, {21230, -5720}, {134223, 12323}, {1048576, 7},
        {1050001, -245321}
    }};
    constexpr std::array<contracts::ChunkPos, 37> distance{{
        {-90461, -213978}, {-90461, -213977}, {-90461, -213976}, {-90460, -213978}, {-90460, -213977},
        {-90460, -213976}, {-90459, -213978}, {-90459, -213977}, {-90459, -213976}, {-32768, 0}, {-32768, 1},
        {-2, 39158}, {-2, 39159}, {-2, 39160}, {-1, 39158}, {-1, 39159}, {-1, 39160}, {0, 39158}, {0, 39159},
        {0, 39160}, {23169, 0}, {23169, 1}, {23170, 0}, {23170, 1}, {23171, 0}, {23171, 1}, {32768, 0},
        {32768, 1}, {1589393, 438083}, {1589393, 438084}, {1589393, 438085}, {1589394, 438083},
        {1589394, 438084}, {1589394, 438085}, {1589395, 438083}, {1589395, 438084}, {1589395, 438085}
    }};
    constexpr std::array<contracts::ChunkPos, 18> raised{{
        {23168, -1}, {23168, 0}, {23168, 1}, {23169, -1}, {23169, 0}, {23169, 1}, {23170, -1}, {23170, 0},
        {23170, 1}, {23171, -1}, {23171, 0}, {23171, 1}, {23172, -1}, {23172, 0}, {23172, 1}, {23173, -1},
        {23173, 0}, {23173, 1}
    }};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(id);
        DensityPack pack;
        pack.files[pack.shape] = R"({"type":"minecraft:add",
            "argument1":{"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":192,"from_value":0.84375,"to_value":-1.15625},
            "argument2":{"type":"minecraft:end_islands"}})";
        const auto check = [&](std::int64_t seed, std::span<const contracts::ChunkPos> targets, std::uint64_t expected) {
            const auto data = read(bundle, pack);
            require(!server::read_density_preset(bundle, data, "lab:hollow"), "island density is spatial");
            const auto terrain = server::read_spatial_preset(bundle, data, "lab:hollow", seed).value();
            require(terrain->palette().size() == 2 && terrain->palette()[1] == gameplay::blocks::stone(), "dry stone field");
            std::uint64_t hash = 14695981039346656037ULL;
            for (const auto column : targets) {
                const auto cells = terrain->column(column);
                for (int at = 0; at < 256; ++at) {
                    int height = 0;
                    while (height < bundle.world.height && cells[height * 256 + at]) ++height;
                    require(height <= 200, "upper island density bound");
                    bool empty = true;
                    for (int y = height; y < bundle.world.height; ++y)
                        if (cells[y * 256 + at]) empty = false;
                    require(empty, "no secondary filled interval");
                    hash = (hash ^ static_cast<std::uint64_t>(height)) * 1099511628211ULL;
                }
            }
            require(hash == expected, "every first-free height from the original pack on both releases");
        };
        check(7654321, meadow, 0x560983adef3c92feULL);
        pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
        check(-72635, distant, 0xbf6f7821965fc6adULL);
        pack.replace(pack.settings, R"("size_vertical":1)", R"("size_vertical":2)");
        check(5566778899LL, horizon, 0xda2a56793cfb1c39ULL);
        check(5566778899LL, distance, 0x4803f811aa606ff7ULL);
        // A lifted ramp would leave at least twenty stone layers even
        // under the lowest island value. The far gap stays completely dry.
        pack.replace(pack.shape, "0.84375", "1.0");
        pack.replace(pack.shape, "-1.15625", "-1.0");
        check(5566778899LL, raised, 0x7d7acb30829a82e5ULL);
        pack.files[pack.shape] = R"({"type":"minecraft:end_islands","seed":1})";
        require(!server::read_spatial_preset(bundle, read(bundle, pack), "lab:hollow", 7654321), "unknown island parameter");
    }
}

CIRCUIT_TEST("tree soil is sampled before decoration and survives opposite visits and cache eviction") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const auto dirt = gameplay::expand_flat_layers(bundle, gameplay::FlatLayers{{"minecraft:dirt", 1}}).value().at(0);
        for (const auto name : {"minecraft:coarse_dirt", "minecraft:rooted_dirt", "minecraft:moss_block",
                                "minecraft:mycelium", "minecraft:podzol", "minecraft:mud", "minecraft:muddy_mangrove_roots",
                                "minecraft:grass_block", "minecraft:stone"}) {
            const auto original = gameplay::expand_flat_layers(bundle, gameplay::FlatLayers{{name, 1}}).value().at(0);
            const auto build = [&](bool force, bool check) {
                DensityPack pack;
                pack.forest();
                pack.replace(pack.settings, "minecraft:stone", name);
                if (!force) pack.replace(pack.tree, R"("force_dirt":true)", R"("force_dirt":false)");
                pack.replace(pack.tree, R"("ignore_vines":true)", R"("ignore_vines":false)");
                if (check) pack.replace(pack.placement, R"("WORLD_SURFACE_WG"})",
                    R"("WORLD_SURFACE_WG"},{"type":"minecraft:block_predicate_filter","predicate":{
                    "type":"minecraft:would_survive","state":{"Name":"minecraft:birch_sapling","Properties":{"stage":"0"}}}})");
                return server::read_spatial_preset(bundle, read(bundle, pack), "lab:hollow", 41, true).value();
            };
            const auto force = build(true, false), keep = build(false, false), check = build(false, true);
            const bool convert = std::string_view(name) == "minecraft:grass_block" ||
                                 std::string_view(name) == "minecraft:mycelium" || std::string_view(name) == "minecraft:stone";
            const auto index = [](const auto& source, gameplay::BlockState value) {
                const auto states = source->palette();
                const auto at = std::ranges::find(states, value);
                require(at != states.end(), "material belongs to the active palette");
                return static_cast<std::uint8_t>(at - states.begin());
            };
            const auto soil = index(keep, original);
            const auto converted = index(force, dirt);
            const auto original_count = std::ranges::count(force->column({0, 0}), converted);
            require(original_count == 1, "one valid root per source column");
            const auto west = keep->column({-1, 0});
            const auto east = keep->column({0, 0});
            require(std::ranges::count(east, converted) == (convert ? 1 : 0), "only roots requiring replacement become dirt");
            auto expected = force->column({0, 0});
            if (!convert) std::ranges::replace(expected, converted, soil);
            require(east == expected, "no incidental change to trunk, leaves or underground layers");
            (void)keep->column({4, 4});
            require(keep->column({0, 0}) == east && keep->column({-1, 0}) == west,
                    "an evicted forest can be visited from the other side");
            const auto tested = check->column({0, 0});
            if (std::string_view(name) == "minecraft:stone") {
                require(std::ranges::all_of(tested, [&](auto block) { return block == 0 || block == soil; }),
                        "a sapling needs soil before the trunk can turn stone into dirt");
            } else require(tested == east, "surviving saplings do not change the feature stream");
        }
    }
}

CIRCUIT_TEST("tree soil predicates follow an offset and reject extra fields, stages and states") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        for (int i = 0; i < 5; ++i) {
            DensityPack pack;
            pack.forest();
            pack.replace(pack.placement, R"("WORLD_SURFACE_WG"})",
                R"("WORLD_SURFACE_WG"},{"type":"minecraft:block_predicate_filter","predicate":{
                "type":"minecraft:would_survive","state":{"Name":"minecraft:oak_sapling","Properties":{"stage":"0"}}}})");
            if (i == 0) {
                // The ground is level, so the next root answers the same.
                const auto near = server::read_spatial_preset(bundle, read(bundle, pack), "lab:hollow", 41, true).value();
                const auto cells = states(*near, near->column({0, 0}));
                pack.replace(pack.placement, R"("predicate":{)", R"("predicate":{"offset":[1,0,0],)");
                const auto aside = server::read_spatial_preset(bundle, read(bundle, pack), "lab:hollow", 41, true).value();
                require(aside->has_trees() && states(*aside, aside->column({0, 0})) == cells, "a neighboring root");
                pack.replace(pack.placement, R"([1,0,0])", R"([0,1,0])");
                const auto above = server::read_spatial_preset(bundle, read(bundle, pack), "lab:hollow", 41, true).value();
                pack.files[pack.plains] = DensityPack().files.at(pack.plains);
                const auto bare = server::read_spatial_preset(bundle, read(bundle, pack), "lab:hollow", 41, true).value();
                require(states(*above, above->column({0, 0})) == states(*bare, bare->column({0, 0})), "no soil above the ground");
                continue;
            }
            if (i == 1) pack.replace(pack.placement, R"("stage":"0")", R"("stage":"1","age":"1")");
            if (i == 2) pack.replace(pack.placement, "minecraft:oak_sapling", "minecraft:stone");
            if (i == 3) pack.replace(pack.placement, R"("stage":"0")", R"("stage":"2")");
            if (i == 4) pack.replace(pack.tree, R"("ignore_vines":true)", R"("ignore_vines":2)");
            require(!server::read_spatial_preset(bundle, read(bundle, pack), "lab:hollow", 41, true), "unsafe root check");
        }
    }
}

CIRCUIT_TEST("tree selectors in spatial presets validate every referenced child even at zero probability") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(game, contracts::portal_rules);
        const auto parse = [&](std::string selector) {
            DensityPack pack;
            pack.forest();
            pack.replace(pack.placement, "lab:straight", "lab:select");
            pack.files["data/lab/worldgen/configured_feature/select.json"] = std::move(selector);
            pack.files["data/lab/worldgen/placed_feature/oak.json"] = R"({"feature":"lab:straight","placement":[]})";
            pack.files["data/lab/worldgen/placed_feature/self.json"] = R"({"feature":"lab:select","placement":[]})";
            return server::read_spatial_preset(b, read(b, pack), "lab:hollow", 41, true);
        };
        for (const auto* selector : {
            R"({"type":"minecraft:random_boolean_selector","config":{"feature_true":"lab:oak","feature_false":{"feature":"lab:straight","placement":[]}}})",
            R"({"type":"minecraft:simple_random_selector","config":{"features":["lab:oak","lab:oak"]}})",
            R"({"type":"minecraft:random_selector","config":{"features":[],"default":"lab:oak"}})",
            R"({"type":"minecraft:random_selector","config":{"features":[{"feature":"lab:oak","chance":1}],"default":"lab:oak"}})"}) {
            const auto forest = parse(selector);
            require(forest && (*forest)->has_trees() && !(*forest)->column({-1, -1}).empty(), "valid tree selector");
        }
        for (const auto* selector : {
            R"({"type":"minecraft:random_boolean_selector","config":{"feature_true":"lab:oak"}})",
            R"({"type":"minecraft:simple_random_selector","config":{"features":[]}})",
            R"({"type":"minecraft:simple_random_selector","config":{"features":["lab:oak",{"feature":"lab:straight","placement":[]}]}})",
            R"({"type":"minecraft:random_selector","config":{"features":[{"feature":"lab:self","chance":0}],"default":"lab:oak"}})",
            R"({"type":"minecraft:random_selector","config":{"features":[{"feature":"lab:oak","chance":1.001}],"default":"lab:oak"}})",
            R"({"type":"minecraft:random_selector","config":{"features":[],"default":{"feature":"lab:straight","placement":[{"type":"minecraft:biome"}]}}})",
            R"({"type":"minecraft:random_selector","config":{"features":[],"default":"lab:missing"}})"})
            require(!parse(selector), "incomplete or unsupported selector");
    }
}

CIRCUIT_TEST("legacy random ore veins reach solid aquifer walls while leaving open pools alone") {
    constexpr std::array<contracts::ChunkPos, 6> columns{{{8,-2},{9,-2},{-33,35},{-32,35},{64,1},{-77,2}}};
    constexpr std::array rock{
        "minecraft:granite", "minecraft:copper_ore", "minecraft:raw_copper_block",
        "minecraft:tuff", "minecraft:deepslate_iron_ore", "minecraft:raw_iron_block"};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        for (bool variable : {false, true}) {
            DensityPack pack;
            for (auto name : {"legacy_random_source", "ore_veins_enabled", "aquifers_enabled"})
                pack.replace(pack.settings, std::string(name) + R"(":false)", std::string(name) + R"(":true)");
            pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":63)");
            pack.replace(pack.settings, R"("initial_density_without_jaggedness":0)",
                R"("initial_density_without_jaggedness":{"type":"minecraft:y_clamped_gradient",
                    "from_y":64,"to_y":144,"from_value":1,"to_value":-1})");
            pack.replace(pack.settings, R"("vein_toggle":0,"vein_ridged":0,"vein_gap":0)", R"(
                "vein_toggle":{"type":"minecraft:range_choice","input":"lab:y","min_inclusive":-1000,
                    "max_exclusive":0,"when_in_range":-0.7,"when_out_of_range":0.7},"vein_ridged":-1,"vein_gap":1)");
            pack.files[pack.gradient] = R"({"type":"minecraft:y_clamped_gradient",
                "from_y":-64,"to_y":319,"from_value":-64,"to_value":319})";
            pack.files[pack.shape] = R"({"type":"minecraft:range_choice","input":"lab:y",
                "min_inclusive":-30,"max_exclusive":31,"when_in_range":-0.05,"when_out_of_range":{
                    "type":"minecraft:y_clamped_gradient","from_y":110,"to_y":111,"from_value":1,"to_value":-1}})";
            if (variable) {
                pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
                pack.files["data/lab/worldgen/noise/fronts.json"] = R"({"firstOctave":-2,"amplitudes":[0.3,1,0,0.5]})";
                pack.files["data/lab/worldgen/density_function/signal.json"] =
                    R"({"type":"minecraft:noise","noise":"lab:fronts","xz_scale":0.75,"y_scale":0.625})";
                pack.replace(pack.settings, R"("fluid_level_floodedness":0)", R"("fluid_level_floodedness":"lab:signal")");
                pack.replace(pack.settings, R"("when_in_range":-0.7,"when_out_of_range":0.7)", R"("when_in_range":-0.6,"when_out_of_range":0.6)");
                pack.replace(pack.settings, R"("vein_ridged":-1,"vein_gap":1)", R"("vein_ridged":"lab:signal","vein_gap":"lab:signal")");
                pack.replace(pack.shape, R"("min_inclusive":-30,"max_exclusive":31)", R"("min_inclusive":-29,"max_exclusive":26)");
            } else {
                pack.replace(pack.settings, R"("fluid_level_floodedness":0)", R"("fluid_level_floodedness":0.5)");
            }
            const auto seed = variable ? static_cast<std::uint64_t>(-7195215LL) : 98123071921ULL;
            const auto terrain = server::read_spatial_preset(bundle, read(bundle, pack), "lab:hollow", seed, true).value();
            const auto palette = terrain->palette();
            std::array<std::uint8_t, 256> code{};
            code.fill(255);
            for (std::size_t j = 0; j < palette.size(); ++j) {
                if (palette[j].is_air()) code[j] = 0;
                if (palette[j] == gameplay::blocks::stone()) code[j] = 1;
                if (palette[j] == gameplay::blocks::water_source()) code[j] = 3;
                for (std::size_t k = 0; k < rock.size(); ++k) {
                    const std::array layers{gameplay::FlatLayer{rock[k], 1}};
                    if (palette[j] == gameplay::expand_flat_layers(bundle, layers).value().front()) code[j] = 7 + k;
                }
            }
            // FNV-1a in Y, Z, X order over the observed material codes.
            std::uint64_t digest = 14695981039346656037ULL;
            for (auto pos : columns)
                for (auto index : terrain->column(pos)) digest = (digest ^ code[index]) * 1099511628211ULL;
            require(digest == (variable ? 0xed1f51e34d549ff8ULL : 0x210a2464c267635dULL),
                    "all six mineral products and pressure walls agree with the observed columns");
        }
    }
}


// Each fixture records every state from -64 through 223 in an isolated
// 9x9 slab. The source packs create no structures, trees, ores or pools.
void gallery(DensityPack& pack, bool gorge) {
    pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":235,"to_y":236,
                                 "from_value":1,"to_value":-1})";
    pack.replace(pack.plains, R"("carvers":[])", gorge ? R"("carvers":["lab:canyon","lab:canyon2"])" :
        R"("carvers":["lab:cave","lab:canyon","lab:nether_cave"])");
    const std::string path = "data/lab/worldgen/configured_carver/";
    const std::string canyon = R"({"type":"minecraft:canyon","config":{"yScale":1,"replaceable":"minecraft:stone",
        "lava_level":{"above_bottom":0},"shape":{"distance_factor":0.85,"thickness":3,"horizontal_radius_factor":1,
        "vertical_radius_default_factor":1,"vertical_radius_center_factor":0,"width_smoothness":5},)";
    if (gorge) {
        pack.files[path + "canyon.json"] = canyon + R"("y":{"absolute":88},"vertical_rotation":0,"probability":0.055}})";
        pack.files[path + "canyon2.json"] = canyon + R"("y":{"absolute":160},"vertical_rotation":0.075,"probability":0.035}})";
    } else {
        pack.files[path + "canyon.json"] = canyon + R"("y":{"absolute":92},"vertical_rotation":0,"probability":0.01}})";
        const std::string tail = R"(,"yScale":1,"replaceable":"minecraft:stone","lava_level":{"above_bottom":0},
            "floor_level":-0.84,"horizontal_radius_multiplier":1,"vertical_radius_multiplier":1}})";
        pack.files[path + "cave.json"] = R"({"type":"minecraft:cave","config":{"y":{"absolute":16},"probability":0.16)" + tail;
        pack.files[path + "nether_cave.json"] =
            R"({"type":"minecraft:nether_cave","config":{"y":{"absolute":170},"probability":0.118)" + tail;
    }
}

CIRCUIT_TEST("carver paths cross column edges in independent frozen stone galleries") {
    for (bool gorge : {false, true}) {
        const auto id = gorge ? "java-1.21.8" : "java-1.21.4";
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        DensityPack pack;
        gallery(pack, gorge);
        const auto data = read(b, pack);
        const auto seed = static_cast<std::uint64_t>(gorge ? -3435212 : 1271313);
        const auto build = [&] { return server::read_spatial_preset(b, data, "lab:hollow", seed, true).value(); };
        const auto forward = build(), reverse = build();
        std::uint64_t digest = 14695981039346656037ULL;
        std::array<std::uint64_t, 81> fingerprints{};
        const auto hash = [](const auto& terrain, contracts::ChunkPos pos, std::uint64_t& full) {
            std::uint64_t local = 14695981039346656037ULL;
            const auto column = terrain->column(pos);
            const auto palette = terrain->palette();
            for (int i = 0; i < 288 * 256; ++i) {
                const auto state = palette[column[i]];
                const auto value = state == gameplay::blocks::stone() ? 1 : state == gameplay::blocks::air() ? 0 :
                                   state == gameplay::blocks::cave_air() ? 2 : 3;
                full = (full ^ value) * 1099511628211ULL;
                local = (local ^ value) * 1099511628211ULL;
            }
            return local;
        };
        for (int i = 0; i < 81; ++i)
            fingerprints[i] = hash(forward, {i / 9 - 4, i % 9 - 4}, digest);
        std::uint64_t scratch{};
        for (int i = 80; i >= 0; --i)
            require(hash(reverse, {i / 9 - 4, i % 9 - 4}, scratch) == fingerprints[i], "order-independent carver masks");
        require(digest == (gorge ? 0x12cecfc33fe78664ULL : 0xca3fc7b10d1a6eaaULL),
                "carved cells match the frozen server gallery including both air states");
    }
}

CIRCUIT_TEST("carver definitions require a spatial reader, valid providers and normal mode") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        DensityPack pack;
        gallery(pack, true);
        pack.replace(pack.plains, R"(["lab:canyon","lab:canyon2"])", R"("lab:canyon")");
        constexpr auto file = "data/lab/worldgen/configured_carver/canyon.json";
        pack.replace(file, R"("thickness":3)", R"("thickness":{"type":"minecraft:trapezoid","min":1,"max":3,"plateau":0})");
        pack.replace(file, R"("y":{"absolute":88})", R"("y":{"type":"minecraft:uniform","min_inclusive":{"above_bottom":2},
            "max_inclusive":{"below_top":15}})");
        const auto make = [&] { return server::read_spatial_preset(b, read(b, pack), "lab:hollow", 1, true); };
        const auto data = read(b, pack);
        require(!server::read_density_preset(b, data, "lab:hollow") &&
                !server::read_spatial_preset(b, data, "lab:hollow", 1) && make(), "require biome-aware spatial generation");
        const auto original = pack.files.at(file);
        const auto reject = [&](std::string_view before, std::string_view after) {
            pack.files[file] = original;
            pack.replace(file, before, after);
            require(!make(), "invalid carver rejected at startup");
        };
        reject(R"("width_smoothness":5)", R"("width_smoothness":0)");
        reject(R"("plateau":0)", R"("plateau":3)");
        reject(R"("probability":0.055)", R"("probability":1.1)");
        reject("minecraft:stone", "#lab:missing");
        reject(R"("yScale":1)", R"("yScale":1,"debug_settings":{"debug_mode":true})");
    }
}


CIRCUIT_TEST("spatial biome definitions preserve population intervals, effects and group sizes by release") {
    using Family = gameplay::BiomePopulation::Category;
    using Mob = gameplay::EntityKind;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        DensityPack pack;
        pack.spatial();
        pack.replace(pack.plains, R"("spawners":{},"spawn_costs":{})", R"(
            "creature_spawn_probability":0.35,
            "spawners":{"creature":[{"type":"minecraft:cow","weight":4,"minCount":1,"maxCount":3},
              {"type":"minecraft:horse","weight":6,"minCount":2,"maxCount":4},
              {"type":"minecraft:sheep","weight":2,"minCount":1,"maxCount":1}],
              "water_ambient":[{"type":"minecraft:pufferfish","weight":7,"minCount":2,"maxCount":2}]},
            "spawn_costs":{"minecraft:cow":{"charge":1.5,"energy_budget":2}})");
        pack.replace(pack.plains, R"("sky_color":7988254)", R"("sky_color":7988254,"music_volume":0.4,
            "ambient_sound":"minecraft:ambient.cave","grass_color_modifier":"swamp")");
        pack.replace(pack.plains, "[[],[],[],[],[],[],[],[],[],[],[]]", "[]");
        const auto make = [&] { return server::read_spatial_preset(b, read(b, pack), "lab:hollow", 8, true); };
        const auto terrain = make().value();
        const auto* entries = terrain->population("minecraft:plains");
        require(entries && terrain->has_spawn_costs() && !terrain->population("minecraft:desert") &&
                entries->generation_chance == .35f, "world-owned population data");
        const auto& group = entries->pool(Family::creature);
        require(group.total == 12 && !group.draw(-1) && !group.draw(12) &&
                group.draw(0)->kind == Mob::cow && group.draw(3)->maximum == 3 &&
                group.draw(4)->type == "minecraft:horse" && group.draw(9)->minimum == 2 &&
                group.draw(10)->kind == Mob::sheep && group.draw(11)->kind == Mob::sheep,
                "keep each full half-open interval in pack order");
        require(!entries->pool(Family::monster).total && entries->pool(Family::fish).permits(Mob::pufferfish) &&
                !entries->pool(Family::fish).permits(Mob::cod) && entries->cost(Mob::cow)->charge == 1.5 &&
                entries->cost(Mob::cow)->budget == 2 && !entries->cost(Mob::sheep), "independent pools and costs");
        const auto original = pack.files[pack.plains];
        const auto reject = [&](std::string_view before, std::string_view after) {
            pack.files[pack.plains] = original;
            pack.replace(pack.plains, before, after);
            require(!make(), "reject invalid biome table at preset selection");
        };
        reject("minecraft:horse", "minecraft:missing");
        reject(R"("weight":4)", R"("weight":2147483647)");
        reject(R"("minCount":1)", R"("minCount":4)");
        reject("water_ambient", "unknown_group");
        reject(R"("charge":1.5)", R"("charge":-0.25)");
        reject(R"("music_volume":0.4)", R"("music_volume":"quiet")");
        pack.files[pack.plains] = original;
        pack.replace(pack.plains, R"("music_volume":0.4)", R"("music_volume":0.4,"dry_foliage_color":9876)");
        require(make().has_value() == (b.protocol == 772), "dry foliage is release-specific");
    }
}
} // namespace

// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/density_preset.hpp"
#include "../support/density_pack.hpp"

namespace {
using namespace circuit;
using test::DensityPack;
using test::require;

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
        require(!make(), "never replace local aquifers by a global sea");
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
            case 4: pack.replace(pack.tree, R"("upper_size":1)", R"("upper_size":2)"); break;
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
        require(!compile(), "a duplicate filter cannot hide a malformed placement");
        pack.files[pack.placement] = saved;
        auto& other = pack.files["data/minecraft/worldgen/biome/desert.json"];
        other = pack.files[pack.plains];
        require(compile().has_value(), "two biomes can reference one shared feature");
        other.replace(other.find("lab:canopy"), 10, "lab:second");
        pack.files["data/lab/worldgen/placed_feature/second.json"] = saved;
        require(!compile(), "two placement identities remain two features");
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
        require(!compile(), "reject duplicate depth modifiers");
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
} // namespace

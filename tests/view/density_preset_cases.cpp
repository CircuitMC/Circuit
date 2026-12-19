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
} // namespace

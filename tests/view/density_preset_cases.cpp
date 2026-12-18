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
} // namespace

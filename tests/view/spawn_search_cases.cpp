// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "../../src/server/anvil_density.hpp"
#include "../../src/server/density_preset.hpp"
#include "../support/density_pack.hpp"
#include <array>
#include <format>

namespace {
using namespace circuit;
using test::DensityPack;
using test::require;
using contracts::Vec3;

constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
constexpr auto radial = R"({"type":"minecraft:end_islands"})";
constexpr auto gradient = R"({"type":"minecraft:y_clamped_gradient","from_y":49,"to_y":50,"from_value":1,"to_value":-1})";

std::string climate(std::string temperature, std::string depth = "0", std::string offset = "0") {
    return R"({"temperature":)" + temperature + R"(,"humidity":0,"continentalness":0,"erosion":0,"depth":)"
        + depth + R"(,"weirdness":0,"offset":)" + offset + "}";
}

void targets(DensityPack& pack, const std::string& array) {
    pack.replace(pack.settings, R"("spawn_target":[])", R"("spawn_target":)" + array);
    pack.files[pack.shape] = gradient;
}

app::Config settings(DensityPack& pack, const char* release, int seed) {
    pack.save();
    auto c = app::parse_config("entity-namespace=943a61b5-c51a-4eec-b651-41277233ebff\nplayer-rules=v15\n"
                               "level-type=lab:hollow\ngame-rule.spawnChunkRadius=0\ndata-pack=" +
                               pack.root.string() + "\nlevel-seed=" + std::to_string(seed) + "\n");
    c.version = release;
    return c;
}

void check(DensityPack& pack, const char* release, int seed, Vec3 feet) {
    const auto c = settings(pack, release, seed);
    app::World world(c, app::World::Open::prepare);
    const auto state = world.engine().dump();
    require(world.spawn() == feet, "observed SpawnX/Z plus one half and exact feet height");
    require(!state.time && state.tickets.empty() && state.overworld().chunks.empty(), "sampling leaves the map pristine");
}

CIRCUIT_TEST("spawn targets select a signed climate chunk independently of the displayed biome") {
    for (auto release : versions) {
        DensityPack pack;
        targets(pack, "[" + climate("-0.84375") + "]");
        pack.replace(pack.settings, R"("temperature":0)", std::string(R"("temperature":)") + radial);
        check(pack, release, 123, {160.5,50.,-127.5});
        pack.files[pack.shape] = "-1";
        check(pack, release, 41, {168.5,64.,-119.5});

        DensityPack deep;
        targets(deep, "[" + climate("0", "-0.84375") + "]");
        deep.replace(deep.settings, R"("depth":0)", std::string(R"("depth":)") + radial);
        check(deep, release, 123, {.5,50.,.5});

        DensityPack live;
        targets(live, "[" + climate("0.85") + "]");
        live.files["data/lab/worldgen/noise/x.json"] = R"({"firstOctave":-10,"amplitudes":[1]})";
        live.replace(live.settings, R"("temperature":0)", R"("temperature":{
            "type":"minecraft:noise","noise":"lab:x","xz_scale":1,"y_scale":0})");
        check(live, release, 123, {-1983.5,50.,80.5});
        live.replace(live.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})",
                     std::string(R"({"type":"minecraft:multi_noise","biomes":[{"biome":"minecraft:plains","parameters":)")
                     + climate("0.85") + "}]}");
        check(live, release, 123, {-1983.5,50.,80.5});

        DensityPack origin;
        targets(origin, "[" + climate("-0.84375") + "," + climate("[0.25,0.75]") + "]");
        origin.replace(origin.settings, R"("temperature":0)", std::string(R"("temperature":)") + radial);
        check(origin, release, 123, {.5,50.,.5});
    }
}

CIRCUIT_TEST("spatial spawn scans east first, accepts the fifth ring and falls back at the chunk center") {
    for (auto release : versions) {
        const auto shore = [&](int size, Vec3 expected) {
            DensityPack pack;
            targets(pack, "[" + climate("0") + "]");
            pack.files[pack.shape] = std::string(R"({"type":"minecraft:min","argument1":{"type":"minecraft:range_choice",
                "input":{"type":"minecraft:end_islands"},"min_inclusive":-1,"max_exclusive":)")
                + std::format("{}", .71875 - (size - .002) / 16.) +
                R"(,"when_in_range":0.8,"when_out_of_range":-0.8},"argument2":)" + gradient + "}";
            check(pack, release, size, expected);
        };
        shore(3, {24.5,50.,.5});
        shore(9, {48.5,50.,56.5});
        shore(15, {88.5,50.,88.5});
        shore(16, {8.5,64.,8.5});
        DensityPack wet;
        targets(wet, "[" + climate("0") + "]");
        wet.replace(wet.settings, R"("sea_level":-64)", R"("sea_level":140)");
        check(wet, release, 140, {8.5,64.,8.5});
    }
}

CIRCUIT_TEST("spawn target parsing rejects malformed intervals and excessive work before creating a world") {
    for (auto release : versions) {
        const auto test = [&](const std::string& list, bool accepted) {
            DensityPack pack;
            targets(pack, list);
            const auto c = settings(pack, release, 41);
            const auto data = app::load_world_data(c);
            require(server::read_spatial_preset(c.bundle(), *data->packs, "lab:hollow", 41, true).has_value() == accepted,
                    "bounded v15 target list");
            const auto& old = **contracts::BundleRegistry::select_for_replay(release, contracts::player_rules);
            require(!server::read_spatial_preset(old, *data->packs, "lab:hollow", 41, true) &&
                    !server::read_density_preset(c.bundle(), *data->packs, "lab:hollow"), "legacy readers require no targets");
        };
        for (const auto& bad : {climate("[-1,1,2]"), climate("[1,-1]"), climate("2.1"),
                                climate("0","0","-0.01"), climate("0","0","1.001"), std::string("{}")})
            test("[" + bad + "]", false);
        test("{}", false);
        auto many = "[" + climate("0");
        for (int i = 1; i < 512; ++i) many += "," + climate("0");
        test(many + "]", true);
        test(many + "," + climate("0") + "]", false);
    }
}
} // namespace

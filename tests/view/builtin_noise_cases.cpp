// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/anvil_density.hpp"
#include "../../src/server/density_preset.hpp"
#include "../support/density_pack.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace circuit;
using test::DensityPack;
using test::require;
namespace fs = std::filesystem;

void fixed_plains(DensityPack& pack, std::string_view settings) {
    pack.files.erase(pack.settings);
    pack.files.erase(pack.shape);
    pack.files.erase(pack.gradient);
    pack.replace(pack.preset, "lab:hollow", settings);
    pack.save();
}

std::uint64_t digest(const contracts::VersionBundle& b, const gameplay::Terrain& terrain, contracts::ChunkPos pos) {
    namespace reg = gameplay::registry;
    // Palette order is fixed independently of either server's wire IDs.
    const auto state = [&](std::string_view name) {
        const auto id = reg::find_block(b.schema.content_release, name).value();
        return gameplay::BlockState::registered(reg::block(id).default_state);
    };
    const std::array expected{gameplay::blocks::air(), state("bedrock"), state("copper_ore"), state("deepslate"),
                              state("deepslate_iron_ore"), state("dirt"), state("granite"), state("grass_block"),
                              state("gravel"), gameplay::lava_source(), gameplay::blocks::stone(), state("tuff"),
                              gameplay::blocks::water_source()};
    std::array<std::uint8_t, 256> codes{};
    codes.fill(255);
    const auto palette = terrain.palette();
    for (std::size_t i = 0; i < palette.size(); ++i) {
        const auto found = std::ranges::find(expected, palette[i]);
        if (found != expected.end()) codes[i] = static_cast<std::uint8_t>(found - expected.begin());
    }
    const auto column = terrain.column(pos);
    require(column.size() == 384 * 256, "complete block range");
    std::uint64_t h = 14695981039346656037ULL;
    for (auto index : column) {
        if (codes[index] == 255) throw std::runtime_error("unknown state in reference column");
        h = (h ^ codes[index]) * 1099511628211ULL;
    }
    return h;
}

CIRCUIT_TEST("built-in noise settings reproduce fixed plains with aquifers, surface layers and veins") {
    struct Sample {
        const char* name;
        std::int64_t seed;
        contracts::ChunkPos pos;
        std::uint64_t hash;
    };
    // Full columns from fresh frozen worlds. Only the named noise settings
    // come from the server. These profiles have no carvers or decorators.
    constexpr Sample samples[]{
        {"minecraft:overworld", 416207, {254, 4}, 0xe63196bd81475e7bULL},
        {"minecraft:amplified", -72934587, {256, 2}, 0x61a9517dfef83c8aULL},
        {"minecraft:large_biomes", 51130257, {257, 2}, 0xba86f723d3481cc0ULL}};
    for (auto version : {769, 772}) {
        const auto* jar = test::official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& b = **contracts::BundleRegistry::select_for_replay(
            version == 769 ? "java-1.21.4" : "java-1.21.8", contracts::portal_rules);
        for (const auto& [name, seed, pos, expected] : samples) {
            DensityPack pack, output;
            fixed_plains(pack, name);
            const data::PackOptions options{jar, {pack.root}};
            auto active = data::DataPacks::load(b, options, {}).value();
            require(active.builtin_noise_settings(b, name), "verified settings");
            const auto terrain = server::read_spatial_preset(b, active, "lab:hollow", seed, true).value();
            require(!terrain->biomes() && digest(b, *terrain, pos) == expected, "frozen column digest");

            const auto source = server::anvil::WorldgenSource::select(b, options, active, "lab:hollow").value();
            const auto generator = source.generator(seed);
            const auto* gen = generator.find("dimensions")->find("minecraft:overworld")->find("generator");
            require(gen->find("settings")->text() == name && source.matches_generator(seed, generator),
                    "level.dat retains the named settings");
            source.write_pack(output.root).value();
            const auto root = output.root / "datapacks" / pack.root.filename();
            std::size_t files{};
            for (const auto& file : fs::recursive_directory_iterator(root))
                if (file.is_regular_file()) ++files;
            require(files == 3 && fs::exists(root / pack.plains) && fs::exists(root / pack.preset) &&
                    source.check_pack(b, output.root).has_value(), "only the manifest, biome and preset travel");
        }
    }
}

CIRCUIT_TEST("built-in noise settings lose their origin when replaced, filtered or loaded for another release") {
    const auto* jar = test::official_jar("CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return;
    const auto& b = **contracts::BundleRegistry::select_for_replay("java-1.21.8", contracts::portal_rules);
    const auto& other = **contracts::BundleRegistry::select_for_replay("java-1.21.4", contracts::portal_rules);
    constexpr auto key = "minecraft:overworld";
    DensityPack pack;
    fixed_plains(pack, key);
    const auto alone = data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
    require(!server::read_spatial_preset(b, alone, "lab:hollow", 42, true), "matching base pack required");
    const data::PackOptions options{jar, {pack.root}};
    const auto original = data::DataPacks::load(b, options, {}).value();
    require(!original.builtin_noise_settings(other, key), "verified only for one release");
    pack.files["data/minecraft/worldgen/noise_settings/overworld.json"] = "{}";
    pack.save();
    const auto shadow = data::DataPacks::load(b, options, {}).value();
    require(!shadow.builtin_noise_settings(b, key) && shadow.builtin_noise_settings(b, "minecraft:amplified") &&
            !server::read_spatial_preset(b, shadow, "lab:hollow", 42, true), "origin is per effective resource");

    DensityPack filtered;
    filtered.files["pack.mcmeta"] = R"({"pack":{"pack_format":81,"description":"Drop settings"},
        "filter":{"block":[{"namespace":"minecraft","path":"worldgen/noise_settings/overworld.json"}]}})";
    fixed_plains(filtered, key);
    const auto hidden = data::DataPacks::load(b, {jar, {filtered.root}}, {}).value();
    require(!hidden.builtin_noise_settings(b, key) && !server::read_spatial_preset(b, hidden, "lab:hollow", 42, true),
            "filtered resource is absent");
}


void dry_realms(DensityPack& pack) {
    for (auto key : {pack.settings, pack.shape, pack.gradient}) pack.files.erase(key);
    for (auto name : {"basalt_deltas", "warped_forest", "soul_sand_valley", "crimson_forest",
                      "the_end", "small_end_islands", "end_barrens", "end_midlands", "end_highlands"})
        pack.files["data/minecraft/worldgen/biome/" + std::string(name) + ".json"] = pack.files.at(pack.plains);
    // An artificial two-by-two climate grid keeps this independent of any external biome report.
    std::string choices;
    for (auto name : {"basalt_deltas", "warped_forest", "soul_sand_valley", "crimson_forest"}) {
        const std::string_view id{name};
        const auto warm = id == "soul_sand_valley" || id == "crimson_forest";
        const auto humid = id == "warped_forest" || id == "crimson_forest";
        if (!choices.empty()) choices += ',';
        choices += R"({"biome":"minecraft:)";
        choices += name;
        choices += R"(","parameters":{"temperature":)";
        choices += warm ? "0.75" : "-0.75";
        choices += R"(,"humidity":)";
        choices += humid ? "0.75" : "-0.75";
        choices += R"(,"continentalness":0,"erosion":0,"depth":0,"weirdness":0,"offset":0}})";
    }
    pack.files[pack.preset] = R"({"dimensions":{
        "minecraft:overworld":{"type":"minecraft:overworld","generator":{"type":"minecraft:noise",
            "settings":"minecraft:overworld","biome_source":{"type":"minecraft:fixed","biome":"minecraft:plains"}}},
        "minecraft:the_nether":{"type":"minecraft:the_nether","generator":{"type":"minecraft:noise",
            "settings":"minecraft:nether","biome_source":{"type":"minecraft:multi_noise","biomes":[)" + choices + R"(]}}},
        "minecraft:the_end":{"type":"minecraft:the_end","generator":{"type":"minecraft:noise",
            "settings":"minecraft:end","biome_source":{"type":"minecraft:the_end"}}}}})";
    pack.save();
}

std::uint64_t realm_digest(const contracts::VersionBundle& b, const gameplay::Terrain& level, contracts::ChunkPos pos) {
    namespace reg = gameplay::registry;
    const auto state = [&](std::string_view name) {
        return gameplay::BlockState::registered(reg::block(reg::find_block(b.schema.content_release, name).value()).default_state);
    };
    const std::array materials{gameplay::blocks::air(), state("end_stone"), state("bedrock"), state("netherrack"),
        state("basalt"), state("blackstone"), state("gravel"), gameplay::lava_source(), state("warped_nylium"),
        state("crimson_nylium"), state("nether_wart_block"), state("warped_wart_block"), state("soul_sand"), state("soul_soil")};
    constexpr std::string_view names[]{"minecraft:the_end", "minecraft:small_end_islands", "minecraft:end_barrens",
        "minecraft:end_midlands", "minecraft:end_highlands", "minecraft:basalt_deltas", "minecraft:warped_forest",
        "minecraft:soul_sand_valley", "minecraft:crimson_forest"};
    const auto column = level.column(pos);
    const auto biomes = level.biomes()->column(pos);
    require(column.size() == 256 * 256 && biomes.size() == 16 * 64, "secondary level block and quart heights");
    std::uint64_t h = 14695981039346656037ULL;
    const auto add = [&](const auto& table, const auto& value) {
        const auto found = std::ranges::find(table, value);
        if (found == std::end(table)) throw std::runtime_error("unexpected secondary level sample");
        h = (h ^ static_cast<std::uint64_t>(found - std::begin(table))) * 1099511628211ULL;
    };
    for (auto index : column) add(materials, level.palette()[index]);
    for (auto index : biomes) add(names, level.biomes()->palette()[index]);
    return h;
}

CIRCUIT_TEST("built-in noise settings reproduce Nether surfaces, biome boundaries and End islands in both releases") {
    using contracts::DimensionId;
    struct Sample {
        std::uint64_t seed;
        contracts::ChunkPos pos;
        std::uint64_t nether, end;
    };
    // Frozen stock saves with the dry three-level preset above. Each digest covers
    // all block states first, then all biome cells, ordered by y, z and x.
    constexpr Sample samples[]{
        {416207, {-35, -109}, 0x788519140fbb4523ULL, 0x830bf0611170c639ULL},
        {416207, {145, 150}, 0x937d7a33f0d18974ULL, 0x4eee8334edc5fc9aULL},
        {9223372036854775807ULL, {-34, -109}, 0xdff2d294d309cda2ULL, 0xfa8d183a1212f725ULL},
        {9223372036854775807ULL, {-166, 51}, 0xb154eacf6655fe4aULL, 0x63cf1022cf2258b1ULL}};
    for (auto version : {769, 772}) {
        const auto* jar = test::official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& b = **contracts::BundleRegistry::select_for_replay(
            version == 769 ? "java-1.21.4" : "java-1.21.8", contracts::portal_rules);
        DensityPack pack, output;
        dry_realms(pack);
        const data::PackOptions options{jar, {pack.root}};
        const auto active = data::DataPacks::load(b, options, {}).value();
        const auto source = server::anvil::WorldgenSource::select(b, options, active, "lab:hollow").value();
        require(source.has_dimensions(), "the saved preset includes both additional levels");
        source.write_pack(output.root).value();
        require(source.check_pack(b, output.root).has_value(), "export retains all the custom biome definitions");
        for (const auto& [seed, pos, nether, end] : samples) {
            const auto terrain = server::read_spatial_preset(b, active, "lab:hollow", seed, true).value();
            const auto lower = terrain->select(DimensionId::the_nether);
            const auto outer = terrain->select(DimensionId::the_end);
            require(lower && outer && lower->biomes() && outer->biomes(), "both secondary generators are present");
            require(realm_digest(b, *lower, pos) == nether, "frozen Nether column and quart cells");
            require(realm_digest(b, *outer, pos) == end, "frozen End column and quart cells");
            const auto saved = source.biomes(b, seed).value();
            for (auto level : {DimensionId::the_nether, DimensionId::the_end}) {
                const auto field = gameplay::BiomeField::select(saved, level);
                require(field && field->column(pos) == terrain->select(level)->biomes()->column(pos),
                        "the exported source reconstructs the same biome cells");
            }
        }
        pack.replace(pack.preset, R"("settings":"minecraft:end")", R"("settings":"minecraft:nether")");
        pack.save();
        const auto wrong = data::DataPacks::load(b, options, {}).value();
        require(!server::read_spatial_preset(b, wrong, "lab:hollow", 416207, true), "reject swapped secondary settings");
    }
}

CIRCUIT_TEST("clay bands repeat below zero and move independently at each column position") {
    // Separate material codes make this check independent of wire and
    // terrain palette order. Each stock sample contains two full periods.
    struct Sample {
        std::int64_t seed;
        contracts::ChunkPos pos;
        std::uint64_t expected;
    };
    constexpr Sample samples[]{
        {416207, {-144, 108}, 0xa9a9656d5016354dULL},
        {-72934587, {130, 36}, 0x1bbbcc3d364b8905ULL},
        {9223372036854775807LL, {1, 0}, 0xfff77c7ddb0ec125ULL},
        {1, {0, 0}, 0x29d468fce2877975ULL}};
    for (int version : {769, 772}) {
        const auto* jar = test::official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& b = **contracts::BundleRegistry::select_for_replay(
            version == 769 ? "java-1.21.4" : "java-1.21.8", contracts::portal_rules);
        DensityPack pack;
        pack.files.erase(pack.shape);
        pack.files.erase(pack.gradient);
        pack.replace(pack.settings, R"("final_density":"lab:shape")", R"("final_density":1)");
        pack.replace(pack.settings, R"("initial_density_without_jaggedness":0)", R"("initial_density_without_jaggedness":1)");
        pack.replace(pack.settings, R"({"type":"minecraft:sequence","sequence":[]})", R"({"type":"minecraft:bandlands"})");
        pack.save();
        const auto packs = data::DataPacks::load(b, {jar, {pack.root}}, {}).value();
        namespace reg = gameplay::registry;
        std::array<gameplay::BlockState, 7> states;
        std::size_t next{};
        for (auto name : {"terracotta", "orange_terracotta", "yellow_terracotta", "brown_terracotta",
                          "red_terracotta", "white_terracotta", "light_gray_terracotta"}) {
            const auto id = reg::find_block(b.schema.content_release, name).value();
            states[next++] = gameplay::BlockState::registered(reg::block(id).default_state);
        }
        for (const auto& [seed, pos, expected] : samples) {
            const auto level = server::read_spatial_preset(b, packs, "lab:hollow", seed, true).value();
            const auto column = level->column(pos);
            require(column.size() == 384 * 256, "all build layers");
            std::uint64_t hash = 14695981039346656037ULL;
            for (auto index : column) {
                const auto code = std::ranges::find(states, level->palette()[index]);
                if (code == states.end()) throw std::runtime_error("unexpected clay layer");
                hash = (hash ^ static_cast<std::uint64_t>(code - states.begin())) * 1099511628211ULL;
            }
            require(hash == expected, "every layer and horizontal noise shift");
        }
        const auto empty = data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
        require(!server::read_spatial_preset(b, empty, "lab:hollow", 1, true), "missing offset noise");
        pack.replace(pack.settings, R"("type":"minecraft:bandlands")", R"("type":"minecraft:bandlands","other":1)");
        pack.save();
        const auto invalid = data::DataPacks::load(b, {jar, {pack.root}}, {}).value();
        require(!server::read_spatial_preset(b, invalid, "lab:hollow", 1, true), "unknown rule parameters");
    }
}

CIRCUIT_TEST("dry eroded badlands and ocean spires respect the exposed roof, temperature and local height") {
    struct Sample {
        const char* name;
        const char* temperature;
        int rock, estimate, sea;
        contracts::ChunkPos pos;
        std::uint64_t expected;
    };
    // Complete columns from both releases, with a calcite rule marking
    // all painted rock. Each map is flat before applying the surface.
    constexpr Sample samples[]{
        {"eroded_badlands", "0.55", 62, -1, 63, {436, -1139}, 0xe6d0491dcf566027ULL},
        {"frozen_ocean", "0.55", 22, -1, 63, {1727, 1507}, 0x288bfbd44a6bbf25ULL},
        {"frozen_ocean", "0.55", 22, 22, 63, {1727, 1507}, 0x99b62d4529e7c071ULL},
        {"eroded_badlands", "0.55", 60, 60, 63, {436, -1139}, 0xefef654cf77f6125ULL},
        {"frozen_ocean", "0.1", 22, 22, 63, {1727, 1507}, 0xf4f4d4f6bb9a7da6ULL},
        {"frozen_ocean", "0.11", 22, 22, 63, {1727, 1507}, 0x99b62d4529e7c071ULL},
        {"deep_frozen_ocean", "0.15", 22, 22, 79, {1727, 1507}, 0xa04e764f3beed071ULL},
        {"eroded_badlands", "0.1", 32, 32, 30, {436, -1139}, 0xecf5b907829f0f37ULL},
        {"frozen_ocean", "0.11", 22, 72, 63, {1727, 1507}, 0xaa6a11dae29dce59ULL},
        {"deep_frozen_ocean", "0.15", 22, 54, 63, {1727, 1507}, 0xa4fe4e47cb661113ULL}
    };
    const auto ramp = [](int y) {
        return R"({"type":"minecraft:y_clamped_gradient","from_y":)" + std::to_string(y) +
               R"(,"to_y":)" + std::to_string(y + 1) + R"(,"from_value":1,"to_value":-1})";
    };
    for (auto version : {769, 772}) {
        const auto* jar = test::official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& b = **contracts::BundleRegistry::select_for_replay(
            version == 769 ? "java-1.21.4" : "java-1.21.8", contracts::portal_rules);
        namespace reg = gameplay::registry;
        const auto block = [&](std::string_view name) {
            const auto id = reg::find_block(b.schema.content_release, name).value();
            return gameplay::BlockState::registered(reg::block(id).default_state);
        };
        const std::array codes{gameplay::blocks::air(), gameplay::blocks::water_source(),
                               block("calcite"), block("packed_ice"), block("snow_block")};
        for (const auto& s : samples) {
            DensityPack pack;
            pack.files.erase(pack.gradient);
            pack.files[pack.shape] = ramp(s.rock);
            pack.replace(pack.preset, "minecraft:plains", std::string("minecraft:") + s.name);
            pack.replace(pack.plains, "0.55", s.temperature);
            pack.files["data/minecraft/worldgen/biome/" + std::string(s.name) + ".json"] = pack.files[pack.plains];
            pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":)" + std::to_string(s.sea));
            if (s.estimate >= 0)
                pack.replace(pack.settings, R"("initial_density_without_jaggedness":0)",
                             R"("initial_density_without_jaggedness":)" + ramp(s.estimate));
            pack.replace(pack.settings, R"({"type":"minecraft:sequence","sequence":[]})",
                         R"({"type":"minecraft:block","result_state":{"Name":"minecraft:calcite"}})");
            pack.save();
            const auto packs = data::DataPacks::load(b, {jar, {pack.root}}, {}).value();
            const auto level = server::read_spatial_preset(b, packs, "lab:hollow", 339611287, true).value();
            auto cells = level->column(s.pos);
            require(cells.size() == 384 * 256, "complete spire column");
            std::uint64_t hash = 14695981039346656037ULL;
            for (auto index : cells) {
                const auto found = std::ranges::find(codes, level->palette()[index]);
                if (found == codes.end()) throw std::runtime_error("unexpected material on the plateau");
                hash = (hash ^ static_cast<std::uint64_t>(found - codes.begin())) * 1099511628211ULL;
            }
            require(hash == s.expected, s.name);
        }
    }
}
} // namespace

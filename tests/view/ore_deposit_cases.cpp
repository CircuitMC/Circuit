// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/density_preset.hpp"
#include "../support/density_pack.hpp"
#include <array>
#include <format>

namespace {
using namespace circuit;
using test::DensityPack;
using test::require;

constexpr std::array<contracts::ChunkPos, 10> columns{{
    {-1,-1}, {-1,0}, {0,-1}, {0,0}, {1,0}, {255,0}, {256,0}, {256,-1}, {-515,457}, {-514,457}}};
constexpr auto primary = "data/lab/worldgen/configured_feature/metal.json";
constexpr auto placement = "data/lab/worldgen/placed_feature/metal.json";

void layer(DensityPack& pack, bool split, bool two) {
    pack.replace(pack.plains, "[[],[],[],[],[],[],[],[],[],[],[]]",
                 two ? R"([[],[],[],[],[],[],["lab:metal","lab:speck"],[],[],[],[]])"
                     : R"([[],[],[],[],[],[],["lab:metal"],[],[],[],[]])");
    pack.files[pack.gradient] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":319,
        "from_value":-64,"to_value":319})";
    pack.files[pack.shape] = split ? R"({"type":"minecraft:range_choice","input":"lab:y",
        "min_inclusive":-1000,"max_exclusive":72,"when_in_range":{"type":"minecraft:range_choice",
        "input":"lab:y","min_inclusive":-14,"max_exclusive":-4,"when_in_range":-1,"when_out_of_range":1},
        "when_out_of_range":-1})" : R"({"type":"minecraft:range_choice","input":"lab:y",
        "min_inclusive":-1000,"max_exclusive":90,"when_in_range":1,"when_out_of_range":-1})";
}

void feature(DensityPack& pack, const std::string& key, bool scattered, int size, int count, const std::string& material,
             int low, int high, double discard = 0., int plateau = -1, int rarity = 0) {
    const std::string prefix = "data/lab/worldgen/";
    auto config = std::format(R"({{"type":"minecraft:{}","config":{{"size":{},"discard_chance_on_air_exposure":{},)",
                              scattered ? "scattered_ore" : "ore", size, discard);
    config += R"("targets":[{"target":{"predicate_type":"minecraft:block_match","block":"minecraft:stone"},)";
    config += R"("state":{"Name":"minecraft:)" + material + R"("}}]}})";
    pack.files[prefix + "configured_feature/" + key + ".json"] = config;
    std::string modifiers;
    if (count != 1) modifiers += std::format(R"({{"type":"minecraft:count","count":{}}},)", count);
    if (rarity) modifiers += std::format(R"({{"type":"minecraft:rarity_filter","chance":{}}},)", rarity);
    modifiers += R"({"type":"minecraft:in_square"},{"type":"minecraft:height_range","height":)";
    if (low == high) {
        modifiers += std::format(R"({{"absolute":{}}})", low);
    } else {
        modifiers += plateau < 0 ? R"({"type":"minecraft:uniform",)"
                                 : std::format(R"({{"type":"minecraft:trapezoid","plateau":{},)", plateau);
        modifiers += std::format(R"("min_inclusive":{{"above_bottom":{}}},"max_inclusive":{{"below_top":{}}}}})",
                                 low + 64, 319 - high);
    }
    pack.files[prefix + "placed_feature/" + key + ".json"] =
        R"({"feature":"lab:)" + key + R"(","placement":[)" + modifiers + R"(},{"type":"minecraft:biome"}]})";
}

auto load(const contracts::VersionBundle& bundle, const DensityPack& pack) {
    pack.save();
    auto result = data::DataPacks::load(bundle, {{}, {pack.root}}, {});
    if (!result) throw std::invalid_argument(result.error());
    return std::move(*result);
}

void check(const DensityPack& pack, std::uint64_t seed, std::uint64_t expected) {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        auto packs = load(bundle, pack);
        require(!server::read_density_preset(bundle, packs, "lab:hollow"), "no height-only shortcut");
        auto forward = server::read_spatial_preset(bundle, packs, "lab:hollow", seed, true).value();
        auto backward = server::read_spatial_preset(bundle, packs, "lab:hollow", seed, true).value();
        std::array<gameplay::Terrain::Cells, columns.size()> reversed;
        for (auto i = columns.size(); i > 0; --i) reversed[i-1] = backward->column(columns[i-1]);
        std::uint64_t hash = 14695981039346656037ULL;
        for (std::size_t i = 0; i < columns.size(); ++i) {
            const auto blocks = forward->column(columns[i]);
            require(blocks == reversed[i], "origin and clipping are independent of load order");
            for (auto b : blocks) hash = (hash ^ b) * 1099511628211ULL;
        }
        require(hash == expected, "reference layout in all ten columns");
    }
}

CIRCUIT_TEST("ore deposits cross columns from independent spherical and scattered proposals") {
    DensityPack blobs;
    layer(blobs, false, false);
    feature(blobs, "metal", false, 17, 12, "diamond_ore", 35, 35);
    check(blobs, 835017, 0xb56fd7b24e471065ULL);
    DensityPack scattered;
    layer(scattered, false, false);
    feature(scattered, "metal", true, 8, 12, "ancient_debris", 35, 35);
    check(scattered, 835017, 0xb47c162b7795ee94ULL);
}

CIRCUIT_TEST("ore deposits use separate feature indices, trapezoids, rarity and uniform heights") {
    DensityPack twin;
    layer(twin, false, true);
    feature(twin, "metal", false, 9, 15, "iron_ore", -57, 82, 0., 0);
    feature(twin, "speck", true, 3, 9, "ancient_debris", -39, 64, 0., 10);
    check(twin, static_cast<std::uint64_t>(-12146258375901LL), 0xac0d248fbdb7fc8aULL);
    DensityPack quarry;
    layer(quarry, false, true);
    feature(quarry, "metal", false, 64, 1, "granite", -52, 43, 0., -1, 2);
    feature(quarry, "speck", false, 4, 37, "coal_ore", -59, 79);
    check(quarry, 41777, 0x93f018a7bd671373ULL);
}

CIRCUIT_TEST("ore deposits check all six sides of buried cavities without replacing air") {
    DensityPack paired;
    layer(paired, true, true);
    feature(paired, "metal", false, 20, 22, "lapis_ore", -32, 72, 1.);
    feature(paired, "speck", true, 7, 10, "emerald_ore", -36, 75, 1.);
    check(paired, 777368162401ULL, 0x65919d5ee8666719ULL);
}

CIRCUIT_TEST("ore deposits reject malformed stacks and unsupported placement before publishing terrain") {
    const auto& b = **contracts::BundleRegistry::select_for_replay("java-1.21.8", contracts::portal_rules);
    const auto reject = [&](const char* path, auto field, auto replacement) {
        DensityPack pack;
        layer(pack, false, false);
        feature(pack, "metal", false, 17, 12, "diamond_ore", -40, 50);
        pack.replace(path, field, replacement);
        require(!server::read_spatial_preset(b, load(b, pack), "lab:hollow", 41, true), field);
    };
    reject(primary, "minecraft:ore", "minecraft:lake");
    reject(primary, "minecraft:block_match", "minecraft:always_true");
    reject(primary, "minecraft:stone", "minecraft:air");
    reject(primary, "minecraft:diamond_ore", "minecraft:lava");
    reject(primary, R"("size":17)", R"("size":65)");
    reject(primary, R"("discard_chance_on_air_exposure":0)", R"("discard_chance_on_air_exposure":1.1)");
    reject(placement, "minecraft:count", "minecraft:biome");
    reject(placement, "minecraft:height_range", "minecraft:heightmap");
    reject(placement, R"("above_bottom":24)", R"("above_bottom":370)");
    reject(placement, "lab:metal", "lab:missing");
    reject(DensityPack::plains, R"(["lab:metal"])", R"(["lab:metal","lab:metal"])");
}

CIRCUIT_TEST("ore deposits with probabilistic rejection replay the same source window from either side") {
    DensityPack ledge;
    layer(ledge, true, false);
    feature(ledge, "metal", false, 33, 9, "gold_ore", -24, 78, .5);
    // This pins Circuit's canonical order. Official worlds approached
    // along opposite axes can differ here, even at the same seed.
    check(ledge, static_cast<std::uint64_t>(-6873141182LL), 0xd7b1ab414e147e2cULL);
}
} // namespace

// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/density_preset.hpp"
#include "../support/density_pack.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <array>
#include <format>
#include <span>
#include <vector>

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
    reject(primary, "minecraft:diamond_ore", "minecraft:lava");
    reject(primary, R"("size":17)", R"("size":65)");
    reject(primary, R"("discard_chance_on_air_exposure":0)", R"("discard_chance_on_air_exposure":1.1)");
    reject(placement, "minecraft:count", "minecraft:biome");
    reject(placement, "minecraft:height_range", "minecraft:heightmap");
    reject(placement, R"("above_bottom":24)", R"("above_bottom":370)");
    reject(placement, "lab:metal", "lab:missing");
    reject(DensityPack::plains, R"(["lab:metal"])", R"(["lab:metal","lab:metal"])");
}

CIRCUIT_TEST("an ore whose host is air fills only cavities") {
    // The feature program accepts any block as a host.
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        DensityPack pack;
        layer(pack, true, false);
        feature(pack, "metal", false, 17, 12, "diamond_ore", -30, 20);
        pack.replace(primary, "minecraft:stone", "minecraft:sandstone");
        const auto bare = server::read_spatial_preset(bundle, load(bundle, pack), "lab:hollow", 41, true).value();
        pack.replace(primary, "minecraft:sandstone", "minecraft:air");
        const auto filled = server::read_spatial_preset(bundle, load(bundle, pack), "lab:hollow", 41, true).value();
        const auto ore = gameplay::registry::block(
            *gameplay::registry::find_block(bundle.schema.content_release, "minecraft:diamond_ore")).default_state;
        std::size_t changed{};
        for (const auto pos : columns) {
            const auto before = bare->column(pos), after = filled->column(pos);
            for (std::size_t i = 0; i < before.size(); ++i) {
                const auto was = bare->palette()[before[i]], is = filled->palette()[after[i]];
                if (was == is) continue;
                require(was.is_air() && is == gameplay::BlockState::registered(ore), "stone stays");
                ++changed;
            }
        }
        require(changed > 0, "the cavity receives ore");
    }
}

CIRCUIT_TEST("ore deposits with probabilistic rejection replay the same source window from either side") {
    DensityPack ledge;
    layer(ledge, true, false);
    feature(ledge, "metal", false, 33, 9, "gold_ore", -24, 78, .5);
    // This pins Circuit's canonical order. Official worlds approached
    // along opposite axes can differ here, even at the same seed.
    check(ledge, static_cast<std::uint64_t>(-6873141182LL), 0xd7b1ab414e147e2cULL);
}

constexpr auto woodland = "data/minecraft/worldgen/biome/forest.json";
constexpr auto arid = "data/minecraft/worldgen/biome/desert.json";
constexpr auto fixed_plains = R"({"type":"minecraft:fixed","biome":"minecraft:plains"})";
constexpr auto board = R"({"type":"minecraft:checkerboard","scale":0,"biomes":["minecraft:plains","minecraft:forest"]})";

void regions(DensityPack& pack) {
    layer(pack, false, true);
    pack.files[woodland] = pack.files.at(pack.plains);
    pack.replace(pack.preset, fixed_plains, board);
    feature(pack, "metal", false, 17, 12, "diamond_ore", 35, 35);
    feature(pack, "speck", true, 8, 26, "ancient_debris", -27, 17);
    pack.replace(woodland, R"(["lab:metal","lab:speck"])", R"(["lab:speck"])");
}

void reference_ores(const DensityPack& pack, std::int64_t seed, std::uint64_t expected,
                    std::span<const contracts::ChunkPos> visit = columns) {
    // Shared material codes, independent of the order in which each
    // dimension allocates palette slots. Include air and unmodified rock.
    constexpr std::array names{"minecraft:stone", "minecraft:diamond_ore", "minecraft:ancient_debris",
                               "minecraft:iron_ore", "minecraft:gold_ore"};
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(release, contracts::portal_rules);
        const auto packs = load(bundle, pack);
        const auto open = [&] {
            return server::read_spatial_preset(bundle, packs, "lab:hollow", static_cast<std::uint64_t>(seed), true).value();
        };
        auto left = open(), right = open();
        std::vector<gameplay::Terrain::Cells> cells(visit.size());
        for (auto i = visit.size(); i-- > 0;) cells[i] = right->column(visit[i]);
        const auto palette = left->palette();
        std::array<std::uint8_t, 256> code{};
        code.fill(255);
        for (std::size_t slot = 0; slot < palette.size(); ++slot)
            if (palette[slot].is_air()) code[slot] = 0;
        for (std::size_t i = 0; i < names.size(); ++i) {
            const std::array layers{gameplay::FlatLayer{names[i], 1}};
            const auto block = gameplay::expand_flat_layers(bundle, layers).value().front();
            for (std::size_t slot = 0; slot < palette.size(); ++slot)
                if (palette[slot] == block) code[slot] = static_cast<std::uint8_t>(i + 1);
        }
        std::uint64_t hash = 14695981039346656037ULL;
        for (std::size_t i = 0; i < visit.size(); ++i) {
            require(left->column(visit[i]) == cells[i], "independent of neighbouring column requests");
            for (auto id : cells[i]) {
                require(code[id] != 255, "unexpected material in ore column");
                hash = (hash ^ code[id]) * 1099511628211ULL;
            }
        }
        require(hash == expected, "all observed blocks in Y, Z, X order");
    }
}

CIRCUIT_TEST("ore deposits use the biome at each candidate and retain shared feature indices") {
    DensityPack pack;
    regions(pack);
    reference_ores(pack, 835017, 0x74528b896b603251ULL);
    pack.replace(pack.plains, R"(["lab:metal","lab:speck"])", R"(["lab:metal"])");
    reference_ores(pack, 71202814123LL, 0xd8843ed567e53693ULL);
    pack.replace(pack.preset, R"(["minecraft:plains","minecraft:forest"])", R"(["minecraft:forest","minecraft:plains"])");
    reference_ores(pack, 71202814123LL, 0x3701e7627890dab6ULL);
}

CIRCUIT_TEST("ore deposits without a biome filter are activated by the surrounding columns") {
    DensityPack pack;
    regions(pack);
    pack.replace(pack.preset, R"("scale":0)", R"("scale":2)");
    pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
    pack.replace(pack.plains, R"(["lab:metal","lab:speck"])", R"(["lab:metal"])");
    pack.replace(woodland, R"(["lab:speck"])", "[]");
    pack.replace(placement, R"(,{"type":"minecraft:biome"})", "");
    std::array<contracts::ChunkPos, 12> line{};
    for (int i = 0; i < 12; ++i) line[i] = {i - 6, 0};
    reference_ores(pack, -2499891, 0xf16077deaf6bf749ULL, line);
}

CIRCUIT_TEST("ore deposits respect vertical climate changes and features added before a shared entry") {
    DensityPack pack;
    regions(pack);
    pack.replace(pack.preset, board, R"({"type":"minecraft:multi_noise","biomes":[
        {"biome":"minecraft:plains","parameters":{"temperature":0,"humidity":0,"continentalness":0,"erosion":0,"depth":-0.5,"weirdness":0,"offset":0}},
        {"biome":"minecraft:forest","parameters":{"temperature":0,"humidity":0,"continentalness":0,"erosion":0,"depth":0.5,"weirdness":0,"offset":0}}]})");
    pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
    pack.replace(pack.settings, R"("depth":0)", R"("depth":{"type":"minecraft:y_clamped_gradient",
        "from_y":-36,"to_y":38,"from_value":-1,"to_value":1})");
    std::swap(pack.files[woodland], pack.files[pack.plains]);
    feature(pack, "metal", false, 10, 15, "iron_ore", -50, 60);
    feature(pack, "speck", true, 6, 32, "ancient_debris", -24, 32);
    reference_ores(pack, -12146258375901LL, 0x51d078583fea5fbbULL);
}

CIRCUIT_TEST("ore deposits merge shared prefixes, suffixes and independent placement chains once") {
    DensityPack pack;
    regions(pack);
    feature(pack, "pearls", false, 10, 15, "iron_ore", 47, 65);
    pack.replace(woodland, R"(["lab:speck"])", R"(["lab:metal","lab:pearls"])");
    reference_ores(pack, 678232109, 0xa9c94525da5aaaceULL);
    std::swap(pack.files[woodland], pack.files[pack.plains]);
    pack.replace(woodland, R"(["lab:metal","lab:speck"])", R"(["lab:speck","lab:pearls"])");
    reference_ores(pack, -32567811, 0x76fcf240166d63a8ULL);
    feature(pack, "shales", false, 14, 21, "gold_ore", -50, -38);
    pack.replace(pack.preset, R"("minecraft:forest"])", R"("minecraft:forest","minecraft:desert"])");
    pack.replace(pack.plains, "lab:pearls", "lab:speck");
    pack.replace(woodland, R"(["lab:speck","lab:pearls"])", R"(["lab:pearls","lab:shales"])");
    pack.files[arid] = pack.files.at(pack.plains);
    pack.replace(arid, "lab:speck", "lab:shales");
    reference_ores(pack, 111552913, 0x1ef9c490ede8c701ULL);
}

CIRCUIT_TEST("ore deposits reject a cross-biome cycle and validate references even in a remote biome") {
    const auto& bundle = **contracts::BundleRegistry::select_for_replay("java-1.21.8", contracts::portal_rules);
    for (auto list : {R"(["lab:speck","lab:metal"])", R"(["lab:metal","lab:metal"])", R"(["lab:unknown"])"}) {
        DensityPack pack;
        regions(pack);
        pack.replace(woodland, R"(["lab:speck"])", list);
        require(!server::read_spatial_preset(bundle, load(bundle, pack), "lab:hollow", 835017, true),
                "invalid feature order or reference");
    }
}

CIRCUIT_TEST("ore deposits use immediate successors when an early placement also ends a later chain") {
    DensityPack pack;
    regions(pack);
    feature(pack, "pearls", false, 10, 15, "iron_ore", 47, 65);
    feature(pack, "shales", false, 14, 21, "gold_ore", -50, -38);
    pack.replace(pack.preset, R"("minecraft:forest"])", R"("minecraft:forest","minecraft:desert","minecraft:taiga"])");
    constexpr auto boreal = "data/minecraft/worldgen/biome/taiga.json";
    pack.files[arid] = pack.files.at(pack.plains);
    pack.files[boreal] = pack.files.at(pack.plains);
    pack.replace(pack.plains, R"(["lab:metal","lab:speck"])", R"(["lab:metal"])");
    pack.replace(arid, "lab:speck", "lab:pearls");
    pack.replace(boreal, R"("lab:speck")", R"("lab:shales","lab:speck")");
    reference_ores(pack, -17235511, 0x3ac6acbd71d7c1b0ULL);
    pack.replace(pack.plains, "lab:metal", "lab:pearls");
    pack.replace(woodland, "lab:speck", "lab:shales");
    pack.replace(arid, R"(["lab:metal","lab:pearls"])", R"(["lab:pearls","lab:speck"])");
    pack.replace(boreal, R"(["lab:metal","lab:shales","lab:speck"])", R"(["lab:pearls","lab:metal","lab:shales"])");
    reference_ores(pack, 138934504, 0x0f98235fd943d362ULL);
}
} // namespace

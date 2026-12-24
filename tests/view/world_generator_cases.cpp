// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/density_preset.hpp"
#include "../../src/server/world_generator.hpp"
#include "../support/jigsaw_socket.hpp"
#include "../support/spatial_jigsaw.hpp"
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <map>
#include <vector>

namespace circuit::test {
namespace {
using namespace contracts;
using gameplay::GenerationFailure;
using gameplay::WorldGenerator;
namespace registry = gameplay::registry;
constexpr auto level = DimensionId::overworld;

std::string_view name(gameplay::BlockState block) {
    return registry::game_name(registry::block_of(gameplay::physics::registry_state_of(block).value()).value());
}

// A level of glass up to y 59 in the columns from (-3, -3) to (3, 3).
gameplay::GenerationWindow window(int& reads) {
    return {[](ChunkPos p) { return std::abs(p.x) <= 3 && std::abs(p.z) <= 3; },
            [&reads](BlockPos p) {
                ++reads;
                return p.y < 60 ? gameplay::blocks::glass() : gameplay::blocks::air();
            },
            [](BlockPos) { return std::string_view("minecraft:plains"); }, 0};
}

struct World {
    const VersionBundle& bundle;
    DensityPack pack, joined;
    data::DataPacks data;
    gameplay::WorldGenerator::Handle service;
    explicit World(std::string_view release, bool sockets = false)
        : bundle(**BundleRegistry::select_for_replay(release, portal_rules)), data([&] {
              jigsaw::spatial(pack, bundle);
              // In a decorated level the structures are stages of the terrain, as those
              // of the official packs are. The service needs these stages.
              for (const auto* biome : {"data/minecraft/worldgen/biome/plains.json", "data/minecraft/worldgen/biome/desert.json"})
                  pack.replace(biome, "[[],[],[],[],[],[],[],[],[],[],[]]",
                               R"([[],[],[],[],[],[],[],[],[],["lab:far"],[]])");
              pack.files["data/lab/worldgen/placed_feature/far.json"] = R"({"feature":"lab:block","placement":[
                  {"type":"minecraft:fixed_placement","positions":[[4000,200,4000]]}]})";
              pack.files["data/minecraft/tags/block/logs.json"] = R"({"values":["minecraft:oak_log"]})";
              pack.files["data/lab/worldgen/configured_feature/block.json"] = R"({"type":"minecraft:simple_block","config":{
                  "to_place":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:gold_block"}}}})";
              for (const std::string plant : {"closed_eyeblossom", "glowstone"})
                  pack.files["data/lab/worldgen/configured_feature/" + plant + ".json"] =
                      R"({"type":"minecraft:simple_block","config":{"schedule_tick":true,"to_place":{
                      "type":"minecraft:simple_state_provider","state":{"Name":"minecraft:)" + plant + R"("}}}})";
              pack.files["data/lab/worldgen/configured_feature/odd.json"] = R"({"type":"lab:odd","config":{}})";
              pack.save();
              std::vector<std::filesystem::path> roots{pack.root};
              if (sockets) {
                  jigsaw::linked(joined, bundle);
                  roots.push_back(joined.root);
              }
              return data::DataPacks::load(bundle, {{}, roots}, [&](std::string_view registry, std::string_view key)
                      -> std::optional<bool> {
                  if (registry != "block") return {};
                  return key.empty() || registry::find_block(bundle.schema.content_release, key).has_value();
              }).value();
          }()) {
        const auto terrain = server::read_spatial_preset(bundle, data, "lab:hollow", jigsaw::seed, true,
                                                         gameplay::ClimateTies::column, true).value();
        service = server::world_generator(bundle, data, terrain, jigsaw::seed);
    }
};

GenerationFailure reason(const WorldGenerator::Result& result) {
    require(!result, "a refusal");
    return result.error().reason;
}

CIRCUIT_TEST("the generator service places one feature in a live level and names its refusals") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        const World world(release);
        int reads = 0;
        const auto view = window(reads);
        gameplay::LevelRandom random(5);
        using enum WorldGenerator::Kind;
        require(world.service->contains(feature, "lab:block") && world.service->contains(pool, "lab:frame") &&
                world.service->contains(structure, "lab:beam") && !world.service->contains(structure, "lab:block"), "entries");
        const auto placed = world.service->feature(level, "lab:block", {3, 60, -5}, view, random);
        require(placed.has_value(), placed ? "" : placed.error().message);
        require(placed->blocks.size() == 1 && placed->blocks[0].pos == BlockPos{3, 60, -5} &&
                name(placed->blocks[0].state) == "gold_block" && placed->turns.empty() && placed->residents.empty(), "one block");
        // An official server saves the turn of either block with a delay of one
        // tick; that of glowstone does nothing and has no counterpart here.
        const auto turning = [&](std::string_view key) {
            auto soil = view;
            const auto dirt = registry::find_block(world.bundle.schema.content_release, "minecraft:dirt").value();
            soil.block = [dirt](BlockPos p) {
                return p.y < 60 ? gameplay::BlockState::registered(registry::block(dirt).default_state) : gameplay::blocks::air();
            };
            const auto made = world.service->feature(level, key, {8, 60, 8}, soil, random);
            require(made && made->blocks.size() == 1, "a block over dirt");
            return made->turns;
        };
        require(turning("lab:glowstone").empty() &&
                turning("lab:closed_eyeblossom") == std::vector{gameplay::GeneratedTurn{{8, 60, 8}, 1, false}}, "turns");
        require(reason(world.service->feature(level, "lab:none", {}, view, random)) == GenerationFailure::unknown, "unknown");
        require(reason(world.service->feature(level, "lab:odd", {}, view, random)) == GenerationFailure::unsupported, "unsupported");
        require(reason(world.service->feature(level, "lab:block", {100, 60, 0}, view, random)) == GenerationFailure::unloaded,
                "unloaded");
        // Without a generated terrain only features exist.
        const auto flat = server::world_generator(world.bundle, world.data, {}, jigsaw::seed);
        require(flat->feature(level, "lab:block", {3, 60, -5}, view, random).has_value() &&
                reason(flat->structure(level, "lab:beam", {}, view, random)) == GenerationFailure::unsupported, "a flat world");
    }
}

CIRCUIT_TEST("the generator service starts a structure in any biome over the live blocks") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        const World world(release);
        int reads = 0;
        const auto view = window(reads);
        gameplay::LevelRandom random(5);
        const auto before = random.state();
        // Neighbouring columns belong to different biomes, and each
        // structure to one of them. A command starts it in both.
        for (const auto* id : {"lab:beam", "lab:frame"}) for (const int column : {0, 1}) {
            const auto placed = world.service->structure(level, id, {column * 16 + 7, 90, 7}, view, random);
            require(placed.has_value(), placed ? "" : std::string(id) + ": " + placed.error().message);
            std::map<std::string_view, BlockPos> cells;
            for (const auto& block : placed->blocks) cells.emplace(name(block.state), block.pos);
            require(placed->blocks.size() == 2 && cells.contains("lime_concrete") && cells.contains("gold_block"),
                    "the two blocks of the piece and nothing else");
            const auto low = cells["lime_concrete"], high = cells["gold_block"];
            require(low.x >> 4 == column && low.z >> 4 == 0 && high.y == low.y + 1 && std::abs(high.x - low.x) == 1 &&
                    std::abs(high.z - low.z) == 1, "the piece starts in the column of the position");
            const auto again = world.service->structure(level, id, {column * 16 + 2, 10, 15}, view, random);
            require(again && again->blocks == placed->blocks, "the seed and the column decide");
        }
        require(random.state() == before, "a structure does not draw from the level");
        require(reason(world.service->structure(level, "lab:none", {}, view, random)) == GenerationFailure::unknown, "unknown");
        require(reason(world.service->structure(level, "lab:beam", {200, 60, 0}, view, random)) == GenerationFailure::unloaded,
                "unloaded");
    }
}

CIRCUIT_TEST("the generator service puts the named jigsaw block of a pool at a position") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        const World world(release);
        int reads = 0;
        const auto view = window(reads);
        gameplay::LevelRandom random(5);
        const auto ask = [&](gameplay::JigsawRequest request) { return world.service->jigsaw(level, request, view, random); };
        require(reason(ask({"lab:frame", "lab:absent", 1, {4, 70, 4}})) == GenerationFailure::refused, "no such target");
        require(reason(ask({"lab:none", "lab:absent", 1, {4, 70, 4}})) == GenerationFailure::unknown, "no such pool");
        require(reason(ask({"lab:frame", "lab:absent", 1, {4, 7000, 4}})) == GenerationFailure::refused, "outside the level");
        require(reason(ask({"lab:frame", "lab:absent", 1, {4, 70, 4}, true})) == GenerationFailure::unsupported, "kept blocks");

        const World joined(release, true);
        const auto place = [&](std::int32_t depth, BlockPos at) {
            const auto placed = joined.service->jigsaw(level, {"lab:tail", "lab:mate", depth, at}, view, random);
            require(placed.has_value(), placed ? "" : placed.error().message);
            std::map<std::string_view, std::vector<BlockPos>> cells;
            for (const auto& block : placed->blocks) cells[name(block.state)].push_back(block.pos);
            return cells;
        };
        for (int turn = 0; turn < 8; ++turn) {
            const auto before = random.state();
            const BlockPos at{4 + turn, 70 + turn, -5};
            const auto one = place(0, at);
            require(random.state() == before && place(0, at) == one, "the seed and the column decide the layout");
            require(one.at("iron_block") == std::vector{at}, "the named jigsaw block becomes its final state there");
            const auto two = place(1, at);
            require(two.at("iron_block").size() == 2 && std::ranges::contains(two.at("iron_block"), at) &&
                    two.at("gold_block").size() == 2, "one level of children");
        }
    }
}
} // namespace
} // namespace circuit::test

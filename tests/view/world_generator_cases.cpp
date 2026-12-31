// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/density_preset.hpp"
#include "../../src/server/world_generator.hpp"
#include "../../src/server/block_interpreter.hpp"
#include "../../src/server/server_data.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/scenario.hpp"
#include "../support/jigsaw_socket.hpp"
#include "../support/spatial_jigsaw.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/structure_program.hpp>
#include <circuit/runtime/strict.hpp>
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
    gameplay::Terrain::Handle terrain;
    gameplay::WorldGenerator::Handle service;
    explicit World(std::string_view release, bool sockets = false, std::uint64_t seed = jigsaw::seed,
                   void (*more)(DensityPack&, const VersionBundle&) = nullptr)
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
              if (sockets || more) {
                  if (more) more(joined, bundle);
                  else jigsaw::linked(joined, bundle);
                  roots.push_back(joined.root);
              }
              return data::DataPacks::load(bundle, {{}, roots}, [&](std::string_view registry, std::string_view key)
                      -> std::optional<bool> {
                  if (registry != "block") return {};
                  return key.empty() || registry::find_block(bundle.schema.content_release, key).has_value();
              }).value();
          }()) {
        terrain = server::read_spatial_preset(bundle, data, "lab:hollow", seed, true,
                                                         gameplay::ClimateTies::column, true).value();
        service = server::world_generator(bundle, data, terrain, seed);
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
            for (const int levels : {0, -1})
                require(reason(joined.service->jigsaw(level, {"lab:tail", "lab:mate", levels, at}, view, random)) ==
                        GenerationFailure::refused, "nothing without levels");
            const auto two = place(1, at);
            require(random.state() == before && place(1, at) == two, "the seed and the column decide the layout");
            require(two.at("iron_block").size() == 2 && std::ranges::contains(two.at("iron_block"), BlockPos{at.x, at.y - 1, at.z}) &&
                    two.at("gold_block").size() == 2, "the named jigsaw block one below the position, and one level of children");
        }
    }
}

// A cube of wool with a jigsaw block in the middle of its western side, from
// a pool of one red and three blue ones.
void wool(DensityPack& pack, const VersionBundle& bundle) {
    using protocol::nbt::Tag;
    using protocol::nbt::TagType;
    jigsaw::write(pack, bundle);
    const auto triple = [](int x, int y, int z) {
        auto list = Tag::list(TagType::int_);
        for (const int n : {x, y, z}) list.push(Tag::int_(n));
        return list;
    };
    for (const std::string color : {"red", "blue"}) {
        auto cube = Tag::compound();
        cube.set("DataVersion", Tag::int_(bundle.data_version));
        cube.set("size", triple(3, 3, 3));
        cube.set("entities", Tag::list(TagType::compound));
        auto palette = Tag::list(TagType::compound);
        auto plain = Tag::compound();
        plain.set("Name", Tag::string("minecraft:" + color + "_wool"));
        palette.push(std::move(plain));
        auto socket = Tag::compound();
        socket.set("Name", Tag::string("minecraft:jigsaw"));
        socket.set("Properties", Tag::compound()).set("orientation", Tag::string("west_up"));
        palette.push(std::move(socket));
        cube.set("palette", std::move(palette));
        auto blocks = Tag::list(TagType::compound);
        for (int i = 0; i < 27; ++i) {
            const bool joint = i == 3;
            auto cell = Tag::compound();
            cell.set("pos", triple(i % 3, i / 9, i / 3 % 3));
            cell.set("state", Tag::int_(joint));
            if (joint) {
                auto data = Tag::compound();
                data.set("id", Tag::string("minecraft:jigsaw"));
                data.set("joint", Tag::string("aligned"));
                data.set("name", Tag::string("lab:in"));
                data.set("target", Tag::string("minecraft:empty"));
                data.set("pool", Tag::string("minecraft:empty"));
                data.set("selection_priority", Tag::int_(0));
                data.set("placement_priority", Tag::int_(0));
                data.set("final_state", Tag::string("minecraft:" + color + "_wool"));
                cell.set("nbt", std::move(data));
            }
            blocks.push(std::move(cell));
        }
        cube.set("blocks", std::move(blocks));
        jigsaw::save(pack, "data/lab/structure/" + color + ".nbt", cube);
    }
    const auto entry = [](const std::string& color, int weight) {
        return R"({"weight":)" + std::to_string(weight) + R"(,"element":{"element_type":"minecraft:single_pool_element",)"
               R"("location":"lab:)" + color + R"(","processors":[],"projection":"rigid"}})";
    };
    pack.files["data/lab/worldgen/template_pool/wool.json"] =
        R"({"fallback":"minecraft:empty","elements":[)" + entry("red", 1) + "," + entry("blue", 3) + "]}";
    // A structure of the level has to draw from the pool.
    pack.replace("data/lab/worldgen/structure/beam.json", "lab:frame", "lab:wool");
    pack.save();
}

CIRCUIT_TEST("a placed jigsaw picks the piece and the turn that official servers pick in nine columns") {
    // /place jigsaw with a pool of these cubes in a world of seed 0; 1.21.4 and
    // 1.21.8 gave the same blocks. The cube extends from its jigsaw block by
    // two blocks in the direction (x, z).
    struct Placed { BlockPos at; std::string_view color; int x, z; };
    constexpr std::array official{
        Placed{{20, -60, 20}, "blue_wool", 0, -1}, Placed{{4, -60, 4}, "blue_wool", -1, 0},
        Placed{{36, -60, 4}, "blue_wool", 1, 0},   Placed{{4, -60, 36}, "red_wool", -1, 0},
        Placed{{36, -60, 36}, "blue_wool", 1, 0},  Placed{{20, -60, 4}, "red_wool", 0, 1},
        Placed{{4, -60, 20}, "blue_wool", 0, -1},  Placed{{36, -60, 20}, "blue_wool", 1, 0},
        Placed{{20, -60, 36}, "blue_wool", 0, -1}, Placed{{21, -60, 21}, "blue_wool", 0, -1},
        Placed{{31, -60, 31}, "blue_wool", 0, -1}};
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        const World world(release, false, 0, wool);
        int reads = 0;
        const auto view = window(reads);
        gameplay::LevelRandom random(5);
        for (const auto& [at, color, x, z] : official) {
            const auto placed = world.service->jigsaw(level, {"lab:wool", "lab:in", 1, at}, view, random);
            require(placed.has_value() && placed->blocks.size() == 27, placed ? "27 blocks" : placed.error().message);
            for (const auto& block : placed->blocks) {
                const int along = (block.pos.x - at.x) * x + (block.pos.z - at.z) * z;
                const int aside = (block.pos.x - at.x) * z + (block.pos.z - at.z) * x;
                const auto where = std::to_string(at.x) + " " + std::to_string(at.z);
                require(name(block.state) == color, "the piece at " + where);
                require(along >= 0 && along <= 2 && std::abs(aside) <= 1, "its turn at " + where);
                require(block.pos.y >= at.y - 1 && block.pos.y <= at.y + 1, "its height at " + where);
            }
        }
    }
}

CIRCUIT_TEST("place commands replay feature, jigsaw and structure generation in both engines") {
    constexpr PlayerKey alice{62, 11};
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        const World world(release, false, 0, wool);
        server::ServerData data;
        runtime::EngineOptions options;
        options.overworld_floor_y = -64;
        options.generator = world.service;
        options.block_interpreter = server::command_interpreter(data);
        WorldDump initial;
        initial.entity_namespace = entity::Uuid{27, 51};
        initial.next_entity_id = 1;
        auto live = runtime::strict_engine_factory()(world.bundle, 0, options, &initial);
        auto reference = oracle::oracle_engine_factory()(world.bundle, 0, options, &initial);
        Admissions admit;
        const auto advance = [&](std::vector<CommandBody> commands) {
            TickInput tick{live->time() + 1, admit(std::move(commands))};
            const auto decoded = decode_tick_input(encode_tick_input(tick));
            require(decoded && *decoded == tick, "existing command encoding");
            live->advance(tick.commands);
            reference->advance(decoded->commands);
            require(live->dump() == reference->dump() && live->trace() == reference->trace() &&
                    live->events() == reference->events() && live->changes() == reference->changes() &&
                    live->persistence() == reference->persistence() && live->block_effects() == reference->block_effects(),
                    "generator placements and draws agree after replay");
        };
        advance({ticket(12, {}, 2), SetGameRule{"randomTickSpeed", 0}, PlayerPresence{alice, {0.5, 7., 2.5}},
                 PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"}});
        const auto place = [&](std::string text) {
            StoredPlacement body;
            body.return_only = true;
            body.operation = RunCommand{std::move(text), alice};
            advance({std::move(body)});
        };
        place("place feature lab:block 3 60 5");
        require(name(live->block(level, {3, 60, 5}).value()) == "gold_block", "the feature's block");
        place("place jigsaw lab:wool lab:in 1 4 -60 4");
        for (int y = -61; y <= -59; ++y) for (int x = 2; x <= 4; ++x) for (int z = 3; z <= 5; ++z)
            require(name(live->block(level, {x, y, z}).value()) == "blue_wool", "the recorded blue cube and turn");
        place("place jigsaw lab:wool lab:in 21 4 3 4");
        require(live->block(level, {4, 3, 4})->is_air(), "depth outside the declared range");
        place("place structure lab:frame 20 60 7");
        bool gold{};
        for (int x = 15; x < 33; ++x) for (int z = -2; z < 18; ++z) for (int y = -64; y < 120; ++y) {
            const auto block = live->block(level, {x, y, z}).value();
            if (!block.is_air() && name(block) == "gold_block") gold = true;
        }
        require(gold, "the structure's gold block");
    }
}

// One set of three structures: one for each biome and one for both.
void mixed(DensityPack& pack, const VersionBundle& bundle) {
    jigsaw::write(pack, bundle);
    const auto frame = pack.files.at(jigsaw::frame);
    const auto info = pack.files.at("pack.mcmeta");
    pack.files.clear();
    pack.files["pack.mcmeta"] = info;
    for (const auto& [key, biomes] : {std::pair<std::string, std::string>{"green", R"("minecraft:plains")"},
             {"sandy", R"("minecraft:desert")"}, {"either", R"(["minecraft:plains","minecraft:desert"])"}}) {
        const auto file = "data/lab/worldgen/structure/" + key + ".json";
        pack.files[file] = frame;
        pack.replace(file.c_str(), R"("minecraft:plains")", biomes);
    }
    pack.files["data/lab/worldgen/structure_set/mixed.json"] = R"({"structures":[{"structure":"lab:green","weight":3},
        {"structure":"lab:either","weight":2},{"structure":"lab:sandy","weight":3}],
        "placement":{"type":"minecraft:random_spread","spacing":3,"separation":1,"salt":7}})";
    pack.save();
}

CIRCUIT_TEST("a search for some members of a set agrees with the start that generation chooses") {
    const World world("java-1.21.8", false, jigsaw::seed, mixed);
    const auto program = world.terrain->structures();
    const auto sets = program->layout().sets();
    const auto set = std::ranges::find(sets, "lab:mixed", &gameplay::StructureSet::name);
    require(set != sets.end() && set->members.size() == 3, "the set");
    const auto index = static_cast<std::size_t>(set - sets.begin());
    std::map<std::string, int> wins;
    for (int x = -20; x <= 20; ++x) for (int z = -20; z <= 20; ++z) {
        const auto site = set->candidate(jigsaw::seed, {x * 3, z * 3}).value();
        const auto all = program->predict(site).value();
        std::optional<std::string> winner;
        for (const auto& member : set->members) if (std::ranges::contains(all, member.name)) {
            require(!winner, "one start of a set");
            winner = member.name;
        }
        require(winner.has_value(), "one member fits every biome");
        ++wins[*winner];
        for (unsigned mask = 0; mask < 8; ++mask) {
            const auto wanted = [&](std::string_view name) {
                for (unsigned i = 0; i < 3; ++i) if (set->members[i].name == name) return bool(mask >> i & 1);
                return false;
            };
            const auto found = program->predict_member(site, index, wanted).value();
            require(found == (wanted(*winner) ? winner : std::nullopt), "the same start for every choice of members");
        }
        require(!program->predict_member({site.x + 1, site.z}, index, [](std::string_view) { return true; }).value() ||
                program->layout().selected(index, {site.x + 1, site.z}), "nothing beside a site");
    }
    require(wins["lab:green"] > 300 && wins["lab:either"] > 300 && wins["lab:sandy"] > 300, "each member wins somewhere");
}
} // namespace
} // namespace circuit::test

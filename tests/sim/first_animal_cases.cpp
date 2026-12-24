// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/terrain.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <map>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto level = DimensionId::overworld;
using Category = circuit::gameplay::BiomePopulation::Category;

struct Meadow {
    const VersionBundle& bundle;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    explicit Meadow(std::string_view game) : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        const std::array biome{std::string("minecraft:plains")};
        const auto field = circuit::gameplay::BiomeField::create(bundle, 41, biome, [](ChunkPos) {
            return circuit::gameplay::BiomeField::Cells(24 * 64);
        }).value();
        circuit::gameplay::BiomePopulation life;
        life.generation_chance = .5f;
        auto& pool = life.pools[static_cast<std::size_t>(Category::creature)];
        pool.groups = {{"minecraft:sheep", EntityKind::sheep, 12, 4, 4}, {"minecraft:pig", EntityKind::pig, 10, 4, 4},
                       {"minecraft:chicken", EntityKind::chicken, 10, 4, 4}, {"minecraft:cow", EntityKind::cow, 8, 4, 4},
                       {"minecraft:horse", EntityKind::horse, 5, 2, 6}, {"minecraft:donkey", EntityKind::donkey, 1, 1, 3}};
        pool.total = 46;
        const std::array materials{std::string("minecraft:stone"), std::string("minecraft:grass_block")};
        options.terrain = Terrain::create(bundle, 41, materials, [](ChunkPos) {
            Terrain::Cells cells(384 * 256);
            std::fill_n(cells.begin(), 256, 1);
            std::fill_n(cells.begin() + 256, 256, 2);
            return cells;
        }, field, -63, Terrain::Materials::natural, {}, {{"minecraft:plains", life}}).value();
        options.native_plains_habitat = true;
        options.overworld_spawn = {0, -62, 0};
        WorldDump empty;
        empty.entity_namespace = circuit::entity::Uuid{155, 281};
        empty.next_entity_id = 1;
        open(empty);
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
    }
    WorldDump step(std::vector<CommandBody> input = {}) {
        const auto commands = admit(std::move(input));
        strict->advance(commands);
        oracle->advance(commands);
        const auto state = strict->dump();
        require(state == oracle->dump() && strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "both engines agree on a new column");
        return state;
    }
};

using Herds = std::map<ChunkPos, std::vector<std::tuple<EntityKind, double, double, double, bool>>>;
Herds herds(const WorldDump& state) {
    Herds out;
    for (const auto& e : state.level(level).entities) {
        const auto species = animal_species(e.kind);
        const bool baby = species ? e.animal().timers.age < 0 : e.mob().equipped().profile.age < 0;
        out[chunk_of(block_of(e.position))].emplace_back(e.kind, e.position.x, e.position.y, e.position.z, baby);
    }
    return out;
}

CIRCUIT_TEST("a new column is born with animals that depend on the seed and its place alone") {
    // Recorded on both official servers in 1024 new columns (herdA): without
    // a player and with doMobSpawning false, on block corners, in groups of up
    // to four, moved inwards where the body would leave the column.
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Meadow scene(game);
        // The first turn of an animal moves it at most by its fall.
        const auto wide = scene.step({SetGameRule{"doMobSpawning", 0}, ticket(1, {0, 0}, 5)});
        const auto all = herds(wide);
        std::size_t animals{}, young{}, edge{};
        for (const auto& [column, herd] : all) {
            animals += herd.size();
            for (const auto& [kind, x, y, z, baby] : herd) {
                young += baby;
                require(y == -62., "on the grass");
                for (const auto& [at, corner] : {std::pair{x, column.x * 16}, std::pair{z, column.z * 16}}) {
                    if (at == std::floor(at)) continue;
                    ++edge;
                    require(at - corner < 1.5 || at - corner > 14.5, "only a body at the edge is off a corner");
                }
            }
        }
        const auto columns = std::ranges::count_if(wide.level(level).chunks, [](const auto& c) { return c.level != ChunkLevel::unloaded; });
        require(columns >= 121 && std::ssize(all) * 5 >= columns * 2 && std::ssize(all) * 5 <= columns * 3,
                std::format("{} of {} columns with a chance of one half", all.size(), columns));
        require(animals > all.size() * 2 && young && young * 8 < animals && edge, std::format("{} animals, {} young", animals, young));

        // The same columns one after the other, from the far side, later.
        Meadow slow(game);
        slow.step({SetGameRule{"doMobSpawning", 0}});
        for (int x = 1; x >= -1; --x) slow.step({ticket(static_cast<std::uint64_t>(x + 5), {x, 1}, 0)});
        const auto part = herds(slow.step());
        for (int x = -1; x <= 1; ++x) {
            const ChunkPos at{x, 1};
            const auto a = all.find(at), b = part.find(at);
            require((a == all.end()) == (b == part.end()) && (a == all.end() || a->second.size() == b->second.size()), "the same herd in any order");
        }

        // A column that comes back has only the animals it was saved with.
        scene.step({RemoveTicket{1}});
        for (int i = 0; i < 3; ++i) scene.step();
        const auto back = scene.step({ticket(2, {0, 0}, 5)});
        require(back.level(level).entities.size() == wide.level(level).entities.size(), "born once");
    }
}
} // namespace

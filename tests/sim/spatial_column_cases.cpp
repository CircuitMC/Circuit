// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
using Ground = circuit::gameplay::Terrain;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
constexpr auto level = DimensionId::overworld;
constexpr std::uint64_t seed = 0xffff'ffff'ffff'ff19ull;
constexpr ChunkKey west{level, {-1, 0}}, east{level, {0, 0}};

AddTicket load(std::uint32_t id, ChunkPos pos) {
    return {id, pos, 0, TicketType::unknown, 33};
}

runtime::EngineOptions spatial_options(const VersionBundle& b) {
    runtime::EngineOptions options;
    options.chunk_lifecycle = runtime::ChunkLifecycle::live;
    const std::array names{std::string("minecraft:stone"), std::string("minecraft:glass"), std::string("minecraft:grass_block")};
    options.terrain = Ground::create(b, seed, names, [](ChunkPos pos) {
        Ground::Cells cells(384 * 256);
        for (int z = 0; z < 16; ++z) for (int x = 0; x < 16; ++x) {
            const int slot = z * 16 + x;
            cells[slot] = 1;
            cells[slot + 256 * (32 + ((pos.x * 16 + x + z) & 7))] = pos.x < 0 ? 2 : 1;
        }
        cells[0] = 3;
        cells.back() = 2;
        return cells;
    }).value();
    return options;
}

struct Pair {
    const VersionBundle& bundle;
    runtime::EngineOptions options;
    std::unique_ptr<runtime::Engine> strict, oracle;
    Admissions admit;

    Pair(const VersionBundle& b, const WorldDump* initial = nullptr) : bundle(b), options(spatial_options(b)) {
        open(initial);
    }

    void open(const WorldDump* saved) {
        strict = runtime::strict_engine_factory()(bundle, seed, options, saved);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, seed, options, saved);
        require(strict->dump() == oracle->dump(), "same starting columns");
    }

    WorldDump advance(const std::vector<Command>& input) {
        strict->advance(input);
        oracle->advance(input);
        auto after = strict->dump();
        require(after == oracle->dump() && strict->trace() == oracle->trace(), "terrain and order");
        require(strict->changes() == oracle->changes() && strict->events() == oracle->events(), "visible changes");
        require(strict->persistence() == oracle->persistence() &&
                strict->light_candidates() == oracle->light_candidates(), "persistence and light work");
        return after;
    }
};

CIRCUIT_TEST("spatial columns use world coordinates and the same palette across a seam in either order") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(id);
        Pair a(b), reverse(b);
        const auto left = load(1, west.pos), right = load(2, east.pos);
        a.advance(a.admit({left}));
        reverse.advance(reverse.admit({right}));
        const auto forward = a.advance(a.admit({right}));
        const auto backward = reverse.advance(reverse.admit({left}));
        require(forward.overworld().blocks == backward.overworld().blocks &&
                forward.overworld().blocks.size() == 2 * 513, "entry side cannot change a column");
        for (int x = -16; x < 16; ++x) for (int z = 0; z < 16; ++z) {
            const BlockPos p{x, -32 + ((x + z) & 7), z};
            require(state_at(forward, p) == (x < 0 ? blocks::glass() : blocks::stone()), "height at local XZ");
        }
        require(state_at(forward, {-1, 319, 15}) == blocks::glass(), "last palette cell at build height");
        const auto stable = a.advance({});
        for (auto key : {west, east}) {
            const auto column = a.strict->column(key).value();
            require(column.sections[0] && !column.sections[1] && column.sections[2] && column.sections.back(),
                    "empty section is sparse");
            require(column.light == a.oracle->column(key)->light, "light propagated through the hollow");
        }
        a.open(&stable);
        require(a.advance({}).overworld().blocks == stable.overworld().blocks, "no second pass on restore");
    }
}

CIRCUIT_TEST("an empty saved column and an edited surface both override spatial generation") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(id);
        WorldDump imported;
        imported.next_entity_id = 1;
        imported.level(level).chunks.push_back({west.pos, 0, ChunkLevel::unloaded});
        Pair pair(b, &imported);
        const auto first = pair.advance(pair.admit({load(1, west.pos), load(2, east.pos)}));
        require(first.overworld().blocks.size() == 513 && state_at(first, {-1, -64, 1}).is_air(), "never refill a saved hole");
        constexpr BlockPos edit{15, 319, 15};
        pair.advance(pair.admit({place(edit, blocks::air())}));
        const auto off = pair.advance(pair.admit({RemoveTicket{2}}));
        pair.open(&off);
        const auto back = pair.advance(pair.admit({load(3, east.pos), load(4, {1, 0})}));
        require(state_at(back, edit).is_air() && state_at(back, {31, 319, 15}) == blocks::glass(),
                "recover an empty top section while generating its neighbour");
        require(back.overworld().blocks.size() == 513 + 512, "only the new column contributes a full set");
        auto other = pair.advance(pair.admit({load(5, {1, 0})}, [](auto) { return DimensionId::the_end; }));
        require(other.level(DimensionId::the_end).blocks.empty(), "overworld source is never sampled for the End");
    }
}

CIRCUIT_TEST("a spatial generator must belong to the selected release and cannot coexist with flat or void sources") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(id);
        const auto& peer = **BundleRegistry::select_for_simulation(b.id == "java-1.21.4" ? "java-1.21.8" : "java-1.21.4");
        for (const auto& make : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            const auto reject = [&](const VersionBundle& release, std::uint64_t world, const runtime::EngineOptions& options) {
                try { (void)make(release, world, options, nullptr); }
                catch (const std::invalid_argument&) { return; }
                require(false, "conflicting generator");
            };
            auto options = spatial_options(b);
            reject(b, 1, options);
            reject(peer, seed, options);
            options.overworld_floor_y = -1;
            reject(b, seed, options);
            options.overworld_floor_y.reset();
            options.void_start_platform = true;
            reject(b, seed, options);
            options.void_start_platform = false;
            options.flat_layers = {{"minecraft:glass", 1}};
            reject(b, seed, options);
        }
    }
}

CIRCUIT_TEST("a tree across a step follows its root and cannot undo a saved edit in a neighboring column") {
    constexpr BlockPos leaf{-1, 6, 0};
    constexpr BlockPos root{0, 1, 0};
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        WorldDump start;
        start.next_entity_id = 1;
        start.entity_namespace = circuit::entity::Uuid{3, 5};
        const auto forest = [&] {
            const std::array names{std::string("minecraft:stone")};
            const auto field = Ground::create(b, seed, names, [](ChunkPos pos) {
                Ground::Cells cells(384 * 256);
                std::fill_n(cells.begin(), (pos.x < 0 ? 66 : 65) * 256, 1);
                return cells;
            }).value();
            return Ground::with_trees(b, field, {"minecraft:birch_log", "minecraft:oak_leaves", 5, 2, 3}).value();
        };
        Pair left(b, &start), right(b, &start);
        left.options.terrain = forest();
        left.open(&start);
        right.options.terrain = forest();
        right.open(&start);
        const auto first = left.advance(left.admit({load(1, west.pos)}));
        require(!state_at(first, leaf).is_air() && state_at(first, root).is_air(), "crown first");
        right.advance(right.admit({load(2, east.pos)}));
        const auto full = right.advance(right.admit({load(1, west.pos)}));
        const auto branch = left.advance(left.admit({load(2, east.pos)}));
        require(full.overworld().blocks == branch.overworld().blocks && !state_at(full, root).is_air(),
                "both engines agree in both arrival orders");
        Pair edited(b, &first);
        edited.options.terrain = forest();
        edited.open(&first);
        edited.admit = left.admit;
        const auto changed = edited.advance(edited.admit({place(leaf, blocks::glass())}));
        require(state_at(changed, leaf) == blocks::glass(), "player change before the root loads");
        const auto off = edited.advance(edited.admit({RemoveTicket{1}}));
        edited.options.terrain = forest();
        edited.open(&off);
        const auto resumed = edited.advance(edited.admit({load(3, east.pos), load(4, west.pos)}));
        require(state_at(resumed, root) == state_at(full, root) && state_at(resumed, leaf) == blocks::glass(),
                "the root still grows at the original height and the saved block wins");
    }
}

CIRCUIT_TEST("aquifer contacts and queued jobs survive reversed requests and a cold reload at a seam") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        WorldDump initial;
        initial.next_entity_id = 1;
        initial.entity_namespace = circuit::entity::Uuid{7, 9};
        auto source = [&] {
            const std::array palette{std::string("minecraft:water"), std::string("minecraft:lava")};
            auto raw = Ground::create(b, seed, palette, [](ChunkPos pos) {
                Ground::Cells cells(384 * 256);
                if (pos == west.pos) {
                    for (int z : {0, 8}) {
                        cells[15 + z * 16 + 512] = 1;
                        cells[15 + z * 16 + 256] = 2;
                        cells[15 + z * 16] = 2;
                    }
                    cells[15 + 4 * 16 + 512] = 1;
                }
                if (pos == east.pos) {
                    cells[256] = cells[257] = 2;
                    cells[4 * 16 + 512] = 2;
                }
                return cells;
            }).value();
            return Ground::with_fluid_contacts(raw, [](ChunkPos c) {
                return [c](BlockPos p) {
                    require(chunk_of(p) == c, "a site probe is confined to its source column");
                    return p.z == 0;
                };
            }).value();
        };
        Pair forward(b, &initial), reverse(b, &initial);
        forward.options.terrain = source();
        reverse.options.terrain = source();
        forward.open(&initial);
        reverse.open(&initial);
        forward.advance(forward.admit({load(1, west.pos)}));
        reverse.advance(reverse.admit({load(2, east.pos)}));
        const auto left = forward.advance(forward.admit({load(2, east.pos)}));
        const auto right = reverse.advance(reverse.admit({load(1, west.pos)}));
        require(left.overworld().blocks == right.overworld().blocks, "raw neighbours are independent of arrival direction");
        require(state_at(left, {-1, -63, 0}) == blocks::water_falling() &&
                state_at(left, {-1, -64, 0}) == blocks::obsidian() &&
                state_at(left, {0, -63, 0}) == blocks::obsidian() &&
                state_at(left, {0, -62, 4}) == blocks::obsidian() &&
                state_at(left, {-1, -63, 8}) == blocks::obsidian(), "vertical, horizontal and falling contacts");
        auto work = [](const WorldDump& world) {
            std::vector<std::pair<BlockPos, std::uint32_t>> result;
            for (const auto& job : world.overworld().ticks) {
                require(job.list == TickList::fluid && job.tick.registry_target == fluid_ticks::target(state_at(world, job.tick.pos)),
                        "precise jobs on the surviving fluids only");
                result.emplace_back(job.tick.pos, job.tick.registry_target);
            }
            std::ranges::sort(result);
            return result;
        };
        const auto expected = work(left);
        require(expected.size() == 6 && work(right) == expected, "same six water and lava jobs on both sides");
        const auto cold = forward.advance(forward.admit({RemoveTicket{1}, RemoveTicket{2}}));
        forward.options.terrain = source();
        forward.open(&cold);
        const auto reload = forward.advance(forward.admit({load(3, east.pos), load(4, west.pos)}));
        require(work(reload) == expected && reload.overworld().next_suborder == left.overworld().next_suborder,
                "a cold column cannot inject fresh fluid jobs");
        for (int i = 0; i < 7; ++i) forward.advance({});
    }
}

CIRCUIT_TEST("spatial columns regenerate only unseen positions in each dimension across restarts") {
    using Field = circuit::gameplay::BiomeField;
    constexpr auto below = DimensionId::the_nether, outer = DimensionId::the_end;
    for (auto game : versions) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto profile = [&](DimensionId id, std::string block, std::string name) {
            auto projected = b;
            projected.world = b.shape(id);
            const auto height = static_cast<std::size_t>(projected.world.height);
            const std::array biomes{std::move(name)};
            const auto field = Field::create(projected, seed, biomes,
                [height](ChunkPos) { return Field::Cells(4 * height); }).value();
            const std::array palette{std::move(block)};
            return Ground::create(projected, seed, palette, [height](ChunkPos pos) {
                Ground::Cells out(height * 256);
                out[pos.x < 0 ? 0 : 15] = 1;
                out.back() = 1;
                return out;
            }, field).value();
        };
        auto root = profile(level, "minecraft:stone", "minecraft:plains");
        root = Ground::with_dimension(b, root, outer, profile(outer, "minecraft:obsidian", "minecraft:the_end")).value();
        root = Ground::with_dimension(b, root, below, profile(below, "minecraft:glass", "minecraft:nether_wastes")).value();
        WorldDump start;
        start.next_entity_id = 1;
        start.entity_namespace = circuit::entity::Uuid{220, 49};
        Pair pair(b, &start);
        pair.options.terrain = root;
        pair.open(&start);
        const std::array order{outer, level, below};
        const auto tag = [&](auto i) { return order[i]; };
        const auto state = pair.advance(pair.admit({load(1, west.pos), load(2, west.pos), load(3, west.pos)}, tag));
        require(state_at(state, {-16, -64, 0}) == blocks::stone() &&
                state_at(state, {-16, 0, 0}, below) == blocks::glass() &&
                state_at(state, {-16, 0, 0}, outer) == blocks::obsidian() &&
                state_at(state, {-1, 255, 15}, outer) == blocks::obsidian(), "build bounds and palettes follow the ticket");
        pair.advance(pair.admit({place({-16, 0, 0}, blocks::air())}, [](auto) { return below; }));
        const auto saved = pair.advance(pair.admit({RemoveTicket{1}, RemoveTicket{2}, RemoveTicket{3}}, tag));
        pair.open(&saved);
        const auto back = pair.advance(pair.admit({load(4, east.pos), load(5, east.pos), load(6, west.pos)}, tag));
        require(state_at(back, {15, 0, 0}, outer) == blocks::obsidian() &&
                state_at(back, {15, -64, 0}) == blocks::stone() &&
                state_at(back, {-16, 0, 0}, below).is_air() &&
                state_at(back, {-1, 255, 15}, below) == blocks::glass(), "preserve edits while exploring two other levels");
    }
}

CIRCUIT_TEST("initial water discharge crosses a seam once and preserves the surviving tick targets") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto build = [&] {
            const std::array names{std::string("minecraft:stone"), std::string("minecraft:water"),
                                   std::string("minecraft:lava")};
            auto ground = Ground::create(b, seed, names, [](ChunkPos pos) {
                Ground::Cells cells(384 * 256);
                for (int z = 0; z < 16; ++z) for (int x = 0; x < 16; ++x) {
                    const auto i = 20 * 256 + z * 16 + x;
                    const int ax = pos.x * 16 + x, az = pos.z * 16 + z;
                    cells[i - 256] = 1;
                    cells[i] = 1;
                    if (az == 2 && ax >= -1 && ax <= 1) cells[i] = ax ? 2 : 0;
                    if (az == 6 && ax >= -1 && ax <= 1) cells[i] = ax < 0 ? 2 : 0;
                    if (az == 10 && ax == -1) {
                        cells[i] = 2;
                        cells[i - 256] = 0;
                    }
                    if (az == 14 && ax >= -1 && ax <= 0) cells[i] = ax ? 2 : 0;
                }
                return cells;
            }).value();
            return Ground::with_fluid_contacts(ground, [](ChunkPos source) {
                return [source](BlockPos p) {
                    require(chunk_of(p) == source, "probe in its source column");
                    return p.z < 14;
                };
            }, 4).value();
        };
        const auto a = build(), bwd = build();
        Ground::FluidUpdates east_a, east_b, west_a, west_b;
        const auto left = a->column(west.pos, &west_a);
        const auto right = a->column(east.pos, &east_a);
        require(bwd->column(east.pos, &east_b) == right && bwd->column(west.pos, &west_b) == left,
                "loading the destination first preserves both sides");
        require(east_a == east_b && west_a == west_b, "job order is independent of exploration");
        const auto state = [&](int z, int x = 0) { return a->palette()[right[20 * 256 + z * 16 + x]]; };
        require(state(2) == blocks::water_source(), "two sources replenish on solid rock");
        require(state(6) == blocks::water_flowing(1) && state(6, 1).is_air(), "one side step before a real tick");
        require(state(14).is_air(), "a sealed pool waits for an ordinary neighbour update");
        require(a->palette()[left[19 * 256 + 10 * 16 + 15]] == blocks::water_falling(), "downward spill");
        require(east_a.size() == 3 && west_a.size() == 4, "one job for each discharge and its wet neighbours");
        for (const auto& job : east_a)
            require(job.state == state(job.pos.z, job.pos.x), "queued target matches the new cell");
    }
}
} // namespace

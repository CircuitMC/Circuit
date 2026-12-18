// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
constexpr auto surface = DimensionId::overworld;

// A level-33 ticket loads exactly this column, without simulation.
AddTicket border(std::uint32_t id, ChunkPos pos) { return {id, pos, 0, TicketType::unknown, 33}; }

struct Terrain {
    const VersionBundle& bundle;
    runtime::EngineOptions options;
    std::unique_ptr<runtime::Engine> strict, oracle;
    Admissions admit;

    Terrain(const VersionBundle& b, FlatLayers layers, const WorldDump* saved = nullptr) : bundle(b) {
        options.chunk_lifecycle = runtime::ChunkLifecycle::live;
        options.flat_layers = std::move(layers);
        open(saved);
    }

    void open(const WorldDump* saved) {
        strict = runtime::strict_engine_factory()(bundle, 7, options, saved);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, options, saved);
        require(strict->dump() == oracle->dump(), "matching terrain at startup");
    }

    WorldDump step(std::vector<Command> commands = {}) {
        strict->advance(commands);
        oracle->advance(commands);
        auto state = strict->dump();
        require(state == oracle->dump(), "matching blocks, levels and random tick state");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events(), "matching ordered effects");
        require(strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "matching net changes and dirty columns");
        require(strict->light_candidates() == oracle->light_candidates(), "matching light candidates");
        return state;
    }
};

CIRCUIT_TEST("ordinary flat rows survive edits and extend across a newly explored column on restart") {
    constexpr ChunkKey left{surface, {-1, 0}}, right{surface, {0, 0}};
    const FlatLayers layers{{"minecraft:ancient_debris", 1}, {"minecraft:blue_concrete", 15},
                            {"minecraft:diamond_ore", 1}, {"minecraft:pale_oak_planks", 1}};
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const auto y = bundle.world.min_y;
        Terrain initial(bundle, layers);
        initial.step(initial.admit({border(1, left.pos)}));
        const BlockPos edit{-1, y + 16, 0};
        const auto saved = initial.step(initial.admit({place(edit, blocks::air())}));
        Terrain reopened(bundle, layers, &saved);
        const auto out = reopened.step(reopened.admit({border(2, right.pos)}));
        require(state_at(out, edit) == blocks::air() && out.overworld().blocks.size() == 2 * 18 * 256 - 1,
                "no refill of a mined block");
        for (int dy = 0; dy < 18; ++dy) {
            const auto& layer = layers[dy == 0 ? 0 : dy < 16 ? 1 : dy == 16 ? 2 : 3];
            const auto block = registry::find_block(bundle.schema.content_release, layer.block).value();
            const auto expected = BlockState::registered(registry::block(block).default_state);
            for (int z = 0; z < 16; ++z) for (int x = -16; x < 16; ++x) {
                const BlockPos p{x, y + dy, z};
                require(state_at(out, p) == (p == edit ? blocks::air() : expected), "bottom-up rows across zero");
            }
        }
    }
}

CIRCUIT_TEST("flat layers span sections and columns with next-tick skylight across the seam") {
    constexpr ChunkKey left{surface, {-1, -1}}, right{surface, {0, -1}};
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(id);
        const auto y = b.world.min_y;
        Terrain t(b, {{"minecraft:bedrock", 1}, {"minecraft:dirt", 2}, {"minecraft:air", 29},
                      {"minecraft:obsidian", 1}, {"minecraft:glass", 1}});
        const auto first = t.step(t.admit({border(1, left.pos), border(2, right.pos), border(3, left.pos), border(4, left.pos)},
            [](auto i) { return i == 3 ? DimensionId::the_end : i == 2 ? DimensionId::the_nether : surface; }));
        require(first.overworld().blocks.size() == 2 * 5 * 256 && first.level(DimensionId::the_nether).blocks.empty() &&
                first.level(DimensionId::the_end).blocks.empty(), "non-air rows in only the overworld");
        const auto registered = [&](std::string_view name) {
            const auto block = registry::find_block(b.schema.content_release, name).value();
            return BlockState::registered(registry::block(block).default_state);
        };
        require(state_at(first, {-16, y, -16}) == registered("minecraft:bedrock") &&
                state_at(first, {15, y + 2, -1}) == registered("minecraft:dirt"), "release-specific bottom rows");
        require(t.strict->changes().blocks.size() == first.overworld().blocks.size() &&
                t.strict->persistence().columns.size() == 4 && of_kind(t.strict->trace(), TraceKind::block_changed).empty(),
                "generation publishes columns without placement reactions");
        const BlockPos roof{-1, y + 32, -1}, below{-1, y + 31, -1}, across{0, y + 31, -1};
        for (const auto& engine : {t.strict.get(), t.oracle.get()}) {
            const auto column = engine->column(left).value();
            require(column.min_y == y && column.sections[0] && !column.sections[1] && column.sections[2],
                    "an entire air section stays sparse");
            require(!column.light_tick && column.light.empty() && engine->light(surface, roof).second == 0,
                    "no light baseline before the first load");
            require(engine->block(surface, roof) == blocks::obsidian() && engine->block(surface, below) == blocks::air() &&
                    engine->block(surface, {0, y + 33, -1}) == blocks::glass(), "ordered rows across zero");
        }
        t.step(t.admit({place(roof, blocks::air())}));
        require(t.strict->light(surface, below).second == 0 && t.oracle->light(surface, below).second == 0,
                "opening the roof still samples the previous opaque layer");
        const auto lit = t.step();
        for (const auto& key : {left, right}) {
            require(std::ranges::contains(t.strict->light_candidates(), key), "relight both sides of the boundary");
            const auto column = t.strict->column(key).value();
            require(column.light_tick == 2 && column.light == t.oracle->column(key)->light,
                    "all sky and block light nibbles match");
        }
        require(t.strict->light(surface, below).second == 15 && t.strict->light(surface, across).second == 14,
                "sky through glass and a hole reaches the adjacent column");
        const auto seam = t.strict->column(right)->light;
        t.open(&lit);
        for (const auto& engine : {t.strict.get(), t.oracle.get()}) {
            const auto restored = engine->column(right).value();
            require(restored.light_tick == lit.time && restored.light == seam && engine->light_candidates().empty(),
                    "restored terrain supplies a fresh light baseline without a new edit");
        }
    }
}

CIRCUIT_TEST("flat layers keep imported empty columns and edits through reload and generate independently of order") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(id);
        const auto y = b.world.min_y;
        const FlatLayers layers{{"minecraft:stone", 1}, {"minecraft:air", b.world.height - 4}, {"minecraft:glass", 1}};
        WorldDump imported;
        imported.next_entity_id = 1;
        imported.level(surface).chunks.push_back({{-2, 0}, 0, ChunkLevel::unloaded});
        Terrain a(b, layers, &imported), reverse(b, layers, &imported);
        const auto old = border(1, {-2, 0}), first = border(2, {-1, 0}), second = border(3, {0, 0});
        a.step(a.admit({old, first}));
        reverse.step(reverse.admit({old, second}));
        const auto loaded = a.step(a.admit({second}));
        require(loaded == reverse.step(reverse.admit({first})), "opposite load orders produce identical state");
        const BlockPos hole{-1, y, 0}, top{0, y + b.world.height - 3, 0};
        require(loaded.overworld().blocks.size() == 2 * 2 * 256 && state_at(loaded, {-17, y, 0}) == blocks::air() &&
                state_at(loaded, hole) == blocks::stone() && state_at(loaded, top) == blocks::glass(),
                "the oldest empty column stays empty, new ones retain two blocks of headroom");
        a.step(a.admit({place(hole, blocks::air())}));
        const auto saved = a.step(a.admit({RemoveTicket{2}}));
        require(!a.strict->column({surface, first.center}), "the edited column unloaded");
        a.open(&saved);
        const auto resumed = a.step(a.admit({first, border(4, {1, 0})}));
        require(a.strict->block(surface, hole) == blocks::air() && state_at(resumed, {-17, y, 0}) == blocks::air() &&
                state_at(resumed, top) == blocks::glass() && state_at(resumed, {16, y, 0}) == blocks::stone() &&
                a.strict->changes().blocks.size() == 2 * 256, "only the newly reached column generates after recovery");
    }
}

CIRCUIT_TEST("flat layers register grass for random ticks on first load and after restore") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(id);
        Terrain grass(b, {{"minecraft:grass_block", 1}}), dirt(b, {{"minecraft:dirt", 1}});
        const auto first = grass.step(grass.admit({ticket(1, {}, 0)}));
        const auto inert = dirt.step(dirt.admit({ticket(1, {}, 0)}));
        require((first.overworld().random_tick != inert.overworld().random_tick) ==
                (b.rules->random_ticks == RandomTickRange::entity_ticking), "release-specific activation without a player");
        const PlayerPresence near{{1, 2}, {1.5, 2, 1.5}};
        const auto active = grass.step(grass.admit({near}));
        const auto control = dirt.step(dirt.admit({near}));
        require(active.overworld().random_tick != control.overworld().random_tick, "nearby grass consumes position draws");
        Terrain resumed(b, grass.options.flat_layers, &active);
        require(grass.step() == resumed.step(), "restoring grass preserves the active sections and random sequence");
    }
}

CIRCUIT_TEST("flat layers reject conflicting or invalid generators at construction and recovery") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(id);
        Terrain valid(b, {{"minecraft:stone", 1}});
        const auto saved = valid.step(valid.admit({border(1, {})}));
        for (const auto& factory : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            for (bool restore : {false, true}) {
                const auto reject = [&](runtime::EngineOptions options) {
                    try { factory(b, 7, options, restore ? &saved : nullptr); }
                    catch (const std::invalid_argument&) { return; }
                    require(false, "invalid terrain must be rejected before use");
                };
                auto mixed = valid.options;
                mixed.overworld_floor_y = b.world.min_y;
                reject(mixed);
                auto invalid = valid.options;
                invalid.flat_layers.push_back({"minecraft:air", 1});
                reject(invalid);
            }
        }
    }
}

CIRCUIT_TEST("region corner edits preserve identical flat snapshots in both exploration orders") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(id);
        const FlatLayers layers{{"minecraft:bedrock", 1}, {"minecraft:air", 14}, {"minecraft:stone", 1},
                                {"minecraft:glass", 1}};
        Terrain a(b, layers), z(b, layers);
        const auto west = border(1, {-33, -1}), east = border(2, {-32, -1});
        const auto south = border(3, {-33, 0}), corner = border(4, {-32, 0});
        a.step(a.admit({west, south}));
        z.step(z.admit({corner, east}));
        const auto first = a.step(a.admit({east, corner}));
        require(first == z.step(z.admit({south, west})), "both directions populate all four sides");
        const BlockPos low{-513, -49, -1}, high{-512, -48, 0};
        const auto edit = [&](Terrain& t) {
            return t.step(t.admit({place(low, blocks::air()), place(high, blocks::obsidian()),
                                   place({-512, -40, -1}, blocks::stone())}));
        };
        const auto edited = edit(a);
        require(edited == edit(z) && state_at(edited, low) == blocks::air() && state_at(edited, high) == blocks::obsidian() &&
                state_at(edited, {-512, -49, -1}) == blocks::stone() && state_at(edited, {-513, -48, 0}) == blocks::glass(),
                "holes, new sections and overwrites are local to their targets");
        const auto saved = a.step(a.admit({RemoveTicket{1}, RemoveTicket{4}}));
        require(saved == z.step(z.admit({RemoveTicket{1}, RemoveTicket{4}})), "matching saved edits");
        a.open(&saved);
        const auto reopen = [&](Terrain& t) { return t.step(t.admit({west, corner, border(5, {-34, 0})})); };
        const auto after = reopen(a);
        require(after == reopen(z) && state_at(after, low) == blocks::air() && state_at(after, high) == blocks::obsidian() &&
                state_at(after, {-544, -49, 0}) == blocks::stone(), "new and previously modified terrain after reopening");
    }
}
} // namespace

CIRCUIT_TEST("the void start platform cannot silently replace another terrain generator") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        for (const bool floor : {true, false}) {
            runtime::EngineOptions options;
            if (floor) options.overworld_floor_y = 0;
            else options.flat_layers.push_back({"minecraft:stone", 1});
            options.void_start_platform = true;
            const auto refuses = [&](auto make) {
                try {
                    (void)make(bundle, 17, options, nullptr);
                    return false;
                } catch (const std::invalid_argument&) {
                    return true;
                }
            };
            require(refuses(runtime::strict_engine_factory()) && refuses(circuit::oracle::oracle_engine_factory()),
                    "only zero-layer presets can select a platform");
        }
    }
}

CIRCUIT_TEST("a flat tree footprint has distinct local cells and cannot use an unproven provider") {
    const FlatLayers dirt{{"minecraft:bedrock", 1}, {"minecraft:dirt", 3}};
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const FlatTree tree{"minecraft:oak_log", "minecraft:oak_leaves", 5, 2, 3};
        const auto cells = flat_decorations(bundle, dirt, tree);
        require(cells && !cells->empty(), "fixed dirt surface");
        std::optional<BlockPos> previous;
        for (const auto& [p, state] : *cells) {
            require(chunk_of(p) == ChunkPos{} && p.y >= bundle.world.min_y + 4 &&
                    (!previous || *previous < p) && !state.is_air(), "ordered, distinct and above the surface");
            previous = p;
        }
        auto bad = tree;
        bad.log = "minecraft:stone";
        require(!flat_decorations(bundle, dirt, bad), "reject a non-log trunk");
        bad = tree;
        bad.leaves = "minecraft:oak_log";
        require(!flat_decorations(bundle, dirt, bad), "reject a non-leaf crown");
        bad = tree;
        bad.radius = INT32_MAX;
        require(!flat_decorations(bundle, dirt, bad), "reject an overlapping or unbounded crown");
        bad = tree;
        bad.height = INT32_MIN;
        require(!flat_decorations(bundle, dirt, bad), "reject before adding to the world height");
        require(!flat_decorations(bundle, {}, tree) &&
                !flat_decorations(bundle, FlatLayers{{"minecraft:stone", 2}}, tree) &&
                !flat_decorations(bundle, FlatLayers{{"minecraft:dirt", 382}}, tree),
                "require soil and clearance");
    }
}

CIRCUIT_TEST("seeded tree height and anchor selection at a four-region corner are stable") {
    static_assert(FlatGrove::algorithm == 1);
    const FlatLayers layers{{"minecraft:bedrock", 1}, {"minecraft:dirt", 3}};
    struct Case {
        std::int64_t seed;
        int a, b;
        std::array<int, 6> heights;
    };
    // Heights observed in our fixed-biome pack on the two supported servers.
    constexpr std::array cases{
        Case{41, 11, 0, {15, 11, 5, 6, 15, 14}}, Case{-24987, 0, 9, {9, 6, 13, 11, 7, 8}},
        Case{2263498976750, 3, 5, {6, 4, 7, 9, 5, 5}}, Case{2147483648, 1, 1, {4, 6, 5, 6, 5, 6}}};
    constexpr std::array<ChunkPos, 6> anchors{{{0, 0}, {-1, -1}, {255, -1}, {255, 0}, {256, -1}, {256, 0}}};
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        FlatTree tree{"minecraft:oak_log", "minecraft:oak_leaves", 4, 2, 3};
        for (const auto& sample : cases) {
            tree.height_rand_a = sample.a;
            tree.height_rand_b = sample.b;
            const auto grove = FlatGrove::compile(bundle, layers, tree, static_cast<std::uint64_t>(sample.seed));
            require(grove && !flat_decorations(bundle, layers, tree), "a varying tree needs the positional generator");
            for (std::size_t i = 0; i < anchors.size(); ++i)
                require(grove->height(anchors[i]) == sample.heights[i], "observed height at the source of each crown");
            const auto cells = grove->column({255, -1});
            require(std::ranges::is_sorted(cells, {}, &FlatDecorations::value_type::first), "canonical cell order");
            for (std::size_t i = 1; i < cells.size(); ++i)
                require(cells[i - 1].first != cells[i].first, "each decorated coordinate has one owner");
            auto fixed = tree;
            fixed.height_rand_a = fixed.height_rand_b = 0;
            FlatDecorations expected;
            for (std::size_t i = 2; i < anchors.size(); ++i) {
                fixed.height = sample.heights[i];
                const auto single = flat_decorations(bundle, layers, fixed).value();
                for (const auto& cell : single) {
                    const auto [p, block] = cell;
                    if ((p.x > 8) == (anchors[i].x == 256) && (p.z > 8) == (anchors[i].z == 0))
                        expected.emplace_back(p, block);
                }
            }
            std::ranges::sort(expected, {}, &FlatDecorations::value_type::first);
            require(cells == expected, "neighbouring trees contribute their own heights");
        }
        tree.height_rand_a = -1;
        require(!FlatGrove::compile(bundle, layers, tree, 0), "reject a negative random height");
        tree.height_rand_a = std::numeric_limits<std::int32_t>::max();
        require(!FlatGrove::compile(bundle, layers, tree, 0), "height sum cannot overflow");
        tree.height_rand_a = 12;
        require(!FlatGrove::compile(bundle, layers, tree, 0), "check the maximum combined height");
        tree.height_rand_b = 0;
        require(FlatGrove::compile(bundle, layers, tree, 0).has_value(), "maximum accepted height");
        require(!FlatGrove::compile(bundle, FlatLayers{{"minecraft:dirt", 370}}, tree, 0),
                "the highest possible tree needs clearance");
    }
}

CIRCUIT_TEST("flat feature requests never fall back to an undecorated generator") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        for (auto kind : {0, 1, 2}) {
            runtime::EngineOptions options;
            if (kind == 0) {
                options.void_start_platform = true;
            } else {
                options.flat_layers = {{"minecraft:bedrock", 1}, {"minecraft:dirt", 3}};
                options.flat_tree = FlatTree{"minecraft:oak_log", "minecraft:oak_leaves", 5, 2, 3};
                if (kind == 2) options.flat_tree->height_rand_a = 4;
            }
            for (const auto& make : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
                bool refused = false;
                try {
                    (void)make(bundle, 41, options, nullptr);
                } catch (const std::invalid_argument&) {
                    refused = true;
                }
                require(refused, "reject declared features until the engine can place them");
            }
        }
    }
}

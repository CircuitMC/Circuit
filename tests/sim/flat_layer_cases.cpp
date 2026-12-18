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

struct FlatTestWorld {
    const VersionBundle& bundle;
    runtime::EngineOptions options;
    std::uint64_t seed;
    std::unique_ptr<runtime::Engine> strict, oracle;
    Admissions admit;

    FlatTestWorld(const VersionBundle& b, FlatLayers layers, const WorldDump* saved = nullptr, bool platform = false,
            std::optional<FlatTree> tree = {}, std::uint64_t world_seed = 7) : bundle(b), seed(world_seed) {
        options.flat_tree = std::move(tree);
        options.void_start_platform = platform;
        options.chunk_lifecycle = runtime::ChunkLifecycle::live;
        options.flat_layers = std::move(layers);
        open(saved);
    }

    void open(const WorldDump* saved) {
        strict = runtime::strict_engine_factory()(bundle, seed, options, saved);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, seed, options, saved);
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
        FlatTestWorld initial(bundle, layers);
        initial.step(initial.admit({border(1, left.pos)}));
        const BlockPos edit{-1, y + 16, 0};
        const auto saved = initial.step(initial.admit({place(edit, blocks::air())}));
        FlatTestWorld reopened(bundle, layers, &saved);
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
        FlatTestWorld t(b, {{"minecraft:bedrock", 1}, {"minecraft:dirt", 2}, {"minecraft:air", 29},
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
        FlatTestWorld a(b, layers, &imported), reverse(b, layers, &imported);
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
        FlatTestWorld grass(b, {{"minecraft:grass_block", 1}}), dirt(b, {{"minecraft:dirt", 1}});
        const auto first = grass.step(grass.admit({ticket(1, {}, 0)}));
        const auto inert = dirt.step(dirt.admit({ticket(1, {}, 0)}));
        require((first.overworld().random_tick != inert.overworld().random_tick) ==
                (b.rules->random_ticks == RandomTickRange::entity_ticking), "release-specific activation without a player");
        const PlayerPresence near{{1, 2}, {1.5, 2, 1.5}};
        const auto active = grass.step(grass.admit({near}));
        const auto control = dirt.step(dirt.admit({near}));
        require(active.overworld().random_tick != control.overworld().random_tick, "nearby grass consumes position draws");
        FlatTestWorld resumed(b, grass.options.flat_layers, &active);
        require(grass.step() == resumed.step(), "restoring grass preserves the active sections and random sequence");
    }
}

CIRCUIT_TEST("flat layers reject conflicting or invalid generators at construction and recovery") {
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(id);
        FlatTestWorld valid(b, {{"minecraft:stone", 1}});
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
        FlatTestWorld a(b, layers), z(b, layers);
        const auto west = border(1, {-33, -1}), east = border(2, {-32, -1});
        const auto south = border(3, {-33, 0}), corner = border(4, {-32, 0});
        a.step(a.admit({west, south}));
        z.step(z.admit({corner, east}));
        const auto first = a.step(a.admit({east, corner}));
        require(first == z.step(z.admit({south, west})), "both directions populate all four sides");
        const BlockPos low{-513, -49, -1}, high{-512, -48, 0};
        const auto edit = [&](FlatTestWorld& t) {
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
        const auto reopen = [&](FlatTestWorld& t) { return t.step(t.admit({west, corner, border(5, {-34, 0})})); };
        const auto after = reopen(a);
        require(after == reopen(z) && state_at(after, low) == blocks::air() && state_at(after, high) == blocks::obsidian() &&
                state_at(after, {-544, -49, 0}) == blocks::stone(), "new and previously modified terrain after reopening");
    }
}

CIRCUIT_TEST("square placement draws offsets before height and owns each scattered trunk exactly once") {
    const FlatLayers layers{{"minecraft:bedrock", 1}, {"minecraft:dirt", 3}};
    struct Site {
        ChunkPos column;
        int x, z, height;
    };
    const std::array sites{
        Site{{-2, -2}, 12, 14, 8}, Site{{-2, -1}, 1, 2, 14}, Site{{-2, 0}, 12, 15, 11},
    };
    FlatTree tree{"minecraft:oak_log", "minecraft:oak_leaves", 4, 2, 3, 11, 0, true};
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        auto grove = FlatGrove::compile(bundle, layers, tree, 41).value();
        const auto log = registry::find_block(bundle.schema.content_release, tree.log).value();
        const auto trunk = BlockState::registered(registry::block(log).default_state);
        for (const auto& [pos, x, z, height] : sites) {
            const auto cells = grove.column(pos);
            require(grove.height(pos) == height && std::ranges::is_sorted(cells, {}, &FlatDecorations::value_type::first),
                    "draw both offsets before choosing a height and keep local position order");
            int logs = 0;
            std::optional<BlockPos> last;
            for (const auto& [p, state] : cells) {
                require(p != last && p.x >= 0 && p.x < 16 && p.z >= 0 && p.z < 16,
                        "each cell has exactly one owner");
                if (state == trunk) {
                    require(p.x == x && p.z == z && p.y == -60 + logs, "continuous trunk starts in its root column");
                    ++logs;
                }
                last = p;
            }
            require(logs == height, "no duplicate or missing logs");
        }
        auto fixed = tree;
        fixed.height_rand_a = 0;
        const auto scattered = FlatGrove::compile(bundle, layers, fixed, 41).value();
        const auto other = FlatGrove::compile(bundle, layers, fixed, 42).value();
        require(fixed.varies() && !flat_decorations(bundle, layers, fixed) &&
                scattered.column({}) != other.column({}), "fixed height still needs a seeded placement");
    }
}

CIRCUIT_TEST("the tree rarity filter skips an anchor once without clipping a neighboring crown") {
    const FlatLayers layers{{"minecraft:bedrock", 1}, {"minecraft:dirt", 3}};
    const FlatTree tree{"minecraft:birch_log", "minecraft:birch_leaves", 4, 2, 3, 0, 9, false, true, 2};
    constexpr ChunkPos west{-2, -1}, east{-1, -1};
    constexpr BlockPos branch{-17, -47, -16}, trunk{-16, -60, -16};
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(id);
        const auto seed = static_cast<std::uint64_t>(-24987);
        const auto grove = FlatGrove::compile(b, layers, tree, seed).value();
        require(grove.height(west) == 0 && grove.height(east) == 13, "the root owns the chance and height draws");
        FlatTestWorld left(b, layers, nullptr, false, tree, seed);
        FlatTestWorld right(b, layers, nullptr, false, tree, seed);
        const auto a = left.step(left.admit({border(1, west)}));
        const auto z = right.step(right.admit({border(1, east)}));
        require(!state_at(a, branch).is_air() && state_at(a, {-32, -60, -16}).is_air() &&
                !state_at(z, trunk).is_air(), "borrow leaves from a tree whose trunk is still cold");
        left.open(&a);
        right.open(&z);
        const auto both = left.step(left.admit({border(2, east)}));
        require(both.overworld().blocks == right.step(right.admit({border(2, west)})).overworld().blocks,
                "reversing the visit order cannot reroll a tree");
        auto control = tree;
        control.blob = false;
        control.rarity = 1;
        control.height_rand_b = 0;
        require(control.varies() && !flat_decorations(b, layers, control), "even a guaranteed filter needs its descriptor");
        const auto always = FlatGrove::compile(b, layers, control, seed).value();
        require(always.height(west) == 4 && always.height(east) == 4, "chance one never rejects an anchor");
        control.height_rand_b = 9;
        const auto rolled = FlatGrove::compile(b, layers, control, seed).value();
        control.rarity = 0;
        const auto unfiltered = FlatGrove::compile(b, layers, control, seed).value();
        require(rolled.height(east) == 13 && rolled.height(east) != unfiltered.height(east),
                "the chance-one modifier still advances the sequence");
        control.rarity = -1;
        require(!FlatGrove::compile(b, layers, control, seed), "negative rarity");
    }
}

CIRCUIT_TEST("blob crowns draw corners before clipping and agree after opposite cold approaches") {
    const FlatLayers layers{{"minecraft:bedrock", 1}, {"minecraft:dirt", 3}};
    const FlatTree tree{"minecraft:oak_log", "minecraft:oak_leaves", 4, 2, 3, 11, 0, true, true};
    constexpr ChunkPos owner{-2, -2}, neighbor{-2, -1};
    for (auto id : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(id);
        const auto grove = FlatGrove::compile(b, layers, tree, 41).value();
        require(!flat_decorations(b, layers, tree), "random corners cannot use a periodic stamp");
        require(grove.height(owner) == 8, "a new crown never moves its trunk");
        FlatTestWorld first(b, layers, nullptr, false, tree, 41);
        FlatTestWorld second(b, layers, nullptr, false, tree, 41);
        auto left = first.step(first.admit({border(1, owner)}));
        auto right = second.step(second.admit({border(1, neighbor)}));
        first.open(&left);
        second.open(&right);
        const auto a = first.step(first.admit({border(2, neighbor)}));
        const auto z = second.step(second.admit({border(2, owner)}));
        require(a.overworld().blocks == z.overworld().blocks, "no decoration writes into already visited neighbors");
        // Observed at (-20,-18) on both releases, X before Z. The
        // southern corners of the lower rows cross the ownership edge.
        constexpr bool masks[][4]{
            {false, false, false, false}, {true, true, true, false},
            {true, true, true, false}, {true, true, false, true}};
        for (int depth = 0; depth < 4; ++depth) {
            const int r = 1 + depth / 2;
            int i = 0;
            for (int x : {-r, r})
                for (int zz : {-r, r})
                    require(!state_at(a, {-20 + x, -52 - depth, -18 + zz}).is_air() == masks[depth][i++],
                            "observed retained or missing corner");
        }
        auto periodic = tree;
        periodic.height_rand_a = 0;
        periodic.in_square = false;
        require(periodic.varies() && !flat_decorations(b, layers, periodic), "a fixed trunk still has a seeded crown");
        const auto x = FlatGrove::compile(b, layers, periodic, 41).value();
        const auto y = FlatGrove::compile(b, layers, periodic, 42).value();
        require(x.column({}) != y.column({}), "seed-dependent corner choices");
        periodic.radius = 1;
        require(!FlatGrove::compile(b, layers, periodic, 41), "reject an unobserved radius");
        periodic.radius = 2;
        periodic.crown_height = 2;
        require(!FlatGrove::compile(b, layers, periodic, 41), "reject an unobserved height");
    }
}

CIRCUIT_TEST("competing crowns on a seam preserve the nearer trunk, opposite approaches and later edits") {
    const FlatLayers layers{{"minecraft:bedrock", 1}, {"minecraft:dirt", 3}};
    const FlatTree tree{"minecraft:birch_log", "minecraft:birch_leaves", 4, 2, 3, 1, 1, true};
    constexpr std::uint64_t seed = 2147483648;
    constexpr ChunkPos north{1, 0}, south{1, 1};
    constexpr BlockPos overlap{18, -56, 15}, across{18, -55, 16};
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const auto leaves = registry::find_block(bundle.schema.content_release, tree.leaves).value();
        const auto at = [&](const char* distance) {
            const std::array fields{registry::Property{"distance", distance}};
            return BlockState::registered(registry::state_of(leaves, fields).value());
        };
        FlatTestWorld forward(bundle, layers, nullptr, false, tree, seed);
        FlatTestWorld reverse(bundle, layers, nullptr, false, tree, seed);
        const auto a = forward.step(forward.admit({border(1, north)}));
        const auto b = reverse.step(reverse.admit({border(1, south)}));
        require(state_at(a, overlap) == at("1") && state_at(b, across) == at("2"),
                "connected foliage sees trunks in neighbouring columns before loading them");
        forward.open(&a);
        reverse.open(&b);
        const auto c = forward.step(forward.admit({border(2, south)}));
        const auto d = reverse.step(reverse.admit({border(2, north)}));
        require(c.overworld().blocks == d.overworld().blocks, "composing opposite orders yields the same canopy");
        reverse.step(reverse.admit({place(across, blocks::glass())}));
        const auto saved = reverse.step(reverse.admit({RemoveTicket{1}, RemoveTicket{2}}));
        reverse.open(&saved);
        const auto restored = reverse.step(reverse.admit({border(3, north), border(4, south)}));
        require(state_at(restored, across) == blocks::glass() && state_at(restored, overlap) == at("1"),
                "recreating a nearby canopy must not replace an edit");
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
                auto engine = make(bundle, 41, options, nullptr);
                Admissions admit;
                engine->advance(admit({border(1, {})}));
                const auto loaded = engine->dump();
                const auto marker = kind == 0 ? BlockPos{8, -61, 8} : BlockPos{0, -60, 0};
                const auto name = kind == 0 ? "minecraft:cobblestone" : "minecraft:oak_log";
                const auto block = registry::find_block(bundle.schema.content_release, name).value();
                const auto expected = BlockState::registered(registry::block(block).default_state);
                require(state_at(loaded, marker) == expected, "feature present on the first visit");
                auto resumed = make(bundle, 41, options, &loaded);
                require(resumed->dump() == loaded, "feature state survives restore");
            }
        }
    }
}

CIRCUIT_TEST("a void platform spans nine independent columns and leaves the surrounding ring empty") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const auto center = registry::find_block(bundle.schema.content_release, "minecraft:cobblestone").value();
        const auto expected = BlockState::registered(registry::block(center).default_state);
        const auto y = bundle.world.min_y + 3;
        std::vector<CommandBody> west, east;
        for (int x = -2; x <= 2; ++x)
            for (int z = -2; z <= 2; ++z)
                west.emplace_back(border(static_cast<std::uint32_t>(west.size() + 1), {x, z}));
        east.assign(west.rbegin(), west.rend());
        FlatTestWorld a(bundle, {}, nullptr, true), b(bundle, {}, nullptr, true);
        // Separate steps prevent ticket sorting from erasing the order.
        for (int i = 0; i < 25; ++i) {
            a.step(a.admit({west[i]}));
            b.step(b.admit({east[i]}));
        }
        const auto first = a.strict->dump();
        const auto other = b.strict->dump();
        require(first.overworld().blocks == other.overworld().blocks && first.overworld().blocks.size() == 33 * 33,
                "same complete footprint from each side");
        for (int z = -8; z <= 24; ++z)
            for (int x = -8; x <= 24; ++x) {
                const auto block = x == 8 && z == 8 ? expected : blocks::stone();
                require(state_at(first, {x, y, z}) == block, "one cobblestone and an otherwise stone floor");
            }
    }
}

CIRCUIT_TEST("a resumed void generator never fills a missing block or a mined-out column") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const auto y = bundle.world.min_y + 3;
        FlatTestWorld world(bundle, {}, nullptr, true);
        world.step(world.admit({border(1, {-1, -1}), border(2, {0, 0})}));
        std::vector<CommandBody> edits{place({8, y, 8}, blocks::glass())};
        for (int x = -8; x < 0; ++x)
            for (int z = -8; z < 0; ++z) edits.push_back(place({x, y, z}, blocks::air()));
        world.step(world.admit(std::move(edits)));
        const auto saved = world.step(world.admit({RemoveTicket{1}, RemoveTicket{2}}));
        FlatTestWorld reopened(bundle, {}, &saved, true);
        const auto restored = reopened.step(reopened.admit({border(3, {-1, -1}), border(4, {0, 0}), border(5, {1, 1})}));
        require(state_at(restored, {8, y, 8}) == blocks::glass() && state_at(restored, {-8, y, -8}).is_air() &&
                state_at(restored, {24, y, 24}) == blocks::stone() && restored.overworld().blocks.size() == 256 + 81,
                "restore edits, retain air and generate only the untouched corner");
        const auto end = reopened.step(reopened.admit({border(6, {0, 0})}, [](auto) { return DimensionId::the_end; }));
        require(end.level(DimensionId::the_end).blocks.empty(), "platform generator stays in the overworld");
    }
}

CIRCUIT_TEST("tree crowns are clipped to each column before either exploration order, edits and reload") {
    constexpr auto home = DimensionId::overworld;
    const FlatLayers layers{{"minecraft:bedrock", 1}, {"minecraft:dirt", 3}};
    const FlatTree tree{"minecraft:oak_log", "minecraft:oak_leaves", 5, 2, 3};
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const auto y = bundle.world.min_y + 4;
        const BlockPos trunk{4096, y + 4, 0}, west{4095, y + 4, 0}, north{4096, y + 4, -1}, corner{4095, y + 4, -1};
        const auto leaf = registry::find_block(bundle.schema.content_release, tree.leaves).value();
        const auto expected = [&](int distance) {
            const std::array props{registry::Property{"distance", std::to_string(distance)}};
            return BlockState::registered(registry::state_of(leaf, props).value());
        };
        const auto log = registry::find_block(bundle.schema.content_release, tree.log).value();
        FlatTestWorld east_first(bundle, layers, nullptr, false, tree), west_first(bundle, layers, nullptr, false, tree);
        const std::array<BlockPos, 4> sites{trunk, north, west, corner};
        for (unsigned i = 0; i < sites.size(); ++i) {
            east_first.step(east_first.admit({border(1 + i, chunk_of(sites[i]))}));
            west_first.step(west_first.admit({border(1 + i, chunk_of(sites[3 - i]))}));
            if (i == 0) {
                require(west_first.strict->block(home, corner) == expected(2), "corner appears before the trunk");
                require(!west_first.strict->column({home, chunk_of(trunk)}), "generating one corner does not load a neighbour");
            }
        }
        const auto original = east_first.strict->dump();
        require(original.overworld().blocks == west_first.strict->dump().overworld().blocks &&
                state_at(original, trunk) == BlockState::registered(registry::block(log).default_state) &&
                state_at(original, north) == expected(1) && state_at(original, west) == expected(1) &&
                state_at(original, corner) == expected(2), "same complete trees from both directions");
        east_first.step(east_first.admit({place(west, blocks::glass())}));
        const auto saved = east_first.step(east_first.admit({RemoveTicket{3}}));
        FlatTestWorld reopened(bundle, layers, &saved, false, tree);
        const auto after = reopened.step(reopened.admit({border(5, chunk_of(west)), border(6, {254, 0})}));
        require(state_at(after, west) == blocks::glass() && state_at(after, {4079, y + 4, 0}) == expected(1),
                "reloading a changed crown and extending the same forest preserve the edit");
    }
}

CIRCUIT_TEST("a variable grove keeps clipped crowns and edits across both approach directions and a cold seam") {
    const FlatLayers layers{{"minecraft:bedrock", 1}, {"minecraft:dirt", 3}};
    const FlatTree tree{"minecraft:oak_log", "minecraft:oak_leaves", 4, 2, 3, 11, 0};
    constexpr std::array<ChunkPos, 4> sites{{{255, -1}, {255, 0}, {256, -1}, {256, 0}}};
    constexpr BlockPos corner{4095, -47, -1};
    constexpr BlockPos trunk{4096, -47, 0};
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const auto leaves = registry::find_block(bundle.schema.content_release, tree.leaves).value();
        const auto log = registry::find_block(bundle.schema.content_release, tree.log).value();
        const std::array props{registry::Property{"distance", "2"}};
        const auto expected = BlockState::registered(registry::state_of(leaves, props).value());
        FlatTestWorld west(bundle, layers, nullptr, false, tree, 41), east(bundle, layers, nullptr, false, tree, 41);
        for (std::uint32_t i = 0; i < sites.size(); ++i) {
            const auto a = west.step(west.admit({border(i + 1, sites[i])}));
            const auto b = east.step(east.admit({border(i + 1, sites[sites.size() - i - 1])}));
            if (i == 0)
                require(state_at(a, corner) == expected && !west.strict->column({surface, chunk_of(trunk)}),
                        "a tall tree contributes across two seams before its anchor loads");
            if (i == 1) {
                west.open(&a);
                east.open(&b);
            }
        }
        const auto final = west.strict->dump();
        require(final.overworld().blocks == east.strict->dump().overworld().blocks &&
                state_at(final, trunk) == BlockState::registered(registry::block(log).default_state),
                "all four columns match after opposite approaches with an interruption");

        FlatTestWorld edited(bundle, layers, nullptr, false, tree, 41);
        edited.step(edited.admit({border(1, sites[0])}));
        edited.step(edited.admit({place(corner, blocks::glass())}));
        const auto saved = edited.step(edited.admit({RemoveTicket{1}}));
        FlatTestWorld restored(bundle, layers, &saved, false, tree, 41);
        const auto loaded = restored.step(restored.admit({border(2, sites[3]), border(3, sites[0])}));
        require(state_at(loaded, corner) == blocks::glass() && state_at(loaded, trunk) == state_at(final, trunk),
                "creating the anchor cannot overwrite an earlier edit to a borrowed crown");
    }
}

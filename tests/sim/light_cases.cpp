// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/light_reference.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
constexpr auto level = DimensionId::overworld;
constexpr ChunkKey left{level, {0, 0}}, right{level, {1, 0}};
constexpr BlockPos lamp{15, 15, 8}, near{16, 16, 8}, roof{16, 17, 8};

struct Scene {
    std::unique_ptr<runtime::Engine> server, oracle;
    Admissions admit;
    explicit Scene(const VersionBundle& b, const WorldDump* initial = nullptr)
        : server(runtime::server_engine_factory()(b, 1, {}, initial)),
          oracle(circuit::oracle::oracle_engine_factory()(b, 1, {}, initial)) {}

    void step(std::vector<CommandBody> batch = {}) {
        const auto input = admit(std::move(batch));
        server->advance(input);
        oracle->advance(input);
        require(server->dump() == oracle->dump() && server->changes() == oracle->changes() &&
                server->events() == oracle->events() && server->persistence() == oracle->persistence(), "light inputs");
    }

    void check(ChunkKey key, BlockPos pos, int brightness) {
        const auto got = server->column(key).value();
        const auto reference = oracle->column(key).value();
        require(got.light_tick && got.light_tick == reference.light_tick && got.light == reference.light, "all sky and block nibbles");
        require(server->column(key)->light == got.light, "repeated reads");
        const auto sample = server->light(level, pos);
        require(sample == oracle->light(level, pos) && sample.first == brightness, "independent light sample");
    }
};

CIRCUIT_TEST("reference light keeps only identical previous inputs through edits, unload and skipped reads") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{43, 19};
        initial.next_entity_id = 1;
        Scene scene(**BundleRegistry::select_for_replay(id, portal_rules), &initial);
        scene.step({ticket(1, left.pos, 0), ticket(2, {3, 0}, 0)});
        scene.step({place(lamp, registry_block("glowstone"))});
        scene.step();
        scene.check(right, near, 13);
        const auto original = scene.oracle->column(right).value();
        scene.step();
        scene.step();
        const auto same = scene.oracle->column(right).value();
        require(same.light == original.light && *same.light_tick == *original.light_tick + 2, "same bytes at a later tick");
        scene.step({RemoveTicket{1}});
        scene.check(right, near, 13);
        scene.step();
        scene.check(right, near, 0);
        scene.step({ticket(3, left.pos, 0)});
        scene.step();
        scene.check(right, near, 13);
        scene.step({place(lamp, blocks::air()), place(roof, blocks::stone())});
        scene.check(right, near, 13);
        scene.step();
        scene.check(right, near, 0);
        require(scene.oracle->light(level, near).second < 15, "same loaded area with a new obstruction");
    }
}

CIRCUIT_TEST("retained light propagates through section and column borders after skipped reads") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Scene scene(**BundleRegistry::select_for_simulation(id));
        const auto glow = registry_block("glowstone");
        scene.step({ticket(1, left.pos, 0)});
        scene.step({place(lamp, glow), place(roof, blocks::stone())});
        const auto old = scene.server->column(right).value();
        scene.check(right, near, 0);
        scene.step();
        scene.check(right, near, 13);
        require(scene.server->light(level, near).second < 15, "roof shades the direct sky");
        scene.step({place(lamp, blocks::stone()), place(lamp, glow), place(roof, blocks::air())});
        scene.step({place(lamp, blocks::air())});
        scene.step();
        scene.check(right, near, 0);
        require(old.light == scene.server->column(right)->light, "return to unobstructed light");
        scene.step({place(lamp, glow)});
        scene.step({place(lamp, blocks::air())});
        scene.check(right, near, 13);
        require(old.light != scene.server->column(right)->light, "saved snapshot is immutable");
    }
}

CIRCUIT_TEST("light keeps occupancy through transparent edits and picks up distant changes on first sample") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{43, 19};
        initial.next_entity_id = 1;
        Scene scene(**BundleRegistry::select_for_replay(id, portal_rules), &initial);
        constexpr ChunkKey far{level, {8, 0}};
        constexpr BlockPos distant{130, 15, 2};
        scene.step({ticket(1, left.pos, 0), ticket(2, far.pos, 0)});
        scene.step();
        scene.check(left, lamp, 0);
        scene.step({place(lamp, blocks::glass()), place(distant, registry_block("glowstone"))});
        scene.step();
        const auto glass = scene.server->column(left).value();
        require(glass.light_sections && *glass.light_sections &&
                glass.light_sections == scene.oracle->column(left)->light_sections, "glass counts toward section coverage");
        scene.check(far, distant, 15);
        scene.step({place(lamp, blocks::stone())});
        scene.step();
        scene.check(left, lamp, 0);
        require(!scene.server->light(level, lamp).second, "an opaque edit now blocks the sky");
    }
}

CIRCUIT_TEST("retained light drops a departing halo and joins its saved last edit on reload") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Scene scene(**BundleRegistry::select_for_simulation(id));
        const auto glow = registry_block("glowstone");
        // A radius-zero ticket loads a two-column border. The second
        // ticket retains x=1 and lets x=0 leave with its final edits.
        scene.step({ticket(1, left.pos, 0), ticket(2, {3, 0}, 0)});
        scene.step({place(lamp, glow)});
        scene.step();
        scene.check(right, near, 13);
        constexpr BlockPos higher{15, 16, 8};
        scene.step({place(lamp, blocks::air()), place(higher, glow), RemoveTicket{1}});
        require(!scene.server->column(left), "source is saved");
        scene.step();
        scene.check(right, near, 0);
        scene.step({ticket(3, left.pos, 0)});
        require(!scene.server->column(left)->light_tick, "generation has no previous sample");
        scene.step();
        scene.check(right, near, 14);
        scene.check(left, higher, 15);
    }
}

CIRCUIT_TEST("a leaf roof across the top of a light field keeps its sky source on reload") {
    using namespace circuit::gameplay;
    // The five-by-five oak roof in sky_light, with its center at X=15.
    const auto leaves = registry_block("oak_leaves", {{"persistent", "true"}});
    std::map<BlockPos, BlockState> states;
    for (int x = 13; x <= 17; ++x)
        for (int z = 6; z <= 10; ++z) states[{x, 15, z}] = leaves;
    std::set<ChunkPos> columns{left.pos, right.pos};
    const MapLightWorld world(states, columns);
    LightField field(0, 16);
    const auto check = [&] {
        const ReferenceLight reference(world, columns, 0, 15);
        for (int x : {15, 16})
            for (int y = 0; y < 16; ++y) {
                const BlockPos p{x, y, 8};
                require(field.get(LightKind::sky, p) == reference.get(LightKind::sky, p), "sky across the seam");
            }
        require(field.get(LightKind::sky, {15, 15, 8}) == 14 && field.get(LightKind::sky, {15, 14, 8}) == 13,
                "recorded light in and under the leaves");
    };
    for (auto c : columns) field.load(c, world);
    check();
    columns.erase(left.pos);
    field.unload(left.pos, world);
    columns.insert(left.pos);
    field.load(left.pos, world);
    check();
}

CIRCUIT_TEST("full sky skips saturated neighbors and refills a shaded shaft straight down") {
    using namespace circuit::gameplay;
    struct Sky final : LightWorld {
        mutable int reads{};
        BlockPos cover{8, 24, 8};
        BlockState roof = blocks::air();
        BlockState block(BlockPos p) const override {
            ++reads;
            return p == cover ? roof : blocks::air();
        }
        bool loaded(ChunkPos c) const override { return c == ChunkPos{}; }
        bool empty(ChunkPos, std::int32_t section) const override { return section == 0 || roof.is_air(); }
    } world;
    LightField field(0, 32);
    field.load({}, world);
    require(world.reads <= 2 * 256, "at most two reads per seed with no darker neighbors");
    const auto check = [&] {
        std::array<std::uint8_t, 2048> packed;
        for (const auto kind : {LightKind::block, LightKind::sky}) {
            const auto value = kind == LightKind::sky ? 0xff : 0;
            packed.fill(0x55);
            require(field.section(kind, {}, 0, packed) &&
                    std::ranges::all_of(packed, [&](auto byte) { return byte == value; }), "all light nibbles");
        }
    };
    check();
    world.roof = blocks::stone();
    field.change(world.cover, blocks::air(), world);
    require(field.get(LightKind::sky, {8, 0, 8}) == 14, "light from beside the roof");
    world.roof = blocks::air();
    field.change(world.cover, blocks::stone(), world);
    check();
}

CIRCUIT_TEST("a light field without a sky source still propagates block light across its top and column boundaries") {
    using namespace circuit::gameplay;
    constexpr BlockPos edge{15, 15, 3}, next{16, 15, 3};
    std::map<BlockPos, BlockState> states;
    std::set<ChunkPos> columns{{0, 0}, {1, 0}};
    const MapLightWorld world(states, columns);
    LightField dark(0, 16, false), lit(0, 16);
    for (const auto pos : columns) {
        dark.load(pos, world);
        lit.load(pos, world);
    }
    const auto check = [&](int value) {
        const ReferenceLight reference(world, columns, 0, 15, false);
        for (auto pos : {edge, next, BlockPos{16, 0, 3}}) {
            for (auto kind : {LightKind::block, LightKind::sky})
                require(dark.get(kind, pos) == reference.get(kind, pos), "rebuild agrees after each edit");
            require(!dark.get(LightKind::sky, pos), "no direct or lateral sky source");
            require(dark.get(LightKind::block, pos) == lit.get(LightKind::block, pos), "unchanged emission");
        }
        require(lit.get(LightKind::sky, next) == 15 && dark.get(LightKind::block, next) == value,
                "open neighbor keeps the default sky and the expected block level");
    };
    const auto write = [&](BlockState state) {
        const auto before = world.block(edge);
        states[edge] = state;
        dark.change(edge, before, world);
        lit.change(edge, before, world);
    };
    check(0);
    write(blocks::stone());
    check(0);
    write(registry_block("glowstone"));
    check(14);
    write(blocks::air());
    check(0);
}

CIRCUIT_TEST("v15 disables sky outside the Overworld while v14 preserves its recorded light samples") {
    constexpr BlockPos corner{527, 208, 527}, neighbor{528, 208, 528};
    constexpr ChunkPos home{32, 32}, diagonal{33, 33};
    for (auto name : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        const auto& bundle = **BundleRegistry::select_for_replay(name, rules);
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = circuit::entity::Uuid{3, 5};
        auto server = runtime::server_engine_factory()(bundle, 17, {}, &state);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 17, {}, &state);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> bodies = {}) {
            const auto commands = admit(std::move(bodies), [](auto i) { return level_order[i]; });
            server->advance(commands);
            oracle->advance(commands);
            require(server->dump() == oracle->dump() && server->changes() == oracle->changes() &&
                    server->events() == oracle->events(), "strict and oracle keep identical live states");
        };
        const auto edit = [&](BlockState block) {
            step(std::vector<CommandBody>(level_order.size(), place(corner, block)));
            step();
        };
        const auto check = [&](int block) {
            for (auto dim : level_order) {
                const auto sky = dim == DimensionId::overworld || rules == player_rules ? 15 : 0;
                const auto verify = [&](BlockPos pos, int emission) {
                    const auto sample = server->light(dim, pos);
                    require(sample == oracle->light(dim, pos) && sample.first == emission && sample.second == sky,
                            "dimension-local source and emission");
                };
                verify(neighbor, block);
                verify({528, bundle.shape(dim).min_y + bundle.shape(dim).height, 528}, 0);
                const auto sample = server->column({dim, diagonal}).value();
                require(sample.light_tick && sample.light == oracle->column({dim, diagonal})->light,
                        "strict and oracle agree on all sky and block nibbles");
                if (!sky) for (const auto& s : sample.light)
                    require(std::ranges::all_of(s.sky, [](auto n) { return n == 0; }), "all sky nibbles are zero");
            }
        };
        step({ticket(1, home, 0), ticket(2, home, 0), ticket(3, home, 0)});
        step();
        check(0);
        edit(blocks::stone());
        check(0);
        edit(registry_block("glowstone"));
        check(13);
        edit(blocks::air());
        check(0);
    }
}

CIRCUIT_TEST("block light crosses a loaded four-column corner above the build ceiling only in v15") {
    constexpr ChunkPos home{32, 32}, diagonal{33, 33};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = {3, 5};
        auto server = runtime::server_engine_factory()(bundle, 17, {}, &state);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 17, {}, &state);
        Admissions admit;
        const auto ceiling = [&](DimensionId dim) { return dim == DimensionId::overworld ? 320 : 256; };
        const auto step = [&](std::vector<CommandBody> bodies = {}) {
            const auto commands = admit(std::move(bodies), [](auto i) { return level_order[i]; });
            server->advance(commands);
            oracle->advance(commands);
            require(server->dump() == oracle->dump() && server->changes() == oracle->changes() &&
                    server->events() == oracle->events(), "lighting does not add blocks or events");
        };
        const auto edit = [&](BlockState block) {
            std::vector<CommandBody> actions;
            for (auto dim : level_order) actions.push_back(place({527, ceiling(dim) - 1, 527}, block));
            step(std::move(actions));
        };
        const auto check = [&](bool lit) {
            for (auto dim : level_order) {
                const auto count = static_cast<std::size_t>(dim == DimensionId::overworld ? 24 : 16);
                const bool upper = lit && rules == portal_rules;
                const auto sky = dim == DimensionId::overworld || rules == player_rules ? 15 : 0;
                const BlockPos above{528, ceiling(dim), 528};
                const auto sample = server->light(dim, above);
                require(sample.first == (upper ? 12 : 0) && sample.second == sky &&
                        sample == oracle->light(dim, above), "the level above the diagonal corner");
                const ChunkKey key{dim, diagonal};
                const auto column = server->column(key).value();
                require(column.light_tick && column.light.size() == count + upper && column.sections.size() == count &&
                        column.light == oracle->column(key)->light, "only the light vector can extend above the ceiling");
                if (!upper) continue;
                require(!server->block(dim, above), "the light boundary is outside the block store");
                for (int cx : {32, 33}) for (int cz : {32, 33}) {
                    const auto neighbor = server->column({dim, {cx, cz}}).value();
                    require(neighbor.light.size() == count + 1, "all four columns have the upper section");
                    const auto& light = neighbor.light.back();
                    for (int y = 0; y < 16; ++y) for (int z = 0; z < 16; ++z) for (int x = 0; x < 16; ++x) {
                        const int dx = cx == 32 ? 15 - x : x + 1;
                        const int dz = cz == 32 ? 15 - z : z + 1;
                        const auto i = (y * 256 + z * 16 + x) / 2;
                        const auto block = (light.block[i] >> (4 * (x % 2))) & 15;
                        require(block == std::max(0, 14 - dx - dz - y) && light.sky[i] == 17 * sky,
                                "corner source radiance and independent sky above the ceiling");
                    }
                }
            }
        };
        step({ticket(1, home, 0), ticket(2, home, 0), ticket(3, home, 0)});
        edit(registry_block("glowstone"));
        check(false);
        step();
        check(true);
        const auto lit = server->column({DimensionId::overworld, diagonal})->light;
        edit(blocks::air());
        require(server->column({DimensionId::overworld, diagonal})->light == lit, "removal waits one tick");
        step();
        check(false);
        require(lit.size() == (rules == portal_rules ? 25U : 24U), "the owned snapshot remains unchanged");
    }
}

CIRCUIT_TEST("light coverage follows the sampled 3 by 3 columns and survives palette slot reuse") {
    constexpr ChunkKey center{level, {-1, -1}}, edge{level, {-3, -1}};
    constexpr BlockPos bottom{-32, -64, -31}, middle{-15, -17, -5}, top{0, 319, 0};
    constexpr auto full = std::uint32_t{7} | (7U << 2) | (7U << 23);
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
        WorldDump empty;
        empty.next_entity_id = 1;
        empty.entity_namespace = {3, 5};
        auto server = runtime::server_engine_factory()(bundle, 17, {}, &empty);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 17, {}, &empty);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> commands = {}) {
            const auto input = admit(std::move(commands));
            server->advance(input);
            oracle->advance(input);
            require(server->dump() == oracle->dump() && server->changes() == oracle->changes() &&
                    server->events() == oracle->events(), "independent lighting inputs");
        };
        const auto check = [&](ChunkKey key, std::optional<std::uint32_t> expected) {
            const auto candidate = server->column(key).value();
            const auto reference = oracle->column(key).value();
            if (rules == player_rules) expected.reset();
            require(candidate.light_sections == expected && reference.light_sections == expected,
                    "the retained and reference light samples have exact coverage");
            require(candidate.light == reference.light && candidate.light_tick == reference.light_tick,
                    "coverage does not change the sky or block sample");
            return candidate;
        };
        step({ticket(1, center.pos, 0)});
        check(center, std::nullopt);
        step({place(bottom, blocks::stone()), place(middle, blocks::stone()), place(top, blocks::stone())});
        check(center, 0);
        step();
        const auto held = check(center, full);
        check(edge, std::nullopt); // One column of the neighbourhood is unknown.
        step({place(bottom, blocks::air()), place(top, blocks::air())});
        check(center, full);
        step({place(middle, blocks::air())});
        check(center, 7U << 2);
        step();
        check(center, 0);
        require(held.light_sections == (rules == player_rules ? std::nullopt : std::optional{full}),
                "an owned sample keeps its original coverage");
    }
}
} // namespace

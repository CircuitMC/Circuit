// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/trident.hpp>
#include <array>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto level = DimensionId::overworld;
constexpr BlockPos site{7, -60, 12};
constexpr auto sky_cell = site.relative(Direction::up);
constexpr auto games = {"java-1.21.4", "java-1.21.8"};

struct WeatherTest {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    rt::EngineOptions options;

    explicit WeatherTest(std::string_view game, bool raised_sea = false)
        : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        if (raised_sea) {
            using Source = circuit::gameplay::Terrain;
            const std::array materials{std::string("minecraft:stone")};
            options.terrain = Source::create(bundle, 27, materials, [](ChunkPos) {
                return Source::Cells(384 * 256);
            }, {}, 63).value();
        }
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{19, 207};
        initial.next_entity_id = 1;
        open(&initial);
        advance({ticket(1, {}, 0), PlayerPresence{{13, 42}, {.5, -60., .5}},
                 SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doWeatherCycle", 0},
                 SetGameRule{"doMobSpawning", 0}, SetGameRule{"doDaylightCycle", 0}});
    }
    BlockState state(std::string_view name, std::vector<registry::Property> props = {}) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        const auto raw = props.empty() ? registry::block(id).default_state : registry::state_of(id, props).value();
        return BlockState::registered(raw);
    }
    void open(const WorldDump* save) {
        strict = rt::strict_engine_factory()(bundle, 27, options, save);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 27, options, save);
        require(strict->dump() == oracle->dump(), "same weather history after reopening");
    }
    WorldDump advance(std::vector<CommandBody> input) {
        const auto commands = admit(std::move(input));
        strict->advance(commands);
        oracle->advance(commands);
        auto a = strict->dump();
        const auto b = oracle->dump();
        require(a == b && digest(a) == digest(b) && strict->trace() == oracle->trace() &&
                strict->events() == oracle->events() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence(), "matching weather checks and dirty columns");
        return a;
    }
    void sample(std::string biome, bool rain, int limit = 1, bool enabled = true) {
        auto save = advance({SetGameRule{"snowAccumulationHeight", limit}, SetGameRule{"randomTickSpeed", 0}});
        save.weather.raining = rain;
        save.weather.rain_level = rain ? 1.f : 0.f;
        save.weather.rain_time = save.weather.thunder_time = 500;
        auto& data = save.level(level);
        for (auto& chunk : data.chunks) chunk.biomes = ColumnBiomes::create(level, {biome}, {}).value();
        // Raw state zero rolls a weather check and then a low cauldron
        // draw. Its position stream starts at local coordinates (7, 12).
        data.random = 0;
        data.random_tick = 0;
        open(&save);
        const auto after = advance({SetGameRule{"randomTickSpeed", enabled ? 1 : 0}});
        require((after.overworld().random_tick != 0) == enabled, "weather sampling follows randomTickSpeed");
    }
    BlockState at(BlockPos pos) const { return strict->block(level, pos).value(); }
};

CIRCUIT_TEST("precipitation limits snow depth and preserves the top surface across cold starts") {
    for (auto game : games) {
        WeatherTest test(game);
        test.advance({place(site, blocks::stone())});
        test.sample("minecraft:snowy_plains", true, 0);
        require(test.at(sky_cell).is_air(), "a zero cap suppresses snowfall");
        for (int i = 1; i <= 9; ++i) {
            test.sample("minecraft:snowy_plains", true, i <= 3 ? 3 : 12);
            const auto snow = test.state("snow", {{"layers", std::to_string(std::min(8, i))}});
            require(test.at(sky_cell) == snow && test.at(sky_cell.relative(Direction::up)).is_air(),
                    "accumulate on one cell up to eight layers");
            if (i == 3) {
                test.sample("minecraft:snowy_plains", true, 3);
                require(test.at(sky_cell) == snow, "stop at the configured limit");
            }
        }
    }
}

CIRCUIT_TEST("precipitation checks the real snow support and the block light at the destination") {
    for (auto game : games) for (auto name : {"ice", "packed_ice", "blue_ice", "barrier", "soul_sand", "glowstone"}) {
        WeatherTest test(game);
        test.advance({place(site, test.state(name))});
        test.sample("minecraft:snowy_plains", true);
        const bool snowy = std::string_view(name) == "blue_ice" || std::string_view(name) == "soul_sand";
        require(test.at(sky_cell) == (snowy ? test.state("snow", {{"layers", "1"}}) : blocks::air()),
                "snow support or illumination mismatch");
    }
}

CIRCUIT_TEST("precipitation fills cauldrons by biome without mixing liquids or bypassing a roof") {
    for (auto game : games) for (int scenario = 0; scenario < 7; ++scenario) {
        WeatherTest test(game);
        const bool cold = scenario < 3;
        const auto start = scenario == 1 ? test.state("water_cauldron", {{"level", "1"}}) :
                           scenario == 2 ? test.state("powder_snow_cauldron", {{"level", "2"}}) : test.state("cauldron");
        test.advance({place(site, start), place({7, -57, 12}, scenario == 4 ? blocks::glass() : blocks::air())});
        if (scenario == 4) require(test.at({7, -57, 12}) == blocks::glass(), "cauldron roof is in place");
        test.sample(cold ? "minecraft:snowy_plains" : scenario == 5 ? "minecraft:desert" : "minecraft:plains",
                    scenario != 6, 0);
        const auto expected = scenario == 0 ? test.state("powder_snow_cauldron", {{"level", "1"}}) :
                              scenario == 2 ? test.state("powder_snow_cauldron", {{"level", "3"}}) :
                              scenario == 3 ? test.state("water_cauldron", {{"level", "1"}}) : start;
        require(test.at(site) == expected && test.at(sky_cell).is_air(), "observed cauldron level and material");
    }
}

CIRCUIT_TEST("precipitation checks exposed source edges even in clear weather but respects waterlogged neighbors") {
    for (auto game : games) for (int scenario = 0; scenario < 6; ++scenario) {
        WeatherTest test(game);
        std::vector<CommandBody> setup{
            place(site.relative(Direction::down), scenario == 3 ? test.state("glowstone") : blocks::stone()),
            place({7, -57, 12}, scenario == 2 ? blocks::glass() : blocks::air())};
        const auto side = scenario == 1 ?
            test.state("oak_slab", {{"type", "bottom"}, {"waterlogged", "true"}}) : blocks::stone();
        for (auto dir : horizontal_directions) setup.push_back(place(site.relative(dir), side));
        setup.push_back(place(site, blocks::water_source()));
        test.advance(std::move(setup));
        if (scenario == 2) require(test.at({7, -57, 12}) == blocks::glass(), "source roof is in place");
        test.sample(scenario == 4 ? "minecraft:plains" : "minecraft:snowy_plains", false, 1, scenario != 5);
        require(test.at(site) == (scenario == 0 ? test.state("ice") : blocks::water_source()),
                "only a cold, unlit, exposed source at the edge freezes");
    }
}

CIRCUIT_TEST("precipitation wets tilled soil only in open rainy columns and leaves the saved biome query unchanged") {
    // The first position pick reaches the local (7, 11, 12) cell.
    constexpr BlockPos field{7, -53, 12};
    for (auto game : games) for (int i = 0; i < 5; ++i) {
        WeatherTest test(game);
        const std::string biome = i == 1 ? "minecraft:desert" : i == 2 ? "minecraft:snowy_plains" : "minecraft:plains";
        const auto start = test.state("farmland", {{"moisture", "4"}});
        auto save = test.advance({place(field, start), place({7, -49, 12}, i == 3 ? blocks::glass() : blocks::air())});
        if (i == 3) require(test.at({7, -49, 12}) == blocks::glass(), "farmland roof is in place");
        auto& world = save.level(level);
        for (auto& chunk : world.chunks) chunk.biomes = ColumnBiomes::create(level, {biome}, {}).value();
        save.weather.raining = i != 4;
        save.weather.rain_time = save.weather.thunder_time = 400;
        save.weather.rain_level = i != 4 ? 1.f : 0.f;
        world.random = LevelRandom(41).state();
        world.random_tick = 0;
        test.open(&save);
        for (auto* engine : {test.strict.get(), test.oracle.get()}) {
            const auto before = engine->dump();
            require(engine->biome_at(level, field) == biome && engine->biome_at(level, {7, -10000, 12}).empty() &&
                    engine->dump() == before, "published biome reads use the saved palette without changing world state");
        }
        test.advance({SetGameRule{"randomTickSpeed", 1}});
        require(test.at(field) == test.state("farmland", {{"moisture", i == 0 ? "7" : "3"}}),
                "exposed rain replenishes farmland, a roof or unsuitable climate lets it dry");
    }
}

CIRCUIT_TEST("precipitation admits a Riptide start in open rain or water, including water in a desert") {
    for (auto game : games) for (int i = 0; i < 5; ++i) {
        WeatherTest test(game);
        const std::string biome = i == 1 || i == 4 ? "minecraft:desert" :
                                  i == 2 ? "minecraft:snowy_plains" : "minecraft:plains";
        test.advance({place(site.relative(Direction::down), blocks::stone()),
                      place(site, i == 4 ? blocks::water_source() : blocks::air()),
                      place({7, -57, 12}, i >= 3 ? blocks::glass() : blocks::air())});
        if (i >= 3) require(test.at({7, -57, 12}) == blocks::glass(), "Riptide roof is in place");
        test.sample(biome, true, 0, false);
        for (auto* engine : {test.strict.get(), test.oracle.get()}) {
            const bool wet = trident_wet(test.bundle, level, {7.5, -60., 12.5}, 0, true, engine->biome_at(level, site),
                engine->overworld_sea_level().value(),
                [engine](BlockPos pos) { return engine->block(level, pos).value_or(BlockState::unloaded_sentinel()); });
            require(wet == (i == 0 || i == 4), "matched the held trident outcome in the five release scenarios");
        }
    }
}

CIRCUIT_TEST("precipitation crosses the measured first cold height at signed coordinates in both releases") {
    struct Point { int x, z, first; bool modified; };
    // Windswept hills in the standard flat world. A taiga's boundary is
    // forty blocks higher, and old growth pine taiga's is eighty higher.
    constexpr Point points[]{{7, 12, -8, false}, {0, 0, -5, true}, {1, -1, -6, false}, {-1, 0, -9, true},
                             {0, 1, -2, true}, {-10, 3, -4, true}, {2, -10, -7, true}, {15, -15, -2, true}};
    for (auto game : games) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (const auto [x, z, first, modified] : points) {
            const auto rain = [&](std::string_view name, int y) {
                return trident_wet(bundle, level, {x + .5, double(y), z + .5}, 0, true, name, -63,
                                   [](BlockPos) { return blocks::air(); });
            };
            for (int i : {0, 1, 2}) {
                const auto name = i == 0 ? "minecraft:windswept_hills" :
                                  i == 1 ? "minecraft:taiga" : "minecraft:old_growth_pine_taiga";
                const auto boundary = first + 40 * i;
                require(rain(name, boundary - 1) && !rain(name, boundary), "local weather crosses the measured height");
            }
            require(rain("minecraft:frozen_ocean", -30) == modified &&
                    rain("minecraft:deep_frozen_ocean", 60) != modified, "ocean bases share one modifier mask");
            require(!rain("minecraft:frozen_ocean", 60) && rain("minecraft:deep_frozen_ocean", -30),
                    "the replacement base is still adjusted for altitude");
            require(rain("minecraft:plains", 310) && !rain("minecraft:desert", 310), "warm and dry controls");
        }
    }
}

CIRCUIT_TEST("precipitation uses the generator sea level for cold ground and the air immediately above it") {
    for (auto game : games) for (const int sea : {-63, 63}) {
        // At this column the first cold air is 55 blocks above sea level.
        for (int delta : {-2, -1, 0}) {
            WeatherTest test(game, sea == 63);
            const BlockPos at{7, sea + 55 + delta, 12};
            test.advance({place(at, blocks::stone())});
            test.sample("minecraft:windswept_hills", true);
            const auto air = at.relative(Direction::up);
            require(test.at(air) == (delta < -1 ? blocks::air() : test.state("snow", {{"layers", "1"}})),
                    "snowfall samples the air above the surface");
            std::vector<CommandBody> setup{place(air, blocks::air()), place(at.relative(Direction::down), blocks::stone())};
            for (auto d : horizontal_directions) setup.push_back(place(at.relative(d), blocks::stone()));
            setup.push_back(place(at, blocks::water_source()));
            test.advance(std::move(setup));
            test.sample("minecraft:windswept_hills", false);
            require(test.at(at) == (delta < 0 ? blocks::water_source() : test.state("ice")),
                    "freezing samples the surface water itself");
            for (auto* engine : {test.strict.get(), test.oracle.get()})
                require(engine->overworld_sea_level() == sea, "the view sees the restored generator sea level");
        }
    }
}

CIRCUIT_TEST("precipitation extinguishes resting items only on their movement phase") {
    for (auto game : games) {
        WeatherTest test(game);
        auto save = test.advance({place(site, blocks::stone()),
                                  SpawnItem{{7.5, -59., 12.5}, {}, ItemStack{1, 1}, 32767, 0, true, true}});
        save.weather.raining = true;
        save.weather.rain_level = 1;
        save.weather.rain_time = save.weather.thunder_time = 500;
        auto& drop = save.level(level).entities.at(0);
        drop.on_ground = true;
        drop.item().health = 99;
        drop.item().fire = 100;
        int delayed = 0;
        for (unsigned phase = 0; phase != 4; ++phase) {
            drop.tick_count = 8 + phase;
            test.open(&save);
            const auto next = test.advance({});
            const auto fire = next.overworld().entities.at(0).item().fire;
            const bool moved = (drop.tick_count + 1 + drop.id.value) % 4 == 0;
            require(fire == (!moved ? 99 : test.bundle.protocol == 769 ? -1 : 0),
                    "the rain check shares the item's movement cadence");
            delayed += fire == 99;
        }
        require(delayed == 3, "one of four stationary phases checks contact immediately");
    }
}
} // namespace

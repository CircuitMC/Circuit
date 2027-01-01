// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/fish_population.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "rule_stub.hpp"
#include <array>

namespace {
using namespace circuit::test;
using namespace circuit::gameplay::spawning;

struct Tank final : rules::RuleStub {
    using Category = BiomePopulation::Category;
    explicit Tank(const VersionBundle& bundle) : RuleStub(bundle) {
        table.pools[static_cast<unsigned>(Category::underground)] =
            {{{"minecraft:glow_squid", EntityKind::glow_squid, 1, 4, 4}}, 1};
        table.pools[static_cast<unsigned>(Category::fish)] =
            {{{"minecraft:tropical_fish", EntityKind::tropical_fish, 1, 4, 4}}, 1};
    }
    BiomePopulation table;
    BiomePopulation::Pool empty;
    LevelRandom random{32};
    std::vector<Entity> bodies;
    bool dry{}, ready{true};
    Tick now() const override { return 1; }
    LevelRandom& level_random() override { return random; }
    std::vector<Presence> presences() override { return {{{1, 1}, {.5, -60., .5}}}; }
    std::int32_t game_rule(std::string_view key) override { return key == "doMobSpawning"; }
    std::string_view biome_at(BlockPos) const override { return "minecraft:lush_caves"; }
    const BiomePopulation* biome_population(std::string_view) const noexcept override { return &table; }
    const BiomePopulation::Pool* structure_population(BlockPos p, Category category) override {
        if (category == Category::underground && p.x >= 40) return &empty;
        if (category == Category::fish && p.x < 40) return &empty;
        return nullptr;
    }
    std::optional<Generation> chunk_generation(ChunkPos) override { return Generation{1}; }
    std::optional<std::int32_t> column_top(std::int32_t, std::int32_t) override { return -57; }
    BlockState load_block(BlockPos p) override {
        if (p.y > -57) return blocks::air();
        return dry ? blocks::stone() : blocks::water_source();
    }
    std::uint8_t light(BlockPos) override {
        require(ready, "no darkness check before the column has light");
        return 0;
    }
    std::uint8_t sky_light(BlockPos p) override { return light(p); }
    bool spawn_light_ready(ChunkPos) const override { return ready; }
    std::vector<EntityId> entities_in_cells(BlockPos, BlockPos) override { return {}; }
    bool can_spawn_linked(unsigned) const override { return true; }
    EntityId spawn_entity(const Entity& body) override {
        auto& added = bodies.emplace_back(body);
        added.assign_spawn_id({bodies.size()});
        return added.id;
    }
    const Entity* peek_entity(EntityId id) override { return &bodies.at(id.value - 1); }
    std::uint32_t record(TraceKind, BlockPos, std::uint64_t, std::uint64_t, std::uint64_t) override { return 0; }
};

CIRCUIT_TEST("bats and glow squid wait for stable light while fish can spawn immediately") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Tank tank(**BundleRegistry::select_for_replay(game, portal_rules));
        tank.table.pools[static_cast<unsigned>(Tank::Category::ambient)] =
            {{{"minecraft:bat", EntityKind::bat, 1, 4, 4}}, 1};
        const auto pass = [&] {
            tank.bodies.clear();
            for (int i = 0; i < 64; ++i) spawn_fish(tank, {0, -60, 0}, 0, {{2, 0}});
        };
        tank.ready = false;
        pass();
        require(!tank.bodies.empty() && std::ranges::all_of(tank.bodies, [](const Entity& e) {
            return e.kind == EntityKind::tropical_fish;
        }), "a cold tank admits only ordinary fish");
        tank.dry = true;
        pass();
        require(tank.bodies.empty(), "a cold floor admits no bats");
        tank.ready = true;
        pass();
        require(!tank.bodies.empty() && tank.bodies.front().kind == EntityKind::bat, "a dark floor admits bats");
    }
}

CIRCUIT_TEST("empty structure pools suppress only their own schools within the piece") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Tank tank(**BundleRegistry::select_for_replay(game, portal_rules));
        for (int i = 0; i < 32; ++i) spawn_fish(tank, {0, -60, 0}, 0, {{2, 0}});
        bool squid{}, fish{};
        for (const auto& body : tank.bodies) {
            if (body.kind == EntityKind::glow_squid) {
                require(body.position.x < 40., "underground water creatures excluded on the right");
                squid = true;
            } else {
                require(body.kind == EntityKind::tropical_fish && body.position.x >= 40.,
                        "water ambient creatures excluded on the left");
                fish = true;
            }
        }
        require(squid && fish, "omitted categories keep the biome pool on both sides");
    }
}

CIRCUIT_TEST("fish spawning admits the generator sea band and a tropical cave exception") {
    const auto sea = fish_habitat("minecraft:cold_ocean");
    for (int height : {-61, 0, 47, 63, 85})
        require(!sea.admits(height - 14, height) && sea.admits(height - 13, height) &&
                sea.admits(height, height) && !sea.admits(height + 1, height),
                "water ambient band is relative to the configured sea level");
    require(!sea.admits(INT32_MIN, INT32_MAX) && sea.admits(INT32_MAX, INT32_MAX) &&
            !sea.admits(INT32_MAX, INT32_MIN), "height arithmetic is widened");
    const auto cave = fish_habitat("minecraft:lush_caves");
    require(cave.admits(-60, 63) && cave.admits(68, 63) && cave.permits(EntityKind::tropical_fish) &&
            !cave.permits(EntityKind::cod), "a tropical school can appear outside the ordinary band");
    for (const auto name : {"minecraft:swamp", "minecraft:plains", "custom:ocean", "ocean"})
        require(!fish_habitat(name).admits(60, 63), "no implicit fallback for a missing population");
}

CIRCUIT_TEST("fish spawning draws only the species admitted to the habitat") {
    constexpr std::array species{EntityKind::cod, EntityKind::salmon, EntityKind::tropical_fish, EntityKind::pufferfish};
    const auto check = [&](std::string_view name, unsigned expected) {
        const auto area = fish_habitat(name);
        require(!area.draw(-1) && !area.draw(area.total()) && !area.permits(EntityKind::drowned),
                "exclude out-of-range draws and unrelated aquatic creatures");
        unsigned seen{};
        for (int draw = 0; draw < area.total(); ++draw) {
            const auto selected = area.draw(draw);
            require(selected && area.permits(*selected), "all choices are admitted");
            for (unsigned i = 0; i < species.size(); ++i)
                if (*selected == species[i]) seen |= 1U << i;
        }
        require(seen == expected, "observed species in the selected biome");
    };
    for (auto name : {"minecraft:ocean", "minecraft:deep_ocean"}) check(name, 1);
    for (auto name : {"minecraft:cold_ocean", "minecraft:deep_cold_ocean"}) check(name, 3);
    for (auto name : {"minecraft:frozen_ocean", "minecraft:deep_frozen_ocean"}) check(name, 2);
    for (auto name : {"minecraft:river", "minecraft:frozen_river"}) check(name, 2);
    for (auto name : {"minecraft:lukewarm_ocean", "minecraft:deep_lukewarm_ocean"}) check(name, 13);
    for (auto name : {"minecraft:mangrove_swamp", "minecraft:lush_caves"}) check(name, 4);
    check("minecraft:warm_ocean", 12);
    check("minecraft:swamp", 0);
}

} // namespace

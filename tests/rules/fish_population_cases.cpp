// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/fish_population.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <array>

namespace {
using namespace circuit::test;
using namespace circuit::gameplay::spawning;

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

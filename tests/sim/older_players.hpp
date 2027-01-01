// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../support/scenario.hpp"
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <memory>
#include <string_view>
#include <vector>

// Players under rule set v14. The header uses only what 1b0d20dc has as well,
// so that the same scene could run there for the digests.
namespace circuit::test::older {
namespace rt = circuit::runtime;

// Two players who walk, sneak, sprint, climb and fall on many floors, are fed
// and starved, take potions, wounds and blows, and die and come back. `watch` sees the digest of every tick.
template <class Watch>
std::unique_ptr<rt::Engine> players(const rt::EngineFactory& make, const VersionBundle& bundle, Watch&& watch) {
    constexpr PlayerKey walker{17, 20}, rival{17, 21};
    rt::EngineOptions options;
    options.overworld_floor_y = 63;
    WorldDump seed;
    seed.entity_namespace = circuit::entity::Uuid{161, 83};
    seed.next_entity_id = 1;
    auto engine = make(bundle, 41, options, &seed);
    Admissions admit;
    const auto step = [&](std::vector<CommandBody> input = {}) {
        engine->advance(admit(std::move(input)));
        watch(digest(engine->dump()));
    };
    const auto item = [](std::string_view name, std::uint8_t count = 1) {
        return ItemStack{items::by_name("minecraft:" + std::string(name)).value(), count};
    };
    const auto effect = [](PlayerKey who, std::string_view name, std::int32_t amplifier, std::int32_t duration) {
        return PlayerEffect{who, effects::id(name).value(), amplifier, duration};
    };
    step({ticket(11, {0, 0}, 3), SetDifficulty{3}, SetGameRule{"randomTickSpeed", 0}});
    // One floor every four blocks along x.
    constexpr std::array<std::string_view, 9> floors{"stone", "farmland", "slime_block", "hay_block", "cobweb", "sweet_berry_bush",
                                                     "powder_snow", "honey_block", "red_bed"};
    std::vector<CommandBody> ground;
    for (std::size_t i = 0; i < floors.size(); ++i)
        for (int z = 7; z < 10; ++z) ground.push_back(place({static_cast<int>(i) * 4, 64, z}, registry_block(floors[i])));
    ground.push_back(PlayerPresence{walker, {.5, 65., 8.5}});
    ground.push_back(PlayerPresence{rival, {1.5, 64., 5.5}});
    ground.push_back(PlayerMode{walker, 0});
    ground.push_back(PlayerMode{rival, 0});
    step(std::move(ground));
    step({SetPlayerSlot{walker, 36, item("diamond_sword")}, SetPlayerSlot{walker, 5, item("diamond_helmet")},
          SetPlayerSlot{walker, 6, item("netherite_chestplate")}, SetPlayerSlot{walker, 8, item("leather_boots")},
          SetPlayerSlot{rival, 36, item("iron_axe")}, SetPlayerSlot{rival, 7, item("iron_leggings")}});

    // Falls of four or 3.2 blocks on every floor, every second one while sneaking.
    for (std::size_t i = 0; i < floors.size(); ++i) {
        const double x = static_cast<double>(i) * 4 + .5;
        const double top = i % 3 == 0 ? 68.2 : 69.;
        step({PlayerPresence{walker, {x, top, 8.5}}});
        step({PlayerSneak{walker, i % 2 == 1}});
        for (double y = top - .75; y > 65.; y -= .75) step({PlayerMove{walker, {x, y, 8.5}, 0, 0, false, false}});
        step({PlayerMove{walker, {x, 65., 8.5}, 0, 0, true, false}});
        for (int t = 0; t < 12; ++t) step({PlayerMove{walker, {x + .05 * t, 65., 8.5}, 0, 0, true, t % 3 == 0}});
        step({PlayerSneak{walker, false}});
    }
    // Hunger, peaceful food, potions and what they change.
    step({effect(walker, "hunger", 60, 200), effect(rival, "jump_boost", 2, 300), effect(rival, "speed", 1, 300)});
    for (int t = 0; t < 120; ++t) step();
    step({SetDifficulty{0}, effect(walker, "absorption", 1, 400), effect(rival, "slow_falling", 0, 60)});
    for (int t = 0; t < 45; ++t) step();
    step({SetDifficulty{2}, effect(walker, "health_boost", 1, 100), effect(walker, "regeneration", 2, 100), effect(rival, "poison", 1, 100)});
    for (int t = 0; t < 110; ++t) step();

    // Blows: sweeping, sprinting, by an axe, in a clock that runs, at who sneaks.
    step({PlayerPresence{walker, {1.5, 64., 3.5}}, PlayerPresence{rival, {1.5, 64., 5.5}}, effect(walker, "strength", 0, 400), effect(rival, "resistance", 2, 400)});
    for (int t = 0; t < 30; ++t) step();
    for (const int charge : {20, 3, 20, 20}) {
        step({PlayerAttack{.player = walker, .target = rival, .charge_ticks = charge, .sprinting = charge == 20}});
        for (int t = 0; t < 4; ++t) step();
        step({PlayerAttack{.player = rival, .target = walker, .charge_ticks = charge, .sprinting = false}});
        for (int t = 0; t < 14; ++t) step();
    }
    for (int blow = 0; blow < 3; ++blow) {
        step({PlayerAttack{.player = walker, .target = rival, .charge_ticks = 20, .sprinting = false}});
        for (int t = 0; t < 7; ++t) step();
    }
    step({PlayerSneak{rival, true}, PlayerAttack{.player = walker, .target = rival, .charge_ticks = 20, .sprinting = false}});
    for (std::uint8_t kind = 0; kind < 12; ++kind) {
        step({PlayerHurt{walker, 2.5F, kind}});
        for (int t = 0; t < 11; ++t) step();
    }
    // A death, the way back and a last fall with a full bar.
    step({PlayerHurt{walker, 400.F, 0}});
    for (int t = 0; t < 25; ++t) step();
    step({PlayerRespawn{walker, {8.5, 64., 3.5}}});
    step({PlayerResume{walker, 0}});
    for (int t = 0; t < 40; ++t) step();
    return engine;
}
} // namespace circuit::test::older

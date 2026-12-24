// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/statistics.hpp>
#include <circuit/contracts/version.hpp>
#include <algorithm>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("player statistics keep distinct releases, explicit zeroes and a stable private snapshot") {
    using enum StatisticKind;
    require(statistic_names(769).kinds.size() == 9 && statistic_names(772).kinds.size() == 9 &&
            statistic_names(769).custom.size() == 75 && statistic_names(772).custom.size() == 76 &&
            statistic_names(769).custom[21] == "minecraft:jump" &&
            statistic_names(772).custom[17] == "minecraft:happy_ghast_one_cm" &&
            statistic_names(772).custom[22] == "minecraft:jump" &&
            statistic_names(771).kinds.empty(), "registry order");
    Statistics saved;
    require(!saved.add(769, custom, "minecraft:happy_ghast_one_cm", 1) &&
            !saved.set(772, used, "minecraft:", 1) && !saved.set(772, used, "x:a", 1) &&
            !saved.set(772, custom, "minecraft:stone", 1) &&
            !saved.set(772, static_cast<StatisticKind>(9), "minecraft:stone", 1) &&
            !saved.add(772, custom, "minecraft:jump", -1) && saved.empty(), "no mutation on rejection");
    require(saved.set(772, custom, "minecraft:happy_ghast_one_cm", 0) &&
            saved.set(772, mined, "minecraft:stone", INT32_MAX - 1) &&
            saved.set(772, custom, "minecraft:play_time", -1) && saved.size() == 3 &&
            !saved.valid(769) && saved.valid(772), "explicit zero requires its release");
    auto working = saved;
    require(working.add(772, custom, "minecraft:play_time", 1) && working != saved &&
            working.group(custom).at("minecraft:play_time") == 0 &&
            saved.group(custom).at("minecraft:play_time") == -1 &&
            &working.group(mined) == &saved.group(mined), "clock isolates the modified category");
    require(working.add(772, mined, "minecraft:stone", 20) &&
            working.get(mined, "minecraft:stone") == INT32_MAX &&
            saved.get(mined, "minecraft:stone") == INT32_MAX - 1, "large counts saturate");
}

CIRCUIT_TEST("player statistics tag 142 accepts only a session departure and a death screen turn in v15") {
    constexpr PlayerKey key{47, 9};
    CommandQueue queue;
    require(!queue.admit(PlayerStatistic{}) &&
            !queue.admit(PlayerStatistic{key, static_cast<StatisticAction>(2)}), "new command input bounds");
    for (auto level : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end}) {
        for (auto value : {StatisticAction::leave, StatisticAction::death_screen}) {
            const TickInput input{1, {Command{3, PlayerStatistic{key, value}, level}}};
            auto bytes = encode_tick_input(input);
            require(bytes.size() == 39 && bytes.at(20) == std::byte{142} &&
                    bytes.back() == static_cast<std::byte>(value) &&
                    decode_tick_input(bytes) == input, "bounded statistic command");
            for (auto bad : {2, 253, 255}) {
                auto other = bytes;
                other.back() = static_cast<std::byte>(bad);
                require(!decode_tick_input(other), "invented events rejected");
            }
            bytes.pop_back();
            require(!decode_tick_input(bytes), "missing session action");
            bytes.at(20) = std::byte{117};
            const TickInput clock{1, {Command{3, PlayerFrozenTick{key}, level}}};
            require(encode_tick_input(clock) == bytes && decode_tick_input(bytes) == clock, "living turn unchanged");
            for (auto game : {"java-1.21.4", "java-1.21.8"}) {
                const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
                ReplayLog replay{game, std::string(portal_rules), 3, {input}, std::string(bundle.rules->block_registry)};
                require(decode_replay(encode_replay(replay).value()) == replay, "versioned replay");
                replay.rules_id = player_rules;
                require(!encode_replay(replay), "earlier rules cannot award statistics");
            }
        }
    }
}
CIRCUIT_TEST("the first blow against a note block has replay tag 312 in v15") {
    constexpr PlayerKey key{47, 9};
    CommandQueue queue;
    require(!queue.admit(PlayerHitBlock{}) && !queue.admit(PlayerHitBlock{key, {0, 5000, 0}}), "a player and a cell of the world");
    for (auto level : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end}) {
        const TickInput input{1, {Command{3, PlayerHitBlock{key, {4, -60, -9}}, level}}};
        auto bytes = encode_tick_input(input);
        require(decode_tick_input(bytes) == input, "the player and the block");
        for (auto game : {"java-1.21.4", "java-1.21.8"}) {
            const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
            ReplayLog replay{game, std::string(portal_rules), 3, {input}, std::string(bundle.rules->block_registry)};
            require(decode_replay(encode_replay(replay).value()) == replay, "versioned replay");
            replay.rules_id = player_rules;
            require(!encode_replay(replay), "earlier rules have no such blow");
        }
        bytes.pop_back();
        require(!decode_tick_input(bytes), "a cut position");
    }
}
} // namespace

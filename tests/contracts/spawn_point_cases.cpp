// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/contracts/trace.hpp>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("forced spawn inputs encode a target, signed coordinates and canonical yaw in the command level") {
    const SetPlayerSpawn body{{41, 108}, {-7, 350, 3}, -55.0f};
    const TickInput tick{42, {{2, body, DimensionId::the_nether}}};
    const auto bytes = encode_tick_input(tick);
    require(bytes.size() == 54 && bytes.at(20) == std::byte{79} &&
            decode_tick_input(bytes) == tick, "forced spawn extension");
    for (std::size_t n = 20; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "truncated spawn");
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
        ReplayLog log{release, std::string(portal_rules), 9, {tick}, std::string(b.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "both dimensions survive the log");
        require(supports_extensions(tick.commands, portal_rules), "the rules accept a forced spawn");
        for (auto rules : {identity_rules, player_rules}) {
            log.rules_id = rules;
            require(!encode_replay(log) && !supports_extensions(tick.commands, rules), "a legacy WAL cannot take this input");
        }
    }
}

CIRCUIT_TEST("personal spawn coordinates use command bounds and canonical angles before admission") {
    CommandQueue queue;
    SetPlayerSpawn s{{7, 19}, {-30'000'000, -20'000'000, 29'999'999}, -180};
    require(queue.admit(s).value() == 1, "inclusive low end");
    const auto reject = [&](SetPlayerSpawn value) {
        require(!queue.admit(value) && !encode_tick_input(TickInput{1, {{2, value}}}, {}), "reject invalid point");
    };
    reject({{}, s.position});
    for (auto angle : {-0.0f, -181.0f, 180.0f, std::numeric_limits<float>::infinity(),
                       std::numeric_limits<float>::quiet_NaN()}) reject({s.player, s.position, angle});
    for (BlockPos p : {BlockPos{30'000'000, 0, 0}, {0, 0, -30'000'001}, {0, 20'000'000, 0}, {0, -20'000'001, 0}})
        reject({s.player, p});
    require(!queue.admit(s, static_cast<DimensionId>(3)), "unknown dimension");
    require(queue.admit(SetPlayerSpawn{s.player, {0, 19'999'999, 0}, 179.5f}).value() == 2,
            "rejections do not advance admission");
}

CIRCUIT_TEST("block spawn feedback keeps both player key halves and the reason for staying awake") {
    static_assert(static_cast<unsigned>(TraceKind::player_spawn_block) == 40);
    const TraceRecord use{{21, Phase::commands, 2, 0}, TraceKind::player_spawn_block, {8, -60, 9},
                          4294967299, 4294967301, spawn_feedback::daylight | spawn_feedback::changed};
    require(describe(use) == "t=21 commands root=2 seq=0 player_spawn_block pos=(8,-60,9) a=4294967299 b=4294967301 c=3",
            "the recipient can see both outcomes");
}


CIRCUIT_TEST("leaving a bed has a separate replay input and requires an overworld player") {
    static_assert(static_cast<unsigned>(TraceKind::player_sleep) == 43);
    const TickInput tick{77, {{4, PlayerWake{{41, 108}}, DimensionId::overworld}}};
    const auto bytes = encode_tick_input(tick);
    require(bytes.size() == 38 && bytes.at(20) == std::byte{80} && decode_tick_input(bytes) == tick,
            "a wake request carries only the player key");
    for (std::size_t n = 20; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "wake requires both halves");
    require(!valid_player_extension(PlayerWake{}, DimensionId::overworld) &&
            !valid_player_extension(tick.commands.front().body, DimensionId::the_nether), "invalid wake inputs");
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
        ReplayLog log{release, std::string(portal_rules), 9, {tick}, std::string(b.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "a wake is replayable");
        log.rules_id = player_rules;
        require(!encode_replay(log) && !supports_extensions(tick.commands, player_rules), "legacy rule selection");
    }
}
} // namespace

// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("a world border moves linearly with real time and comes to rest at its target") {
    WorldBorder border;
    require(!border.moving() && border.size() == WorldBorder::widest && border.valid(), "the default border");
    border.rest(100);
    border.move(200, 10000);
    require(border.moving() && border.size() == 100 && border.left() == 10000, "from the present size");
    border.advance(2500);
    require(border.size() == 125 && border.left() == 7500 && border.valid(), "a quarter of the way");
    border.move(25, 1000);
    require(border.from == 125 && border.size() == 125, "a new move starts where the last one was");
    border.advance(1000);
    require(!border.moving() && border.size() == 25 && border.from == 25 && border.valid(), "at rest");
    border.move(25, 1000);
    require(!border.moving(), "no move to the same size");
}

CIRCUIT_TEST("the Nether divides the center of the border and keeps its diameter") {
    WorldBorder border;
    border.x = 80;
    border.z = -160;
    border.rest(21);
    require(edges(border, DimensionId::overworld) == BorderEdges{69.5, -170.5, 90.5, -149.5}, "overworld");
    require(edges(border, DimensionId::the_end) == edges(border, DimensionId::overworld), "End");
    const auto nether = edges(border, DimensionId::the_nether);
    require(nether == BorderEdges{-.5, -30.5, 20.5, -9.5}, "Nether");
    require(nether.contains(BlockPos{20, 0, -30}) && nether.contains(BlockPos{0, 0, -10}) &&
            !nether.contains(BlockPos{21, 0, -30}) && !nether.contains(BlockPos{-1, 0, -10}), "blocks by their corner");
    require(nether.distance(10, -20) == 10.5 && nether.distance(22.5, -20) == -2 && nether.distance(22.5, -34.5) == -4,
            "the nearest edge, or the farthest one beyond a corner");
}

CIRCUIT_TEST("border changes are overworld-only v15 inputs within the limits of the state") {
    WorldBorder state;
    state.x = -12.5;
    state.rest(50);
    state.move(80, 4000);
    state.advance(1);
    state.damage = 1.5;
    state.warning_seconds = 3;
    for (const auto& change : {WorldBorderChange{50}, WorldBorderChange{0, state}, WorldBorderChange{50, state}}) {
        TickInput input{1, {{1, change, DimensionId::overworld}}};
        auto bytes = encode_tick_input(input);
        require(bytes.at(20) == std::byte{255} && bytes.at(21) == std::byte{48} && bytes.at(22) == std::byte{1} &&
                decode_tick_input(bytes) == input, "tag 304");
        require(supports_extensions(input.commands, portal_rules, "java-1.21.4") &&
                supports_extensions(input.commands, portal_rules, "java-1.21.8") &&
                !supports_extensions(input.commands, player_rules, "java-1.21.8"), "rule set");
        for (std::size_t n = 0; n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "truncated change");
        input.commands.front().dimension = DimensionId::the_nether;
        require(encode_tick_input(input, {}) == std::unexpected(ErrorCode::malformed_record), "one border for all levels");
    }
    const auto refused = [&](auto edit) {
        auto bad = state;
        edit(bad);
        const TickInput input{1, {{1, WorldBorderChange{0, bad}, DimensionId::overworld}}};
        return encode_tick_input(input, {}) == std::unexpected(ErrorCode::malformed_record);
    };
    require(refused([](auto& b) { b.to = -1; }) && refused([](auto& b) { b.from = std::numeric_limits<double>::quiet_NaN(); }) &&
            refused([](auto& b) { b.x = 3e7; }) && refused([](auto& b) { b.elapsed = b.duration; }) &&
            refused([](auto& b) { b.duration = -1; }) && refused([](auto& b) { b.duration = b.elapsed = 0; }) &&
            refused([](auto& b) { b.damage = std::numeric_limits<double>::infinity(); }), "states no border has");
    for (const auto& empty : {WorldBorderChange{}, WorldBorderChange{-1, state}}) {
        const TickInput input{1, {{1, empty, DimensionId::overworld}}};
        require(encode_tick_input(input, {}) == std::unexpected(ErrorCode::malformed_record), "nothing to change");
    }
}
} // namespace

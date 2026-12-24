// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("a pick names rows, a hotbar slot and the stacks that the click saw") {
    const PlayerPick swap{{3, 9}, 4, 9, PlayerPick::none, {1, 3}, {2, 5}};
    const PlayerPick made{{3, 9}, 0, PlayerPick::none, 35, {1, 1}, {2, 5}};
    require(swap.valid() && made.valid(), "both forms");
    const auto broken = [](PlayerPick pick, auto change) {
        change(pick);
        return !pick.valid();
    };
    require(broken(swap, [](auto& p) { p.player = {}; }) && broken(swap, [](auto& p) { p.hotbar = 9; }) &&
            broken(swap, [](auto& p) { p.source = 36; }) && broken(swap, [](auto& p) { p.source = 8; }) &&
            broken(swap, [](auto& p) { p.stack = {}; }) && broken(swap, [](auto& p) { p.spare = 10; }) &&
            broken(made, [](auto& p) { p.old = {}; }), "nothing else");
    for (const auto& pick : {swap, made}) {
        const TickInput input{1, {{1, pick, DimensionId::the_nether}}};
        const auto bytes = encode_tick_input(input);
        require(bytes.at(20) == std::byte{255} && bytes.at(21) == std::byte{55} && bytes.at(22) == std::byte{1} &&
                decode_tick_input(bytes) == input, "tag 311");
        require(supports_extensions(input.commands, portal_rules, "java-1.21.4") &&
                !supports_extensions(input.commands, player_rules, "java-1.21.8"), "rule set");
        for (std::size_t n = 0; n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "truncated pick");
    }
}
} // namespace

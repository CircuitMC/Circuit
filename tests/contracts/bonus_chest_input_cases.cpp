// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <algorithm>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("bonus chest inspection tag 135 binds one reveal to its seed and dimension") {
    for (const auto dim : level_order) {
        TickInput input{1, {{1, ResolveLoot{{-13, 72, 5}, -57}, dim}}};
        const auto bytes = encode_tick_input(input);
        require(bytes.at(20) == std::byte{135} && decode_tick_input(bytes) == input, "signed seed and position");
        require(supports_extensions(input.commands, portal_rules) && !supports_extensions(input.commands, player_rules),
                "exclusive to v15");
        for (std::size_t length = 0; length < bytes.size(); ++length)
            require(!decode_tick_input(std::span(bytes).first(length)), "truncated inspection");
        require(!decode_tick_input(bytes, {}, false) && !decode_tick_input(bytes, {}, true, false) &&
                !decode_tick_input(bytes, {}, true, true, false) && !decode_tick_input(bytes, {}, true, true, true, false),
                "historical wire layouts");
        auto altered = bytes;
        altered.at(21) = std::byte{255};
        require(!decode_tick_input(altered), "unknown dimension");
        altered = bytes;
        std::fill(altered.end() - 8, altered.end(), std::byte{});
        input.commands.front().body = ResolveLoot{{-13, 72, 5}, 0};
        require(decode_tick_input(altered) == input, "a seal without a seed");
        CommandQueue queue;
        require(queue.admit(ResolveLoot{{}, 0}, dim).has_value() && queue.drain().size() == 1, "admitted as seen");
    }
}
} // namespace

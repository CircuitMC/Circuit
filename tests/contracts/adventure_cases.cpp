// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("adventure has its own replay tag and preserves old rejected player modes") {
    static_assert(circuit::survival_like(0) && circuit::survival_like(2));
    static_assert(!circuit::survival_like(1) && !circuit::survival_like(3));
    static_assert(!circuit::valid_player_mode(2, false) && circuit::valid_player_mode(2, true));
    static_assert(!circuit::valid_player_mode(4, true));
    TickInput tick{14, {{9, PlayerMode{{4, 3}, 2}}}};
    auto& body = circuit::contracts::get<PlayerMode>(tick.commands.front().body);
    auto bytes = encode_tick_input(tick);
    require(bytes.at(20) == std::byte{50} && decode_tick_input(bytes) == tick, "untouched legacy payload");
    require(supports_extensions(tick.commands, player_rules), "v14 accepts a stream containing this rejected input");
    body.adventure = true;
    bytes[20] = std::byte{82};
    require(encode_tick_input(tick) == bytes && decode_tick_input(bytes) == tick, "explicit adventure");
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
        ReplayLog log{release, std::string(portal_rules), 14, {tick}, std::string(b.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "both bundles");
        log.rules_id = player_rules;
        require(!encode_replay(log) && !supports_extensions(tick.commands, player_rules), "no v14 activation");
    }
    for (auto value : {0, 1, 3, 4, 255}) {
        bytes.back() = static_cast<std::byte>(value);
        body.mode = static_cast<std::uint8_t>(value);
        require(!decode_tick_input(bytes) && !supports_extensions(tick.commands, portal_rules), "reserved tag payload");
    }
    body.player = {};
    body.mode = 2;
    require(!supports_extensions(tick.commands, portal_rules), "no empty player");
}

CIRCUIT_TEST("a world default mode has a distinct global journal entry on both portal bundles") {
    for (std::uint8_t m = 0; m <= 3; ++m) {
        CommandQueue q;
        require(!q.admit(SetDefaultGameMode{m}, DimensionId::the_nether) &&
                !q.admit(SetDefaultGameMode{4}) && !q.admit(SetDefaultGameMode{255}), "reject before admission");
        require(q.admit(SetDefaultGameMode{m}) == 1, "valid default");
        TickInput tick{14, q.drain()};
        auto bytes = encode_tick_input(tick);
        require(bytes.size() == 23 && bytes.at(20) == std::byte{83} &&
                bytes.at(21) == std::byte{static_cast<std::uint8_t>(DimensionId::overworld)} && bytes.at(22) == std::byte{m} &&
                decode_tick_input(bytes) == tick, "exact world command");
        auto local = bytes;
        local[21] = std::byte{static_cast<std::uint8_t>(DimensionId::the_nether)};
        require(!decode_tick_input(local), "wrong dimension on disk");
        bytes.back() = std::byte{4};
        require(!decode_tick_input(bytes), "unknown default");
        bytes.pop_back();
        require(!decode_tick_input(bytes), "missing mode");
        for (auto release : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
            ReplayLog log{release, std::string(portal_rules), 14, {tick}, std::string(b.rules->block_registry)};
            require(decode_replay(encode_replay(log).value()) == log, "v15 only");
            log.rules_id = player_rules;
            require(!encode_replay(log) && !supports_extensions(tick.commands, player_rules), "v14 rejects the extension");
        }
        tick.commands[0].dimension = DimensionId::the_end;
        require(!supports_extensions(tick.commands, portal_rules), "no local default in the End");
    }
}

CIRCUIT_TEST("forced mode records are unambiguous and restricted to v15") {
    constexpr PlayerKey key{3, 5};
    for (std::uint8_t m = 0; m <= 3; ++m) {
        CommandQueue queue;
        require(!queue.admit(PlayerMode{key, m, true, true}) && !queue.admit(PlayerMode{key, 4, false, true}) &&
                !queue.admit(PlayerMode{{}, m, false, true}), "invalid override");
        queue.admit(PlayerMode{key, m, false, true}, DimensionId::the_end).value();
        TickInput tick{1, queue.drain()};
        auto bytes = encode_tick_input(tick);
        require(bytes.at(20) == std::byte{84} && decode_tick_input(bytes) == tick &&
                supports_extensions(tick.commands, portal_rules) && !supports_extensions(tick.commands, player_rules),
                "only tag 84 selects the override");
        bytes.back() = std::byte{4};
        require(!decode_tick_input(bytes), "invalid mode");
    }
}
} // namespace

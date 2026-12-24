// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("loot inputs preserve table order, address and distinct recipients under v15") {
    using enum LootGrant::Mode;
    const PlayerKey p{7, 4};
    CommandQueue queue;
    for (auto grant : {LootGrant{p, {"demo:a", "demo:a"}}, LootGrant{p, {"demo:a"}, give, {p, {9, 8}}},
                       LootGrant{p, {"demo:b"}, spawn, {}, {-4.5, 8, 0.25}},
                       LootGrant{p, {"demo:c"}, insert, {}, {9, 41, -31}}})
        require(queue.admit(grant).has_value(), "valid delivery");
    for (auto bad : {LootGrant{p, {}}, LootGrant{p, {"demo:INVALID"}}, LootGrant{p, {"demo:c"}, give, {}},
                     LootGrant{p, {"demo:c"}, give, {p, p}}, LootGrant{p, {"demo:a"}, reward, {p}},
                     LootGrant{p, {"demo:b", "demo:a"}, spawn}, LootGrant{p, {"demo:a"}, insert, {}, {30000000, 0, 0}}})
        require(!queue.admit(bad), "malformed loot input");
    TickInput tick{1, queue.drain()};
    const auto bytes = encode_tick_input(tick);
    require(bytes.at(20) == std::byte{143} && decode_tick_input(bytes) == tick, "replay identity");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "reject truncation");
    require(supports_extensions(tick.commands, portal_rules) && !supports_extensions(tick.commands, player_rules),
            "versioned command");
}

void verify(CommandBody body, std::byte tag) {
    CommandQueue queue;
    require(!queue.admit(body, static_cast<DimensionId>(255)) && queue.admit(body) == 1, "dimension");
    TickInput tick{1, queue.drain()};
    auto bytes = encode_tick_input(tick);
    require(bytes.at(20) == tag && decode_tick_input(bytes) == tick, "dedicated input tag");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "no truncated input");
    bytes.back() = std::byte{2};
    require(!decode_tick_input(bytes), "strict pose boolean");
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        ReplayLog log{id, std::string(portal_rules), 0, {tick}, std::string(b.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "both releases");
        log.rules_id = player_rules;
        require(!encode_replay(log) && !supports_extensions(tick.commands, player_rules), "no legacy extension");
    }
}

CIRCUIT_TEST("one give input identifies a recipient, unit stack, total quantity, launch stream and pose") {
    const PlayerKey p{46, 99};
    CommandQueue q;
    for (auto bad : {PlayerGive{{}, {1, 1}, 1}, PlayerGive{p, {}, 1}, PlayerGive{p, {1, 2}, 2},
                     PlayerGive{p, {1, 1}, 0}, PlayerGive{p, {1, 1}, 9901}})
        require(!q.admit(bad), "invalid grant");
    verify(PlayerGive{p, {1, 1, 7}, 9900, UINT64_MAX, true}, std::byte{87});
}

CIRCUIT_TEST("an animal strike input retains the durable target, charge and sprint flag") {
    const PlayerKey p{5, 6};
    CommandQueue q;
    for (auto bad : {PlayerAttackAnimal{{}, {1}}, PlayerAttackAnimal{p, {}},
                     PlayerAttackAnimal{p, {UINT64_MAX}}, PlayerAttackAnimal{p, {2}, -1}})
        require(!q.admit(bad), "invalid attack");
    verify(PlayerAttackAnimal{p, {UINT64_MAX - 1}, INT32_MAX, true}, std::byte{88});
}
} // namespace

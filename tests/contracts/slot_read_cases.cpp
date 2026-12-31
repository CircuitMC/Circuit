// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

constexpr PlayerKey alice{3, 9}, bob{4, 8};

void round_trip(const CommandBody& body, unsigned tag, bool older) {
    const TickInput input{1, {{1, body, DimensionId::the_nether}}};
    const auto bytes = encode_tick_input(input);
    require(bytes.at(20) == std::byte{255} && bytes.at(21) == static_cast<std::byte>(tag & 255) &&
            bytes.at(22) == static_cast<std::byte>(tag >> 8) && decode_tick_input(bytes) == input, "tag " + std::to_string(tag));
    require(supports_extensions(input.commands, portal_rules, "java-1.21.8") &&
            supports_extensions(input.commands, portal_rules, "java-1.21.4") == older &&
            !supports_extensions(input.commands, player_rules, "java-1.21.8"), "rule set");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "truncated");
}

CIRCUIT_TEST("a guarded slot write names the stack it was computed from") {
    const SlotRead seen{bob, 40, {7, 5}};
    SetPlayerSlot body{alice, 36, {7, 3}, false, false, true, seen}, ender{alice, 80, {}, false, true, true, seen},
        extra{alice, 106, {}, true, false, true, SlotRead{alice, 106, {8, 1, 4}}}, plain{alice, 36, {}, false, false, true};
    round_trip(body, 315, true);
    round_trip(ender, 315, true);
    round_trip(extra, 315, false);
    round_trip(plain, 315, true);
    plain.slot = player_slots; // the cursor, for /clear
    round_trip(plain, 315, true);
    round_trip(InsertItem{{1, 2, 3}, 4, {7, 5}, true, seen}, 316, true);
    StoredPlacement job{{1, 2, 3}, {1, 2, 3}, 0, false, {}, {}};
    job.return_only = true;
    job.operation = SetActorItem{{{EntityId{4}, 1, 2, DimensionId::overworld}}, 98, {7, 5}};
    job.read = seen;
    round_trip(job, 317, true);

    const auto broken = [](auto body, auto change) {
        change(body);
        return !valid_player_extension(body, DimensionId::overworld);
    };
    require(broken(body, [](auto& b) { b.guarded = false; }) && broken(body, [](auto& b) { b.player = {}; }) &&
            broken(body, [](auto& b) { b.slot = 47; }) && broken(body, [](auto& b) { b.slot = 80; }) &&
            broken(body, [](auto& b) { b.slot = 106; }) && broken(ender, [](auto& b) { b.ender = false; }) &&
            broken(extra, [](auto& b) { b.slot = 108; }) && broken(body, [](auto& b) { b.stack = {7, 0}; }) &&
            broken(body, [](auto& b) { b.read->player = {}; }) && broken(body, [](auto& b) { b.read->slot = 50; }) &&
            broken(body, [](auto& b) { b.read->stack = {0, 3}; }), "nothing else");
    require(broken(InsertItem{{}, 4, {7, 5}, true, seen}, [](auto& b) { b.replace = false; }) &&
            broken(job, [](auto& b) { b.operation.reset(); }), "only an assignment has a read");
}

CIRCUIT_TEST("a read still holds after wear and no other change") {
    const SlotRead seen{alice, 6, {8, 1, 4}}, nothing{alice, 6, {}};
    require(seen.still({8, 1, 4}) && seen.still({8, 1, 9}) && nothing.still({}), "worn");
    require(!seen.still({8, 2, 4}) && !seen.still({9, 1, 4}) && !seen.still({}) && !nothing.still({8, 1}), "changed");
}
} // namespace

// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("resolved consumption uses tag 100 only in v15 and retains tags 42 and 57 byte for byte") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
        const std::uint16_t type = bundle.protocol == 769 ? 21 : 20;
        const auto patch = ComponentPatch::make(bundle.protocol, {}, {type}, {});
        const ConsumeItem use{{41, 77}, offhand_slot, {12, 2, 0, patch}, false, {0.5, 70.25, -2.0}, false, true};
        CommandQueue queue;
        auto invalid = use;
        invalid.with_components = true;
        require(!queue.admit(invalid) && !encode_tick_input({1, {{1, invalid}}}, {}), "conflicting variants");
        invalid = use;
        invalid.slot = 35;
        require(!queue.admit(invalid), "no consumption outside a hand");
        invalid = use;
        invalid.eye.y = std::numeric_limits<double>::infinity();
        require(!queue.admit(invalid), "the item drop needs a finite position");
        invalid = use;
        invalid.stack.components = {};
        require(!queue.admit(invalid), "plain stacks use a historical tag");
        require(queue.admit(use, DimensionId::the_end) == 1, "only the valid input took an admission");
        const TickInput frame{1, queue.drain()};
        auto bytes = encode_tick_input(frame);
        require(bytes.at(20) == std::byte{100} && decode_tick_input(bytes) == frame, "dimension and stack fields");
        for (std::size_t n = 0; n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "truncated stack");
        const auto other = bundle.protocol == 769 ? "java-1.21.8" : "java-1.21.4";
        require(!supports_extensions(frame.commands, portal_rules, other), "wrong component registry");
        ReplayLog log{release, std::string(portal_rules), 1, {frame}, std::string(bundle.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "resolved consumption replays in its own release");
        log.rules_id = player_rules;
        require(!supports_extensions(frame.commands, player_rules) && !encode_replay(log), "no earlier histories");
        for (auto tag : {42, 57}) {
            auto old = frame;
            auto& body = circuit::contracts::get<ConsumeItem>(old.commands.front().body);
            body.resolved = false;
            body.with_components = tag == 57;
            bytes[20] = static_cast<std::byte>(tag);
            require(encode_tick_input(old) == bytes && decode_tick_input(bytes) == old, "unchanged historical layout");
        }
    }
}
} // namespace

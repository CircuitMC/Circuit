// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/bundle_use.hpp>
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("bundle menu and hand records keep ordinary clicks and drops byte stable") {
    const PlayerKey player{1, 0};
    const auto check = [](auto body, int old_tag, int new_tag, std::size_t size) {
        const auto input = [](auto command) { return TickInput{1, {{1, command}}}; };
        auto fixed = std::vector<std::byte>(size);
        fixed[0] = fixed[8] = fixed[12] = fixed[22] = std::byte{1};
        fixed[20] = static_cast<std::byte>(old_tag);
        fixed[old_tag == 13 ? 39 : 38] = std::byte{36};
        fixed[old_tag == 13 ? 41 : 39] = std::byte{1};
        require(encode_tick_input(input(body)) == fixed && decode_tick_input(fixed) == input(body), "ordinary record");
        for (int index : {0, 1, 255}) {
            body.bundle_index = index;
            const auto tick = input(body);
            auto bytes = fixed;
            bytes[20] = static_cast<std::byte>(new_tag);
            bytes.push_back(static_cast<std::byte>(index));
            require(encode_tick_input(tick) == bytes && decode_tick_input(bytes) == tick, "one extra byte");
            require(!decode_tick_input(bytes, {}, true, true, true, false), "no historical downgrade");
            require(!decode_tick_input(std::span(bytes).first(bytes.size() - 1)), "index required");
            for (auto id : {"java-1.21.4", "java-1.21.8"}) {
                for (auto rules : {player_rules, portal_rules}) {
                    const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
                    ReplayLog log{id, std::string(rules), 23, {tick}, std::string(bundle.rules->block_registry)};
                    const auto encoded = encode_replay(log);
                    if (rules == portal_rules) require(encoded && decode_replay(*encoded) == log, "accepted on v15");
                    else require(!encoded && !check_replay_rules(log, bundle), "earlier rules refuse the selection");
                }
            }
        }
        for (int bad : {-2, 256}) {
            body.bundle_index = bad;
            require(!encode_tick_input(input(body), {}), "index cannot wrap");
        }
    };
    ContainerClick click{player, {}, 36, 1, 0, false, {}, {}};
    DropItem drop{player, 36, true, {}, {}};
    check(click, 13, 101, 92);
    check(drop, 12, 102, 88);
    click.bundle_index = drop.bundle_index = 1;
    click.button = 0;
    drop.whole_stack = false;
    require(!valid_player_extension(click, {}) && !valid_player_extension(drop, {}), "only explicit extractions");
    click.button = 1;
    drop.whole_stack = true;
    click.slot = -999;
    drop.slot = 35;
    require(!valid_player_extension(click, {}) && !valid_player_extension(drop, {}), "must identify the real slot");
}

CIRCUIT_TEST("bundle feedback distinguishes insertion, failure, extraction and hand drops") {
    static_assert(static_cast<unsigned>(TraceKind::bundle_use) == 95);
    for (auto action : {BundleUse::insert, BundleUse::failed, BundleUse::extract, BundleUse::drop}) {
        TraceRecord event{{23, Phase::commands, 1, 4}, TraceKind::bundle_use, {-2, 64, 9}, 1, 2, static_cast<unsigned>(action)};
        require(bundle_use_data(event) == action && describe(event).find("bundle_use") != std::string::npos, "operation");
        event.c |= 1ull << 32;
        require(!bundle_use_data(event), "no extra bits");
        event.kind = TraceKind::cake_use;
        event.c = static_cast<unsigned>(action);
        require(!bundle_use_data(event), "different event");
    }
}
} // namespace

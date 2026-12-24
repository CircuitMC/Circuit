// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/fishing.hpp>
#include <circuit/contracts/version.hpp>
#include <algorithm>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("fishing records carry a hand and aim without changing the splash layout") {
    constexpr PlayerKey who{1, 73};
    for (auto world : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end}) {
        for (auto slot : {hotbar_first, offhand_slot}) {
            const TickInput use{1, {Command{1, PlayerFishing{who, slot, -90, 45, UINT64_MAX}, world}}};
            auto bytes = encode_tick_input(use);
            require(bytes.size() == 55 && bytes.at(20) == std::byte{123} && bytes.at(38) == std::byte{slot} &&
                    decode_tick_input(bytes) == use, "slot and rotation round trip");
            for (std::size_t n = 0; n < bytes.size(); ++n)
                require(!decode_tick_input(std::span(bytes).first(n)), "truncated cast");
            for (auto game : {"java-1.21.4", "java-1.21.8"}) {
                const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
                ReplayLog log{game, std::string(portal_rules), 45, {use}, std::string(b.rules->block_registry)};
                require(decode_replay(encode_replay(log).value()) == log, "current fishing replay");
                log.rules_id = player_rules;
                require(!encode_replay(log), "old rules reject the use");
            }
            bytes.at(20) = std::byte{192};
            const TickInput wind{1, {Command{1, PlayerWindCharge{who, slot, -90, 45, UINT64_MAX}, world}}};
            require(encode_tick_input(wind) == bytes && decode_tick_input(bytes) == wind, "wind charge aim and stream");
            require(!supports_extensions(wind.commands, player_rules), "wind charges require v15");
            for (std::size_t n = 0; n < bytes.size(); ++n)
                require(!decode_tick_input(std::span(bytes).first(n)), "truncated wind charge");
            bytes.at(20) = std::byte{200};
            const TickInput mist{1, {Command{1, PlayerLingering{who, slot, -90, 45, UINT64_MAX}, world}}};
            require(encode_tick_input(mist) == bytes && decode_tick_input(bytes) == mist &&
                    !supports_extensions(mist.commands, player_rules), "independent lingering hand and aim");
            for (std::size_t n = 0; n < bytes.size(); ++n)
                require(!decode_tick_input(std::span(bytes).first(n)), "truncated lingering throw");
            bytes.at(20) = std::byte{97};
            const TickInput old{1, {Command{1, PlayerSplash{who, slot, -90, 45, UINT64_MAX}, world}}};
            require(encode_tick_input(old) == bytes && decode_tick_input(bytes) == old, "old splash remains distinct");
            bytes.at(20) = std::byte{123};
            bytes.at(38) = std::byte{35};
            require(!decode_tick_input(bytes), "storage slot");
            bytes.at(38) = std::byte{slot};
            std::fill(bytes.begin() + 22, bytes.begin() + 38, std::byte{});
            require(!decode_tick_input(bytes), "empty identity");
        }
    }
    auto bad = PlayerFishing{who, hotbar_first, 0, 91, 1};
    require(!valid_player_extension(bad, DimensionId::overworld), "unreachable pitch");
    bad.pitch = 0;
    bad.yaw = std::numeric_limits<float>::quiet_NaN();
    require(!valid_player_extension(bad, DimensionId::overworld), "nonfinite aim");
}

CIRCUIT_TEST("fishing feedback identifies one bite, one hook and one finite point") {
    const Vec3 spot{.5, -.109, 1.375};
    const auto pitch = std::bit_cast<std::uint32_t>(1.f);
    const TraceRecord bite{{4, Phase::entities, 8, 3}, TraceKind::fishing_bite, block_of(spot), 8,
                           (4ULL << 32) | 11, pitch};
    TraceRecord point{{4, Phase::entities, 8, 4}, TraceKind::fishing_particles, bite.pos,
                      double_bits(spot.x), double_bits(spot.y), double_bits(spot.z)};
    require(fishing_event::particles(bite, point) == spot, "unrounded negative coordinate");
    ++point.key.seq;
    require(!fishing_event::particles(bite, point), "not adjacent");
    --point.key.seq;
    ++point.key.root;
    require(!fishing_event::particles(bite, point), "foreign hook");
    --point.key.root;
    point.b = double_bits(std::numeric_limits<double>::quiet_NaN());
    require(!fishing_event::particles(bite, point), "invalid position");
    point.b = double_bits(-.8);
    require(!fishing_event::particles(bite, point), "different sound position");
    TraceRecord entry{bite.key, TraceKind::fishing_splash, bite.pos, 8,
                      (std::uint64_t{pitch} << 32) | pitch, contact_position::encode(1, spot)};
    require(fishing_event::sound(entry), "separate water contact");
    entry.c |= 256;
    require(!fishing_event::sound(entry), "reserved water contact bits");
}

CIRCUIT_TEST("fishing impulse cannot borrow an identity or motion from another input") {
    using enum TraceKind;
    TraceRecord pull{{5, Phase::commands, 3, 1}, fishing_pull, {}, 8};
    std::array group{pull, TraceRecord{{5, Phase::commands, 3, 2}, entity_removed, {}, 8},
                     TraceRecord{{5, Phase::commands, 3, 3}, fishing_reel, {}, 8, 0, std::bit_cast<std::uint32_t>(.4f)},
                     TraceRecord{{5, Phase::commands, 3, 4}, fishing_pull_entity, {}, 8, 7},
                     TraceRecord{{5, Phase::commands, 3, 5}, fishing_impulse, {}, double_bits(.1), 0, double_bits(-.2)}};
    require(fishing_event::impulse(group) == Vec3{.1, 0, -.2}, "one complete group");
    require(!fishing_event::impulse(std::span{group}.first(4)), "missing vector");
    group.front().b = 5;
    require(!fishing_event::impulse(group), "player pull");
    group.front().b = 0;
    ++group[3].a;
    require(!fishing_event::impulse(group), "foreign hook");
    --group[3].a;
    ++group.back().key.root;
    require(!fishing_event::impulse(group), "foreign motion");
    --group.back().key.root;
    group.back().a = double_bits(std::numeric_limits<double>::infinity());
    require(!fishing_event::impulse(group), "nonfinite motion");
}
} // namespace

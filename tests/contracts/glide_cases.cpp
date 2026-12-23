// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/trace.hpp>
#include <circuit/contracts/version.hpp>
#include <algorithm>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("glide requests and air boosts keep distinct hand and clock records in v15") {
    static_assert(static_cast<unsigned>(TraceKind::player_glide) == 135);
    constexpr PlayerKey key{45, 181};
    CommandQueue queue;
    require(!queue.admit(PlayerGlide{}) && !queue.admit(PlayerBoost{{}, hotbar_first, 0}), "actor required");
    require(!queue.admit(PlayerGlide{key}, static_cast<DimensionId>(254)), "no unknown dimension");
    require(!queue.admit(PlayerBoost{key, hotbar_first - 1, 11}) &&
            !queue.admit(PlayerBoost{key, offhand_slot + 1, 0}), "hand slot required");
    require(queue.admit(PlayerGlide{key}, DimensionId::overworld) == 1, "admit glide");
    TickInput start{1, queue.drain()};
    auto bytes = encode_tick_input(start);
    require(bytes.size() == 38 && bytes.at(20) == std::byte{118} && decode_tick_input(bytes) == start, "glide wire");
    auto frozen = bytes;
    frozen.at(20) = std::byte{117};
    const TickInput old{1, {Command{1, PlayerFrozenTick{key}, DimensionId::overworld}}};
    require(encode_tick_input(old) == frozen && decode_tick_input(frozen) == old, "old clock wire unchanged");
    std::fill(bytes.begin() + 22, bytes.end(), std::byte{});
    require(!decode_tick_input(bytes), "missing glide identity");
    for (auto level : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end}) {
        const TickInput boost{2, {Command{2, PlayerBoost{key, offhand_slot, UINT64_MAX}, level}}};
        auto wire = encode_tick_input(boost);
        require(wire.size() == 47 && wire.at(20) == std::byte{119} && wire.at(38) == std::byte{offhand_slot} &&
                decode_tick_input(wire) == boost, "boost wire");
        for (std::size_t n = 0; n < wire.size(); ++n)
            require(!decode_tick_input(std::span(wire).first(n)), "truncated boost");
        wire.at(38) = std::byte{4};
        require(!decode_tick_input(wire), "invalid hand at decode");
        for (auto game : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
            ReplayLog log{game, std::string(portal_rules), 9, {start, boost}, std::string(b.rules->block_registry)};
            require(decode_replay(encode_replay(log).value()) == log, "both commands replay in order");
            log.rules_id = player_rules;
            require(!encode_replay(log), "legacy glide must fail");
            log.ticks.erase(log.ticks.begin());
            require(!encode_replay(log), "legacy boost must fail");
        }
    }
}
} // namespace

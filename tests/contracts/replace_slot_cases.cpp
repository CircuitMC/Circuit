// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <array>
#include <stdexcept>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("container replacement changes only the tag of a direct slot insertion") {
    const InsertItem add{{-5, -60, 7}, 26, {1, 4, 7}};
    TickInput tick{5, {{12, add, DimensionId::the_nether}}};
    constexpr std::array<unsigned char, 44> golden{
        5,0,0,0,0,0,0,0, 1,0,0,0, 12,0,0,0,0,0,0,0, 2,1,
        251,255,255,255, 196,255,255,255, 7,0,0,0, 26, 1,0,4,7,0, 0,0,0,0
    };
    auto expected = std::as_bytes(std::span(golden));
    auto bytes = encode_tick_input(tick);
    require(std::ranges::equal(bytes, expected) && decode_tick_input(bytes, {}, true, true, true, false) == tick,
            "tag 2 remains a non-player input with the original payload");
    require(supports_extensions(tick.commands, player_rules), "direct additions keep their rule set");
    circuit::contracts::get<InsertItem>(tick.commands.front().body).replace = true;
    bytes[20] = std::byte{89};
    require(encode_tick_input(tick) == bytes && encode_tick_input(tick, {}) == bytes &&
            decode_tick_input(bytes) == tick, "tag 89 reuses the complete stack representation");
    for (std::size_t i = 0; i < bytes.size(); ++i)
        require(!decode_tick_input(std::span(bytes).first(i)), "no truncated command");
    require(!decode_tick_input(bytes, {}, false) && !decode_tick_input(bytes, {}, true, false) &&
            !decode_tick_input(bytes, {}, true, true, false) && !decode_tick_input(bytes, {}, true, true, true, false),
            "no replacement in earlier log encodings");
    require(!supports_extensions(tick.commands, player_rules), "player histories before v15 cannot execute replacement");
    require(supports_extensions(tick.commands, portal_rules), "v15 supports slot assignment");
    ReplayLimits limits;
    limits.max_bytes = bytes.size() - 1;
    require(!encode_tick_input(tick, limits) && !decode_tick_input(bytes, limits), "both paths enforce the size limit");
    for (const auto index : {21, 34, 37}) {
        auto invalid = bytes;
        invalid[index] = std::byte{255};
        require(!decode_tick_input(invalid), "dimension, slot and count bounds");
    }
}

CIRCUIT_TEST("slot assignment carries cleared and component stacks only in current player replays") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto patch = ComponentPatch::make(bundle.protocol, {}, {1}, {});
        const InsertItem set{{-5, -60, 7}, 0, {1, 1, 7, patch}, true}, clear{{-5,-60,7}, 1, {}, true};
        CommandQueue queue;
        for (auto bad : {InsertItem{{}, 27, {}, true}, InsertItem{{}, 0, {1,100}, true},
                         InsertItem{{}, 0, {1,0}, true}, InsertItem{{}, 0, {0,1}, true},
                         InsertItem{{}, 0, {0,0,1}, true}, InsertItem{{}, 0, {0,0,0,patch}, true},
                         InsertItem{{world_border,0,0}, 0, {}, true}}) {
            const TickInput tick{1, {{1,bad}}};
            require(!queue.admit(bad) && !encode_tick_input(tick, {}), "invalid assignment");
            bool threw{};
            try { (void)encode_tick_input(tick); }
            catch (const std::invalid_argument&) { threw = true; }
            require(threw, "the direct encoder rejects malformed replacements");
        }
        require(!queue.admit(set, static_cast<DimensionId>(255)) &&
                queue.admit(set) == 1 && queue.admit(clear) == 2, "invalid input consumes no admission");
        ReplayLog log{id, std::string(portal_rules), 0, {{8,queue.drain()}}, std::string(bundle.rules->block_registry)};
        const auto bytes = encode_replay(log).value();
        require(decode_replay(bytes) == log, "v15 round trip");
        log.rules_id = player_rules;
        require(!encode_replay(log), "no v14 encoding");
        for (auto& command : log.ticks.front().commands) circuit::contracts::get<InsertItem>(command.body).replace = false;
        auto old = encode_replay(log).value();
        require(decode_replay(old) == log, "historical structural checks are unchanged");
        constexpr std::size_t last_record = 32;
        require(old[old.size() - last_record + 8] == std::byte{2}, "the final record is tag 2");
        old[old.size() - last_record + 8] = std::byte{89};
        require(!decode_replay(old), "no v14 decoding of a replacement with a valid body");
    }
}
} // namespace

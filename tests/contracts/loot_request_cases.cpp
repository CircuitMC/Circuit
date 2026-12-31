// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;
constexpr auto level = DimensionId::the_nether;

std::vector<std::byte> round_trip(const StoredPlacement& body) {
    TickInput tick{1, {{7, body, level}}};
    auto bytes = encode_tick_input(tick);
    require(bytes.at(20) == std::byte{255} && bytes.at(21) == std::byte{69} && bytes.at(22) == std::byte{1} &&
            decode_tick_input(bytes) == tick, "loot tag 325");
    require(12 + encoded_size(body, level) == bytes.size() && encode_tick_input(tick, {bytes.size()}) == bytes &&
            encode_tick_input(tick, {bytes.size() - 1}) == std::unexpected(ErrorCode::record_too_large), "exact budget");
    require(!supports_extensions(tick.commands, player_rules) && !decode_tick_input(bytes, {}, true, true, true, false),
            "only v15");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "no truncated request");
    for (const auto offset : {21, 36, 37}) {
        auto broken = bytes;
        broken.at(offset) = std::byte{254};
        require(decode_tick_input(broken) == std::unexpected(ErrorCode::malformed_record), "unknown tag, flag or source");
    }
    return bytes;
}

CIRCUIT_TEST("loot mine journals a block and a release-specific tool before its stores") {
    StoredPlacement body{};
    body.from = body.to = {-3, 9, 4};
    body.stores = {{true, std::vector<ScoreKey>{{"s", "ok"}}}, {false, StorePath{"demo:s", "n", StoreNumber::int_, 1}}};
    auto& grant = body.loot.emplace();
    grant.mode = LootGrant::Mode::spawn;
    grant.destination = {-1.5, 70, 0.25};
    grant.mine = LootGrant::Mine{{2, -60, 3}, {9, 1, 3}};
    auto bytes = round_trip(body);
    bytes.at(50) = std::byte{4};
    require(!decode_tick_input(bytes), "unknown tool");
    for (int protocol : {769, 772}) {
        grant.mine->tool.components = ComponentPatch::make(protocol, {}, {1}, {});
        round_trip(body);
        require(supports_extension({1, body, level}, portal_rules, "java-1.21.4") == (protocol == 769) &&
                supports_extension({1, body, level}, portal_rules, "java-1.21.8") == (protocol == 772), "tool version");
    }
    grant.tables = {"lab:duplicate"};
    require(!body.valid(level), "one source");
    grant.tables.clear();
    grant.mine->tool = {};
    require(!body.valid(level), "explicit stack");
}

CIRCUIT_TEST("loot replacement keeps selector order and distinguishes a missing count from zero") {
    StoredPlacement body{};
    body.return_only = true;
    auto& grant = body.loot.emplace();
    grant.mode = LootGrant::Mode::replace_entity;
    grant.tables = {"minecraft:blocks/dirt"};
    auto& slots = grant.slots.emplace();
    slots.first = 98;
    slots.targets = {{EntityId{9}, 1, 2, level}, {EntityId{4}, 3, 4, level}};
    const auto omitted = round_trip(body);
    slots.count = 0;
    require(round_trip(body).size() == omitted.size() + 4, "explicit zero");
    slots.count = 5;
    grant.executor = BoundActor{{}, 6, 9, level};
    require(body.work() == 10 && decode_tick_input(encode_tick_input({1, {{1, body, level}}})) ==
            TickInput{1, {{1, body, level}}}, "bound executor and target budget");
    require(!grant.valid(), "no extension to tag 143");
    slots.count = UINT32_MAX;
    require(!body.valid(level), "bounded work");
    slots.count.reset();
    slots.targets.back().id = slots.targets.front().id;
    require(!body.valid(level), "duplicate runtime id");
    slots.targets.back() = slots.targets.front();
    slots.targets.back().id = EntityId{11};
    require(!body.valid(level), "duplicate identity");
}
} // namespace

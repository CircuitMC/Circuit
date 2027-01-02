// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/world_operation.hpp>
#include <cmath>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

BoundActor pig(std::uint64_t n) { return {EntityId{n}, 7, n, DimensionId::overworld}; }
BoundActor user() { return {{}, 1, 2, DimensionId::the_nether}; }

std::vector<WorldOperation> samples() {
    const std::array<std::uint32_t, 3> states{1, 9, 27000};
    CloneAction copy{DimensionId::the_nether, DimensionId::overworld, {1, 2, 3}, {4, 5, 6}, {-7, 8, -9},
                     CloneAction::Mask::filtered, CloneAction::Mode::move, true, *StateFilter::of(states)};
    return {EditTags{true, "a.b+c", {pig(4), user()}}, RideAction{user(), pig(4)},
            DamageAction{pig(4), 2.5f, "minecraft:in_fire", Vec3{1, -0.0, 3}},
            EnchantAction{"minecraft:sharpness", 5, {user()}}, copy,
            FillBiome{{1, 2, 3}, {4, 5, 6}, "minecraft:desert", true, {"minecraft:plains"}},
            SpreadPlayers{.5f, -99.5f, 0, 1, 70, true, {pig(1), pig(2)}},
            RandomAction{RandomAction::Kind::reset, 0, 0, "circuit:a", RandomAction::Seed{-7, false, true}},
            ScheduleFunction{"t:say", true, 20, true}, ClearSchedule{"t:say", false},
            MoveActors{Vec3{1.5, -60, -2.5}, {pig(4), pig(5)}, {{-90, 45}, {0, -90}}},
            FillBlocks{{1, 2, 3}, {4, 5, 6}, 9, FillBlocks::Mode::hollow, false, false, true, *StateFilter::of(states)},
            RunCommand{"function d:me", {7, 8}},
            SummonData{"minecraft:pig", {1.5, 60, -2.5}, std::string("\x0a\0", 2)},
            SetActorItem{{pig(4), pig(5)}, 98, {5, 3, 1}},
            SetAttribute{user(), AttributeKey::scale, SetAttribute::Write::modifier_add, -0.5, "ev:x",
                         AttributeOperation::add_multiplied_total},
            ClientLoading{{7, 8}, 60}, DifficultyLock{true},
            EditEntity{pig(4), std::string("\x0a\x01\x00\x06Silent\x01\x00", 12), {"CustomName", "Tags"}, 2},
            // A second form of the eleventh.
            MoveActors{Vec3{1.5, 60, -2.5}, {pig(4)}, {}, DimensionId::the_nether}};
}

StoredPlacement framed(WorldOperation op) {
    StoredPlacement body;
    body.from = body.to = {1, 2, 3};
    body.operation = std::move(op);
    body.stores.push_back({false, std::vector<ScoreKey>{{"A", "B"}}});
    return body;
}

CIRCUIT_TEST("world operations keep their published ids and read back exactly") {
    const auto all = samples();
    require(all.size() == 20, "one sample per published id, and a second MoveActors");
    for (std::size_t i = 0; i < all.size(); ++i) {
        std::vector<std::byte> bytes;
        write_operation(bytes, all[i]);
        const auto id = i < 19 ? i + 1 : std::size_t{11};
        require(bytes.front() == static_cast<std::byte>(id) && operation_id(all[i]) == static_cast<WorldOperationId>(id),
                "operation ids are fixed");
        std::size_t used{};
        const auto size = bytes.size();
        bytes.push_back(std::byte{77});
        require(read_operation(bytes, used) == all[i] && used == size, "exact payload and its length");
        for (std::size_t n = 0; n < size; ++n)
            require(!read_operation(std::span(bytes).first(n), used), "truncated payload");
    }
    for (const auto id : {0, 11, 16, 20, 200, 255}) {
        const std::vector<std::byte> bytes(64, static_cast<std::byte>(id));
        std::size_t used{};
        require(!read_operation(bytes, used), "unknown operation id");
    }
}

CIRCUIT_TEST("replay tag 303 carries every operation with its stores and only the current rules accept it") {
    TickInput input{1, {}};
    std::uint64_t admission{};
    for (auto& op : samples()) input.commands.push_back({++admission, framed(std::move(op))});
    const auto bytes = encode_tick_input(input);
    require(bytes[20] == std::byte{255} && bytes[21] == std::byte{0x2F} && bytes[22] == std::byte{1}, "tag 303");
    require(decode_tick_input(bytes) == input, "exact record");
    for (std::size_t size = 0; size < bytes.size(); ++size)
        require(!decode_tick_input(std::span(bytes).first(size)), "incomplete operation");
    require(supports_extensions(input.commands, portal_rules), "current rules");
    for (const auto old : {player_rules, identity_rules})
        require(!supports_extensions(input.commands, old), "old rules reject the tag");
    CommandQueue queue;
    for (const auto& command : input.commands) require(bool(queue.admit(command.body, command.dimension)), "admitted");
}

CIRCUIT_TEST("replay tag 326 carries attribute writes and no other operation") {
    using Write = SetAttribute::Write;
    for (const auto& op : {SetAttribute{user(), AttributeKey::max_health, Write::base_set, -1e300},
                           SetAttribute{pig(4), AttributeKey::waypoint_receive_range, Write::base_reset},
                           SetAttribute{user(), AttributeKey::armor, Write::modifier_add, -0.0, "minecraft:a/b",
                                        AttributeOperation::add_multiplied_base},
                           SetAttribute{user(), AttributeKey::armor, Write::modifier_remove, 0, "minecraft:a/b"}}) {
        const TickInput input{1, {{1, framed(op)}}};
        auto bytes = encode_tick_input(input);
        require(bytes[20] == std::byte{255} && bytes[21] == std::byte{0x46} && bytes[22] == std::byte{1}, "tag 326");
        require(decode_tick_input(bytes) == input, "exact record");
        for (std::size_t size = 0; size < bytes.size(); ++size)
            require(!decode_tick_input(std::span(bytes).first(size)), "incomplete write");
        bytes[21] = std::byte{0x2F};
        require(!decode_tick_input(bytes), "tag 303 refuses it");
    }
    auto other = encode_tick_input({1, {{1, framed(ClearSchedule{"t:say", false})}}});
    other[21] = std::byte{0x46};
    require(!decode_tick_input(other), "tag 326 takes nothing else");
}

CIRCUIT_TEST("an operation at each limit is admitted and readable, one past it is refused") {
    const auto check = [](WorldOperation op, bool accepted) {
        const auto body = framed(std::move(op));
        CommandQueue queue;
        require(bool(queue.admit(body)) == accepted && valid_operation(*body.operation) == accepted, "admission");
        if (!accepted) return;
        const TickInput input{1, {{1, body}}};
        require(decode_tick_input(encode_tick_input(input)) == input, "record at the limit");
    };
    std::vector<BoundActor> crowd;
    for (std::uint64_t i = 1; i <= max_operation_actors; ++i) crowd.push_back(pig(i));
    check(EditTags{false, "a", crowd}, true);
    crowd.push_back(pig(max_operation_actors + 1));
    check(EditTags{false, "a", crowd}, false);
    check(EditTags{false, "a", {}}, false);
    check(EditTags{false, std::string(max_operation_tag, 'a'), {pig(1)}}, true);
    check(EditTags{false, std::string(max_operation_tag + 1, 'a'), {pig(1)}}, false);
    check(EditTags{false, "", {pig(1)}}, false);
    const auto id = [](std::size_t size) { return "t:" + std::string(size - 2, 'a'); };
    check(ScheduleFunction{id(max_operation_name), false, 1, false}, true);
    check(ScheduleFunction{id(max_operation_name + 1), false, 1, false}, false);
    check(ScheduleFunction{"t:a", false, std::numeric_limits<std::int32_t>::max(), false}, true);
    check(ScheduleFunction{"t:a", false, 0, false}, false);
    check(FillBiome{{}, {}, "minecraft:plains", true, std::vector<std::string>(max_biome_filters, "a:b")}, true);
    check(FillBiome{{}, {}, "minecraft:plains", true, std::vector<std::string>(max_biome_filters + 1, "a:b")}, false);
    check(FillBiome{{}, {}, "minecraft:plains", false, {"a:b"}}, false);
    const std::uint32_t last = max_state_filter_bytes * 8 - 1, past = last + 1;
    CloneAction copy;
    copy.mask = CloneAction::Mask::filtered;
    copy.filter = *StateFilter::of(std::span(&last, 1));
    require(copy.filter.contains(last) && !copy.filter.contains(last - 1) && !StateFilter::of(std::span(&past, 1)),
            "filter range");
    check(copy, true);
    copy.filter.bits.push_back(std::byte{1});
    check(copy, false);
    copy.filter.bits = {std::byte{1}, std::byte{}};
    check(copy, false);
    check(MoveActors{Vec3{}, {pig(1)}}, true);
    check(MoveActors{{}, {pig(1)}}, false);
    check(MoveActors{Vec3{}, {user()}}, false);
    check(MoveActors{Vec3{0, 4097, 0}, {pig(1)}}, false);
    check(MoveActors{Vec3{}, {pig(1)}, {{360, 0}}}, false);
    check(MoveActors{Vec3{}, {pig(1)}, {}, DimensionId::the_end}, true);
    check(MoveActors{Vec3{}, {pig(1)}, {}, DimensionId::overworld}, false); // where it is already
    check(MoveActors{{}, {pig(1)}, {{0, 0}}, DimensionId::the_end}, false);
    check(SummonData{"minecraft:pig", {}, std::string(max_summon_data, 'x')}, true);
    check(SummonData{"minecraft:pig", {}, std::string(max_summon_data + 1, 'x')}, false);
    check(SummonData{"minecraft:pig", {}, {}}, false);
    check(SummonData{"minecraft:pig", {0, 4097, 0}, "x"}, false);
    check(SummonData{"Pig", {}, "x"}, false);
    check(SetActorItem{{pig(1)}, 98, {}}, true);
    check(SetActorItem{{pig(1)}, 98, {5, 100}}, false);
    check(SetActorItem{{pig(1)}, 601, {}}, false);
    check(SetActorItem{{user()}, 98, {}}, false);
    check(EditEntity{pig(1), "x"}, true);
    check(EditEntity{user(), "x"}, false);
    check(EditEntity{pig(1), ""}, false);
    check(EditEntity{pig(1), std::string(max_summon_data + 1, 'x')}, false);
    check(EditEntity{pig(1), "x", std::vector<std::string>(max_removed_fields + 1, "a")}, false);
    check(EditEntity{pig(1), "x", {}, 0}, false);
    check(MoveActors{Vec3{}, {pig(1)}, {{0, 90}, {0, 90}}}, false);
    check(ClientLoading{{1, 2}, 0}, true);
    check(ClientLoading{{1, 2}, 61}, false);
    check(ClientLoading{{}, 60}, false);
    check(FillBlocks{{}, {}, 0, FillBlocks::Mode::keep, true}, true);
    check(FillBlocks{{}, {1, 0, 0}, 0, FillBlocks::Mode::keep, true}, false);
    check(FillBlocks{{}, {}, 0, FillBlocks::Mode::destroy, false, true}, false);
    check(RunCommand{std::string(max_operation_command, 'a'), {1, 2}}, true);
    check(RunCommand{std::string(max_operation_command + 1, 'a'), {1, 2}}, false);
    check(RunCommand{"", {1, 2}}, false);
    check(RunCommand{"function a:b", {}}, false);
    check(EnchantAction{"minecraft:sharpness", 256, {pig(1)}}, false);
    using Write = SetAttribute::Write;
    constexpr auto key = AttributeKey::scale;
    constexpr auto never = std::numeric_limits<double>::infinity();
    check(SetAttribute{user(), key, Write::modifier_add, 1, id(SavedAttributes::max_id)}, true);
    check(SetAttribute{user(), key, Write::modifier_add, 1, id(SavedAttributes::max_id + 1)}, false);
    check(SetAttribute{user(), key, Write::modifier_add, 1, "x"}, false);
    check(SetAttribute{user(), key, Write::modifier_add, never, "a:b"}, false);
    check(SetAttribute{user(), key, Write::base_set, std::numeric_limits<double>::quiet_NaN()}, false);
    check(SetAttribute{user(), key, Write::base_set, 1, "a:b"}, false);
    check(SetAttribute{user(), key, Write::base_reset, 1}, false);
    check(SetAttribute{user(), AttributeKey::count, Write::base_reset}, false);
    check(SetAttribute{{}, key, Write::base_reset}, false);
    check(DamageAction{pig(1), -1.f, "minecraft:generic"}, false);
    check(DamageAction{pig(1), std::numeric_limits<float>::infinity(), "minecraft:generic"}, false);
    check(DamageAction{pig(1), 1.f, "minecraft:generic", {}, {}, pig(2)}, false);
    check(RandomAction{RandomAction::Kind::value, 5, 4}, false);
    check(RandomAction{RandomAction::Kind::reset}, false);
}
} // namespace

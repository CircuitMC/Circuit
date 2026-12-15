// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("WAL tick codec enforces exact byte and command limits with shared components") {
    const auto patch = ComponentPatch::make(769, {{3, {std::byte{17}}}, {9, {std::byte{42}}}}, {8}, {1, 90});
    const SetPlayerSlot slot{{4, 9}, 36, {5, 1, 0, patch}};
    const TickInput tick{23, {{1, slot}, {2, slot}, {3, SetPlayerSlot{{4, 9}, 37, {}}}, {4, RenameItem{{4, 9}, "tool", false}}}};
    const auto bytes = encode_tick_input(tick);
    ReplayLimits limits{.max_bytes = bytes.size(), .max_commands_per_tick = tick.commands.size()};
    require(encode_tick_input(tick, limits) == bytes && decode_tick_input(bytes, limits) == tick, "inclusive limits and identical bytes");
    const auto refused = [&] {
        require(encode_tick_input(tick, limits) == std::unexpected(ErrorCode::record_too_large), "writer limit");
        require(decode_tick_input(bytes, limits) == std::unexpected(ErrorCode::record_too_large), "reader limit");
    };
    --limits.max_bytes;
    refused();
    ++limits.max_bytes;
    --limits.max_commands_per_tick;
    refused();
    require(encode_tick_input({23, {}}, {.max_bytes = 0}) == std::unexpected(ErrorCode::record_too_large), "tick header counts");
}
} // namespace

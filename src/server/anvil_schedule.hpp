// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/function_schedule.hpp>
#include <circuit/protocol/nbt.hpp>
#include <expected>
#include <string>

// Data.ScheduledEvents of level.dat: the pending /schedule entries.
namespace circuit::server::anvil {
// An entry that is no function call, or a list past Circuit's limits, is
// an error: dropping it would silently lose a pending call.
[[nodiscard]] std::expected<gameplay::FunctionSchedule, std::string> read_schedule(const protocol::nbt::Tag&);
[[nodiscard]] protocol::nbt::Tag write_schedule(const gameplay::FunctionSchedule&);
} // namespace circuit::server::anvil

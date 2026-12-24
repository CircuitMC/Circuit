// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/runtime/fault.hpp>
#include <expected>
#include <string>

// The repair of a world whose own state ends every tick with an exception.
// It takes out exactly the unit that the engine was running and says what
// went with it. The caller keeps the state before the repair on disk.
namespace circuit::app::faults {

// The unit in words, with position and type. The state names the blocks; a
// failed engine cannot give one, so it may be null.
[[nodiscard]] std::string describe(const runtime::FaultUnit& unit, const gameplay::WorldDump* state,
                                   const contracts::VersionBundle& bundle);

// Whether the world keeps this kind of unit between ticks.
[[nodiscard]] bool stored(const runtime::FaultUnit& unit) noexcept;

// Removes the unit from the state, or empties it if it is a block entity.
// Returns one line on what is no longer in the world, with each lost stack.
// The error says why nothing was changed.
[[nodiscard]] std::expected<std::string, std::string> remove(gameplay::WorldDump& state, const runtime::FaultUnit& unit,
                                                             const contracts::VersionBundle& bundle);
} // namespace circuit::app::faults

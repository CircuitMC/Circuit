// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>
#include <cstdint>
#include <optional>

namespace circuit::gameplay::detail {

// What a comparator reads from a block whose state alone decides it: cakes,
// copper bulbs, cauldrons, beehives and respawn anchors (comparator_blocks).
// Containers, sensors and other blocks with a record are not among them.
[[nodiscard]] std::optional<std::uint8_t> state_output(BlockState s);

// A lightning rod or a target without the signal it gives, which only a tick
// ends; other states as they are.
[[nodiscard]] BlockState without_signal(BlockState s);

} // namespace circuit::gameplay::detail

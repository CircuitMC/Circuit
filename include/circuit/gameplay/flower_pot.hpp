// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>
#include <optional>
#include <string_view>

namespace circuit::gameplay::flower_pot {

// An engaged zero denotes the empty flower pot. Occupied pots store
// only the plant species, never the original stack's components.
[[nodiscard]] std::optional<std::uint16_t> contents(BlockState);
[[nodiscard]] std::optional<BlockState> state(std::string_view release, std::uint16_t plant);

} // namespace circuit::gameplay::flower_pot

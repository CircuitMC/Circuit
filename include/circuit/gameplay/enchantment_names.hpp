// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>
#include <cstdint>
#include <optional>
#include <string>

namespace circuit::gameplay {
// The registry id of a named enchantment in the loaded data. A component
// patch is the only path from a name to an id.
[[nodiscard]] std::optional<std::uint32_t> enchantment_id(const GameData&, const std::string& name);
// The highest level its definition allows.
[[nodiscard]] std::optional<std::int32_t> enchantment_limit(const GameData&, const std::string& name);
} // namespace circuit::gameplay

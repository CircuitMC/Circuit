// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include "functions.hpp"
#include <circuit/gameplay/reward_loot.hpp>

namespace circuit::server {
[[nodiscard]] std::shared_ptr<const gameplay::ItemModifier>
modifier_argument(const CommandSource&, std::string_view);

// A predicate written out in a command, and where its text ends.
[[nodiscard]] std::optional<std::pair<auth::Json, std::size_t>> inline_predicate(std::string_view command, std::size_t at, bool modern);
// The data that starts there as the JSON text of a pack, and its end.
[[nodiscard]] std::optional<std::pair<std::string, std::size_t>> inline_json(std::string_view command, std::size_t at, bool modern);

// Why modifier_argument found nothing in the rest of a command, with the
// cursor in that command. Nothing when only this server cannot read it.
[[nodiscard]] std::optional<CommandFailure> modifier_failure(std::string_view command, std::size_t at, bool modern);

// An ordinal slot write can log a computed stack. It cannot also advance
// the world's random stream. Leave those programs to a world-side caller.
[[nodiscard]] std::optional<contracts::ItemStack> modify_stack(
    const CommandSource&, const gameplay::ItemModifier&, gameplay::RewardContext, const contracts::ItemStack&);
} // namespace circuit::server

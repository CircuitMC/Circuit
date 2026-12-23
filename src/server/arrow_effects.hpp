// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>
#include <circuit/protocol/components.hpp>

namespace circuit::server {

[[nodiscard]] bool load_skeleton_arrows(const protocol::ComponentCodec&, gameplay::GameData&);

// Resolve one ammunition stack, preserving the original components for
// recovery. Rules and late observers use the same protocol-specific colors.
[[nodiscard]] std::optional<gameplay::GameData::ArrowEffects> arrow_effects(
    const protocol::ComponentCodec& codec, const contracts::ItemStack& stack);

} // namespace circuit::server

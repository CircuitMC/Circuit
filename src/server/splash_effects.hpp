// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>
#include <circuit/protocol/components.hpp>

namespace circuit::server {

// Resolve a single splash potion. The result keeps full-strength durations
// until the simulation knows the target's distance from the impact.
[[nodiscard]] std::optional<gameplay::GameData::SplashEffects> splash_effects(
    const protocol::ComponentCodec& codec, const contracts::ItemStack& stack);

// Protocol 772 chooses cloud versus splash from the entity type. The
// carried item supplies the unmodified dose and the default duration scale.
[[nodiscard]] std::optional<gameplay::GameData::SplashEffects> thrown_effects(
    const protocol::ComponentCodec& codec, const contracts::ItemStack& stack, bool lingering);

} // namespace circuit::server

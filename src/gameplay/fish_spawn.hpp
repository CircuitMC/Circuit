// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/level_random.hpp>

namespace circuit::gameplay::detail {

// A blank bucket and a summon without a compound request a prepared
// form. The mask selects missing fields independently on release.
void prepare_fish(RuleContext&, Entity&, std::uint32_t mask);
[[nodiscard]] std::int32_t sample_fish_variant(EntityKind, std::int32_t fixed,
                                               std::uint32_t mask, LevelRandom&) noexcept;

} // namespace circuit::gameplay::detail

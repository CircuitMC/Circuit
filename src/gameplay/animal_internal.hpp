// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/animal.hpp>
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
[[nodiscard]] contracts::Vec3 mature_position(RuleContext& ctx, contracts::Vec3 feet, contracts::AnimalSpecies species);
void lay_egg(RuleContext&, contracts::Vec3, std::uint64_t);
} // namespace circuit::gameplay::detail

namespace circuit::gameplay::animal {
[[nodiscard]] std::int32_t renew_egg_timer(std::uint64_t& state) noexcept;
} // namespace circuit::gameplay::animal

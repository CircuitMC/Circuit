// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/animal.hpp>
#include <circuit/contracts/villager.hpp>
#include <cstdint>
#include <string_view>

namespace circuit::gameplay::animal {
[[nodiscard]] contracts::AnimalVariant climate_variant(std::string_view biome) noexcept;

inline constexpr int coat_draws = 7680;
// Relative counts from 7,680 frozen egg placements across the two releases.
// Pool the rare colors after permuting white, black and brown by climate.
// These weights are an estimate, independent of the external random stream.
[[nodiscard]] constexpr std::uint8_t coat(int draw, contracts::AnimalVariant climate) noexcept {
    using contracts::AnimalVariant;
    if (draw < 11) return 6;                           // pink
    if (draw < 11 + 366) return 7;                     // gray
    if (draw < 11 + 366 + 386) return 8;               // light gray
    if (draw < 11 + 366 + 386 + 238) return climate == AnimalVariant::warm ? 15 : 12;
    if (draw < 11 + 366 + 386 + 238 + 388) return climate == AnimalVariant::temperate ? 15 : 0;
    return climate == AnimalVariant::cold ? 15 : climate == AnimalVariant::warm ? 12 : 0;
}
} // namespace circuit::gameplay::animal

namespace circuit::gameplay::detail {
[[nodiscard]] contracts::VillagerType village_type(std::string_view biome) noexcept;

[[nodiscard]] constexpr float moon_brightness(std::int64_t day_time) noexcept {
    constexpr float illuminated[]{1.f, .75f, .5f, .25f, 0.f, .25f, .5f, .75f};
    return illuminated[static_cast<std::uint64_t>(day_time / 24000) & 7];
}
} // namespace circuit::gameplay::detail

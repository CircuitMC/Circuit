// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>

namespace circuit::contracts {

// Tags shared by summon requests and the native fish state.
enum class FishSpecies : std::uint8_t { none, cod, salmon, tropical_fish, pufferfish };

[[nodiscard]] constexpr bool valid_fish_species(FishSpecies species) noexcept {
    return species >= FishSpecies::cod && species <= FishSpecies::pufferfish;
}

// 772 validates the shape and pattern as one registry key. Each
// palette index falls back to white independently. 769 retains the
// original signed value instead, including unrecognized patterns.
[[nodiscard]] constexpr std::int32_t normalized_tropical_variant(std::int32_t variant) noexcept {
    auto bits = static_cast<std::uint32_t>(variant);
    if ((bits & 255U) > 1 || ((bits >> 8) & 255U) > 5) bits &= 0xffff0000U;
    if (((bits >> 16) & 255U) > 15) bits &= 0xff00ffffU;
    if ((bits >> 24) > 15) bits &= 0x00ffffffU;
    return static_cast<std::int32_t>(bits);
}

// Salmon use small, medium, large in that order. Tropical fish keep
// all 32 bits, even when a client maps an unknown pattern to a default.
[[nodiscard]] constexpr bool valid_fish_form(FishSpecies species, std::int32_t variant, std::uint8_t puff) noexcept {
    switch (species) {
    case FishSpecies::cod: return !variant && !puff;
    case FishSpecies::salmon: return variant >= 0 && variant <= 2 && !puff;
    case FishSpecies::tropical_fish: return !puff;
    case FishSpecies::pufferfish: return !variant && puff <= 2;
    default: return false;
    }
}

} // namespace circuit::contracts

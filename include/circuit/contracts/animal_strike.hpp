// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/animal.hpp>
#include <circuit/contracts/trace.hpp>
#include <cmath>

namespace circuit::contracts {

// A player_attack on an animal is followed by animal_strike and
// animal_strike_sound. Both use the target's foot cell in that root.
// The first record names the persistent entity and contains the health
// pair and attack result. The second preserves the exact contact position
// even if the victim moves or leaves the level later in this tick.
struct AnimalStrike {
    EntityId target;
    AnimalSpecies species;
    bool baby;
    float before, after;
    std::uint64_t flags; // strike bits and the high 32-bit indicator count
    Vec3 feet;

    [[nodiscard]] constexpr std::uint64_t health_bits() const noexcept {
        return (std::uint64_t{std::bit_cast<std::uint32_t>(before)} << 32) | std::bit_cast<std::uint32_t>(after);
    }
    [[nodiscard]] constexpr std::uint64_t result_bits() const noexcept {
        return flags | (static_cast<std::uint64_t>(species) << 16) | (std::uint64_t{baby} << 24);
    }
    bool operator==(const AnimalStrike&) const = default;
};

namespace strike {
[[nodiscard]] inline std::optional<AnimalStrike>
melee_pair(const TraceRecord& result, const TraceRecord& sound, TraceKind kind) noexcept {
    if (result.kind != kind || sound.kind != TraceKind::animal_strike_sound ||
        result.dimension != sound.dimension || result.pos != sound.pos || !result.a || result.key.seq == UINT32_MAX)
        return std::nullopt;
    auto key = result.key;
    ++key.seq;
    if (key != sound.key) return std::nullopt;
    constexpr auto flags = strike::hit | strike::fresh | strike::killed | strike::critical | strike::strong |
                           strike::sprint | strike::sweep | strike::secondary | strike::enchanted |
                           strike::knockback | strike::resisted | (std::uint64_t{UINT32_MAX} << 32);
    const AnimalStrike parsed{{result.a}, static_cast<AnimalSpecies>((result.c >> 16) & 255),
                              bool(result.c & (1U << 24)), std::bit_cast<float>(std::uint32_t(result.b >> 32)),
                              std::bit_cast<float>(std::uint32_t(result.b)), result.c & flags,
                              {bits_double(sound.a), bits_double(sound.b), bits_double(sound.c)}};
    if (kind == TraceKind::endermite_hurt) {
        if (parsed.species != AnimalSpecies{} || parsed.baby || parsed.before > 8) return std::nullopt;
    } else if (parsed.species < AnimalSpecies::chicken || parsed.species > AnimalSpecies::pig) {
        return std::nullopt;
    }
    if (parsed.result_bits() != result.c || !within_border(parsed.feet) ||
        std::floor(parsed.feet.y) != result.pos.y || block_of(parsed.feet) != result.pos ||
        !std::isfinite(parsed.before) || !std::isfinite(parsed.after) ||
        parsed.before <= 0 || std::signbit(parsed.after) || parsed.after > parsed.before ||
        bool(parsed.flags & strike::killed) != (parsed.after == 0) ||
        ((parsed.flags & strike::resisted) && (parsed.after != parsed.before || parsed.flags >> 32)) ||
        bool(parsed.flags & strike::hit) != (parsed.after < parsed.before || (parsed.flags & strike::resisted)) ||
        (!(parsed.flags & strike::hit) && ((parsed.flags & (strike::fresh | strike::knockback)) || parsed.flags >> 32)))
        return std::nullopt;
    return parsed;
}

} // namespace strike

[[nodiscard]] inline std::optional<AnimalStrike>
animal_strike_data(const TraceRecord& result, const TraceRecord& sound) noexcept {
    return strike::melee_pair(result, sound, TraceKind::animal_strike);
}

[[nodiscard]] inline std::optional<AnimalStrike>
endermite_strike_data(const TraceRecord& result, const TraceRecord& sound) noexcept {
    return strike::melee_pair(result, sound, TraceKind::endermite_hurt);
}

} // namespace circuit::contracts

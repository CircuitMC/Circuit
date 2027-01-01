// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/animal.hpp>
#include <circuit/contracts/animal_health.hpp>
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
    // A saved attribute allowed more health than the kind has. The sign of
    // the first value says so on record.
    bool raised{};

    [[nodiscard]] constexpr std::uint64_t health_bits() const noexcept {
        return (std::uint64_t{std::bit_cast<std::uint32_t>(raised ? -before : before)} << 32) | std::bit_cast<std::uint32_t>(after);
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
    const auto ground = ground_species(kind);
    const bool slime = kind == TraceKind::slime_hurt;
    const auto flags = strike::hit | strike::fresh | strike::killed | strike::critical | strike::strong |
                           strike::sprint | strike::sweep | strike::secondary | strike::enchanted |
                           strike::knockback | strike::resisted | strike::mob_smash | (std::uint64_t{UINT32_MAX} << 32) |
                           (ground != GroundSpecies{} ? ground_guard | ground_silent | warden : 0) |
                           (coded_species(ground) ? coded_mask : 0) |
                           (slime ? slime_guard | slime_size_mask | magma_cube | ground_silent : 0) |
                           (kind == TraceKind::spider_hurt ? strike::spider | strike::spider_silent | strike::cave_spider : 0) |
                           (kind == TraceKind::fish_hurt ? strike::fish_mask | strike::fish_silent : 0) |
                           (kind == TraceKind::undead_variant_hurt ? variant_guard | skeleton_mask | undead_silent : 0) |
                           (kind == TraceKind::hostile_hurt ? strike::drowned | strike::submerged |
                               strike::skeleton_mask | strike::zombified_piglin | strike::creeper |
                               strike::creeper_guard | strike::creeper_silent | strike::undead_silent : 0);
    const auto opening = std::bit_cast<float>(std::uint32_t(result.b >> 32));
    const AnimalStrike parsed{{result.a}, (slime || coded_species(ground)) ? AnimalSpecies{} : static_cast<AnimalSpecies>((result.c >> 16) & 255),
                              bool(result.c & (1U << 24)), std::abs(opening),
                              std::bit_cast<float>(std::uint32_t(result.b)), result.c & flags,
                              {bits_double(sound.a), bits_double(sound.b), bits_double(sound.c)}, std::signbit(opening)};
    const auto above = [&](float limit) {
        return parsed.raised ? parsed.before <= limit || parsed.before > raised_health_limit : parsed.before > limit;
    };
    if (kind == TraceKind::endermite_hurt) {
        if (parsed.species != AnimalSpecies{} || parsed.baby || above(8)) return std::nullopt;
    } else if (slime) {
        const auto size = slime_size(parsed.flags);
        const auto maximum = ground_max_health(GroundSpecies::slime, size);
        if (!size || parsed.baby || (parsed.flags & slime_guard) != slime_guard ||
            // A spawn egg can override size before health is clamped on the
            // first turn. The rolled size carries at most 16 HP. Fresh
            // explicit 769 summons may instead carry exactly 20 HP.
            (parsed.raised ? above(maximum) : parsed.before > maximum && parsed.before > 16.f && parsed.before != 20.f) ||
            (!parsed.raised && parsed.after < parsed.before && parsed.after > maximum)) return std::nullopt;
    } else if (ground != GroundSpecies{}) {
        if (parsed.species != AnimalSpecies{} || (parsed.baby && (!coded_species(ground) ||
            ground == GroundSpecies::allay || ground == GroundSpecies::piglin_brute)) ||
            above(ground_max_health(ground)) ||
            (parsed.flags & (ground_guard | warden | coded_mask)) != ground_flags(ground, false)) return std::nullopt;
    } else if (kind == TraceKind::spider_hurt) {
        if (parsed.species != AnimalSpecies{} || parsed.baby || (parsed.flags & spider) != spider ||
            above((parsed.flags & cave_spider) ? 12.f : 16.f)) return std::nullopt;
    } else if (kind == TraceKind::fish_hurt) {
        if (parsed.species != AnimalSpecies{} || parsed.baby || above(3) ||
            !valid_fish_species(fish_species(parsed.flags))) return std::nullopt;
    } else if (kind == TraceKind::undead_variant_hurt) {
        const auto arch = parsed.flags & skeleton_mask;
        if (parsed.species != AnimalSpecies{} || above(20) ||
            (parsed.flags & variant_guard) != variant_guard || (arch && (arch != skeleton_mask || parsed.baby)))
            return std::nullopt;
    } else if (kind == TraceKind::hostile_hurt) {
        if (parsed.species != AnimalSpecies{} || above(20)) return std::nullopt;
        if (bool(parsed.flags & creeper) != bool(parsed.flags & creeper_guard)) return std::nullopt;
        if ((parsed.flags & undead_silent) && (parsed.flags & creeper)) return std::nullopt;
        if ((parsed.flags & creeper_silent) && !(parsed.flags & creeper)) return std::nullopt;
        if ((parsed.flags & creeper) &&
            (parsed.baby || (parsed.flags & (drowned | skeleton_mask | zombified_piglin)))) return std::nullopt;
        if ((parsed.flags & strike::submerged) && !(parsed.flags & strike::drowned)) return std::nullopt;
        if ((parsed.flags & strike::zombified_piglin) && (parsed.flags & (strike::drowned | strike::skeleton_mask)))
            return std::nullopt;
        if ((parsed.flags & strike::skeleton_mask) && (parsed.baby || (parsed.flags & strike::drowned))) return std::nullopt;
    } else if (parsed.species < AnimalSpecies::chicken || parsed.species > AnimalSpecies::pig) {
        return std::nullopt;
    }
    if (parsed.result_bits() != result.c || !within_border(parsed.feet) ||
        std::floor(parsed.feet.y) != result.pos.y || block_of(parsed.feet) != result.pos ||
        !std::isfinite(parsed.before) || !std::isfinite(parsed.after) ||
        parsed.before <= 0 || std::signbit(parsed.after) || parsed.after > parsed.before ||
        ((parsed.flags & strike::mob_smash) && (parsed.flags & (strike::sweep | strike::secondary))) ||
        bool(parsed.flags & strike::killed) != (parsed.after == 0) ||
        ((parsed.flags & strike::resisted) && (parsed.after != parsed.before || parsed.flags >> 32)) ||
        // A contact that hit may cost no health: a shell, armor or an effect
        // took it, or too little was left of it. Only the reverse is wrong.
        (!(parsed.flags & strike::hit) && (parsed.after < parsed.before || (parsed.flags & strike::resisted))) ||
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

[[nodiscard]] inline std::optional<AnimalStrike>
undead_variant_strike_data(const TraceRecord& result, const TraceRecord& sound) noexcept {
    return strike::melee_pair(result, sound, TraceKind::undead_variant_hurt);
}

[[nodiscard]] inline std::optional<AnimalStrike>
slime_strike_data(const TraceRecord& result, const TraceRecord& sound) noexcept {
    return strike::melee_pair(result, sound, TraceKind::slime_hurt);
}

[[nodiscard]] inline std::optional<AnimalStrike>
ground_strike_data(const TraceRecord& result, const TraceRecord& sound) noexcept {
    if (strike::ground_species(result.kind) == GroundSpecies{}) return std::nullopt;
    return strike::melee_pair(result, sound, result.kind);
}

[[nodiscard]] inline std::optional<AnimalStrike>
spider_strike_data(const TraceRecord& result, const TraceRecord& sound) noexcept {
    return strike::melee_pair(result, sound, TraceKind::spider_hurt);
}

[[nodiscard]] inline std::optional<AnimalStrike>
hostile_strike_data(const TraceRecord& result, const TraceRecord& sound) noexcept {
    return strike::melee_pair(result, sound, TraceKind::hostile_hurt);
}

[[nodiscard]] inline std::optional<AnimalStrike>
fish_strike_data(const TraceRecord& result, const TraceRecord& sound) noexcept {
    return strike::melee_pair(result, sound, TraceKind::fish_hurt);
}

} // namespace circuit::contracts

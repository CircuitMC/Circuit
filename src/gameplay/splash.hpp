// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::gameplay::detail {
inline bool accepts_potion_effect(const Entity& body, std::uint8_t effect) noexcept {
    if (body.undead_effects() && (effect == 9 || effect == 18)) return false;
    if (body.kind == EntityKind::wither_skeleton && effect == 19) return false;
    if (body.kind == EntityKind::wither && !effects::instant(effect)) return false;
    return !body.spider_family() || effect != 18;
}

inline contracts::PlayerKey potion_owner(const Entity& potion) noexcept {
    if (potion.kind == EntityKind::splash && potion.splash().thrown) return potion.splash().thrown->owner;
    if (potion.kind == EntityKind::area_effect_cloud && potion.area_cloud().lingering())
        return potion.area_cloud().potion.read().owner;
    return {};
}

inline std::optional<GameData::SplashEffects> potion_dose(
        const GameData* data, const contracts::ItemStack& item, bool lingering) {
    if (!data) return {};
    const auto& resolve = lingering ? data->lingering_effects_of : data->splash_effects_of;
    if (!resolve) return {};
    return resolve(item);
}

// Item duration scaling precedes the distance calculation. On both
// versions a finite level must have at least 21 ticks after rounding.
inline std::int32_t splash_duration(std::int32_t ticks, double strength) noexcept {
    if (ticks == effects::infinite) return ticks;
    return static_cast<std::int32_t>(std::round(ticks * strength));
}

inline float splash_amount(std::uint8_t id, std::int32_t amplifier, double strength) noexcept {
    const double base = id == 5 ? 4.0 : 6.0;
    const double amount = std::round(std::ldexp(base * strength, amplifier));
    return static_cast<float>(std::min(amount, static_cast<double>(std::numeric_limits<float>::max())));
}

// The projectile position is the center of the splash. The caller
// decodes its stack once and computes strength for each recipient.
// The timed levels of a cloud dose have already been scaled. Instant
// healing and instant damage use half strength independent of distance.
bool cloud_body_effects(RuleContext&, const Entity&, EntityId, const GameData::SplashEffects&);

void splash_player(RuleContext&, contracts::PlayerKey target, const Entity& potion,
                   double strength, const GameData::SplashEffects&);

} // namespace circuit::gameplay::detail

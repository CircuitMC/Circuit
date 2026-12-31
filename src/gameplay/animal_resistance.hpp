// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/animal_health.hpp>
#include <circuit/contracts/trace.hpp>
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <stdexcept>

namespace circuit::gameplay::detail {

inline int resistance_level(const Entity& e) {
    const auto& active = e.animal_effects();
    static const auto resistance = effects::id("resistance").value();
    const auto level = std::ranges::find(active, resistance, &effects::Effect::id);
    return level == active.end() ? -1 : level->levels.front().amplifier;
}

// Only call for a source affected by Resistance. In particular, the
// separate void path never passes through this reduction.
inline float animal_damage(const Entity& e, float raw) {
    const auto level = resistance_level(e);
    return level < 0 ? raw : damage::after_resistance(raw, level);
}

// The effect took a whole hit. Some types of damage pass it, so the
// level alone does not tell.
inline bool resisted(const Entity& e, float before, float after) {
    return before == after && resistance_level(e) >= 4;
}

inline std::uint32_t resistance_flag(const Entity& e, float before, float after) {
    return resisted(e, before, after) ? contracts::animal_arrow_event::resisted : 0U;
}

inline std::uint64_t fall_health(const Entity& e, float after) {
    const auto level = resistance_level(e);
    return level < 4 ? contracts::encode_animal_health(after)
                     : contracts::encode_resisted_fall(after, static_cast<std::uint8_t>(level));
}

inline float prior_impact(const Entity& e) {
    if (const auto raw = e.animal_effect_profile().high_hit) return raw;
    return e.kind == EntityKind::endermite ? e.endermite().activity.last_hit : e.animal_last_hit();
}

inline bool protected_creature(const Entity& e) {
    return e.kind == EntityKind::endermite ? e.endermite().health && e.endermite().hurt_time
                                          : e.animal_health() && e.animal().injury.hurt_time;
}

inline void remember_impact(Entity& e, float raw) {
    auto profile = e.animal_effect_profile();
    const float limit = e.kind == EntityKind::endermite ? 8.f : static_cast<float>(AnimalInjury::maximum(e.kind));
    const auto keep = raw > limit && protected_creature(e) ? raw : 0.f;
    if (keep == profile.high_hit) return;
    profile.high_hit = keep;
    if (!e.set_animal_effect_profile(profile)) throw std::logic_error("invalid raw impact");
}

} // namespace circuit::gameplay::detail

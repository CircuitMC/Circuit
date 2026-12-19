// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/animal_effect_profile.hpp>
#include <circuit/gameplay/attributes.hpp>
#include <circuit/gameplay/effects.hpp>
#include <algorithm>

namespace circuit::gameplay {

// Derived from the visible levels only. Zero means absent and an
// amplifier of 255 is level 256. The effect list owns all clocks.
struct AnimalMotionEffects {
    std::uint16_t speed{}, slowness{}, jump_boost{};
    bool operator==(const AnimalMotionEffects&) const = default;

    [[nodiscard]] static AnimalMotionEffects read(std::span<const effects::Effect> active,
                                                  std::uint8_t detached = 0) noexcept {
        AnimalMotionEffects result;
        for (const auto& effect : active) {
            if (effect.levels.empty() || (AnimalEffectProfile::attribute(effect.id) & detached)) continue;
            const auto level = static_cast<std::uint16_t>(effect.levels.front().amplifier + 1);
            switch (effect.id) {
            case speed_id: result.speed = level; break;
            case slow_id: result.slowness = level; break;
            case jump_id: result.jump_boost = level; break;
            default: break;
            }
        }
        return result;
    }

    [[nodiscard]] auto speed_modifier() const noexcept { return modifier(speed_id, speed); }
    [[nodiscard]] auto slowness_modifier() const noexcept { return modifier(slow_id, slowness); }
    [[nodiscard]] auto jump_modifier() const noexcept { return modifier(jump_id, jump_boost); }

    // Follow-food measurements on both releases distinguish this order
    // from multiplying a previously rounded steering speed.
    [[nodiscard]] float movement_speed(float base, double goal = 1.) const noexcept {
        double value = base;
        if (const auto m = speed_modifier()) value *= 1. + m->amount;
        if (const auto m = slowness_modifier()) value *= 1. + m->amount;
        return static_cast<float>(std::max(0., value) * goal);
    }

    [[nodiscard]] float jump_velocity() const noexcept { return .42f + .1f * jump_boost; }

    [[nodiscard]] double safe_fall_distance() const noexcept {
        const auto base = attributes::base(attributes::Attribute::safe_fall_distance);
        const auto jump = jump_modifier();
        return jump ? base + jump->amount : base;
    }

private:
    static constexpr std::uint8_t speed_id = 0, slow_id = 1, jump_id = 7;
    static std::optional<attributes::Modifier> modifier(std::uint8_t effect, std::uint16_t level) noexcept {
        if (!level) return {};
        if (const auto m = attributes::effect_modifier(effect, level - 1)) return m->modifier;
        return {};
    }
};

} // namespace circuit::gameplay

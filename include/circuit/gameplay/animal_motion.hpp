// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/animal_effect_profile.hpp>
#include <circuit/gameplay/attributes.hpp>
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/effects.hpp>
#include <algorithm>

namespace circuit::gameplay {

// For potion levels zero means absent and an amplifier of 255
// is level 256. Frost tracks only an applied movement modifier.
struct AnimalMotionEffects {
    std::uint16_t speed{}, slowness{}, jump_boost{};
    std::uint8_t frost{};
    float jump{.42f}; // the jump_strength attribute without Jump Boost
    bool operator==(const AnimalMotionEffects&) const = default;

    [[nodiscard]] static AnimalMotionEffects read(std::span<const effects::Effect> active,
                                                  std::uint8_t detached = 0,
                                                  std::int32_t applied_frost = 0) noexcept {
        AnimalMotionEffects result;
        result.frost = static_cast<std::uint8_t>(std::clamp(applied_frost, 0, damage::frozen_max));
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
    [[nodiscard]] std::optional<attributes::Modifier> frost_modifier() const noexcept {
        if (!frost) return {};
        return attributes::Modifier{"powder_snow", damage::frost_slowness(frost), attributes::Operation::add_value};
    }

    // Follow-food measurements on both releases distinguish this order
    // from multiplying a previously rounded steering speed.
    [[nodiscard]] float movement_speed(float base, double goal = 1.) const noexcept {
        double value = base;
        if (const auto m = frost_modifier()) value += m->amount;
        if (const auto m = speed_modifier()) value *= 1. + m->amount;
        if (const auto m = slowness_modifier()) value *= 1. + m->amount;
        return static_cast<float>(std::max(0., value) * goal);
    }

    // The attribute is the speed of a jump (survival/leaps).
    [[nodiscard]] AnimalMotionEffects leaping(double strength) const noexcept {
        auto result = *this;
        result.jump = static_cast<float>(strength);
        return result;
    }
    [[nodiscard]] float jump_velocity() const noexcept { return jump + .1f * jump_boost; }

    // What Jump Boost adds to the distance that a fall may have.
    [[nodiscard]] double safe_fall_bonus() const noexcept {
        const auto jump = jump_modifier();
        return jump ? jump->amount : 0.;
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

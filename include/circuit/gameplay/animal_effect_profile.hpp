// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/effects.hpp>
#include <bit>
#include <cstdint>
#include <optional>
#include <span>

namespace circuit::gameplay {

// Summoning with active_effects can leave attributes unmodified. The
// icon and the timer still exist independently of movement modifiers.
struct AnimalEffectProfile {
    static constexpr std::uint8_t speed = 1, slowness = 2, jump = 4, invisible = 8;
    std::uint8_t detached{};
    bool speed_base{};
    // A frozen zero-duration poison record expires on the first turn.
    // It must not participate in pulse selection as a positive timer.
    std::optional<effects::Level> expired_poison;
    // Resistance can leave a body alive after a hit above its maximum
    // health. A stronger hit compares against the raw amount.
    static constexpr float maximum_hit = 2147483648.f;
    float high_hit{};
    bool operator==(const AnimalEffectProfile&) const = default;
    [[nodiscard]] bool frozen() const noexcept { return detached || speed_base || expired_poison; }
    [[nodiscard]] bool present() const noexcept { return frozen() || std::bit_cast<std::uint32_t>(high_hit); }

    [[nodiscard]] static constexpr std::uint8_t attribute(std::uint8_t effect) noexcept {
        switch (effect) {
        case 0: return speed;
        case 1: return slowness;
        case 7: return jump;
        case 13: return invisible;
        default: return 0;
        }
    }
    [[nodiscard]] bool valid(std::span<const effects::Effect>) const noexcept;
    [[nodiscard]] bool has_speed(std::span<const effects::Effect>) const noexcept;
    void reconcile(std::span<const effects::Effect> before, std::span<const effects::Effect> after) noexcept;
};

} // namespace circuit::gameplay

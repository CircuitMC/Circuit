// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>

namespace circuit::gameplay {

// A complete animal record retains its persistence and handedness
// independently of its age and movement. A bare summon can also carry
// an explicit random_spawn_bonus, including a signed zero.
struct AnimalTraits {
    bool mobile{};
    bool persistent{true};
    bool left_handed{};
    std::optional<double> follow_bonus{};
    // NoAI can keep nonzero motion without displacing the feet. An
    // AI animal with NoGravity still moves and experiences drag.
    bool held_motion{}, floating{};
    float yaw{}, pitch{};
    [[nodiscard]] std::uint64_t angles() const noexcept {
        return (std::uint64_t{std::bit_cast<std::uint32_t>(yaw)} << 32) | std::bit_cast<std::uint32_t>(pitch);
    }
    [[nodiscard]] float steering_yaw() const noexcept { return yaw < 0 ? yaw + 360.f : yaw; }
    [[nodiscard]] float body_yaw(float current) const noexcept { return angles() ? yaw : current; }

    [[nodiscard]] bool present() const noexcept {
        return mobile || !persistent || left_handed || follow_bonus.has_value() || held_motion || floating || angles();
    }
    [[nodiscard]] bool valid() const noexcept {
        return (!follow_bonus || std::isfinite(*follow_bonus)) && !(held_motion && mobile) && (!floating || mobile) &&
               std::abs(yaw) < 360.f && std::abs(pitch) <= 90.f;
    }
    [[nodiscard]] bool operator==(const AnimalTraits& other) const noexcept {
        return mobile == other.mobile && persistent == other.persistent && left_handed == other.left_handed &&
               held_motion == other.held_motion && floating == other.floating && angles() == other.angles() &&
               follow_bonus.has_value() == other.follow_bonus.has_value() &&
               (!follow_bonus || std::bit_cast<std::uint64_t>(*follow_bonus) ==
                                 std::bit_cast<std::uint64_t>(*other.follow_bonus));
    }
};

} // namespace circuit::gameplay

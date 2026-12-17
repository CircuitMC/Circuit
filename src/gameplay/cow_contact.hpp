// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "cow_pairing.hpp"
#include <array>
#include <cstdint>
#include <expected>

namespace circuit::gameplay::animal {

struct ContactCow {
    Cow body;
    contracts::Vec3 velocity;
    bool no_gravity{};
    bool on_ground{};
};

enum class StationaryDrag : std::uint8_t { damped, none };
enum class ContactError : std::uint8_t { invalid_body, duplicate_identity, unsupported, capacity };

// Two isolated, non-displacing adults in turn order. The caller owns
// eligibility, the timer turns and any reload boundary. Commit both
// velocities together only on success. Neither position changes.
[[nodiscard]] std::expected<std::array<contracts::Vec3, 2>, ContactError>
stationary_contact(const std::array<ContactCow, 2>& pair, StationaryDrag drag) noexcept;

} // namespace circuit::gameplay::animal

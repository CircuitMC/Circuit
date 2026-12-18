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

// A single mobile turn after displacement. Only velocities change.
// Apply both together before letting the peer take its own turn.
[[nodiscard]] std::expected<std::array<contracts::Vec3, 2>, ContactError>
mobile_contact(const std::array<ContactCow, 2>& pair) noexcept;

// One turn of an isolated adult pair with one NoAI partner. The caller
// always puts the current actor first. Damping applies on the stationary
// turn before the reciprocal impulse, even after separation.
[[nodiscard]] std::expected<std::array<contracts::Vec3, 2>, ContactError>
mixed_contact(const std::array<ContactCow, 2>& pair, StationaryDrag drag) noexcept;

// The calf is created at the initiator's feet before its final movement.
// Only the parent's push runs this turn. The newborn takes its own turn
// with the next census. Each velocity is the result after contact.
struct BirthContact {
    contracts::Vec3 parent;
    contracts::Vec3 calf;
};

[[nodiscard]] std::expected<BirthContact, ContactError>
birth_contact(contracts::Vec3 before, contracts::Vec3 after, contracts::Vec3 velocity,
              contracts::AnimalSpecies species = contracts::AnimalSpecies::cow) noexcept;
} // namespace circuit::gameplay::animal

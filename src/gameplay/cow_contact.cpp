// SPDX-License-Identifier: AGPL-3.0-only
#include "cow_contact.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::animal {
namespace {
constexpr double width = dimensions(contracts::AnimalSpecies::cow, 0)->width;
// Fits from opposite impulses, separation and ordered overlap on the
// two servers. Java 1.21.4 damped stationary velocity, 1.21.8 kept it.
constexpr double impulse = 0.05F;
constexpr double damping = 0.98;

// On both axes the double below 0.01F had no response. The widened
// float itself did, while the width was already outside contact.
contracts::Vec3 push(double dx, double dz) noexcept {
    const double distance = std::max(std::abs(dx), std::abs(dz));
    if (distance >= width || distance < 0.01F) return {};
    const double divisor = std::sqrt(distance);
    return {dx / divisor * impulse, 0, dz / divisor * impulse};
}

bool apply_push(std::array<contracts::Vec3, 2>& result, contracts::Vec3 change) noexcept {
    if (change.x != 0) {
        result[0].x -= change.x;
        result[1].x += change.x;
    }
    if (change.z != 0) {
        result[0].z -= change.z;
        result[1].z += change.z;
    }
    return valid_velocity(result[0]) && valid_velocity(result[1]);
}
} // namespace

std::expected<std::array<contracts::Vec3, 2>, ContactError>
stationary_contact(const std::array<ContactCow, 2>& pair, StationaryDrag drag) noexcept {
    if (drag != StationaryDrag::damped && drag != StationaryDrag::none)
        return std::unexpected(ContactError::unsupported);
    for (const auto& cow : pair) {
        const auto& timers = cow.body.timers;
        if (cow.body.uuid == entity::Uuid{} || !contracts::within_border(cow.body.position) ||
            !valid_velocity(cow.velocity) || timers.egg_lay_time)
            return std::unexpected(ContactError::invalid_body);
        if (!timers.no_ai || !cow.no_gravity || cow.on_ground || timers.age < 0 || timers.in_love != 0)
            return std::unexpected(ContactError::unsupported);
    }
    if (pair[0].body.uuid == pair[1].body.uuid) return std::unexpected(ContactError::duplicate_identity);
    const auto& a = pair[0].body.position;
    const auto& b = pair[1].body.position;
    if (a.y != b.y) return std::unexpected(ContactError::unsupported);
    const auto change = push(b.x - a.x, b.z - a.z);
    std::array result{pair[0].velocity, pair[1].velocity};
    for (auto& velocity : result) {
        if (drag == StationaryDrag::damped)
            velocity = {velocity.x * damping, velocity.y * damping, velocity.z * damping};
        // Each subject's turn changes both velocities before the next turn.
        if (!apply_push(result, change)) return std::unexpected(ContactError::capacity);
    }
    return result;
}

std::expected<std::array<contracts::Vec3, 2>, ContactError>
mobile_contact(const std::array<ContactCow, 2>& pair) noexcept {
    for (const auto& cow : pair) {
        const auto& timers = cow.body.timers;
        if (cow.body.uuid == entity::Uuid{} || !contracts::within_border(cow.body.position) ||
            !valid_velocity(cow.velocity) || timers.egg_lay_time)
            return std::unexpected(ContactError::invalid_body);
        if (timers.no_ai || cow.no_gravity || timers.age != 0)
            return std::unexpected(ContactError::unsupported);
    }
    if (pair[0].body.uuid == pair[1].body.uuid) return std::unexpected(ContactError::duplicate_identity);
    const auto& a = pair[0].body.position;
    const auto& b = pair[1].body.position;
    if (a.y != b.y) return std::unexpected(ContactError::unsupported);
    const auto change = push(b.x - a.x, b.z - a.z);
    std::array result{pair[0].velocity, pair[1].velocity};
    if (!apply_push(result, change)) return std::unexpected(ContactError::capacity);
    return result;
}

std::expected<BirthContact, ContactError>
birth_contact(contracts::Vec3 before, contracts::Vec3 after, contracts::Vec3 velocity) noexcept {
    if (!contracts::within_border(before) || !contracts::within_border(after) || !valid_velocity(velocity))
        return std::unexpected(ContactError::invalid_body);
    constexpr auto calf = *dimensions(contracts::AnimalSpecies::cow, -1);
    const double dx = before.x - after.x, dz = before.z - after.z;
    if (before.y != after.y || std::max(std::abs(dx), std::abs(dz)) >= (width + calf.width) / 2)
        return std::unexpected(ContactError::unsupported);
    const auto impulse = push(dx, dz);
    if (impulse.x != 0) velocity.x -= impulse.x;
    if (impulse.z != 0) velocity.z -= impulse.z;
    if (!valid_velocity(velocity)) return std::unexpected(ContactError::capacity);
    return BirthContact{velocity, impulse};
}
} // namespace circuit::gameplay::animal

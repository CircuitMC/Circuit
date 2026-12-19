// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/entity/uuid.hpp>
#include <bit>
#include <cmath>
#include <cstdint>

namespace circuit::gameplay::animal {

// A controlled adult has a zero speed override, NoGravity and persistence.
// Births get none of those overrides, including after maturity.
// A fed adult that was born in the world keeps a distinct origin even
// while following the same route and steering rules as a summoned adult.
enum class CowOrigin : std::uint8_t {
    stationary, controlled, born, mobile, walking_born = 4, walking_flock = 5, flock_born = 6,
    wild_cow = 7, wild_flock = 8, cage_cow = 9, cage_flock = 10,
    // Off-world spawn eggs keep their own admission origin. Existing
    // walking summons and configured cages remain Overworld records.
    egg_cow = 11, egg_flock = 12
};
enum class CowDecision : std::uint8_t { opening, skip, evaluate };

struct CowActivity {
    entity::Uuid target{}; // zero means no courtship, never a valid entity UUID
    CowOrigin origin{};
    CowDecision next{};
    std::uint8_t elapsed{};
    // Walking adults only. Zero means no waypoint. Codes 1..9 are row-major
    // within the level 3x3 square centered on the actor's current cell.
    std::uint8_t waypoint_code{};
    float yaw{};
    // Count ambient animals separately from explicit persistent summons.
    [[nodiscard]] constexpr bool wild() const noexcept {
        return origin == CowOrigin::wild_cow || origin == CowOrigin::wild_flock;
    }
    [[nodiscard]] constexpr bool from_spawner() const noexcept {
        return origin == CowOrigin::cage_cow || origin == CowOrigin::cage_flock;
    }
    [[nodiscard]] constexpr bool from_spawn_egg() const noexcept {
        return origin == CowOrigin::egg_cow || origin == CowOrigin::egg_flock;
    }
    [[nodiscard]] constexpr bool flock_walking() const noexcept {
        return origin == CowOrigin::walking_flock || origin == CowOrigin::flock_born ||
               origin == CowOrigin::wild_flock || origin == CowOrigin::cage_flock || origin == CowOrigin::egg_flock;
    }
    [[nodiscard]] constexpr bool walking() const noexcept {
        return origin == CowOrigin::mobile || origin == CowOrigin::walking_born ||
               origin == CowOrigin::wild_cow || origin == CowOrigin::cage_cow || origin == CowOrigin::egg_cow ||
               flock_walking();
    }
    [[nodiscard]] constexpr std::uint32_t yaw_bits() const noexcept {
        return std::bit_cast<std::uint32_t>(yaw);
    }
    bool operator==(const CowActivity& b) const noexcept {
        return target == b.target && origin == b.origin && next == b.next && elapsed == b.elapsed &&
               waypoint_code == b.waypoint_code && yaw_bits() == b.yaw_bits();
    }

    [[nodiscard]] bool valid_steering(contracts::Vec3 position) const noexcept {
        if (!walking()) return !waypoint_code && !yaw_bits();
        if (!(yaw >= 0 && yaw <= 360)) return false;
        if (!waypoint_code) return true;
        return target != entity::Uuid{} && valid_waypoint(position, waypoint_code);
    }

    [[nodiscard]] static bool valid_waypoint(contracts::Vec3 position, std::uint8_t code) noexcept {
        if (!code || code > 9 || !contracts::within_border(position) || position.y != std::floor(position.y))
            return false;
        const int index = code - 1;
        return contracts::within_border(contracts::Vec3{
            std::floor(position.x) + index % 3 - 1, position.y, std::floor(position.z) + index / 3 - 1});
    }

    void cancel() noexcept {
        target = {};
        elapsed = 0;
        waypoint_code = 0;
    }

    // Logical server startup only. Replaying a checkpoint and its WAL
    // must continue the saved decision phase and elapsed intervals.
    void restart() noexcept {
        next = CowDecision::opening;
        cancel();
    }
};

// A breed record keeps its species in the owning entity kind. The
// original names and layout remain available to cattle navigation.
using BreedActivity = CowActivity;
using BreedOrigin = CowOrigin;
using BreedDecision = CowDecision;

} // namespace circuit::gameplay::animal

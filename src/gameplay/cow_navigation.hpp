// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "cow_pairing.hpp"
#include "creature_drag.hpp"
#include "ground_path.hpp"
#include <circuit/gameplay/animal_motion.hpp>
#include <expected>
#include <optional>
#include <span>

namespace circuit::gameplay::animal {

// Courtship may target a cow across a wall. Path availability constrains
// walking separately. The caller supplies local, ordered, present cows.
struct CowHeading {
    entity::Uuid target{};
    GroundPath route{};
};
enum class NavigationError { invalid, unavailable, unsupported };

[[nodiscard]] std::expected<CowHeading, NavigationError>
courtship_route(const GroundView&, const Cow& self, std::span<const Cow> candidates, entity::Uuid retained = {});

enum class WalkingInput { damped, direct };
// The movement speed of a grown or young animal before its effects.
[[nodiscard]] float ground_speed(contracts::AnimalSpecies) noexcept;

struct CowMotion {
    contracts::Vec3 position{};
    contracts::Vec3 velocity{};
    bool grounded{};
    float yaw{};
    // Only the current waypoint is retained across calls. Reset it on a
    // target change or when a new approach starts.
    std::optional<contracts::BlockPos> waypoint{};
    AnimalMotionEffects effects{};
    double gravity{.08};
    CreatureDrag contact{};
    std::optional<float> speed{}; // where a saved attribute changes that of the kind
    bool operator==(const CowMotion&) const = default;
};

[[nodiscard]] bool has_walking_floor(const GroundView&, contracts::Vec3 position,
                                    contracts::AnimalSpecies species = contracts::AnimalSpecies::cow);

// An idle or interrupted pursuit still has momentum and gravity. Do
// not ask the pathfinder for a destination in order to coast.
[[nodiscard]] std::expected<CowMotion, NavigationError>
coast_cow(const GroundView&, CowMotion, contracts::AnimalSpecies species = contracts::AnimalSpecies::cow);

// One approach step on ordinary stone. The caller supplies
// the sensor result for this turn. No timer, courtship or world is changed.
[[nodiscard]] std::expected<CowMotion, NavigationError>
walk_toward_cow(const GroundView&, CowMotion, const CowHeading&, WalkingInput, bool follow = true,
                contracts::AnimalSpecies species = contracts::AnimalSpecies::cow);

// All four adult followers can take a one-block dry step.
[[nodiscard]] constexpr int food_step_height(contracts::AnimalSpecies species) noexcept {
    using enum contracts::AnimalSpecies;
    return species == cow || species == sheep || species == pig || species == chicken ? 1 : 0;
}

// The route must reach a loaded standing cell. A removed player's last
// waypoint can finish its current leg before the next sensor decision.
[[nodiscard]] std::expected<CowMotion, NavigationError>
follow_food(const GroundView&, CowMotion, contracts::Vec3 target, WalkingInput, contracts::AnimalSpecies);

// A proposal for one mobile adult and its ordered peers on level terrain.
// Commit movement, timer changes and any birth together after checking the
// destination and reserving identities. An empty path leaves base movement
// to the caller. A copied turn can be retried without changing the world.
struct CowApproach {
    CowMotion motion;
    Pairing pairing;
    std::optional<PathEnd> path;
    std::optional<contracts::Vec3> calf_velocity{};
};

[[nodiscard]] std::expected<CowApproach, NavigationError>
plan_cow_approach(const GroundView&, const Cow& self, std::span<const Cow> peers, CowMotion,
                  std::optional<Courtship>, CowTurn, WalkingInput);

} // namespace circuit::gameplay::animal

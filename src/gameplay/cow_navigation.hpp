// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "cow_pairing.hpp"
#include "ground_path.hpp"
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
struct CowMotion {
    contracts::Vec3 position{};
    contracts::Vec3 velocity{};
    bool grounded{};
    float yaw{};
    // Only the current waypoint is retained across calls. Reset it on a
    // target change or when a new approach starts.
    std::optional<contracts::BlockPos> waypoint{};
    bool operator==(const CowMotion&) const = default;
};

// One gravity-enabled approach step on ordinary stone. The caller supplies
// the sensor result for this turn. No timer, courtship or world is changed.
[[nodiscard]] std::expected<CowMotion, NavigationError>
walk_toward_cow(const GroundView&, CowMotion, const CowHeading&, WalkingInput);

} // namespace circuit::gameplay::animal

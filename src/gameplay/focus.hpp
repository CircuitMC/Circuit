// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::focus {

struct Target {
    AimTarget identity{};
    EntityId actor{};
    contracts::Vec3 feet{};
    double eyes{}, height{}, square{};
    [[nodiscard]] contracts::Vec3 at(double dy) const { return {feet.x, feet.y + dy, feet.z}; }
};

[[nodiscard]] std::optional<Target> select(RuleContext&, const Entity&, AimTarget, double radius, bool search);
void look(Entity&, const Target&, double eyes);
[[nodiscard]] bool monster(const Entity&);

} // namespace circuit::gameplay::detail::focus

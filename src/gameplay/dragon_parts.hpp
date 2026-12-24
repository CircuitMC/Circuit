// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <array>
#include <numbers>

namespace circuit::gameplay::detail {
struct DragonPart {
    Vec3 feet;
    double width, height;
    [[nodiscard]] physics::Aabb box() const noexcept { return physics::box_at(feet, width, height); }
};

// The wire range is one root followed by head, neck, body, three tail
// segments and both wings. A part never owns an entity or a save record.
inline std::array<DragonPart, 8> dragon_parts(const Entity& e) {
    const auto& d = e.dragon();
    constexpr auto rad = std::numbers::pi / 180.;
    const auto p = e.position;
    const auto turn = d.yaw * rad;
    const double x = std::sin(turn), z = -std::cos(turn);
    const auto near = d.past(5, p.y), far = d.past(10, p.y);
    const auto bend = std::clamp((near.height - far.height) * 10. * rad, -1.4, 1.4);
    const auto reach = std::cos(bend);
    const auto look = (d.yaw - d.turn * .01) * rad;
    const double level = d.perched() ? -1. : p.y - near.height;
    const auto front = [&](double length) {
        return Vec3{p.x + std::sin(look)*reach*length, p.y + level + std::sin(bend)*length,
                    p.z - std::cos(look)*reach*length};
    };
    std::array<DragonPart, 8> parts{};
    parts[0] = {front(6.5), 1., 1.};
    parts[1] = {front(5.5), 3., 3.};
    parts[2] = {{p.x + .5*x, p.y, p.z + .5*z}, 5., 3.};
    for (unsigned i = 0; i < 3; ++i) {
        const auto sample = d.past(12 + 2*i, p.y);
        const double angle = (d.yaw + sample.yaw - near.yaw) * rad;
        const double length = 2. * (i + 1);
        parts[i+3] = {{p.x - reach*(1.5*x + std::sin(angle)*length),
                       p.y + sample.height - near.height - (1.5+length)*std::sin(bend) + 1.5,
                       p.z - reach*(1.5*z - std::cos(angle)*length)}, 2., 2.};
    }
    parts[6] = {{p.x - z*4.5, p.y + 2, p.z + x*4.5}, 4., 2.};
    parts[7] = {{p.x + z*4.5, p.y + 2, p.z - x*4.5}, 4., 2.};
    return parts;
}
} // namespace circuit::gameplay::detail

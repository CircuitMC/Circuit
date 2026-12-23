// SPDX-License-Identifier: AGPL-3.0-only
#include "wind_charge.hpp"
#include "entity_bearing.hpp"
#include <cmath>
#include <stdexcept>

namespace circuit::gameplay::detail {

Entity create_wind_charge(EntityKind kind, contracts::Vec3 position, contracts::Vec3 velocity,
                          entity::Uuid owner, const contracts::VersionBundle& bundle) {
    if (kind != EntityKind::wind_charge && kind != EntityKind::breeze_wind_charge)
        throw std::invalid_argument("wind charge kind");
    Entity e{kind};
    e.position = position;
    e.velocity = velocity;
    auto& shot = e.fireball();
    shot.owner = owner;
    shot.fire = bundle.protocol == 769 ? -1 : 0;
    if (velocity.x != 0. || velocity.y != 0. || velocity.z != 0.) {
        shot.yaw = arrow_angle(velocity.z, velocity.x);
        shot.pitch = arrow_angle(std::hypot(velocity.x, velocity.z), velocity.y);
    }
    return e;
}

} // namespace circuit::gameplay::detail

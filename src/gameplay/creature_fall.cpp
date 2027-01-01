// SPDX-License-Identifier: AGPL-3.0-only
#include "creature_fall.hpp"
#include "fall.hpp"
#include "growth.hpp"
#include "internal.hpp"
#include "mount.hpp"

namespace circuit::gameplay::detail {
using contracts::AttributeKey;

bool spike(BlockState s) {
    return growth::name_of(s) == "pointed_dripstone" && growth::value_of(s, "thickness") == "tip" &&
           growth::value_of(s, "vertical_direction") == "up";
}

double creature_fall(RuleContext& ctx, const Entity& body, double distance, double spared) {
    const bool last = ctx.bundle().rules->falls == contracts::FallDistance::with_landing;
    const bool mount = mounts::mount(body.kind);
    const auto safe = body.attribute(AttributeKey::safe_fall_distance, mount ? 6. : 3.,
                                     {{spared, contracts::AttributeOperation::add_value}}) + (body.kind == EntityKind::goat ? 10. : 0.);
    const auto share = body.attribute(AttributeKey::fall_damage_multiplier, mount ? .5 : 1.);
    if (ctx.bundle().rules->id != contracts::portal_rules)
        return fall_points(static_cast<float>(distance), safe, last, share);
    const auto feet = body.position;
    const auto cell = contracts::block_of({feet.x, feet.y - .2, feet.z});
    const auto floor = contracts::within_border(cell) && ctx.world().contains_y(cell.y) ? ctx.block(cell) : blocks::air();
    if (floor.is(BlockType::slime_block)) return 0;
    const auto landing = landing_on(growth::name_of(floor), spike(floor), last);
    return fall_points(static_cast<float>(distance) * landing.share + landing.more, safe, last, share * landing.times);
}

} // namespace circuit::gameplay::detail

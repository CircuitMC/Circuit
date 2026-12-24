// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "sensor.hpp"

namespace circuit::gameplay::vibration {
// Launch is attributed to the thrower, impact to the travelling entity.
// A summoned projectile with no owner has neither a player nor a mob key.
struct Projectile {
    entity::Uuid object{};
    contracts::PlayerKey player{};
    entity::Uuid mob{};

    [[nodiscard]] entity::Uuid owner() const noexcept {
        return player == contracts::PlayerKey{} ? mob : entity::Uuid{player.hi, player.lo};
    }
    void launch(RuleContext& ctx, contracts::Vec3 at) const {
        if (player != contracts::PlayerKey{} && ctx.player_pose(player) == 5) {
            avoided(ctx, at, player);
            return;
        }
        offer(ctx, {Event::projectile_shoot, at, owner()});
    }
    void hit(RuleContext& ctx, contracts::BlockPos p) const {
        if (!dampens(ctx.block(p)))
            offer(ctx, {Event::projectile_land, {p.x + .5, p.y + .5, p.z + .5}, object, owner()});
    }
    void contact(RuleContext& ctx, contracts::Vec3 at) const {
        offer(ctx, {Event::projectile_land, at, object, owner()});
    }
};
} // namespace circuit::gameplay::vibration

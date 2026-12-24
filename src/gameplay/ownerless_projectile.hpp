// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/throwable.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <cmath>
#include <utility>

namespace circuit::gameplay::detail {

// The caller chooses the kind, release, position, velocity and private
// random stream. Start with one validated item and a fresh payload.
[[nodiscard]] inline bool ownerless_projectile(Entity& e, const contracts::ItemStack& single, float yaw, float pitch,
                                                  bool from_dispenser = true) {
    if (!e.matches_kind() || single.count != 1 || !(std::abs(yaw) <= 360.f && std::abs(pitch) <= 90.f)) return false;
    if (e.kind == EntityKind::arrow) {
        if (single.item != items::arrow && single.item != items::spectral_arrow && single.item != items::tipped_arrow)
            return false;
        auto& shot = e.arrow().shot.emplace();
        shot.has_origin = shot.ownerless = true;
        shot.copies_data = from_dispenser && PlayerArrow::has_data(single.components);
        shot.yaw = yaw;
        shot.pitch = pitch;
        if (single != contracts::ItemStack{items::arrow, 1}) shot.projectile = single;
        return true;
    }
    SnowballThrow shot{};
    shot.ownerless = true;
    shot.yaw = yaw;
    shot.pitch = pitch;
    const auto assign = [&](auto& payload, std::uint16_t plain) {
        if (single != contracts::ItemStack{plain, 1}) shot.projectile = single;
        payload.thrown.emplace(std::move(shot));
        return true;
    };
    switch (e.kind) {
    case EntityKind::snowball: return single.item == items::snowball && assign(e.snowball(), items::snowball);
    case EntityKind::egg: return egg_item(single.item) && assign(e.egg(), items::egg);
    case EntityKind::experience_bottle:
        return single.item == items::experience_bottle && assign(e.experience_bottle(), items::experience_bottle);
    case EntityKind::ender_pearl: return single.item == items::ender_pearl && assign(e.ender_pearl(), items::ender_pearl);
    case EntityKind::splash:
        if (single.item != items::splash_potion && single.item != items::lingering_potion) return false;
        e.splash().lingering = single.item == items::lingering_potion;
        // Even an empty potion needs a stack at impact.
        shot.projectile = single;
        e.splash().thrown.emplace(std::move(shot));
        return true;
    default: return false;
    }
}

} // namespace circuit::gameplay::detail

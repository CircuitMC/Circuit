// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <algorithm>

namespace circuit::gameplay::detail {
[[nodiscard]] inline BlockPos patrol_goal(BlockPos p, LevelRandom& random) {
    constexpr auto edge = contracts::world_border;
    for (auto* v : {&p.x, &p.z}) *v = std::clamp(*v + random.next_int(1000) - 500, -edge, edge - 1);
    return p;
}

[[nodiscard]] inline bool lead_patrol(Entity& actor, const GameData* data) {
    if (!raider(actor.kind) || actor.kind == EntityKind::ravager || !data || data->captain_banner.empty())
        return false;
    auto& profile = actor.mob().edit_equipped().profile;
    auto& role = std::get<contracts::RaiderData>(profile.data);
    role.leader = true;
    role.patrolling = !role.raid;
    profile.at(contracts::GearSlot::head) = data->captain_banner;
    profile.drop[std::to_underlying(contracts::GearSlot::head)] = 2.f;
    return true;
}

[[nodiscard]] inline bool drops_omen(const Entity& actor, const GameData* data) {
    if (!data || actor.kind != EntityKind::pillager) return false;
    const auto& p = actor.mob().equipped().profile;
    const auto& role = std::get<contracts::RaiderData>(p.data);
    return role.leader && !role.raid && data->captain(p.at(contracts::GearSlot::head));
}
} // namespace circuit::gameplay::detail

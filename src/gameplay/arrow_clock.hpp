// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {
// Water and an explicit black tint also fade. A bare tipped item or a
// completely empty potion patch has no color to lose.
inline bool arrow_has_color(const PlayerArrow& shot, const GameData* data) {
    if (shot.projectile.item != items::arrow && shot.projectile.item != items::tipped_arrow) return false;
    if (!data || !data->arrow_effects_of) return false;
    const auto effects = data->arrow_effects_of(shot.effect_item());
    return effects && effects->color.has_value();
}

// A replay checkpoint is transparent. An actual level start resets the
// loaded age used by an embedded potion arrow, without extending its life.
// A column returning its entities already resets their tick counts.
inline bool restart_arrow_clock(Entity& entity, const GameData* data) {
    if (entity.kind != EntityKind::arrow || !entity.tick_count) return false;
    const auto& arrow = entity.arrow();
    if (!arrow.in_ground || !arrow.shot) return false;
    if (arrow.shot->projectile.item != items::tipped_arrow && !arrow_has_color(*arrow.shot, data)) return false;
    entity.tick_count = 0;
    return true;
}
} // namespace circuit::gameplay

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {
// A replay checkpoint is transparent. An actual level start resets the
// loaded age used by an embedded tipped arrow, without extending its life.
// A column returning its entities already resets their tick counts.
inline bool restart_tipped_arrow(Entity& entity) {
    if (entity.kind != EntityKind::arrow || !entity.tick_count) return false;
    const auto& arrow = entity.arrow();
    if (!arrow.in_ground || !arrow.shot || arrow.shot->projectile.item != items::tipped_arrow) return false;
    entity.tick_count = 0;
    return true;
}
} // namespace circuit::gameplay

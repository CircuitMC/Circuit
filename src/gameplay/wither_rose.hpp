// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

// The wither rose, as both official servers answer the probe creatures/wither_rose.
namespace circuit::gameplay::detail::roses {

[[nodiscard]] bool is_rose(BlockState);

// The wither and its skeletons never wither.
[[nodiscard]] constexpr bool withers(EntityKind kind) noexcept {
    return kind != EntityKind::wither && kind != EntityKind::wither_skeleton;
}

// The effect of one tick in the flower, not in Peaceful.
void touch(RuleContext&, contracts::EntityId);
void touch(RuleContext&, PlayerAvatar&);

// The wither behind a blow or a skull, or nothing.
[[nodiscard]] entity::Uuid wither_behind(RuleContext&, const Entity& source);

// A creature remembers for 100 ticks the wither that wounded it, unless it
// remembers a player. Another creature takes the place of the wither.
void wounded(RuleContext&, contracts::EntityId victim, const Entity& source);

// Whether the death of this body belongs to a wither.
[[nodiscard]] bool claimed(RuleContext&, const Entity& body);
[[nodiscard]] bool claimed(RuleContext&, const PlayerInventory&);

// The flower of a death that belongs to a wither, after the drops. It is
// planted in the air of the cell, or lies there as an item.
void grow(RuleContext&, contracts::Vec3 feet);

} // namespace circuit::gameplay::detail::roses

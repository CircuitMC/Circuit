// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>

// How far a creature that looks for a target notices a player. Rings of
// twenty of a kind around a player at rest gave the factors on both official
// servers; they multiply the follow range, down to two blocks.
namespace circuit::gameplay::detail::sight {

inline constexpr std::int32_t sneaking_pose = 5;

// The head that hides a player from one kind only. Husks, drowned, strays
// and wither skeletons ignore the heads of their relatives.
[[nodiscard]] constexpr std::uint16_t disguise(EntityKind kind) noexcept {
    switch (kind) {
    case EntityKind::zombie: return items::zombie_head;
    case EntityKind::skeleton: return items::skeleton_skull;
    case EntityKind::creeper: return items::creeper_head;
    case EntityKind::piglin: case EntityKind::piglin_brute: return items::piglin_head;
    default: return 0;
    }
}

[[nodiscard]] inline double range(EntityKind observer, double follow, const PlayerInventory& player, std::int32_t pose) {
    double factor = pose == sneaking_pose ? .8 : 1.;
    static const auto invisibility = effects::id("invisibility").value();
    const auto& active = player.avatar->living.effects;
    if (std::ranges::find(active, invisibility, &effects::Effect::id) != active.end()) {
        // Worn pieces give an unseen player away; bare, a tenth of one does.
        const auto worn = std::ranges::count_if(player.slots.begin() + 5, player.slots.begin() + 9,
                                                [](const auto& stack) { return !stack.empty(); });
        factor *= .7 * (worn ? static_cast<double>(worn) / 4. : .1);
    }
    if (const auto head = disguise(observer); head && player.slots[5].item == head) factor *= .5;
    return factor < 1. ? std::max(2., follow * factor) : follow;
}

} // namespace circuit::gameplay::detail::sight

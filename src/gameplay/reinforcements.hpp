// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// Whom a creature hunts. A fatal wound clears it, so it is read before.
struct Aim {
    contracts::PlayerKey target{};
    entity::Uuid victim{};
    [[nodiscard]] explicit operator bool() const noexcept { return target != contracts::PlayerKey{} || victim != entity::Uuid{}; }
};
[[nodiscard]] inline Aim aim_of(const Entity& e) {
    return e.undead_family() ? Aim{e.undead().activity.target, e.undead().activity.victim} : Aim{};
}

// A wounded zombie, husk, zombie villager or zombified piglin can call
// another of its kind on Hard. `attacked`: the wound has a living source.
// Without one it calls only while it has a target. The newcomer goes for the
// player who struck, or else for the target of the caller, now or `before` the wound.
void call_reinforcements(RuleContext&, contracts::EntityId, bool attacked, Aim before, contracts::PlayerKey by = {});

} // namespace circuit::gameplay::detail

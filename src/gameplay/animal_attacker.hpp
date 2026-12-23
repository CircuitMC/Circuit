// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <stdexcept>

namespace circuit::gameplay::detail {

inline void assign_attacker(Entity& target, AnimalAttacker source) {
    if (!target.set_animal_attacker(source)) throw std::logic_error("invalid animal attacker transition");
}

// The caller has already awarded credit and cleared it on a fatal hit.
// Both versions keep the attacker while the victim is active. Only
// 1.21.8 can recover this reference on a genuine chunk reload.
inline void remember_attacker(Entity& target, contracts::PlayerKey owner, const contracts::VersionBundle& bundle) {
    AnimalAttacker source;
    const bool live_769 = bundle.protocol == 769 && bundle.rules && bundle.rules->id == contracts::portal_rules;
    if ((bundle.protocol == 772 || live_769) && owner != contracts::PlayerKey{}) {
        source.live_769 = live_769;
        source.owner = owner;
        source.player = source.mob = true;
        source.player_stamp = source.mob_stamp = static_cast<std::int32_t>(target.tick_count);
    }
    assign_attacker(target, source);
}

// The original stamps are immutable during an ordinary turn. Only the
// first turn of a converted actor or the end of a reference changes them.
inline AnimalAttacker advance_attacker(const Entity& target) {
    auto source = target.animal_attacker();
    if (source.loading) {
        source.previous_stamp = 0;
        source.loading = false;
    }
    if (source.player && source.player_age(target.tick_count) > player_credit_ticks) {
        source.player = false;
        source.player_stamp = 0;
    }
    if (source.mob && source.elapsed(target.tick_count) > player_credit_ticks) {
        source.mob = false;
        source.mob_stamp = static_cast<std::int32_t>(target.tick_count);
    }
    if (!source.player && !source.mob) {
        source.owner = {};
        source.live_769 = false;
    }
    return source;
}

} // namespace circuit::gameplay::detail

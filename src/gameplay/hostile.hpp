// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <optional>

namespace circuit::gameplay::detail {

// Accepted damage restarts the idle interval even during a protected
// window. Rejected contacts and the normal wound countdown leave it alone.
inline void note_hostile_hit(HostileActivity& activity, float amount) noexcept {
    activity.idle_ticks = 0;
    activity.last_hit = amount;
}

// Both releases accept centre separation 1.3282 for a silverfish
// against a standing player and 1.8282 for a golem. They reject the
// same setups .0002 farther away. Expand both horizontal faces only.
inline constexpr double melee_reach_padding = .8282856485126004;

// Values copied at the start of a hostile turn. Resolving a strike
// may add drops and invalidate references into the entity table.
struct HostileProfile {
    float width, height, speed;
    double eyes, follow;
    float attack;
    bool no_ai, no_gravity, persistent;
    // Not to leave yet, although the idle clock runs.
    bool settling{};
};

// Starts the clocks of a zombified piglin that is angry at a player.
void begin_anger(Entity&, contracts::PlayerKey);
// False requests despawn. Sight gates target acquisition and strikes.
[[nodiscard]] bool sense_hostile(RuleContext&, Entity&, HostileProfile);
// The same decision for an animal, which looks for no target.
[[nodiscard]] bool keep_animal(RuleContext&, Entity&, HostileProfile);
// Steering followed by dry-ground displacement and friction. A positive
// result reports a landing to the creature's own damage resolver.
[[nodiscard]] std::optional<double> walk_hostile(RuleContext&, EntityId, HostileProfile, bool alive,
                                                  std::optional<contracts::Vec3> prey = {});
// Turns the head from the eyes toward a point.
void face(Entity&, contracts::Vec3 eyes, contracts::Vec3 at);
// The clocks of a bow or a trident in the hands of an undead: a tick with
// the target at `at` in sight, one without sight, and the end of the target.
// True means that the creature fights from a distance. A shot appends an
// entity and invalidates references into the table.
[[nodiscard]] bool aim_weapon(RuleContext&, Entity&, contracts::Vec3 at, double height);
void lose_aim(Entity&);
void lower_weapon(Entity&);
// Only a position survives the local target search. Damage can append
// drops, invalidating the target and the attacker references.
[[nodiscard]] std::optional<contracts::Vec3> hunt_ground_mob(RuleContext&, Entity&, HostileProfile);
[[nodiscard]] float melee_strength(RuleContext&, const Entity& attacker, float base);
// Recheck the current hand and armor before applying a melee hit.
void hostile_swing(RuleContext&, const Entity& attacker, contracts::PlayerKey victim, float attack);
// Whether a spider stays calm in the light where it is; nothing when that is
// not known yet.
[[nodiscard]] std::optional<bool> spider_bright(RuleContext&, const Entity&);

} // namespace circuit::gameplay::detail

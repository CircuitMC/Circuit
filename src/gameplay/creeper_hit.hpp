// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "creature_defense.hpp"
#include "blast_impact.hpp"
#include <circuit/gameplay/context.hpp>
#include <optional>

namespace circuit::gameplay::detail {

void ground_reaction(Entity& body, contracts::PlayerKey target, bool call);
[[nodiscard]] std::optional<float> hostile_impact(const Entity&, float amount, bool bypass = false, bool kill = false);
[[nodiscard]] bool wound_hostile_mob(Entity& copy, float amount, bool credited, bool bypass = false,
                                     bool armored = true, bool magical = false, bool kill = false, CreatureDefense defense = {});
[[nodiscard]] bool hit_hostile_mob(RuleContext&, const Entity&, const Entity& projectile, contracts::PlayerKey,
                               contracts::Vec3 impact, float amount, BlastImpact blast = {});
// A guardian hurts at a distance: `beam` is the creature whose magic it is.
void expose_hostile_mob(RuleContext&, EntityId, contracts::TraceKind, float amount, std::uint32_t source = 0,
                        const Entity* beam = nullptr);
[[nodiscard]] bool hit_blast_creature(RuleContext&, const Entity&, const Entity& source, float amount,
                                      contracts::PlayerKey owner = {}, EntityId initiator = {});

void hit_player_blast(RuleContext&, PlayerInventory&, const Entity& source, float amount, contracts::Vec3 push,
                      contracts::PlayerKey owner = {}, EntityId initiator = {});
void detonate_creeper(RuleContext&, const Entity& source);
void detonate_wither(RuleContext&, const Entity& source);
void destroy_crystal(RuleContext&, const Entity&, contracts::PlayerKey owner, bool creative = false);
// No value means a different target kind. A denied hit still
// terminates the flight of a thrown egg, pearl or snowball.
std::optional<bool> hit_decoration(RuleContext&, EntityId, contracts::PlayerKey owner);
void record_blast_source(RuleContext&, const Entity& source, contracts::BlockPos at, contracts::PlayerKey owner,
                         EntityId initiator = {});

inline unsigned blast_power(const Entity& source) noexcept {
    const auto& c = source.creeper();
    return c.explosion_radius * (c.powered ? 2u : 1u);
}

// Capture the detonator before terrain changes or removals can hide it.
inline void record_creeper_source(RuleContext& ctx, const Entity& source, contracts::BlockPos at) {
    ctx.record(contracts::TraceKind::creeper_blast_source, at, source.id.value, blast_power(source),
               ctx.game_rule("mobGriefing") != 0);
}

} // namespace circuit::gameplay::detail

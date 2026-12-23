// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "hostile.hpp"

namespace circuit::gameplay::detail::wardens {

void sound(RuleContext&, const Entity&, contracts::WardenSound, float pitch = 1.f);
[[nodiscard]] std::uint8_t anger(const WardenState&, entity::Uuid);
void provoke(Entity&, entity::Uuid target, unsigned points);
void blast_player(RuleContext&, const Entity&, contracts::PlayerKey, Vec3 unit);
void strike_creature(RuleContext&, const Entity&, const Entity&, Vec3 unit);
void listen(RuleContext&, Entity&);
[[nodiscard]] bool player_target(RuleContext&, contracts::PlayerKey);
[[nodiscard]] bool creature_target(const Entity&);
[[nodiscard]] std::optional<EntityId> nearby_creature(RuleContext&, const Entity&, entity::Uuid);
[[nodiscard]] bool turn(RuleContext&, EntityId, HostileProfile, std::optional<Vec3>& prey);

} // namespace circuit::gameplay::detail::wardens

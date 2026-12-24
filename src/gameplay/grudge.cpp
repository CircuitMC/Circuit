// SPDX-License-Identifier: AGPL-3.0-only
#include "grudge.hpp"
#include "internal.hpp"
#include <circuit/contracts/wildlife.hpp>
#include <circuit/gameplay/avatars.hpp>

namespace circuit::gameplay::detail {
namespace {
using namespace contracts;
namespace wild = contracts::wildlife;

PlayerKey grudge(const Entity& e) {
    switch (e.kind) {
    case EntityKind::zombified_piglin: return e.piglin().angry_at;
    case EntityKind::enderman:
    case EntityKind::iron_golem: return e.mob().angry_at;
    case EntityKind::wolf: return wild::as<wild::Wolf>(e.mob().equipped().profile).angry_at;
    case EntityKind::bee: return wild::as<wild::Bee>(e.mob().equipped().profile).angry_at;
    case EntityKind::polar_bear: return wild::as<wild::PolarBear>(e.mob().equipped().profile).angry_at;
    default: return {};
    }
}
} // namespace

void forgive(RuleContext& ctx, EntityId id) {
    const auto* seen = ctx.peek_entity(id);
    if (!seen) return;
    const auto foe = grudge(*seen);
    if (foe == PlayerKey{}) return;
    const auto* player = ctx.peek_player(foe);
    if (!player || !player->avatar || !player->avatar->living.dead || player->avatar->dimension != ctx.dimension() ||
        !ctx.game_rule("forgiveDeadPlayers")) return;
    auto& e = *ctx.entity(id);
    if (e.kind == EntityKind::zombified_piglin) {
        e.piglin() = {};
        e.zombie().activity.target = {};
        return;
    }
    auto& m = e.mob();
    if (m.activity.target == foe) m.activity.target = {};
    if (m.victim == entity::Uuid{foe.hi, foe.lo}) m.victim = {};
    const auto calm = [](auto& mind) {
        mind.angry_at = {};
        mind.anger = 0;
    };
    switch (e.kind) {
    case EntityKind::wolf: calm(wild::as<wild::Wolf>(m.edit_equipped().profile)); break;
    case EntityKind::bee:
        calm(wild::as<wild::Bee>(m.edit_equipped().profile));
        wild::as<wild::Bee>(m.edit_equipped().profile).rolling = false;
        break;
    case EntityKind::polar_bear: calm(wild::as<wild::PolarBear>(m.edit_equipped().profile)); break;
    default:
        m.angry_at = {};
        m.anger_time = 0;
        if (e.kind == EntityKind::enderman) m.enderman = {.carried = m.enderman.carried, .restored_hurt = m.enderman.restored_hurt};
    }
}
} // namespace circuit::gameplay::detail

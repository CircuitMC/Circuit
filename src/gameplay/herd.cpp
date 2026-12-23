// SPDX-License-Identifier: AGPL-3.0-only
#include "nether_mobs.hpp"
#include "block_ray.hpp"
#include "team_rules.hpp"
#include "internal.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::nether {
using namespace contracts;

void alarm(RuleContext& ctx, PlayerKey key, Vec3 at, bool sight, EntityId hurt) {
    const auto* inventory = ctx.peek_player(key);
    if (!inventory || !inventory->avatar || inventory->avatar->dimension != ctx.dimension() ||
        !survival_like(inventory->avatar->game_mode) || !ctx.difficulty()) return;
    const auto p = inventory->avatar->position;
    const Vec3 eye{p.x, p.y + (ctx.player_pose(key) == 5 ? 1.27f : 1.62f), p.z};
    const physics::Aabb box{at.x - 16., at.y - 16., at.z - 16., at.x + 16., at.y + 16., at.z + 16.};
    for (const auto id : entities_intersecting(ctx, box)) {
        const auto* actor = ctx.peek_entity(id);
        if (id == hurt || !actor || (!hurt.value ? actor->kind != EntityKind::piglin : !pig(actor->kind)) ||
            actor->mob().no_ai || actor->mob().equipped().profile.young() || !actor->mob().health ||
            team_rules::allied(ctx, key, actor->uuid)) continue;
        const auto pos = actor->position;
        if (std::hypot(p.x - pos.x, p.y - pos.y, p.z - pos.z) >= 16.) continue;
        if (sight && first_block(ctx, {pos.x, pos.y + *entity_eye_height(*actor), pos.z}, eye, RayPurpose::item)) continue;
        auto& member = *ctx.entity(id);
        anger(member, key);
        auto& m = member.mob();
        if (!m.equipped().admire) {
            clear(member);
            m.activity.target = key;
        }
    }
}

void guard(RuleContext& ctx, PlayerKey key, BlockState block, bool opened) {
    switch (block.type()) {
    case BlockType::chest: case BlockType::barrel: case BlockType::ender_chest: case BlockType::shulker_box:
        break;
    default: {
        if (opened) return;
        const auto state = physics::registry_state_of(block);
        const auto id = state ? registry::block_of(*state) : std::nullopt;
        if (!id) return;
        const auto name = registry::block(*id).name;
        if (name != "gold_block" && name != "gilded_blackstone" && name != "raw_gold_block" &&
            name != "gold_ore" && name != "deepslate_gold_ore" && name != "nether_gold_ore") return;
        break;
    }
    }
    if (const auto who = ctx.presence_of(key); who && !who->spectator) alarm(ctx, key, who->position, opened);
}

Vec3 toss(RuleContext& ctx, EntityId source, double x, double z, double resistance) {
    auto* actor = ctx.entity(source);
    if (!actor || !boar(actor->kind) || actor->mob().equipped().profile.young()) return {};
    const auto length = std::hypot(x, z);
    const auto strength = std::max(0., 1. - resistance);
    if (length < 1.e-5 || strength == 0.) return {};
    auto random = own_random(*actor);
    const auto amplitude = strength * (random.next_float() * .5f + .2f);
    const auto angle = (random.next_int(21) - 10) * std::numbers::pi / 180.;
    const auto up = strength * random.next_float() * .5;
    keep_random(*actor, random);
    return {amplitude * (x * std::cos(angle) - z * std::sin(angle)) / length,
            up, amplitude * (z * std::cos(angle) + x * std::sin(angle)) / length};
}
} // namespace circuit::gameplay::detail::nether

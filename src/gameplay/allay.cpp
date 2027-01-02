// SPDX-License-Identifier: AGPL-3.0-only
#include "gifts.hpp"
#include "block_ray.hpp"
#include "entity_bearing.hpp"
#include "criteria.hpp"
#include "internal.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::gifts {
using namespace contracts;
namespace {
double range(Vec3 p, Vec3 q) { return std::hypot(q.x - p.x, q.y - p.y, q.z - p.z); }

std::optional<Vec3> receiver(RuleContext& ctx, const Entity& e, AllayData& a) {
    if (a.note_block) {
        const auto p = a.note_block->position;
        const Vec3 center{p.x + .5, p.y + .5, p.z + .5};
        if (a.note_block->dimension == ctx.dimension() && range(e.position, center) <= 1024 &&
            ctx.block(p).type() == BlockType::note_block) return center;
        a.note_block.reset();
        a.note_ticks = 0;
    }
    if (a.liked_player != PlayerKey{}) {
        const auto player = ctx.presence_of(a.liked_player);
        if (player && !player->spectator && range(e.position, player->position) <= 64.) {
            auto target = player->position;
            const auto pose = ctx.player_pose(player->player);
            target.y += player::tall(pose == 3 || pose == 1 || pose == 4 ? .4f : pose == 5 ? 1.27f : 1.62f, pose);
            return target;
        }
    }
    return {};
}

bool accepts(RuleContext& ctx, const EquipmentProfile& p, const ItemStack& item) {
    const auto& sample = p.gear[0];
    if (sample.empty() || sample.item != item.item) return false;
    if (const auto* data = ctx.data(); data && data->potion_of &&
        data->potion_of(sample.components) != data->potion_of(item.components)) return false;
    if (p.inventory.empty()) return true;
    const auto& slot = p.inventory.front();
    return slot.same_kind(item) && slot.count < items::max_stack(slot);
}

void take(RuleContext& ctx, EntityId id, EntityId source) {
    auto& p = ctx.entity(id)->mob().edit_equipped().profile;
    const auto* item = ctx.peek_entity(source);
    const auto before = item->item().stack;
    const auto pos = block_of(item->position);
    const auto limit = items::max_stack(before);
    const int count = p.inventory.empty() ? 0 : p.inventory.front().count;
    const int add = std::min<int>(limit - count, before.count);
    if (add <= 0) return;
    if (!count) p.inventory.push_back(before);
    p.inventory.front().count = static_cast<std::uint8_t>(count + add);
    ctx.record(TraceKind::mob_collect, pos, source.value, id.value, add);
    criteria::given(ctx, *ctx.peek_entity(source), *ctx.peek_entity(id));
    if (add == before.count) {
        ctx.record(TraceKind::entity_removed, pos, source.value, std::to_underlying(RemovalReason::picked_up));
        ctx.remove_entity(source);
    } else {
        auto& rest = ctx.entity(source)->item().stack;
        rest.count -= add;
        ctx.record(TraceKind::entity_stack_changed, pos, source.value, pack_stack(before), pack_stack(rest));
    }
}

void offer(RuleContext& ctx, Entity& actor, Vec3 target) {
    auto& p = actor.mob().edit_equipped().profile;
    auto gift = p.inventory.front();
    gift.count = 1;
    if (!--p.inventory.front().count) p.inventory.clear();
    p.pickup = false;
    std::get<AllayData>(p.data).pickup_delay = 59;
    ctx.credit(std::get<AllayData>(p.data).liked_player,
               {.trigger = "minecraft:allay_drop_item_on_block", .at = block_of(target), .stack = gift});
    const auto origin = actor.position;
    target.y += 1;
    const auto d = range(origin, target);
    Vec3 velocity{};
    if (d > 1.e-4) velocity = {(target.x - origin.x) / d * .2f, (target.y - origin.y) / d * .3f,
                                (target.z - origin.z) / d * .2f};
    if (ctx.now() % 7 == 0 && !actor.mob().silent) {
        auto random = own_random(actor);
        if (random.next_double() < .9) {
            static constexpr float pitches[]{.5625f, .625f, .75f, .9375f, 1.f, 1.125f, 1.25f, 1.5f, 1.875f, 2.f};
            projectile_sound(ctx, TraceKind::allay_throw, actor.id, origin, pitches[random.next_int(std::size(pitches))]);
        }
        keep_random(actor, random);
    }
    drop(ctx, actor, gift, velocity, .2);
}
} // namespace

std::optional<Vec3> gather(RuleContext& ctx, EntityId id) {
    auto& e = *ctx.entity(id);
    auto& state = e.mob().edit_equipped();
    if (state.dancing) return {};
    auto& p = state.profile;
    const auto target = receiver(ctx, e, std::get<AllayData>(p.data));
    const auto feet = e.position;
    if (!p.inventory.empty() && target) {
        if (range(feet, *target) > 3.) return target;
        offer(ctx, e, *target);
        return {};
    }
    if (p.pickup && ctx.game_rule("mobGriefing")) {
        const auto box = entity_box(e);
        const auto touch = box.inflate(1., 1., 1.);
        std::optional<Vec3> goal;
        double best = 32.;
        for (auto id2 : entities_intersecting(ctx, box.inflate(32., 16., 32.))) {
            const auto* item = ctx.peek_entity(id2);
            if (!item || item->kind != EntityKind::item || item->item().pickup_delay ||
                !accepts(ctx, p, item->item().stack)) continue;
            if (touch.intersects(entity_box(*item))) {
                take(ctx, id, id2);
                return {};
            }
            const auto distance = range(feet, item->position);
            const Vec3 from{feet.x, feet.y + .36f, feet.z};
            if (distance < best && !first_block(ctx, from, item->position, RayPurpose::item)) {
                goal = item->position;
                best = distance;
            }
        }
        if (goal) return goal;
    }
    if (target && range(feet, *target) > 4.) return target;
    return {};
}

void steer(Entity& e, std::optional<Vec3> target, Vec3& velocity) {
    auto& m = e.mob();
    m.no_gravity = true;
    if (!target) return;
    const auto dx = target->x - e.position.x, dy = target->y - e.position.y, dz = target->z - e.position.z;
    const auto d = std::hypot(dx, dy, dz);
    if (d < .25) return;
    const auto scale = .1f / d;
    velocity.x += scale * dx;
    velocity.y += scale * dy;
    velocity.z += scale * dz;
    m.head_yaw = m.yaw = arrow_angle(dx, dz) - 90.f;
    m.pitch = std::clamp(-arrow_angle(std::hypot(dx, dz), dy), -90.f, 90.f);
}
} // namespace circuit::gameplay::detail::gifts

// SPDX-License-Identifier: AGPL-3.0-only
#include "stand.hpp"
#include "internal.hpp"
#include "cake.hpp"
#include "sensor.hpp"
#include "statistics.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <cmath>
#include <circuit/gameplay/equipment.hpp>
#include <stdexcept>

namespace circuit::gameplay::detail::stand {
namespace {
using namespace contracts;
const StandData& shape(const Entity& body) {
    return std::get<StandData>(body.mob().equipped().profile.data);
}

bool protected_stand(const Entity& body, bool creative) {
    const auto& form = shape(body);
    return form.marker || form.invisible || (body.mob().invulnerable && !creative);
}

bool enough(RuleContext& ctx, const Entity& body, bool frame, bool gear) {
    if (!ctx.game_rule("doTileDrops")) return true;
    unsigned count = frame ? 1U : 0U;
    if (gear) for (const auto& s : body.mob().equipped().profile.gear) count += !s.empty();
    return !count || (ctx.final_ids() && ctx.can_spawn_linked(count));
}

void feedback(RuleContext& ctx, const Entity& body, unsigned action, bool direct) {
    const auto feet = body.position;
    const auto pos = block_of(feet);
    ctx.record(TraceKind::stand_struck, pos, body.id.value, action,
        (direct ? 1U : 0U) | (shape(body).small ? 2U : 0U) | (body.mob().silent ? 4U : 0U));
    if (action >= 2)
        ctx.record(TraceKind::stand_position, pos, double_bits(feet.x), double_bits(feet.y), double_bits(feet.z));
}

// Block loot and equipment use two different block positions. Hold a
// snapshot before either append, including an equipment-only destruction.
void destroy(RuleContext& ctx, const Entity& target, bool direct, bool particles, bool creative) {
    const auto body = target;
    auto pos = block_of(body.position);
    const bool frame = !creative && particles;
    if (!enough(ctx, body, frame, !creative)) throw std::overflow_error("cannot reserve armor stand items");
    feedback(ctx, body, particles ? 3 : 2, direct);
    if (!creative && ctx.game_rule("doTileDrops")) {
        if (frame) {
            ItemStack stack{items::armor_stand, 1};
            stack.components = body.animal_name();
            pop_resource(ctx, pos, stack);
        }
        auto gear = pos;
        ++gear.y;
        for (const auto& stack : body.mob().equipped().profile.gear)
            if (!stack.empty()) pop_resource(ctx, gear, stack);
    }
    ctx.record(TraceKind::entity_removed, pos, body.id.value, static_cast<std::uint64_t>(RemovalReason::hurt));
    ctx.remove_entity(body.id);
}
} // namespace

namespace {
using Slot = contracts::GearSlot;
unsigned mask(Slot slot) noexcept {
    // The disabled-slots bit index is neither the inventory index
    // nor the order of the wire equipment array.
    constexpr unsigned bits[]{0, 5, 1, 2, 3, 4};
    return 1U << bits[std::to_underlying(slot)];
}

Slot preferred(const ItemStack& stack) {
    if (const auto* piece = equipment::wearable(stack.item)) return static_cast<Slot>(piece->slot);
    return stack.item == items::shield ? Slot::offhand : Slot::mainhand;
}

Slot pointed(const EquipmentProfile& p, float y, bool small) {
    const double h = small ? 2. * y : y;
    const auto has = [&](Slot slot) { return !p.at(slot).empty(); };
    if (h >= .1 && h < (small ? .9 : .55) && has(Slot::feet)) return Slot::feet;
    if (h >= (small ? 1.2 : .9) && h < (small ? 1.9 : 1.6) && has(Slot::chest)) return Slot::chest;
    if (h >= .4 && h < (small ? 1.4 : 1.2) && has(Slot::legs)) return Slot::legs;
    if (h >= 1.6 && has(Slot::head)) return Slot::head;
    if (!has(Slot::mainhand) && has(Slot::offhand)) return Slot::offhand;
    return Slot::mainhand;
}
} // namespace

namespace {
// A new stand with the name its item carries; nothing for an item with
// components that a stand cannot take over.
std::optional<Entity> made(const RuleContext& ctx, const ItemStack& stack, Vec3 feet, float yaw) {
    auto one = stack;
    one.count = 1;
    const auto name = animal_item_name(one, ctx.bundle().protocol);
    if (!name) return {};
    Entity body{EntityKind::armor_stand};
    body.position = feet;
    body.mob().yaw = body.mob().head_yaw = yaw;
    if (!name->empty() && !body.set_animal_name(*name, false)) return {};
    if (entity_payload_fault(body)) return {};
    return body;
}

bool can_add(RuleContext& ctx, Vec3 feet) {
    return within_border(feet) && entity_level(ctx, feet.y) && ctx.chunk_generation(chunk_of(block_of(feet))) &&
           ctx.final_ids() && ctx.can_spawn_linked(1);
}

// Neither blocks nor bodies may be in the way of a hand.
bool room(RuleContext& ctx, const physics::Aabb& box) {
    const auto release = ctx.bundle().schema.content_release;
    const auto low = block_of({box.min_x, box.min_y - 1., box.min_z}), high = block_of({box.max_x, box.max_y, box.max_z});
    for (int x = low.x; x <= high.x; ++x) for (int y = low.y; y <= high.y; ++y) for (int z = low.z; z <= high.z; ++z) {
        const BlockPos cell{x, y, z};
        if (!ctx.world().contains_y(y)) continue;
        for (const auto& b : physics::collision_boxes(ctx.block(cell), release))
            if (box.intersects({x + b.min_x, y + b.min_y, z + b.min_z, x + b.max_x, y + b.max_y, z + b.max_z})) return false;
    }
    for (const auto& who : ctx.presences())
        if (!who.spectator && box.intersects(player::body(who.position, ctx.player_pose(who.player)))) return false;
    return entities_intersecting(ctx, box).empty();
}

void appear(RuleContext& ctx, const Entity& body, PlayerKey who) {
    const auto id = ctx.spawn_entity(body);
    const auto& live = *ctx.peek_entity(id);
    record_spawn(ctx, id, live);
    feedback(ctx, live, 4, false);
    vibration::block(ctx, vibration::Event::entity_place, block_of(body.position), who);
}
} // namespace

Result<std::function<void()>> place(RuleContext& ctx, const PlayerUse& use, BlockState clicked) {
    const auto* inv = ctx.peek_player(use.player);
    if (!inv || !cake::active(ctx, use, *inv)) return std::unexpected(ErrorCode::not_usable);
    const bool here = block_replaceable(clicked);
    if (!(use.reach & 1) || (!here && !(use.reach & 2))) return std::unexpected(ErrorCode::out_of_reach);
    const auto cell = here ? use.pos : use.pos.relative(use.face);
    const Vec3 feet{cell.x + .5, static_cast<double>(cell.y), cell.z + .5};
    if (!in_world(ctx.world(), cell) || !can_add(ctx, feet)) return std::unexpected(ErrorCode::not_usable);
    // It looks at the player, in one of eight directions.
    const auto turn = std::remainder(static_cast<double>(inv->avatar->yaw) + 180., 360.);
    const auto yaw = static_cast<float>(std::remainder(std::floor((turn + 22.5) / 45.) * 45., 360.));
    const auto body = made(ctx, inv->slots[use.slot], feet, yaw);
    if (!body || !room(ctx, entity_box(*body))) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, use, body = *body] {
        appear(ctx, body, use.player);
        auto& mine = ctx.player(use.player);
        statistics::item(ctx, mine, statistics::used, items::armor_stand);
        if (!use.survival) return;
        auto& stack = mine.slots[use.slot];
        if (!--stack.count) stack = {};
        record_slot(ctx, mine, use.slot);
    };
}

bool dispense(RuleContext& ctx, BlockPos front, Direction facing, const ItemStack& stack) {
    if (!in_world(ctx.world(), front)) return false;
    const Vec3 feet{front.x + .5, static_cast<double>(front.y), front.z + .5};
    if (!can_add(ctx, feet)) return false;
    const float yaw = facing == Direction::north ? -180.f : facing == Direction::west ? 90.f : facing == Direction::east ? -90.f : 0.f;
    const auto body = made(ctx, stack, feet, yaw);
    if (!body) return false;
    appear(ctx, *body, {});
    if (ctx.bundle().rules->id == contracts::portal_rules) (void)ctx.random_float();
    return true;
}

Result<std::function<void()>> exchange(RuleContext& ctx, PlayerKey who, const Entity& body, std::uint8_t slot,
                                       ItemStack hand, bool creative, float height) {
    const auto& form = shape(body);
    const auto& p = body.mob().equipped().profile;
    if (form.marker || !std::isfinite(height)) return std::unexpected(ErrorCode::not_usable);
    auto where = hand.empty() ? pointed(p, height, form.small) : preferred(hand);
    if (form.disabled & mask(where)) where = Slot::mainhand;
    const bool arm = where == Slot::mainhand || where == Slot::offhand;
    if ((form.disabled & mask(where)) || (!hand.empty() && arm && !form.arms))
        return std::unexpected(ErrorCode::not_usable);
    auto gear = p.at(where);
    if ((form.disabled & (mask(where) << (gear.empty() ? 16 : 8))) ||
        (hand.empty() && gear.empty()) || (hand.count > 1 && !gear.empty()))
        return std::unexpected(ErrorCode::not_usable);
    if (gear.empty()) {
        gear = hand;
        gear.count = 1;
        if (!creative && !--hand.count) hand = {};
    } else std::swap(hand, gear);
    return [&ctx, who, id = body.id, slot, where, hand, gear] {
        auto& inventory = ctx.player(who);
        auto& actor = *ctx.entity(id);
        actor.mob().edit_equipped().profile.at(where) = gear;
        if (inventory.slots[slot] != hand) {
            inventory.slots[slot] = hand;
            record_slot(ctx, inventory, slot);
        }
    };
}
Result<void> attack(RuleContext& ctx, const Entity& body, const PlayerInventory& player, std::uint64_t admission) {
    const auto& actor = *player.avatar;
    const bool creative = actor.game_mode == 1;
    const bool blocked = protected_stand(body, creative) || actor.game_mode == 2;
    const bool remove = !blocked && (creative || body.mob().equipped().hit_window);
    if (remove && !enough(ctx, body, !creative, !creative)) return std::unexpected(ErrorCode::not_usable);
    ctx.record(TraceKind::player_attack, block_of(actor.position), player.player.hi, player.player.lo, admission);
    if (remove) destroy(ctx, body, true, true, creative);
    else {
        feedback(ctx, body, blocked ? 0 : 1, true);
        // At exactly five elapsed ticks the second strike still breaks it.
        if (!blocked) ctx.entity(body.id)->mob().edit_equipped().hit_window = 6;
    }
    return {};
}

bool blasted(RuleContext& ctx, const Entity& body) {
    if (protected_stand(body, false)) return false;
    destroy(ctx, body, false, false, false);
    return true;
}

bool impact(RuleContext& ctx, const Entity& body, const Entity& source, bool radial, bool creative) {
    if (protected_stand(body, creative)) return false;
    const bool blast = radial || source.kind == EntityKind::creeper || source.kind == EntityKind::end_crystal ||
                       source.kind == EntityKind::firework_rocket;
    if (!blast && source.kind != EntityKind::arrow && source.kind != EntityKind::trident &&
        !source.directional_projectile()) return false;
    destroy(ctx, body, false, !blast, !blast && creative);
    return true;
}

void burn(RuleContext& ctx, EntityId id, TraceKind kind, std::uint32_t source) {
    const auto& body = *ctx.peek_entity(id);
    if (protected_stand(body, false) || !body.mob().health) return;
    namespace hit = contracts::animal_arrow_event;
    const bool fire = kind == TraceKind::animal_environment_hurt &&
                      hit::environment(source) == hit::Environment::in_fire;
    if (kind != TraceKind::animal_arrow_burn && !fire) return;
    auto& m = ctx.entity(id)->mob();
    const float next = m.health - (fire ? .15f : 4.f);
    // The environment scan still owns its reference until the end
    // of the contact pass. Its caller retires a broken stand there.
    m.health = next <= .5f ? 0.f : next;
}

bool retire(RuleContext& ctx, EntityId id) {
    const auto* body = ctx.peek_entity(id);
    if (!body || body->mob().health) return false;
    destroy(ctx, *body, false, false, false);
    return true;
}
} // namespace circuit::gameplay::detail::stand

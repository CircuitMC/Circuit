// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "passive_spawn.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/contracts/instrument.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>

namespace circuit::gameplay::detail {

namespace {
using contracts::AnimalVariant;
using contracts::ErrorCode;
using contracts::PlayerKey;
using Plan = contracts::Result<std::function<void()>>;

// Keep inert custom data and a possible use timer on the stack. In particular,
// never ignore an entity_data override or silently drop a custom entity name.
bool supported(const ItemStack& item, int protocol) {
    if (item.empty() || item.damage || item.count > items::max_stack(item)) return false;
    const auto& patch = item.components;
    if (patch.empty()) return true;
    const auto removed = contracts::removes_use_cooldown(patch);
    if (patch.protocol() != protocol || patch.removed().size() != static_cast<std::size_t>(removed)) return false;
    std::size_t allowed = 0;
    if (!patch.added().empty() && patch.added().front().type == 0) {
        const auto& tag = patch.added().front().value;
        if (tag.empty() || tag.front() != std::byte{10}) return false;
        ++allowed;
    }
    if (!removed && contracts::use_cooldown(patch)) ++allowed;
    return patch.added().size() == allowed;
}

struct Hand {
    PlayerKey player;
    std::uint8_t slot;
    EntityKind kind;
    bool consume;

    void finish(RuleContext& ctx) const {
        if (!consume) return;
        auto& inv = ctx.player(player);
        if (--inv.slots[slot].count == 0) inv.slots[slot] = {};
        record_slot(ctx, inv, slot);
    }
};

std::optional<Hand> current(RuleContext& ctx, PlayerKey player, std::uint8_t slot) {
    const auto* inv = ctx.peek_player(player);
    const auto here = ctx.presence_of(player);
    if (!inv || !inv->avatar || !here || here->spectator || ctx.bundle().rules->id != contracts::portal_rules)
        return {};
    const auto& a = *inv->avatar;
    if (a.living.dead || a.living.health <= 0 || a.awaiting_credits || a.sleeping_at ||
        a.dimension != ctx.dimension() || a.position != here->position || a.held > 8 || a.held != here->held ||
        (slot != contracts::offhand_slot && slot != contracts::hotbar_first + a.held) ||
        (a.game_mode != 1 && !survival_like(a.game_mode)))
        return {};
    const auto& held = inv->slots[slot];
    const auto kind = spawn_egg_kind(held.item);
    if (!kind || !supported(held, ctx.bundle().protocol)) return {};
    return Hand{player, slot, *kind, a.game_mode != 1};
}

bool can_add(RuleContext& ctx, contracts::Vec3 feet) {
    return contracts::within_border(feet) && ctx.world().contains_position_y(feet.y) &&
           ctx.chunk_generation(contracts::chunk_of(contracts::block_of(feet))) &&
           ctx.final_ids() && ctx.can_spawn_linked(1);
}

// Relative counts from 7,680 frozen egg placements across the two releases.
// Pool the rare colors after permuting white, black and brown by climate.
// These weights are an estimate, independent of the external random stream.
std::uint8_t coat(RuleContext& ctx, AnimalVariant climate) {
    const int draw = ctx.random_int(7680);
    if (draw < 11) return 6;                           // pink
    if (draw < 11 + 366) return 7;                     // gray
    if (draw < 11 + 366 + 386) return 8;               // light gray
    if (draw < 11 + 366 + 386 + 238) return climate == AnimalVariant::warm ? 15 : 12;
    if (draw < 11 + 366 + 386 + 238 + 388) return climate == AnimalVariant::temperate ? 15 : 0;
    return climate == AnimalVariant::cold ? 15 : climate == AnimalVariant::warm ? 12 : 0;
}

Plan adult(RuleContext& ctx, Hand hand, contracts::Vec3 feet) {
    if (!can_add(ctx, feet)) return std::unexpected(ErrorCode::not_usable);
    auto climate = AnimalVariant::temperate;
    if (hand.kind != EntityKind::endermite) {
        if (ctx.dimension() != contracts::DimensionId::overworld) return std::unexpected(ErrorCode::unsupported);
        if (ctx.bundle().protocol == 772) {
            const auto biome = ctx.biome_at(contracts::block_of(feet));
            if (biome.empty()) return std::unexpected(ErrorCode::not_usable);
            climate = animal::climate_variant(biome);
        }
    }
    return [&ctx, hand, feet, climate] {
        Entity body{hand.kind};
        body.position = feet;
        const auto yaw = 360.F * ctx.random_float();
        if (hand.kind == EntityKind::endermite) {
            auto& mite = body.endermite();
            mite.yaw = mite.head_yaw = yaw;
            keep_random(body, LevelRandom{ctx.random_draws([](LevelRandom& random) { return random.next_long(); })});
        } else {
            auto& stock = body.animal();
            stock.activity.origin = hand.kind == EntityKind::cow ? animal::BreedOrigin::mobile :
                                                                    animal::BreedOrigin::walking_flock;
            stock.activity.yaw = yaw;
            if (hand.kind == EntityKind::sheep) stock.wool_color = coat(ctx, climate);
            else stock.variant = climate;
            if (hand.kind == EntityKind::chicken) stock.timers.egg_lay_time = 6000 + ctx.random_int(6000);
        }
        const auto id = ctx.spawn_entity(body);
        record_spawn(ctx, id, *ctx.peek_entity(id));
        ctx.record(TraceKind::spawn_egg_sound, contracts::block_of(feet), id.value, hand.player.hi, hand.player.lo);
        hand.finish(ctx);
    };
}

Plan retarget(RuleContext& ctx, Hand hand, BlockPos pos) {
    const auto species = animal_species(hand.kind);
    const auto* cage = ctx.peek_block_entity(pos);
    if (!species || ctx.dimension() != contracts::DimensionId::overworld ||
        !cage || !cage->spawner || !cage->spawner->valid())
        return std::unexpected(ErrorCode::not_usable);
    return [&ctx, hand, pos, species = *species] {
        // A successful re-selection sends the tile update even if the
        // species is unchanged. Timers, limits and block order survive.
        ctx.block_entity(pos)->spawner->species = species;
        ctx.record(TraceKind::spawner_reset, pos, 1, 2);
        hand.finish(ctx);
    };
}
} // namespace

Plan plan_spawn_egg(RuleContext& ctx, const contracts::PlayerUse& use, BlockState clicked) {
    const auto hand = current(ctx, use.player, use.slot);
    if (!hand) return std::unexpected(ErrorCode::not_usable);
    if (!(use.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
    if (is_passive_spawner(clicked)) return retarget(ctx, *hand, use.pos);
    const auto release = ctx.bundle().schema.content_release;
    const bool adjacent = !physics::collision_boxes(clicked, release).empty();
    if (adjacent && !(use.reach & 2)) return std::unexpected(ErrorCode::out_of_reach);
    const auto target = adjacent ? use.pos.relative(use.face) : use.pos;
    if (!in_world(ctx.world(), target) || !ctx.chunk_generation(contracts::chunk_of(target)))
        return std::unexpected(ErrorCode::not_usable);

    // Descend a cell from above the target. An upward face also checks
    // the support itself, so slabs and fences give different feet heights.
    const auto box = entity_box(Entity{hand->kind});
    const int depth = adjacent && use.face == Direction::up ? 1 : 0;
    double height = target.y - depth;
    for (int dy = 0; dy <= depth; ++dy) {
        const auto cell = dy ? use.pos : target;
        for (const auto& shape : physics::collision_boxes(ctx.block(cell), release)) {
            if (shape.max_x <= .5 + box.min_x || shape.min_x >= .5 + box.max_x ||
                shape.max_z <= .5 + box.min_z || shape.min_z >= .5 + box.max_z)
                continue;
            const double surface = cell.y + shape.max_y;
            if (surface <= target.y + 1) height = std::max(height, surface);
        }
    }
    return adult(ctx, *hand, {target.x + .5, height, target.z + .5});
}

Plan plan_spawn_egg(RuleContext& ctx, const contracts::PlayerUseItem& use, BlockPos source) {
    const auto hand = current(ctx, use.player, use.slot);
    if (!hand || use.reach > (hand->consume ? 4.5 : 5.)) return std::unexpected(ErrorCode::not_usable);
    return adult(ctx, *hand, {source.x + .5, static_cast<double>(source.y), source.z + .5});
}

Plan plan_spawn_offspring(RuleContext& ctx, PlayerKey player, std::uint8_t slot, const Entity& parent) {
    const auto hand = current(ctx, player, slot);
    if (!hand || parent.kind != hand->kind || !animal_species(parent.kind) ||
        !breeding_host(parent.kind, animal::BreedOrigin::born, ctx.dimension()) || !can_add(ctx, parent.position))
        return std::unexpected(ErrorCode::not_usable);
    // A matching child copies the parent's appearance, even from a baby.
    // This path does not court, mature, heal or otherwise edit the parent.
    return [&ctx, hand = *hand, feet = parent.position, color = parent.animal().wool_color,
            variant = parent.animal().variant] {
        Entity child{hand.kind};
        child.position = feet;
        auto& baby = child.animal();
        baby.activity.origin = animal::BreedOrigin::born;
        baby.timers.age = -24000;
        baby.wool_color = color;
        baby.variant = variant;
        if (hand.kind == EntityKind::chicken) baby.timers.egg_lay_time = 6000 + ctx.random_int(6000);
        const auto id = ctx.spawn_entity(child);
        record_spawn(ctx, id, *ctx.peek_entity(id));
        ctx.record(TraceKind::spawn_egg_child, contracts::block_of(feet), hand.slot == contracts::offhand_slot,
                   hand.player.hi, hand.player.lo);
        hand.finish(ctx);
    };
}
} // namespace circuit::gameplay::detail

// SPDX-License-Identifier: AGPL-3.0-only
#include "wild_care.hpp"
#include "container_use.hpp"
#include "internal.hpp"
#include "criteria.hpp"
#include "leash.hpp"
#include "item_wear.hpp"
#include "mob_reward.hpp"
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rng.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::care {
using namespace contracts;
using namespace contracts::wildlife;
namespace {
struct Ingredient {
    std::string_view effect;
    int ticks;
};

Ingredient flower(std::uint16_t item) {
    using namespace items;
    switch (item) {
    case dandelion: case blue_orchid: return {"saturation", 7};
    case open_eyeblossom: case azure_bluet: return {"blindness", 220};
    case closed_eyeblossom: return {"nausea", 140};
    case red_tulip: case white_tulip: case orange_tulip: case pink_tulip: return {"weakness", 140};
    case allium: return {"fire_resistance", 60};
    case cornflower: return {"jump_boost", 100};
    case lily_of_the_valley: return {"poison", 220};
    case oxeye_daisy: return {"regeneration", 140};
    case poppy: case torchflower: return {"night_vision", 100};
    case wither_rose: return {"wither", 140};
    default: return {};
    }
}

ItemStack stew(int schema, const Mooshroom& m) {
    if (!m.effect) return {items::mushroom_stew, 1};
    std::vector<std::byte> bytes{std::byte{1}, std::byte(m.effect - 1)};
    auto ticks = static_cast<std::uint32_t>(m.duration);
    while (ticks > 127) {
        bytes.push_back(std::byte((ticks & 127) | 128));
        ticks >>= 7;
    }
    bytes.push_back(std::byte(ticks));
    const std::uint16_t type = schema == 769 ? 42 : 44;
    return {items::suspicious_stew, 1, 0, ComponentPatch::make(schema, {{type, std::move(bytes)}}, {}, {})};
}

// A shorn mooshroom is replaced by a fresh, fully healed cow. The five
// mushrooms are independent item entities at the top of the original body.
std::optional<Entity> shorn(const Entity& actor, DimensionId level, std::uint64_t now) {
    const auto& m = actor.mob();
    const auto& p = m.equipped().profile;
    Entity body{EntityKind::cow};
    body.position = actor.position;
    body.velocity = actor.velocity;
    body.on_ground = actor.on_ground;
    body.last_tick = now;
    auto& stock = body.animal();
    stock.timers.age = p.age;
    stock.timers.no_ai = m.no_ai;
    stock.no_gravity = m.no_gravity;
    if (!m.no_ai) {
        stock.activity.origin = local_origin(body.kind, level, animal::BreedOrigin::mobile);
        stock.activity.yaw = m.yaw;
    }
    AnimalTraits traits;
    traits.mobile = !m.no_ai;
    traits.persistent = m.persistent;
    traits.left_handed = m.left_handed;
    traits.held_motion = m.no_ai && !m.no_gravity;
    traits.floating = !m.no_ai && m.no_gravity;
    traits.yaw = m.yaw;
    traits.pitch = m.pitch;
    if (!body.set_animal_traits(traits)) return {};
    if (actor.animal_display().present() && !body.set_animal_name(actor.animal_name(), actor.animal_name_visible())) return {};
    if (!actor.animal_effects().empty() && !body.set_splash_effects(actor.animal_effects())) return {};
    if (!body.set_tags(actor.tags())) return {};
    keep_random(body, LevelRandom{own_random(actor).next_long()});
    leads::carry(actor, body);
    if (entity_payload_fault(body)) return {};
    return body;
}
} // namespace

std::optional<Plan> products(RuleContext& ctx, const PlayerUseAnimal& c, const Entity& actor, std::uint8_t slot,
                             const ItemStack& held, bool creative, Vec3 eye, std::uint64_t admission) {
    const auto kind = actor.kind;
    const auto& original = actor.mob().equipped().profile;
    if (original.age < 0) return {};
    const auto tool = held.item;
    if (kind != EntityKind::mooshroom && kind != EntityKind::goat &&
        kind != EntityKind::armadillo && kind != EntityKind::wolf) return {};
    auto next = actor;
    auto& p = next.mob().edit_equipped().profile;
    auto pos = actor.position;
    std::optional<Entity> cow;
    std::optional<mob_loot::Reward> mushrooms;
    TraceKind cue{};
    int variant{}, wear{}, count{};
    ItemStack product{}, drop{};
    if (kind == EntityKind::mooshroom || kind == EntityKind::goat) {
        if (tool == items::bucket) {
            product = {items::milk_bucket, 1};
            cue = TraceKind::wild_milk;
            if (kind == EntityKind::goat) variant = as<Goat>(p).screaming ? 2 : 1;
        } else if (kind == EntityKind::mooshroom) {
            auto& m = as<Mooshroom>(p);
            const auto feed = flower(tool);
            if (tool == items::bowl) {
                product = stew(ctx.bundle().schema.component_schema, m);
                cue = TraceKind::wild_bowl;
                variant = m.effect != 0;
                m.effect = 0;
                m.duration = 0;
            } else if (m.brown && !m.effect && feed.ticks) {
                m.effect = effects::id(feed.effect).value() + 1;
                m.duration = feed.ticks;
                cue = TraceKind::wild_eat;
                variant = std::to_underlying(kind);
            } else if (tool == items::shears) {
                cow = shorn(actor, ctx.dimension(), ctx.now());
                if (!cow) return std::unexpected(ErrorCode::not_usable);
                cue = TraceKind::mooshroom_shear;
                wear = 1;
                pos.y += 1.4f;
                if (const auto* table = mob_loot::reward_table(ctx, "minecraft:shearing/mooshroom")) {
                    mushrooms = mob_loot::reward(ctx, actor, *table, &held);
                    if (!mushrooms) return std::unexpected(ErrorCode::not_usable);
                    count = static_cast<int>(mushrooms->drops.stacks.size());
                } else {
                    drop = {m.brown ? items::brown_mushroom : items::red_mushroom, 1};
                    count = 5;
                }
            } else return {};
        } else return {};
    } else if (kind == EntityKind::armadillo) {
        if (tool != items::brush) return {};
        cue = TraceKind::armadillo_brush;
        wear = 16;
        drop = {items::armadillo_scute, 1};
        count = 1;
    } else {
        const auto& dog = as<Wolf>(p);
        if (dog.owner != c.player) return {};
        auto& armor = p.at(GearSlot::body);
        as<Wolf>(p).shell_broken = false;
        if (tool == items::wolf_armor && armor.empty()) {
            armor = held;
            armor.count = 1;
            p.drop[6] = 2;
            cue = TraceKind::wolf_dress;
        } else if (tool == items::shears && armor.item == items::wolf_armor) {
            if (!creative && ctx.data() && ctx.data()->enchanted_with(armor.components, &enchantments::Effects::prevent_armor_change))
                return {};
            drop = armor;
            count = 1;
            armor = {};
            p.drop[6] = 0;
            wear = 1;
            cue = TraceKind::wolf_shear;
        } else if (dog.sitting && tool == items::armadillo_scute && armor.item == items::wolf_armor && armor.damage) {
            armor.damage -= std::min<int>(armor.damage, items::max_damage(armor) / 8);
            cue = TraceKind::wolf_repair;
        } else return {};
    }
    const auto& user = *ctx.peek_player(c.player);
    const auto selected = static_cast<std::uint8_t>(hotbar_first + user.avatar->held);
    const bool spill = !creative && !product.empty() && held.count > 1 && !player_has_room(user, product, selected);
    const auto reserve = count + cow.has_value() + spill;
    if (reserve && (!ctx.final_ids() || !ctx.can_spawn_linked(reserve))) return std::unexpected(ErrorCode::not_usable);
    eye.y -= .3f;
    if ((count && !entity_level(ctx, pos.y)) || (spill && !entity_level(ctx, eye.y)))
        return std::unexpected(ErrorCode::out_of_bounds);
    if (entity_payload_fault(next)) return std::unexpected(ErrorCode::invalid_argument);
    const auto stream = Rng::derive_seed({ctx.now(), admission, c.player.hi, c.player.lo, c.target.value, c.hand});
    return Plan{[=, &ctx] {
        const auto cell = block_of(next.position);
        if (!next.mob().silent) ctx.record(cue, cell, next.id.value, variant);
        if (cow) {
            if (mushrooms) mushrooms->publish(ctx);
            leads::let_go(ctx, next);
            const auto id = ctx.spawn_entity(*cow);
            record_spawn(ctx, id, *cow);
            ctx.record(TraceKind::entity_removed, cell, next.id.value, static_cast<std::uint64_t>(RemovalReason::despawned), 0);
            ctx.remove_entity(next.id);
        } else *ctx.entity(next.id) = next;
        for (int i = 0; i < count; ++i) {
            const auto x = ctx.random_double() * .2 - .1;
            const auto z = ctx.random_double() * .2 - .1;
            spawn_dropped(ctx, block_of(pos), pos, {x, .2, z}, mushrooms ? mushrooms->drops.stacks[i] : drop, 10);
        }
        auto& inventory = ctx.player(c.player);
        auto& hand = inventory.slots[slot];
        if (creative) {
            const auto contents = std::span(inventory.slots).subspan(9);
            if (!product.empty() && std::ranges::find(contents, product) == contents.end())
                add_to_player(ctx, inventory, product, selected);
            return;
        }
        if (wear) {
            int cost{};
            for (int i = 0; i < wear; ++i)
                if (!spares_durability(hand, ctx.data(), stream + i)) ++cost;
            if (cost) criteria::wear_slot(ctx, inventory, slot, cost);
            if (cue == TraceKind::wolf_shear && ctx.bundle().protocol == 772)
                ctx.credit(c.player, {.trigger = "minecraft:player_sheared_equipment", .type = "minecraft:wolf",
                                      .at = cell, .stack = drop, .target = next.position});
            return;
        }
        const bool replace = hand.count == 1;
        if (replace) hand = product;
        else --hand.count;
        record_slot(ctx, inventory, slot);
        if (spill) drop_from_hand(ctx, eye, inventory.avatar->yaw, inventory.avatar->pitch, stream, product);
        else if (!replace && !product.empty()) add_to_player(ctx, inventory, product, selected);
    }};
}
} // namespace circuit::gameplay::detail::care

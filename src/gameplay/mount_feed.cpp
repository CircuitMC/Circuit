// SPDX-License-Identifier: AGPL-3.0-only
#include "mount.hpp"
#include "internal.hpp"
#include "criteria.hpp"
#include "item_wear.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <limits>

namespace circuit::gameplay::detail::mounts {
using namespace contracts;
namespace {
struct Food {
    std::uint16_t item;
    int growth, healing, temper;
    bool breed{};
};

constexpr Food feed[]{
    {items::wheat, 400, 2, 3}, {items::sugar, 600, 1, 3}, {items::apple, 1200, 3, 3},
    {items::hay_block, 3600, 20, 0}, {items::golden_carrot, 1200, 4, 5, true},
    {items::golden_apple, 4800, 10, 10, true}, {items::enchanted_golden_apple, 4800, 10, 10, true}
};
constexpr Food carrot{items::carrot, 1200, 3, 3};
constexpr Food cactus{items::cactus, 200, 2, 0, true};
constexpr Food fungus{items::crimson_fungus, 0, 0, 0, true};
constexpr Food llama_wheat{items::wheat, 200, 2, 3};
constexpr Food llama_hay{items::hay_block, 1800, 10, 6, true};
constexpr Food warped{items::warped_fungus, 0, 0, 0, true};
const Food* ration(EntityKind kind, std::uint16_t item, bool modern) {
    if (llama_kind(kind))
        return item == items::wheat ? &llama_wheat : item == items::hay_block ? &llama_hay : nullptr;
    if (undead_horse(kind)) return nullptr;
    if (kind == EntityKind::camel) return item == cactus.item ? &cactus : nullptr;
    if (kind == EntityKind::strider) return item == warped.item ? &warped : nullptr;
    if (kind == EntityKind::hoglin) return item == fungus.item ? &fungus : nullptr;
    if (modern && item == items::carrot) return &carrot;
    for (auto& food : feed) if (item == food.item) return &food;
    return nullptr;
}

void spend(RuleContext& ctx, PlayerKey key, std::uint8_t slot, bool creative) {
    if (creative) return;
    auto& inv = ctx.player(key);
    auto& stack = inv.slots[slot];
    if (!--stack.count) stack = {};
    record_slot(ctx, inv, slot);
}

Plan nourish(RuleContext& ctx, const Entity& actor, PlayerKey key, std::uint8_t slot, bool creative,
             const Food& food, bool tame) {
    const auto& p = actor.mob().equipped().profile;
    const bool fungus_eater = actor.kind == EntityKind::hoglin || actor.kind == EntityKind::strider;
    const auto maximum = p.maximum(ground_species(actor.kind));
    const bool heal = food.healing && actor.mob().health < maximum;
    const bool court = food.breed && tame && !p.age && !p.love;
    const auto left = std::max<std::int64_t>(0, -static_cast<std::int64_t>(p.age));
    const auto grow = std::min<std::int64_t>(left, fungus_eater ? (left / 200) * 20 : food.growth);
    if (fungus_eater && grow > INT32_MAX - p.forced_age) return std::unexpected(ErrorCode::not_usable);
    const bool temper = food.temper && (!tame || heal || court || grow) &&
                       std::get<MountData>(p.data).temper < 100;
    if (!heal && !court && !left && !temper) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, key, slot, creative, id = actor.id, grow, food, heal, temper, maximum, court, fungus_eater] {
        auto& e = *ctx.entity(id);
        auto& m = e.mob();
        auto& a = m.edit_equipped();
        auto& profile = a.profile;
        if (heal) m.health = std::min(maximum, m.health + food.healing);
        profile.age += static_cast<std::int32_t>(grow);
        if (fungus_eater) {
            profile.forced_age += static_cast<std::int32_t>(grow);
            if (e.kind == EntityKind::hoglin) m.persistent = true;
        }
        if (temper) {
            auto& t = std::get<MountData>(profile.data).temper;
            t = static_cast<std::uint8_t>(std::min(100, t + food.temper));
        }
        if (court) {
            profile.love = 600;
            profile.love_cause = key;
            status(ctx, e, 18);
        }
        if (e.kind == EntityKind::strider) sound(ctx, e, TraceKind::strider_eat);
        else if (!fungus_eater) {
            if (equine(e.kind)) a.mouth = 30;
            sound(ctx, e, e.kind == EntityKind::donkey ? TraceKind::donkey_eat :
                          e.kind == EntityKind::mule ? TraceKind::mule_eat :
                          llama_kind(e.kind) ? TraceKind::llama_eat :
                          e.kind == EntityKind::horse ? TraceKind::horse_eat : TraceKind::camel_eat);
        }
        spend(ctx, key, slot, creative);
    };
}
} // namespace

void sound(RuleContext& ctx, Entity& e, TraceKind kind) {
    if (e.mob().silent) return;
    if (kind == TraceKind::horse_angry) {
        if (e.kind == EntityKind::donkey) kind = TraceKind::donkey_angry;
        else if (e.kind == EntityKind::mule) kind = TraceKind::mule_angry;
        else if (llama_kind(e.kind)) kind = TraceKind::llama_angry;
    }
    if (kind == TraceKind::ghast_harness || kind == TraceKind::ghast_shear ||
        kind == TraceKind::goggles_up || kind == TraceKind::goggles_down ||
        kind == TraceKind::llama_dress || kind == TraceKind::strider_saddle || kind == TraceKind::horse_saddle || kind == TraceKind::horse_dress || kind == TraceKind::camel_saddle ||
        kind == TraceKind::camel_sit || kind == TraceKind::camel_stand || kind == TraceKind::camel_dash_ready) {
        auto position = e.position;
        if (kind == TraceKind::camel_dash_ready) position.y += .5;
        projectile_sound(ctx, kind, e.id, position, 1.f);
        return;
    }
    auto random = own_random(e);
    const auto first = random.next_float();
    const auto pitch = 1.f + (first - random.next_float()) * .2f;
    keep_random(e, random);
    projectile_sound(ctx, kind, e.id, e.position, pitch);
}

void status(RuleContext& ctx, const Entity& e, std::uint8_t code) {
    ctx.record(TraceKind::mount_status, block_of(e.position), e.id.value, code);
}

bool harness(std::uint16_t item) {
    const auto* entry = items::info(item);
    return entry && entry->name.ends_with("_harness");
}

bool carpet(std::uint16_t item) {
    const auto* entry = items::info(item);
    return entry && entry->name.ends_with("_carpet") && item != items::moss_carpet &&
           item != items::pale_moss_carpet;
}

bool chest(RuleContext& ctx, Entity& e, bool audible) {
    if (!pack_kind(e.kind) || !adult(e)) return false;
    auto& p = e.mob().edit_equipped().profile;
    const auto& h = std::get<MountData>(p.data);
    if (!h.tame || !p.inventory.empty()) return false;
    p.inventory.resize(3U * h.columns());
    ctx.record(TraceKind::pack_chest, block_of(e.position), e.id.value, h.columns());
    if (audible) sound(ctx, e, llama_kind(e.kind) ? TraceKind::llama_chest :
                  e.kind == EntityKind::mule ? TraceKind::mule_chest : TraceKind::donkey_chest);
    return true;
}

bool fits(EntityKind type, unsigned slot, const ItemStack& stack) {
    if (!rideable(type) || slot > 1 || (rod_mount(type) && slot)) return false;
    if (stack.empty()) return stack == ItemStack{};
    if (type == EntityKind::happy_ghast) return slot == 1 && harness(stack.item);
    if (llama_kind(type)) return slot == 1 && carpet(stack.item);
    return slot == 0 ? stack.item == items::saddle : type == EntityKind::horse && horse_armor(stack.item) > 0.f;
}

ItemStack equipped(const Entity& e, unsigned slot) {
    if (slot >= 2) {
        if (slot >= slots(e)) return {};
        return e.mob().equipped().profile.inventory[slot - 2];
    }
    if (e.kind == EntityKind::pig) return slot ? ItemStack{} : e.animal().pig.read().saddle;
    return e.mob().equipped().profile.at(slot ? GearSlot::body : GearSlot::saddle);
}

void equip(RuleContext& ctx, Entity& e, unsigned slot, ItemStack stack) {
    if (slot >= 2) {
        if (slot >= slots(e) || stack.count > items::max_stack(stack) || (stack.empty() && stack != ItemStack{}))
            throw std::logic_error("invalid pack cargo");
        auto& item = e.mob().edit_equipped().profile.inventory[slot - 2];
        if (item != stack) {
            item = stack;
            ctx.record(TraceKind::pack_slot, block_of(e.position), e.id.value, slot, pack_stack(item));
        }
        return;
    }
    if (!fits(e.kind, slot, stack) || stack.count > 1) throw std::logic_error("invalid mount equipment");
    if (e.kind == EntityKind::pig) {
        const bool legacy = ctx.bundle().protocol == 769;
        if (!stack.empty() && legacy) stack = {items::saddle, 1};
        auto& ride = e.animal().pig.edit();
        if (ride.saddle == stack) return;
        ride.saddle = stack;
        ride.drop = legacy ? 0.f : 2.f;
        ctx.record(TraceKind::mount_equipment, block_of(e.position), e.id.value, slot, pack_stack(stack));
        if (!stack.empty() && !legacy && !ride.silent) projectile_sound(ctx, TraceKind::pig_saddle, e.id, e.position, 1.f);
        return;
    }
    const bool strider = e.kind == EntityKind::strider;
    if (strider && !stack.empty() && ctx.bundle().protocol == 769) stack = {items::saddle, 1};
    const auto part = slot ? GearSlot::body : GearSlot::saddle;
    auto& p = e.mob().edit_equipped().profile;
    if (p.at(part) == stack) return;
    p.at(part) = stack;
    // In 1.21.4 only a present body item has a saved drop chance.
    const bool legacy = ctx.bundle().protocol == 769;
    p.drop[std::to_underlying(part)] = legacy && (!slot || stack.empty()) ? 0.f : 2.f;
    ctx.record(TraceKind::mount_equipment, block_of(e.position), e.id.value, slot, pack_stack(stack));
    if (e.kind == EntityKind::happy_ghast) {
        if (!stack.empty() && e.tick_count) sound(ctx, e, TraceKind::ghast_harness);
    } else if (strider) {
        if (!stack.empty() && ctx.bundle().protocol == 772) sound(ctx, e, TraceKind::strider_saddle);
    } else if (!stack.empty() && e.tick_count > 20)
        sound(ctx, e, llama_kind(e.kind) ? TraceKind::llama_dress : slot ? TraceKind::horse_dress :
            e.kind == EntityKind::camel ? TraceKind::camel_saddle : TraceKind::horse_saddle);
}

Plan use(RuleContext& ctx, const PlayerUseAnimal& c, const Entity& e, std::uint8_t slot,
         const ItemStack& hand, bool creative) {
    if (e.jockey().value) return std::unexpected(ErrorCode::not_usable);
    const bool pig = e.kind == EntityKind::pig;
    const bool flying = e.kind == EntityKind::happy_ghast;
    if (flying) {
        if (ctx.bundle().protocol != 772) return std::unexpected(ErrorCode::not_usable);
        const auto& profile = e.mob().equipped().profile;
        if (profile.young()) {
            if (hand.item != items::snowball) return std::unexpected(ErrorCode::not_usable);
            const auto grow = static_cast<std::int32_t>((-std::int64_t{profile.age} / 200) * 20);
            if (grow > INT32_MAX - profile.forced_age) return std::unexpected(ErrorCode::not_usable);
            return [&ctx, c, slot, creative, grow] {
                auto& body = *ctx.entity(c.target);
                auto& p = body.mob().edit_equipped().profile;
                p.age += grow;
                p.forced_age += grow;
                ctx.record(TraceKind::ghastling_feed, block_of(body.position), body.id.value, grow);
                spend(ctx, c.player, slot, creative);
            };
        }
    }
    const bool tame = !equine(e.kind) || std::get<MountData>(e.mob().equipped().profile.data).tame;
    if (undead_horse(e.kind) && !tame) return std::unexpected(ErrorCode::not_usable);
    if (!pig && !flying) {
        const bool hoglin = e.kind == EntityKind::hoglin;
        const auto& p = e.mob().equipped().profile;
        if (mount(e.kind) && tame && !p.young() && c.sneaking) {
            if (!accessible(ctx, c.player, c.target, creative)) return std::unexpected(ErrorCode::not_usable);
            return [&ctx, c] {
                end_drag(ctx, c.player);
                const auto& live = *ctx.peek_entity(c.target);
                ctx.record(TraceKind::mount_open, block_of(live.position), c.target.value, c.player.hi, c.player.lo);
            };
        }
        if (const auto* food = ration(e.kind, hand.item, ctx.bundle().protocol == 772))
            return nourish(ctx, e, c.player, slot, creative, *food, tame);
        if (hoglin) return std::unexpected(ErrorCode::not_usable);
    }
    // A horse gives up its armor before its saddle.
    const bool armored = e.kind == EntityKind::horse && !equipped(e, 1).empty();
    if (ctx.bundle().protocol == 772 && hand.item == items::shears && !c.sneaking &&
        passengers(e)[0] == PlayerKey{} && (flying ? harness(equipped(e, 1).item) : armored || !equipped(e, 0).empty())) {
        const unsigned part = flying || armored ? 1 : 0;
        auto position = e.position;
        position.y += pig ? .9f - .03125 : e.kind == EntityKind::horse ? ground_body(e).height - .15625 : ground_body(e).height;
        if (!ctx.final_ids() || !ctx.can_spawn_linked(1) || !entity_level(ctx, position.y))
            return std::unexpected(ErrorCode::not_usable);
        return [&ctx, c, slot, creative, position, flying, part] {
            auto& body = *ctx.entity(c.target);
            const auto removed = equipped(body, part);
            equip(ctx, body, part, {});
            if (flying) body.mob().persistent = true;
            if (body.kind == EntityKind::pig ? !body.animal().pig.read().silent : !body.mob().silent)
                projectile_sound(ctx, flying ? TraceKind::ghast_shear : part ? TraceKind::armor_shear : TraceKind::saddle_shear, body.id, body.position, 1.f);
            const auto x = ctx.random_double() * .2 - .1;
            const auto z = ctx.random_double() * .2 - .1;
            spawn_dropped(ctx, block_of(position), position, {x, .2, z}, removed, 10);
            if (!creative) criteria::wear_slot(ctx, ctx.player(c.player), slot);
            const auto& bare = *ctx.peek_entity(c.target);
            auto fact = criteria::about("minecraft:player_sheared_equipment", bare);
            fact.stack = removed;
            ctx.credit(c.player, std::move(fact));
        };
    }
    if (!hand.empty() && !tame) {
        return [&ctx, id = e.id] {
            auto& body = *ctx.entity(id);
            auto& a = body.mob().edit_equipped();
            a.rear = 20;
            a.mouth = 30;
            sound(ctx, body, TraceKind::horse_angry);
        };
    }
    if (!adult(e)) return std::unexpected(ErrorCode::not_usable);
    if (pack_kind(e.kind) && hand.item == items::chest && !columns(e)) {
        return [&ctx, c, slot, creative] {
            if (!chest(ctx, *ctx.entity(c.target))) throw std::logic_error("stale pack attachment");
            spend(ctx, c.player, slot, creative);
        };
    }
    const unsigned part = hand.item == items::saddle ? 0 : 1;
    if (!hand.empty() && fits(e.kind, part, hand) && equipped(e, part).empty()) {
        auto gear = hand;
        gear.count = 1;
        return [&ctx, c, slot, gear, part, creative] {
            equip(ctx, *ctx.entity(c.target), part, gear);
            spend(ctx, c.player, slot, creative);
        };
    }
    if ((flying || rod_mount(e.kind)) && c.sneaking) return std::unexpected(ErrorCode::not_usable);
    return board(ctx, e, c.player);
}
} // namespace circuit::gameplay::detail::mounts

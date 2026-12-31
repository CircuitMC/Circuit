// SPDX-License-Identifier: AGPL-3.0-only
#include "shearing.hpp"
#include "item_wear.hpp"
#include "internal.hpp"
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/wool.hpp>

namespace circuit::gameplay::detail {
namespace {
// Big-endian halves of the sequence name's MD5. One draw per successful
// sheep shear, including dispensers and worlds with doMobLoot disabled.
const std::string sequence{"minecraft:shearing/sheep"};
constexpr SequenceIdHash hash{0x3f8780693c33d3ecULL, 0x51afb3b735791d35ULL};
const std::string bogged_sequence{"minecraft:shearing/bogged"};
constexpr SequenceIdHash bogged_hash{0x38aa76e5c8e60ea6ULL, 0x662520e401ace990ULL};
} // namespace

std::optional<Shearing> plan_shearing(RuleContext& ctx, const Entity& e, const ItemStack& tool) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !ctx.final_ids() ||
        tool.item != items::shears || tool.count != 1 || !item_wear::fits(tool, ctx.bundle().protocol)) return {};
    const bool bogged = e.kind == EntityKind::bogged;
    const bool snow = e.kind == EntityKind::snow_golem;
    if (bogged) {
        if (!animal::melee_candidate(e, ctx.bundle(), ctx.dimension()) || e.skeleton().sheared ||
            !entity_level(ctx, e.position.y + entity_descriptor(e.kind)->height)) return {};
    } else if (snow) {
        if (!animal::melee_candidate(e, ctx.bundle(), ctx.dimension()) ||
            !std::get<contracts::SnowGolemData>(e.mob().equipped().profile.data).pumpkin ||
            !entity_level(ctx, e.position.y + entity_descriptor(e.kind)->height)) return {};
    } else if (e.kind != EntityKind::sheep || !can_contact_animal(e, ctx.bundle().rules->id, ctx.dimension()) ||
               e.animal().timers.age < 0 || e.animal().sheared || !entity_level(ctx, e.position.y + 1.0)) {
        return {};
    }
    // A missing counter or an unbreakable marker prevents wear, not use.
    // Other components can change loot or consume a different stream.
    for (const auto& added : tool.components.added()) if (added.type < 1 || added.type > 4) return {};
    for (const auto removed : tool.components.removed()) if (removed < 1 || removed > 4) return {};
    static const std::string pumpkin{"minecraft:shearing/snow_golem"};
    const auto& key = bogged ? bogged_sequence : snow ? pumpkin : sequence;
    mob_loot::Reward reward;
    if (const auto* table = mob_loot::reward_table(ctx, key)) {
        auto preview = mob_loot::reward(ctx, e, *table, &tool);
        if (!preview) return {};
        reward = std::move(*preview);
    } else if (snow) {
        reward.drops.stacks.push_back({items::carved_pumpkin, 1});
    } else {
        auto& drops = reward.drops;
        drops.key = key;
        drops.hash = bogged ? bogged_hash : hash;
        const auto state = ctx.preview_random_sequence(key, drops.hash);
        if (!state) return {};
        drops.next = *state;
        if (bogged) {
            for (int i = 0; i < 2; ++i)
                drops.stacks.push_back({drops.next.next_int(2) ? items::red_mushroom : items::brown_mushroom, 1});
        } else {
            const auto fleece = wool::items_by_color.at(e.animal().wool_color);
            drops.stacks.assign(1 + drops.next.next_int(3), ItemStack{fleece, 1});
        }
    }
    if (!reward.drops.stacks.empty() && !ctx.can_spawn_linked(reward.drops.stacks.size())) return {};
    return Shearing{e.id, e.position, e.own_random, std::move(reward)};
}

void shear(RuleContext& ctx, const Shearing& cut, contracts::PlayerKey actor) {
    auto* target = ctx.entity(cut.target);
    const bool bogged = target->kind == EntityKind::bogged;
    const bool snow = target->kind == EntityKind::snow_golem;
    if (snow) std::get<contracts::SnowGolemData>(target->mob().edit_equipped().profile.data).pumpkin = false;
    else if (bogged) target->skeleton().sheared = true;
    else target->animal().sheared = true;
    cut.reward.publish(ctx);
    ctx.record(snow ? contracts::TraceKind::snow_golem_sheared :
               bogged ? contracts::TraceKind::bogged_sheared : contracts::TraceKind::sheep_sheared,
               contracts::block_of(cut.feet), cut.target.value, actor.hi, actor.lo);
    const double height = bogged || snow ? entity_descriptor(target->kind)->height : 1.;
    // Launch scatter uses a local copy, independent of the creature and
    // loot streams. The exact source of this cosmetic draw is unverified.
    auto launch = LevelRandom::from_state(cut.seed);
    const auto spread = [&] {
        const double a = launch.next_double();
        return (a - launch.next_double()) * 0.2;
    };
    for (const auto& stack : cut.reward.drops.stacks) {
        Entity drop;
        drop.position = {cut.feet.x, cut.feet.y + height, cut.feet.z};
        drop.item().stack = stack;
        drop.item().pickup_delay = 10;
        drop.item().fire = ctx.bundle().schema.content_release == "1.21.4" ? -1 : 0;
        drop.item().rotation.yaw = launch.next_float() * 360.0f;
        if (bogged || snow) drop.velocity = {launch.next_double() * .2 - .1, .2, launch.next_double() * .2 - .1};
        else drop.velocity = {spread(), 0.2 + launch.next_double() * 0.05, spread()};
        keep_random(drop, launch);
        record_spawn(ctx, ctx.spawn_entity(drop), drop);
    }
}
} // namespace circuit::gameplay::detail

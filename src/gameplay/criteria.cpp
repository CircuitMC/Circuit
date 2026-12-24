// SPDX-License-Identifier: AGPL-3.0-only
#include "criteria.hpp"
#include "bell.hpp"
#include "catalyst.hpp"
#include "internal.hpp"
#include "item_wear.hpp"
#include <circuit/gameplay/bell.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/jukebox.hpp>
#include <circuit/gameplay/sign.hpp>
#include <algorithm>

namespace circuit::gameplay {

void RuleContext::attack_credit(contracts::PlayerKey player, Criterion event, bool lethal) {
    event.trigger = "minecraft:player_hurt_entity";
    credit(player, event);
    if (!lethal) return;
    event.trigger = "minecraft:player_killed_entity";
    credit(player, event);
    // The catalyst has to be within its own hearing of the death. A player's
    // death is no creature's.
    if (event.target && event.type != "minecraft:player" && detail::catalysts::nearest(*this, *event.target)) {
        event.trigger = "minecraft:kill_mob_near_sculk_catalyst";
        credit(player, event);
    }
    if (event.damage == "minecraft:arrow") {
        event.trigger = "minecraft:killed_by_arrow";
        credit(player, std::move(event));
    }
}

namespace detail::criteria {
namespace {

using contracts::ItemStack;
using contracts::PlayerKey;

bool young(const Entity& e) {
    if (animal_species(e.kind)) return e.animal().timers.age < 0;
    if (e.zombie_family()) return e.zombie().baby;
    if (e.kind == EntityKind::villager) return e.resident().age < 0;
    return equipped_kind(e.kind) && young_equipped(e);
}

// Blocks which answer a bare hand whatever the hand holds.
bool answers(BlockState s) {
    switch (s.type()) {
    case BlockType::lever: case BlockType::button: case BlockType::repeater: case BlockType::comparator:
    case BlockType::daylight_detector: case BlockType::note_block: case BlockType::redstone_wire:
    case BlockType::ender_chest: case BlockType::shulker_box: case BlockType::beacon: return true;
    case BlockType::door: case BlockType::trapdoor: case BlockType::fence_gate: return opens_by_hand(s);
    case BlockType::chiseled_bookshelf: return false;
    // Without a book it takes one from the hand.
    case BlockType::lectern: return s.extra() != 0;
    case BlockType::composter: return composter_ready(s);
    default: break;
    }
    return is_container(s.type()) || is_crafting_table(s) || is_stonecutter(s) || is_smithing_table(s) ||
           is_grindstone(s) || is_loom(s) || is_anvil(s) || is_enchanting_table(s) || is_cartography_table(s) ||
           jukebox_record(s).value_or(false);
}

} // namespace

void worn(RuleContext& ctx, PlayerKey player, const ItemStack& before, const ItemStack& after) {
    const auto most = item_wear::limit(before);
    const bool broke = after.empty() || after.item != before.item;
    const int lost = broke ? most - before.damage : after.damage - before.damage;
    if (before.empty() || most <= 0 || lost <= 0) return;
    ctx.credit(player, {.trigger = "minecraft:item_durability_changed", .stack = before,
                        .numbers = {{"durability", broke ? 0 : most - after.damage}, {"delta", -lost}}});
}

bool wear_slot(RuleContext& ctx, PlayerInventory& inv, std::uint8_t slot, std::int32_t points) {
    auto& stack = inv.slots[slot];
    const auto before = stack;
    if (!item_wear::apply(stack, points)) return false;
    worn(ctx, inv.player, before, stack);
    record_slot(ctx, inv, slot);
    return true;
}

BlockUse before_use(RuleContext& ctx, const contracts::PlayerUse& use, const PlayerInventory& inv) {
    return {ctx.block(use.pos), ctx.block(use.pos.relative(use.face)), inv.slots[use.slot]};
}

// Recorded for levers, chests, plain blocks, placements, bone meal and flint.
// For blocks that both answer a hand and take items, an unchanged stack tells
// that the block answered; a creative player's stack tells nothing, and those
// uses count as the item's.
void used_block(RuleContext& ctx, const contracts::PlayerUse& use, const BlockUse& before) {
    const auto* inv = ctx.peek_player(use.player);
    if (!inv) return;
    const auto& held = before.held;
    const bool spent = inv->slots[use.slot] != held;
    const bool aside = use.sneaking && (!held.empty() || !inv->slots[contracts::offhand_slot].empty() ||
                                        !inv->slots[contracts::hotbar_first + inv->avatar->held].empty());
    const bool own = held.empty() || (!aside && (answers(before.clicked) ||
                     bell::strikeable(before.clicked, use.face, use.cursor_y) || (use.survival && !spent &&
                     (is_sign(before.clicked) || before.clicked.is(BlockType::chiseled_bookshelf) ||
                      before.clicked.is(BlockType::other)) && !item_wear::limit(held) && held.item != items::bone_meal &&
                     held.item != items::lead && held.item != items::filled_map)));
    if (!own) {
        // These can act on nothing at all.
        const bool idle = held.item == items::shears || (held.item == items::bone_meal && use.survival) || fire_item(held.item);
        if (idle && !spent && ctx.block(use.pos) == before.clicked &&
            ctx.block(use.pos.relative(use.face)) == before.beside) return;
    }
    Criterion fact;
    fact.trigger = own ? "minecraft:default_block_use" : "minecraft:item_used_on_block";
    fact.at = use.pos;
    fact.stack = held;
    fact.block_state = ctx.block(use.pos).raw();
    ctx.credit(use.player, fact);
    fact.trigger = "minecraft:any_block_use";
    ctx.credit(use.player, std::move(fact));
}

// Both servers told players up to 8 blocks beside the crafter's middle and
// none 9 blocks beside it or above it. The exact edge lies between.
void crafted(RuleContext& ctx, contracts::BlockPos crafter, std::string_view recipe, std::vector<ItemStack> parts) {
    const physics::Aabb area{crafter.x - 8., crafter.y - 8., crafter.z - 8., crafter.x + 9., crafter.y + 9., crafter.z + 9.};
    for (const auto& who : ctx.presences()) {
        if (who.spectator || !area.intersects(gameplay::player::body(who.position))) continue;
        ctx.credit(who.player, {.trigger = "minecraft:crafter_recipe_crafted", .id = std::string(recipe), .ingredients = parts});
    }
}

void given(RuleContext& ctx, const Entity& item, const Entity& taker) {
    const auto thrower = item.item_thrower();
    if (!thrower) return;
    ctx.credit({thrower->high, thrower->low},
               {.trigger = "minecraft:thrown_item_picked_up_by_entity", .type = entity_kind_name(taker.kind),
                .at = contracts::block_of(taker.position), .stack = item.item().stack, .target = taker.position,
                .baby = young(taker)});
}

void received(RuleContext& ctx, const Entity& item, PlayerKey taker) {
    const auto thrower = item.item_thrower();
    if (!thrower || *thrower == entity::Uuid{taker.hi, taker.lo}) return;
    Criterion fact{.trigger = "minecraft:thrown_item_picked_up_by_player", .stack = item.item().stack};
    if (const auto id = ctx.reserved_actor(*thrower); id.value) {
        const auto* e = ctx.peek_entity(id);
        if (!e) return;
        fact.type = entity_kind_name(e->kind);
        fact.at = contracts::block_of(e->position);
        fact.target = e->position;
        fact.baby = young(*e);
    } else if (const auto who = ctx.presence_of({thrower->high, thrower->low})) {
        fact.type = "minecraft:player";
        fact.at = contracts::block_of(who->position);
        fact.target = who->position;
    } else return;
    ctx.credit(taker, std::move(fact));
}

// The public advancement notes give both ranges: players within 256 blocks,
// and unharmed creatures within 15 blocks, or 21 above. A creature counts as
// harmed while it stands where the bolt discharges.
void struck(RuleContext& ctx, const Entity& bolt) {
    const auto at = bolt.position;
    const physics::Aabb around{at.x - 15., at.y - 15., at.z - 15., at.x + 15., at.y + 21., at.z + 15.};
    const physics::Aabb hit{at.x - 3., at.y - 3., at.z - 3., at.x + 3., at.y + 9., at.z + 3.};
    std::optional<std::vector<Criterion::Actor>> bystanders;
    for (const auto& who : ctx.presences()) {
        const auto p = who.position;
        const auto x = p.x - at.x, y = p.y - at.y, z = p.z - at.z;
        if (who.spectator || x * x + y * y + z * z >= 256. * 256.) continue;
        if (!bystanders) {
            bystanders.emplace();
            for (const auto id : entities_intersecting(ctx, around)) {
                const auto* e = ctx.peek_entity(id);
                if (e && id != bolt.id && !hit.intersects(entity_box(*e)))
                    bystanders->push_back({.type = entity_kind_name(e->kind), .position = e->position, .baby = young(*e)});
            }
        }
        ctx.credit(who.player, {.trigger = "minecraft:lightning_strike",
            .actors = {{.role = "lightning", .type = "minecraft:lightning_bolt", .position = at,
                        .fires = bolt.lightning().fires}},
            .bystanders = *bystanders});
    }
}

} // namespace detail::criteria
} // namespace circuit::gameplay

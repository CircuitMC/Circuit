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
#include <array>
#include <span>

namespace circuit::gameplay {

void RuleContext::attack_credit(contracts::PlayerKey player, Criterion event, bool lethal) {
    event.trigger = "minecraft:player_hurt_entity";
    credit(player, event);
    if (lethal) {
        event.trigger = "minecraft:player_killed_entity";
        credit(player, event);
        // The catalyst has to be within its own hearing of the death. A player's
        // death is no creature's.
        if (event.target && event.type != "minecraft:player" && detail::catalysts::nearest(*this, *event.target)) {
            event.trigger = "minecraft:kill_mob_near_sculk_catalyst";
            credit(player, event);
        }
    }
    // After the first kill even a survivor repeats the bolt's list of
    // victims (progress/event_facts).
    if (event.damage == "minecraft:arrow" && (lethal || !event.victims.empty())) {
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
    if (e.kind == EntityKind::cat) return e.mob().cat().profile.age < 0;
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

// The variants the conditions name. Wolves and frogs keep the order of
// their saved numbers.
std::string_view variant(const Entity& e) {
    constexpr std::array<std::string_view, 9> coats{"minecraft:ashen", "minecraft:black", "minecraft:chestnut", "minecraft:pale",
        "minecraft:rusty", "minecraft:snowy", "minecraft:spotted", "minecraft:striped", "minecraft:woods"};
    constexpr std::array<std::string_view, 3> frogs{"minecraft:cold", "minecraft:temperate", "minecraft:warm"};
    if (e.kind == EntityKind::cat) return contracts::cat_variants[std::to_underlying(e.mob().cat().profile.variant)];
    if (e.kind == EntityKind::wolf) {
        const auto& wolf = contracts::wildlife::as<contracts::wildlife::Wolf>(e.mob().equipped().profile);
        return wolf.variant < coats.size() ? coats[wolf.variant] : std::string_view{};
    }
    if (e.kind == EntityKind::frog) {
        const auto& frog = contracts::wildlife::as<contracts::wildlife::Frog>(e.mob().equipped().profile);
        return frog.variant < frogs.size() ? frogs[frog.variant] : std::string_view{};
    }
    return {};
}

std::optional<Criterion::Gear> gear(const Entity& e) {
    std::span<const ItemStack> worn;
    if (e.undead_family()) worn = e.undead().loadout.get().equipment;
    else if (equipped_kind(e.kind)) worn = e.mob().equipped().profile.gear;
    else return {};
    Criterion::Gear out;
    for (std::size_t i = 0; i < worn.size(); ++i)
        if (!worn[i].empty()) out.emplace_back(contracts::gear_names[i], worn[i]);
    return out;
}

} // namespace

Criterion::Actor describe(const Entity& e, std::string_view role) {
    return {.role = role, .type = entity_kind_name(e.kind), .variant = variant(e), .position = e.position,
            .baby = young(e), .gear = gear(e)};
}

void name(Criterion& fact, const Entity& e) {
    fact.type = entity_kind_name(e.kind);
    if (e.kind == EntityKind::boat) fact.type = boat_name(e.boat());
    if (e.kind == EntityKind::minecart) {
        switch (e.minecart().load.type()) {
        case CartType::chest: fact.type = "minecraft:chest_minecart"; break;
        case CartType::hopper: fact.type = "minecraft:hopper_minecart"; break;
        case CartType::furnace: fact.type = "minecraft:furnace_minecart"; break;
        default: break;
        }
    }
    fact.variant = variant(e);
    fact.at = contracts::block_of(e.position);
    fact.target = e.position;
    fact.baby = young(e);
    fact.gear = gear(e);
}

Criterion about(std::string_view trigger, const Entity& e) {
    Criterion fact{.trigger = trigger};
    name(fact, e);
    return fact;
}

std::optional<std::pair<PlayerKey, bool>> seat(const Entity& e) {
    const auto of = [](PlayerKey owner, bool sitting) -> std::optional<std::pair<PlayerKey, bool>> {
        if (owner == PlayerKey{}) return {};
        return std::pair{owner, sitting};
    };
    using namespace contracts::wildlife;
    if (e.kind == EntityKind::cat) {
        const auto& cat = e.mob().cat().profile;
        return of(cat.owner.value_or(PlayerKey{}), cat.sitting);
    }
    if (e.kind == EntityKind::wolf) {
        const auto& wolf = as<Wolf>(e.mob().equipped().profile);
        return of(wolf.owner, wolf.sitting);
    }
    if (e.kind == EntityKind::parrot) {
        const auto& parrot = as<Parrot>(e.mob().equipped().profile);
        return of(parrot.owner, parrot.sitting);
    }
    return {};
}

void parents(Criterion& fact, const Entity& parent, const Entity& partner) {
    fact.actors.push_back(describe(parent, "parent"));
    fact.actors.push_back(describe(partner, "partner"));
    // Breeding ends the love of grown animals only.
    for (auto& who : fact.actors) who.baby = false;
}

// The bodies of the dead lie for a second, much longer than an arrow flies
// from one to the next.
std::vector<Criterion::Actor> shot_down(RuleContext& ctx, const PlayerArrow& shot) {
    std::vector<Criterion::Actor> out;
    const auto dead = [](const Entity& e) {
        if (e.has_ground_body()) return e.hostile_mob().health <= 0;
        if (e.undead_family()) return e.undead().health <= 0;
        if (e.kind == EntityKind::endermite) return e.endermite().health <= 0;
        if (e.fish_family()) return e.fish().health <= 0;
        return animal_species(e.kind) && e.animal_health() <= 0;
    };
    for (const auto earlier : shot.pierced) {
        const auto* body = ctx.peek_entity(earlier);
        if (body && dead(*body)) out.push_back(describe(*body));
    }
    return out;
}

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
    auto fact = about("minecraft:thrown_item_picked_up_by_entity", taker);
    fact.stack = item.item().stack;
    ctx.credit({thrower->high, thrower->low}, std::move(fact));
}

void received(RuleContext& ctx, const Entity& item, PlayerKey taker) {
    const auto thrower = item.item_thrower();
    if (!thrower) return;
    if (*thrower == entity::Uuid{taker.hi, taker.lo}) {
        // Collecting one's own throw fires the thrower's trigger with
        // a player as the entity (progress/event_facts, dropped gold).
        if (const auto who = ctx.presence_of(taker))
            ctx.credit(taker, {.trigger = "minecraft:thrown_item_picked_up_by_entity", .type = "minecraft:player",
                               .at = contracts::block_of(who->position), .stack = item.item().stack, .target = who->position});
        return;
    }
    Criterion fact{.trigger = "minecraft:thrown_item_picked_up_by_player", .stack = item.item().stack};
    if (const auto id = ctx.reserved_actor(*thrower); id.value) {
        const auto* e = ctx.peek_entity(id);
        if (!e) return;
        name(fact, *e);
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
                    bystanders->push_back(describe(*e));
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

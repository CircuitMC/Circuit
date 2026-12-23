// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "cake.hpp"
#include "item_wear.hpp"
#include "block_tools.hpp"
#include "vessel_use.hpp"
#include "container_use.hpp"
#include "animal_internal.hpp"
#include "shearing.hpp"
#include "cow_breeding.hpp"
#include "passive_spawn.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/adventure.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/wool.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/experience.hpp>
#include <circuit/gameplay/equip_use.hpp>
#include <circuit/gameplay/equipment.hpp>
#include "food.hpp"
#include <circuit/gameplay/player.hpp>
#include "player_spawn.hpp"
#include <circuit/gameplay/survival.hpp>
#include <array>
#include <bit>
#include <cmath>
#include <functional>
#include <numbers>

namespace circuit::gameplay {
namespace {
using contracts::ErrorCode;
using contracts::Result;
using detail::drop_from_hand;

template <class... F>
struct overloaded : F... { using F::operator()...; };

Result<void> check_loaded(RuleContext& ctx, BlockPos pos) {
    if (!in_world(ctx.world(), pos)) return std::unexpected(ErrorCode::out_of_bounds);
    if (!ctx.chunk_generation(contracts::chunk_of(pos))) return std::unexpected(ErrorCode::unloaded_chunk);
    return {};
}

bool valid_stack(ItemStack s) {
    return items::valid(s.item) && s.count >= 1 && s.count <= items::max_stack(s) && items::valid_damage(s);
}

// Each command validates completely before its effect starts, so a rejected
// command never leaves a partial effect.
using Effect = std::function<void()>;
using Plan = Result<Effect>;

Plan plan(RuleContext& ctx, const contracts::SetBlock& c) {
    if (auto ok = check_loaded(ctx, c.pos); !ok) return std::unexpected(ok.error());
    if (c.expected_generation && ctx.chunk_generation(contracts::chunk_of(c.pos)) != c.expected_generation)
        return std::unexpected(ErrorCode::stale_generation);
    const auto state = BlockState::decode(c.state);
    if (!state) return std::unexpected(state.error());
    if (c.spawner) {
        if (!is_passive_spawner(*state)) return std::unexpected(ErrorCode::invalid_block_state);
        const bool same = ctx.block(c.pos) == *state;
        // The older operator command cannot replace a cage profile
        // without also replacing its block.
        if (same && ctx.bundle().protocol == 769) return std::unexpected(ErrorCode::not_usable);
        const auto* prior = same ? ctx.peek_block_entity(c.pos) : nullptr;
        // A profile cannot reinterpret opaque imported data. Explicitly
        // remove the legacy block first if its contents may be discarded.
        if (prior && !prior->spawner) return std::unexpected(ErrorCode::unsupported);
        if (!prior && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
        if (prior && prior->spawner == c.spawner) return [] {};
        return [&ctx, pos = c.pos, s = *state, same, create = !prior, cage = *c.spawner] {
            if (!same) set_block(ctx, pos, s);
            if (ctx.block(pos) != s) return;
            if (create) ctx.create_block_entity(pos, BlockType::other);
            ctx.block_entity(pos)->spawner = cage;
            if (same) ctx.record(TraceKind::spawner_reset, pos, 1, 2);
        };
    }
    // Piston heads, moving pistons and extended pistons only arise from piston actions.
    if (state->is(BlockType::piston_head) || state->is(BlockType::moving_piston) || (is_piston(state->type()) && state->flag()))
        return std::unexpected(ErrorCode::invalid_block_state);
    if (c.command_placement && state->is(BlockType::observer)) {
        return [&ctx, pos = c.pos, s = *state] {
            // Both command forms check the requested state even when
            // the block is unchanged. A fresh powered observer clears
            // without a pulse. Rewriting an existing one can hold it on.
            if (!s.flag()) detail::schedule(ctx, TickList::block, pos, BlockType::observer, 2, 0);
            const bool fresh = !ctx.block(pos).is(BlockType::observer);
            set_block(ctx, pos, fresh ? s.with_flag(false) : s);
        };
    }
    return [&ctx, pos = c.pos, s = *state] { set_block(ctx, pos, s); };
}

Plan plan(RuleContext& ctx, const contracts::UseBlock& c) {
    if (auto ok = check_loaded(ctx, c.pos); !ok) return std::unexpected(ok.error());
    const auto s = ctx.block(c.pos);
    switch (s.type()) {
    case BlockType::lever:
        // A lever also updates around the block it hangs on.
        return [&ctx, pos = c.pos, s] {
            set_block(ctx, pos, s.with_flag(!s.flag()));
            detail::notify_neighbors(ctx, pos);
            detail::notify_neighbors(ctx, pos.relative(detail::lever_attachment(s)), std::nullopt, s);
        };
    // Using a pressed button does nothing.
    case BlockType::button: return [&ctx, pos = c.pos, s] { detail::press_button(ctx, pos, s); };
    // A command uses blocks as a player facing south does; iron doors and
    // trapdoors do not move.
    case BlockType::door: case BlockType::trapdoor: case BlockType::fence_gate:
        return [&ctx, pos = c.pos, s] {
            if (opens_by_hand(s)) detail::use_opening(ctx, pos, s, Direction::south);
        };
    case BlockType::redstone_wire:
        if (!detail::is_dot(s) && !detail::is_cross(s)) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, pos = c.pos, s] { detail::toggle_wire(ctx, pos, s); };
    case BlockType::repeater:
        return [&ctx, pos = c.pos, s] { set_block(ctx, pos, s.with_delay(static_cast<std::uint8_t>(s.delay() % 4 + 1))); };
    case BlockType::comparator:
        return [&ctx, pos = c.pos, s] {
            const auto toggled = s.with_level(s.level() == 0 ? 1 : 0);
            detail::set_block_quiet(ctx, pos, toggled);
            detail::refresh_comparator(ctx, pos, toggled);
        };
    case BlockType::daylight_detector: return [&ctx, pos = c.pos, s] { detail::use_daylight_detector(ctx, pos, s); };
    case BlockType::note_block: return [&ctx, pos = c.pos, s] { detail::use_note_block(ctx, pos, s); };
    // A ready composter gives its bone meal; another does nothing.
    case BlockType::composter:
        return [&ctx, pos = c.pos, s] {
            if (detail::composter_ready(s)) detail::pop_bone_meal(ctx, pos);
        };
    default: return std::unexpected(ErrorCode::not_usable);
    }
}

Plan plan(RuleContext& ctx, const contracts::InsertItem& c) {
    if (auto ok = check_loaded(ctx, c.pos); !ok) return std::unexpected(ok.error());
    const auto* be = ctx.peek_block_entity(c.pos);
    if (!be || !is_container(ctx.block(c.pos).type())) return std::unexpected(ErrorCode::not_a_container);
    if (c.slot >= be->slots.size()) return std::unexpected(ErrorCode::invalid_slot);
    const auto existing = be->slots[c.slot];
    auto after = c.stack;
    if (c.replace) {
        // Other inventories have their own slot rules and derived state.
        if (ctx.bundle().rules->id != contracts::portal_rules ||
            (be->kind != BlockType::chest && be->kind != BlockType::barrel) ||
            be->kind != ctx.block(c.pos).type() || be->slots.size() != container_size(be->kind))
            return std::unexpected(ErrorCode::unsupported);
        if (after.empty() ? after != ItemStack{} :
            !valid_stack(after) ||
            (after.damage && items::max_stack(after) != 1) ||
            (!after.components.empty() && after.components.protocol() != ctx.bundle().protocol))
            return std::unexpected(ErrorCode::invalid_argument);
        if (existing == after) return [] {};
    } else {
        if (!valid_stack(after)) return std::unexpected(ErrorCode::invalid_argument);
        if (!existing.empty() && !existing.same_kind(after)) return std::unexpected(ErrorCode::item_mismatch);
        const unsigned total = (existing.empty() ? 0u : existing.count) + after.count;
        if (total > std::min(contracts::max_stack_size, items::max_stack(after))) return std::unexpected(ErrorCode::stack_overflow);
        after.count = static_cast<std::uint8_t>(total);
    }
    return [&ctx, pos = c.pos, slot = c.slot, existing, after] {
        auto* target = ctx.block_entity(pos);
        target->slots[slot] = after;
        ctx.record(TraceKind::inventory_changed, pos, slot, contracts::pack_stack(existing), contracts::pack_stack(after));
        // A furnace's new input takes its cooking time.
        if (ctx.block(pos).is(BlockType::furnace) && slot == 0) detail::furnace_input_set(ctx, pos, existing);
        for (const auto part : detail::container_parts(ctx, pos)) detail::container_changed(ctx, part);
    };
}

Plan plan(RuleContext& ctx, const contracts::SpawnItem& c) {
    if (c.no_gravity && (!c.command_summon || ctx.bundle().rules->id != contracts::portal_rules))
        return std::unexpected(ErrorCode::invalid_argument);
    // The position is checked before it is narrowed to a block.
    if (!contracts::within_border(c.position) || !ctx.world().contains_position_y(c.position.y))
        return std::unexpected(ErrorCode::out_of_bounds);
    const auto cell = contracts::block_of(c.position);
    if (auto ok = check_loaded(ctx, cell); !ok) return std::unexpected(ok.error());
    if (!valid_stack(c.stack)) return std::unexpected(ErrorCode::invalid_argument);
    if (!valid_velocity(c.velocity)) return std::unexpected(ErrorCode::invalid_argument);
    if (c.pickup_delay > item_pickup_never || !valid_item_age(c.age)) return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, c] {
        Entity e;
        e.position = c.position;
        e.velocity = c.velocity;
        e.item().stack = c.stack;
        e.item().pickup_delay = c.pickup_delay;
        e.item().age = c.age;
        e.item().command_summon = c.command_summon;
        e.item().no_gravity = c.no_gravity;
        if (c.command_summon && ctx.bundle().protocol == 769) e.item().health = 0;
        detail::record_spawn(ctx, ctx.spawn_entity(e), e);
    };
}

Plan plan(RuleContext& ctx, const contracts::SpawnAnimal& c) {
    if (!contracts::within_border(c.position) || !ctx.world().contains_position_y(c.position.y))
        return std::unexpected(ErrorCode::out_of_bounds);
    if (auto ok = check_loaded(ctx, contracts::block_of(c.position)); !ok) return std::unexpected(ok.error());
    const auto kind = animal_kind(c.species);
    if (!kind || (!c.natural && !contracts::valid_animal(c.species, c.egg_lay_time.has_value())))
        return std::unexpected(ErrorCode::invalid_argument);
    const bool mobile = c.natural || c.mobile_cow || c.mobile_livestock;
    const bool has_variant = c.variant != contracts::AnimalVariant::temperate;
    if (has_variant && ctx.bundle().protocol != 772) return std::unexpected(ErrorCode::invalid_argument);
    if (has_variant || c.wool_color || c.controlled_cow || c.controlled_livestock || mobile ||
        c.species == contracts::AnimalSpecies::pig) {
        if (ctx.bundle().rules->id != contracts::portal_rules || !ctx.final_ids() ||
            !contracts::valid_player_extension(c, ctx.dimension()))
            return std::unexpected(ErrorCode::invalid_argument);
        if (mobile && !animal::can_place_mobile_animal(ctx, c.position, c.species))
            return std::unexpected(ErrorCode::not_usable);
        if (!ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
    }
    auto variant = c.variant;
    if (c.natural && ctx.bundle().protocol == 772) {
        const auto biome = ctx.biome_at(contracts::block_of(c.position));
        if (biome.empty()) return std::unexpected(ErrorCode::not_usable);
        variant = animal::climate_variant(biome);
    }
    return [&ctx, c, kind = *kind, mobile, variant] {
        Entity e{kind};
        e.position = c.position;
        auto& payload = e.animal();
        const auto controlled = c.controlled_cow || c.controlled_livestock;
        payload.timers = {c.age, c.in_love, c.egg_lay_time, !controlled && !mobile};
        payload.no_gravity = !mobile;
        payload.wool_color = c.wool_color;
        payload.variant = variant;
        if (c.natural && kind == EntityKind::chicken)
            payload.timers.egg_lay_time = 6000 + ctx.random_int(6000);
        if (mobile)
            payload.activity.origin = kind == EntityKind::cow ? animal::BreedOrigin::mobile :
                                                                animal::BreedOrigin::walking_flock;
        if (controlled) payload.activity.origin = animal::BreedOrigin::controlled;
        detail::record_spawn(ctx, ctx.spawn_entity(e), e);
    };
}

Plan plan(RuleContext& ctx, const contracts::SummonEntity& c) {
    if (!contracts::within_border(c.position) || !ctx.world().contains_position_y(c.position.y))
        return std::unexpected(ErrorCode::out_of_bounds);
    if (auto ok = check_loaded(ctx, contracts::block_of(c.position)); !ok) return std::unexpected(ok.error());
    if (!valid_velocity(c.velocity) || c.fuse < -32768 || c.fuse > 32767 || c.fire < -32768 || c.fire > 32767)
        return std::unexpected(ErrorCode::invalid_argument);
    const bool orb = c.type == "minecraft:experience_orb";
    if ((c.value != 0 || c.count != 1 || c.age != 0) && !orb) return std::unexpected(ErrorCode::invalid_argument);
    if (orb && (c.value < -32768 || c.count < 1 || c.age < -32768 || c.age > 32767)) return std::unexpected(ErrorCode::invalid_argument);
    Entity e;
    if (c.type == "minecraft:tnt") e.set_kind(EntityKind::primed_tnt), e.tnt().fuse = c.fuse;
    else if (c.type == "minecraft:arrow") e.set_kind(EntityKind::arrow), e.arrow().fire = c.fire;
    else if (c.type == "minecraft:snowball") e.set_kind(EntityKind::snowball);
    else if (c.type == "minecraft:minecart") e.set_kind(EntityKind::minecart);
    else if (orb) e.set_kind(EntityKind::experience_orb), e.orb().experience = c.value, e.orb().orbs = c.count, e.orb().age = c.age;
    else if (const auto boat = std::ranges::find(boat_types, c.type); boat != boat_types.end())
        e.set_kind(EntityKind::boat), e.boat().variant = static_cast<std::uint8_t>(boat - boat_types.begin());
    else return std::unexpected(ErrorCode::unknown_command);
    e.position = c.position;
    e.velocity = c.velocity;
    return [&ctx, e] { detail::record_spawn(ctx, ctx.spawn_entity(e), e); };
}

Plan plan(RuleContext& ctx, const contracts::RemoveEntity& c) {
    const auto* e = ctx.peek_entity(c.id);
    if (!e) return std::unexpected(ErrorCode::unknown_entity);
    return [&ctx, id = c.id, cell = contracts::block_of(e->position)] {
        ctx.record(TraceKind::entity_removed, cell, id.value, static_cast<std::uint64_t>(RemovalReason::command));
        ctx.remove_entity(id);
    };
}

// ---- player actions -------------------------------------------------------
//
// Resolved against the state earlier commands left, so that a player's
// actions mean the same however they are grouped into ticks.

// Blocks a placement replaces instead of placing next to.
bool replaceable(BlockState s) { return s.is_air() || s.is(BlockType::water) || is_lava(s); }
bool usable(BlockState s) {
    return s.is(BlockType::lever) || s.is(BlockType::button) || s.is(BlockType::repeater) || s.is(BlockType::comparator)
        || s.is(BlockType::daylight_detector) || s.is(BlockType::note_block) || detail::is_dot(s) || detail::is_cross(s) || (is_opening(s.type()) && opens_by_hand(s));
}

Plan plan(RuleContext& ctx, const contracts::UseBlock& c);

// A building block without rules of its own placed by a player: into the
// clicked cell when it is replaceable or a slab the click doubles, else
// beside it.
Plan plan_building(RuleContext& ctx, const contracts::PlayerUse& c, const ItemStack& held, BlockState clicked, std::uint32_t block) {
    const bool cake_or_candle = detail::cake::placeable(block);
    if (cake_or_candle) {
        const auto* inv = ctx.peek_player(c.player);
        if (!inv || !detail::cake::active(ctx, c, *inv)) return std::unexpected(ErrorCode::not_usable);
    }
    const bool replace = replaceable(clicked) || detail::doubles_slab(block, clicked, c, true) ||
                         detail::snow_replaced(block, clicked, c.face, true) ||
                         (cake_or_candle && detail::cake::stacks(block, clicked, c));
    const auto target = replace ? c.pos : c.pos.relative(c.face);
    const std::uint8_t bit = replace ? 1 : 2;
    if ((c.reach & bit) == 0) return std::unexpected(ErrorCode::out_of_reach);
    if (auto ok = check_loaded(ctx, target); !ok) return std::unexpected(ok.error());
    const auto here = ctx.block(target);
    if (!replaceable(here)
        && !(target == c.pos ? replace : detail::doubles_slab(block, here, c, false) ||
                                        detail::snow_replaced(block, here, c.face, false) ||
                                        (cake_or_candle && detail::cake::stacks(block, here, c))))
        return std::unexpected(ErrorCode::occupied);
    const auto placed = detail::placed_building(ctx, block, c, target);
    if (!placed) return std::unexpected(ErrorCode::unsupported);
    const bool empty_entity = !held.components.empty() && placed->is(BlockType::other) &&
                              !registry::block_entity_type(placed->registry_state()).empty();
    const auto projected = detail::item_placement(ctx, *placed, held.components, empty_entity);
    if (!projected) return std::unexpected(ErrorCode::unsupported);
    const auto state = *projected;
    if (detail::has_collision(state) && (c.free & bit) == 0) return std::unexpected(ErrorCode::occupied);
    // A tall flower needs room for its upper half, a bed for its head.
    const auto second = detail::second_part(state, target);
    if (second) {
        if (!in_world(ctx.world(), second->first)) return std::unexpected(ErrorCode::occupied);
        if (auto ok = check_loaded(ctx, second->first); !ok) return std::unexpected(ok.error());
        if (!replaceable(ctx.block(second->first))) return std::unexpected(ErrorCode::occupied);
    }
    // A block entity of a block without rules of its own starts empty
    // (written out as its type's defaults).
    const auto with_entity = [&ctx](BlockPos pos, BlockState s) {
        set_block(ctx, pos, s);
        if (s.is(BlockType::other) && !registry::block_entity_type(s.registry_state()).empty() && !ctx.peek_block_entity(pos))
            ctx.create_block_entity(pos, BlockType::other);
    };
    return [&ctx, target, state, second, with_entity, c, cake_or_candle] {
        if (cake_or_candle) detail::cake::placement(ctx, c, target, state);
        if (c.survival) {
            auto& inv = ctx.player(c.player);
            auto& slot = inv.slots[c.slot];
            if (--slot.count == 0) slot = {};
            detail::record_slot(ctx, inv, c.slot);
        }
        with_entity(target, state);
        if (second) with_entity(second->first, second->second);
    };
}

enum class AnimalAction { milk, feed, shear, dye, offspring, name, inspect_hand };

struct AnimalContact {
    const Entity& target;
    const PlayerInventory& inventory;
    Vec3 eye;
    std::uint8_t slot;
    AnimalAction action;
};

Result<AnimalContact> animal_contact(RuleContext& ctx, const auto& c, const AvatarPoses* poses, AnimalAction requested) {
    if (!poses) return std::unexpected(ErrorCode::not_usable);
    const auto presence = ctx.presence_of(c.player);
    if (!presence || presence->spectator) return std::unexpected(ErrorCode::not_usable);
    const auto pose = poses->get(c.player).pose.id();
    if (pose != 0 && pose != 5) return std::unexpected(ErrorCode::unsupported);
    const auto* animal = ctx.peek_entity(c.target);
    if (!animal || !gameplay::animal::melee_candidate(*animal, ctx.bundle(), ctx.dimension()))
        return std::unexpected(ErrorCode::not_usable);
    const bool adult_cow = animal->kind == EntityKind::cow && animal->animal().timers.age >= 0;
    if (requested == AnimalAction::milk && !adult_cow) return std::unexpected(ErrorCode::not_usable);
    if (auto ok = check_loaded(ctx, contracts::block_of(animal->position)); !ok) return std::unexpected(ok.error());
    const auto box = detail::entity_box(*animal);
    const auto* inv = ctx.peek_player(c.player);
    if (!inv || !inv->avatar) return std::unexpected(ErrorCode::not_usable);
    const auto& a = *inv->avatar;
    if (a.living.dead || a.living.health <= 0 || a.dimension != ctx.dimension() || a.game_mode == 3 ||
        !circuit::valid_player_mode(a.game_mode, ctx.bundle().rules->id == contracts::portal_rules) ||
        a.position != presence->position || a.held > 8 || a.held != presence->held)
        return std::unexpected(ErrorCode::not_usable);
    const bool creative = a.game_mode == 1;
    const std::uint8_t selected = contracts::hotbar_first + a.held;
    const auto slot = c.hand ? contracts::offhand_slot : selected;
    const auto& held = inv->slots[slot];
    const bool coat = requested == AnimalAction::inspect_hand && animal->kind == EntityKind::sheep &&
                      ctx.bundle().rules->id == contracts::portal_rules;
    const bool shear = coat && held.item == items::shears;
    const bool dye = coat && !animal->animal().sheared && wool::dye_color(held.item).has_value();
    const bool offspring = requested == AnimalAction::inspect_hand && ctx.bundle().rules->id == contracts::portal_rules &&
                           spawn_egg_kind(held.item).has_value(); // The resolved id must match in plan_spawn_offspring.
    const bool name = requested == AnimalAction::inspect_hand && ctx.bundle().rules->id == contracts::portal_rules &&
                      held.item == items::name_tag && !a.sleeping_at && !a.awaiting_credits;
    if (animal->kind == EntityKind::endermite && !name) return std::unexpected(ErrorCode::not_usable);
    if (!valid_stack(held) || (held.damage && !shear) || (!offspring && !name && !shear && !held.components.empty()))
        return std::unexpected(ErrorCode::not_usable);
    const bool milk = requested != AnimalAction::feed && adult_cow && held.item == items::bucket;
    const bool feed = requested != AnimalAction::milk && detail::breeding_food(animal->kind, held.item);
    if (!milk && !feed && !shear && !dye && !offspring && !name) return std::unexpected(ErrorCode::not_usable);

    // Eye height and actor dimensions are widened from floats. Exact
    // equality at the nearest point is out of reach in both modes.
    const Vec3 eye{a.position.x, a.position.y + (pose == 5 ? 1.27f : 1.62f), a.position.z};
    const auto dx = eye.x - std::clamp(eye.x, box.min_x, box.max_x);
    const auto dy = eye.y - std::clamp(eye.y, box.min_y, box.max_y);
    const auto dz = eye.z - std::clamp(eye.z, box.min_z, box.max_z);
    if (dx * dx + dy * dy + dz * dz >= (creative ? 64.0 : 36.0)) return std::unexpected(ErrorCode::not_usable);

    const auto action = name ? AnimalAction::name : offspring ? AnimalAction::offspring :
                        shear ? AnimalAction::shear : dye ? AnimalAction::dye :
                        milk ? AnimalAction::milk : AnimalAction::feed;
    return AnimalContact{*animal, *inv, eye, slot, action};
}

Plan feed_animal(RuleContext&, contracts::PlayerKey, const AnimalContact&);

Plan plan(RuleContext& ctx, const contracts::PlayerUseAnimal& c, const AvatarPoses* poses, std::uint64_t admission) {
    const auto requested = c.inspect_hand ? AnimalAction::inspect_hand : AnimalAction::milk;
    const auto contact = animal_contact(ctx, c, poses, requested);
    if (!contact) return std::unexpected(contact.error());
    if (contact->action == AnimalAction::feed) return feed_animal(ctx, c.player, *contact);
    if (contact->action == AnimalAction::offspring)
        return detail::plan_spawn_offspring(ctx, c.player, contact->slot, contact->target);
    const auto* inv = &contact->inventory;
    const auto slot = contact->slot;
    const auto& held = inv->slots[slot];
    const auto& a = *inv->avatar;
    const auto& eye = contact->eye;
    const std::uint8_t selected = contracts::hotbar_first + a.held;
    const bool creative = a.game_mode == 1;
    if (contact->action == AnimalAction::name)
        return detail::plan_name_tag(ctx, c.player, slot, contact->target, held, creative);
    if (contact->action == AnimalAction::dye) {
        const auto color = *wool::dye_color(held.item);
        if (contact->target.animal().wool_color == color) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, actor = c.player, id = c.target, slot, color, creative] {
            auto& sheep = *ctx.entity(id);
            const auto before = sheep.animal().wool_color;
            const auto feet = contracts::block_of(sheep.position);
            sheep.animal().wool_color = color;
            ctx.record(contracts::TraceKind::sheep_dyed, feet, id.value, actor.hi, actor.lo);
            ctx.record(contracts::TraceKind::sheep_wool_changed, feet, id.value, color, before);
            if (creative) return;
            auto& inventory = ctx.player(actor);
            auto& dye = inventory.slots[slot];
            if (!--dye.count) dye = {};
            detail::record_slot(ctx, inventory, slot);
        };
    }
    if (contact->action == AnimalAction::shear) {
        const auto cut = detail::plan_shearing(ctx, contact->target, held);
        if (!cut) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, actor = c.player, cut = *cut, creative, slot] {
            detail::shear(ctx, cut, actor);
            if (creative) return;
            auto& inventory = ctx.player(actor);
            auto& tool = inventory.slots[slot];
            if (item_wear::one(tool)) detail::record_slot(ctx, inventory, slot);
        };
    }
    const ItemStack milk{items::milk_bucket, 1};
    if (creative) {
        const auto carried = std::span(inv->slots).subspan(9);
        const bool duplicate = std::ranges::find(carried, milk) != carried.end();
        return [&ctx, c, selected, duplicate, milk] {
            if (!duplicate) detail::add_to_player(ctx, ctx.player(c.player), milk, selected);
        };
    }
    const bool drops = held.count > 1 && !detail::player_has_room(*inv, milk, selected);
    const Vec3 at{eye.x, eye.y - 0.3f, eye.z};
    const auto yaw = a.yaw, pitch = a.pitch;
    if (drops) {
        if (!ctx.world().contains_position_y(at.y)) return std::unexpected(ErrorCode::out_of_bounds);
        if (auto ok = check_loaded(ctx, contracts::block_of(at)); !ok) return std::unexpected(ok.error());
    }
    return [&ctx, c, slot, selected, milk, drops, at, yaw, pitch, admission] {
        auto& inventory = ctx.player(c.player);
        auto& bucket = inventory.slots[slot];
        const bool replace = bucket.count == 1;
        if (replace) bucket = milk;
        else --bucket.count;
        detail::record_slot(ctx, inventory, slot);
        if (drops) {
            const auto seed = Rng::derive_seed({ctx.now(), admission, c.player.hi, c.player.lo, c.target.value, c.hand});
            drop_from_hand(ctx, at, yaw, pitch, seed, milk);
        } else if (!replace) detail::add_to_player(ctx, inventory, milk, selected);
    };
}

// Growth uses whole seconds and single-precision scaling. Keep each
// counter update in the observed 32-bit arithmetic, even at INT32_MIN.
bool feed_juvenile(AnimalPayload& payload) {
    const auto signed_word = [](std::uint32_t n) { return std::bit_cast<std::int32_t>(n); };
    auto& age = payload.timers.age;
    const auto previous = static_cast<std::uint32_t>(age);
    const auto seconds = signed_word(0u - previous) / 20;
    const auto gain = 20 * static_cast<std::int32_t>(static_cast<float>(seconds) * 0.1f);
    const auto grown = std::min(0, signed_word(previous + static_cast<std::uint32_t>(gain)));
    const auto change = static_cast<std::uint32_t>(grown) - previous;
    payload.forced_age = signed_word(static_cast<std::uint32_t>(payload.forced_age) + change);
    age = grown ? grown : payload.forced_age;
    return grown == 0;
}

Plan plan(RuleContext& ctx, const contracts::PlayerFeedAnimal& c, const AvatarPoses* poses) {
    const auto contact = animal_contact(ctx, c, poses, AnimalAction::feed);
    if (!contact) return std::unexpected(contact.error());
    return feed_animal(ctx, c.player, *contact);
}

Plan feed_animal(RuleContext& ctx, contracts::PlayerKey player, const AnimalContact& contact) {
    const auto& target = contact.target;
    auto next = target.animal();
    const auto age = next.timers.age;
    if (age > 0 || (age == 0 && next.timers.in_love > 0)) return std::unexpected(ErrorCode::not_usable);

    const auto start = target.position;
    auto feet = start;
    if (age < 0) {
        // A wrapped growth step can pass through maturity before the
        // accumulated counter becomes the new age. The first tick has
        // no position adjustment during the command itself.
        if (feed_juvenile(next) && target.tick_count)
            feet = detail::mature_position(ctx, start, *animal_species(target.kind));
    } else {
        next.timers.in_love = 600;
        next.love_cause = player;
        // A born adult gets its first route only through successful
        // feeding. Aging, reading a save, and growth feeds keep origin 2.
        if (next.activity.origin == animal::BreedOrigin::born && !next.injury.active() &&
            animal::can_place_mobile_animal(ctx, start, *animal_species(target.kind))) {
            if (next.hatched && next.activity.yaw < 0) next.activity.yaw += 360.f;
            next.activity.origin = target.kind == EntityKind::cow ? animal::BreedOrigin::walking_born
                                                                  : animal::BreedOrigin::flock_born;
        }
    }
    const bool consume = circuit::survival_like(contact.inventory.avatar->game_mode);
    return [&ctx, player, id = target.id, slot = contact.slot, next, start, feet, consume, adult = age == 0] {
        if (adult) ctx.record(TraceKind::animal_love_started, contracts::block_of(start), id.value);
        if (consume) {
            auto& inv = ctx.player(player);
            if (--inv.slots[slot].count == 0) inv.slots[slot] = {};
            detail::record_slot(ctx, inv, slot);
        }
        if (feet != start) ctx.relocate_entity(id, feet);
        ctx.entity(id)->animal() = next;
    };
}

Plan plan(RuleContext& ctx, const contracts::PlayerUse& c, const AvatarPoses* poses, std::uint64_t admission) {
    if (c.slot < contracts::hotbar_first || c.slot >= contracts::player_slots) return std::unexpected(ErrorCode::invalid_slot);
    if (auto ok = check_loaded(ctx, c.pos); !ok) return std::unexpected(ok.error());
    const auto* inventory = ctx.peek_player(c.player);
    const auto held = inventory ? inventory->slots[c.slot] : ItemStack{};
    const bool off_hand = c.slot == contracts::offhand_slot;
    const bool holding = !held.empty() || (inventory && !inventory->slots[contracts::offhand_slot].empty());
    const auto clicked = ctx.block(c.pos);
    if (ctx.bundle().rules->id == contracts::portal_rules && inventory && inventory->avatar &&
        clicked.is(BlockType::other)) {
        if (auto action = detail::cake::interact(ctx, c, *inventory, clicked)) return std::move(*action);
        if (auto action = detail::plan_spawn_block(ctx, c, *inventory, clicked)) return std::move(*action);
    }
    // Flint and steel or a fire charge wears by one (unless unbreaking spared
    // it), or is used up, outside creative mode once it acted.
    const auto spend_fire_item = [&ctx, c](bool charge) {
        if (!c.survival) return;
        auto& inv = ctx.player(c.player);
        auto& slot = inv.slots[c.slot];
        if (!charge && (c.spared || (c.wear_stream && spares_durability(slot, ctx.data(), *c.wear_stream)))) return;
        if (charge) {
            if (--slot.count == 0) slot = {};
        } else if (!item_wear::one(slot)) return;
        detail::record_slot(ctx, inv, c.slot);
    };
    std::optional<bool> fire_item;
    if (!held.empty()) fire_item = detail::fire_item(held.item);
    const bool live = ctx.bundle().rules->id == contracts::portal_rules && inventory && inventory->avatar;
    if (live && !c.sneaking && held.item == items::shears && detail::full_hive(clicked))
        return detail::plan_shear_hive(ctx, c, *inventory);
    // A non-sneaking player can use shears with either hand. Older histories
    // only activate the block with the main hand.
    if (!c.sneaking && (!off_hand || contracts::has_player_rules(ctx.bundle().rules->id)) &&
        held.item == items::shears && (detail::shears_carve(clicked) || detail::full_hive(clicked)))
        return [&ctx, c, clicked] {
            if (detail::shears_carve(clicked)) detail::carve_pumpkin(ctx, c.pos, c.face, c.horizontal);
            else detail::harvest_hive(ctx, c.pos);
            if (!c.survival || c.spared) return;
            auto& inv = ctx.player(c.player);
            auto& slot = inv.slots[c.slot];
            if (c.wear_stream && spares_durability(slot, ctx.data(), *c.wear_stream)) return;
            if (item_wear::one(slot)) detail::record_slot(ctx, inv, c.slot);
        };
    // These are interactions with the block, before the placement check.
    if (live) {
        if (auto change = detail::vessel_change(ctx, c, held, clicked)) {
            // A cauldron responds to its contents even while the stack
            // is cooling. Turning dirt into mud is the bottle's own action.
            if (c.cooling && change->action == contracts::VesselUse::mud)
                return std::unexpected(ErrorCode::not_usable);
            if (!(c.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
            const auto& avatar = *inventory->avatar;
            const auto presence = ctx.presence_of(c.player);
            if (!poses || !presence || presence->spectator || avatar.living.dead || avatar.living.health <= 0 ||
                avatar.dimension != ctx.dimension() || avatar.awaiting_credits || avatar.sleeping_at ||
                avatar.position != presence->position || avatar.held > 8 || avatar.held != presence->held)
                return std::unexpected(ErrorCode::not_usable);
            if (change->action == contracts::VesselUse::mud && avatar.game_mode == 2 &&
                !adventure::can_place_on(ctx.bundle(), held, clicked, ctx.data()))
                return std::unexpected(ErrorCode::not_usable);
            const auto selected = static_cast<std::uint8_t>(contracts::hotbar_first + avatar.held);
            auto at = avatar.position;
            if (c.survival && held.count > 1 && change->action != contracts::VesselUse::wash_dye &&
                !detail::player_has_room(*inventory, change->output, selected)) {
                if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
                const auto pose = poses->get(c.player).pose.id();
                at.y += pose == 3 ? 0.4f : pose == 5 ? 1.27f : 1.62f;
                at.y -= 0.3f;
                if (!ctx.world().contains_position_y(at.y)) return std::unexpected(ErrorCode::out_of_bounds);
                if (auto ok = check_loaded(ctx, contracts::block_of(at)); !ok) return std::unexpected(ok.error());
            }
            return [&ctx, c, action = std::move(*change), at, admission, yaw = avatar.yaw, pitch = avatar.pitch] {
                auto extra = detail::exchange_vessel(ctx, ctx.player(c.player), c, action);
                const contracts::VesselUseEvent event{action.action, c.slot};
                if (!extra.empty()) {
                    const auto seed = Rng::derive_seed({ctx.now(), admission, c.player.hi, c.player.lo, event.payload()});
                    drop_from_hand(ctx, at, yaw, pitch, seed, std::move(extra));
                }
                ctx.record(TraceKind::vessel_use, c.pos, c.player.hi, c.player.lo, event.payload());
                set_block(ctx, c.pos, action.state);
            };
        }
    }
    if (!c.sneaking && live && !held.empty() && held.item == items::glass_bottle && detail::full_hive(clicked)) {
        if (!(c.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
        if (!poses) return std::unexpected(ErrorCode::not_usable);
        const auto pose = poses->get(c.player).pose.id();
        auto eye = inventory->avatar->position;
        eye.y += pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f;
        return detail::plan_collection(ctx, {c.player, c.slot, c.survival, eye, admission}, c.pos,
                                       contracts::ContainerUse::bottle_honey, {items::honey_bottle, 1});
    }
    if (!c.sneaking && (!off_hand || live) && fire_item && detail::is_tnt(clicked))
        return [&ctx, c, spend_fire_item, charge = *fire_item] {
            if (detail::prime_used(ctx, c.pos)) spend_fire_item(charge);
        };
    if (!off_hand && !(c.sneaking && holding)) {
        // A composter gives its bone meal when ready; below that it takes a
        // compostable item (used up outside creative mode, whether or not it
        // adds a layer), and at level 7 it takes nothing and the item does
        // nothing else (composter_use, client/composter).
        if (clicked.is(BlockType::composter)) {
            if (detail::composter_ready(clicked)) return [&ctx, c] { detail::pop_bone_meal(ctx, c.pos); };
            if (detail::compost_chance(held) > 0.0f) {
                if (clicked.level() == 7) return [] {};
                return [&ctx, c, held] {
                    detail::compost(ctx, c.pos, held);
                    if (!c.survival) return;
                    auto& inv = ctx.player(c.player);
                    auto& slot = inv.slots[c.slot];
                    if (--slot.count == 0) slot = {};
                    detail::record_slot(ctx, inv, c.slot);
                };
            }
        }
        if (is_opening(clicked.type()) && opens_by_hand(clicked))
            return [&ctx, c, clicked] { detail::use_opening(ctx, c.pos, clicked, c.horizontal); };
        if (usable(clicked)) return plan(ctx, contracts::UseBlock{c.pos});
        // A chiseled bookshelf's front: a book into the slot clicked, or its
        // book out; elsewhere, or an empty slot with another item, the held
        // item's own use (client/bookshelf).
        if (clicked.is(BlockType::chiseled_bookshelf)) {
            const auto slot = detail::bookshelf_slot_at(clicked, c.face, c.cursor_x, c.cursor_y, c.cursor_z);
            const auto* be = ctx.peek_block_entity(c.pos);
            const bool full = slot && be && be->slots.size() == 6 && !be->slots[*slot].empty();
            if (slot && (full || (!held.empty() && detail::is_bookshelf_book(ctx, held.item))))
                return [&ctx, c, slot] { (void)detail::use_bookshelf(ctx, ctx.player(c.player), c.pos, *slot, c.slot, c.survival); };
        }
        // A shulker box opens when its lid can rise (client/shulker).
        if (clicked.is(BlockType::shulker_box)) {
            if (!detail::lid_can_rise(ctx, c.pos, clicked)) return [] {};
            return [&ctx, c] {
                detail::start_viewing(ctx, ctx.player(c.player), c.pos);
                ctx.record(TraceKind::container_opened, c.pos, c.player.hi, c.player.lo);
            };
        }
        if (is_container(clicked.type()) && !clicked.is(BlockType::chiseled_bookshelf)) {
            // A chest under a solid block does not open.
            for (const auto part : detail::container_parts(ctx, c.pos))
                if (ctx.block(part).is(BlockType::chest) && detail::is_conductor(ctx.block(part.relative(Direction::up))))
                    return std::unexpected(ErrorCode::not_usable);
            // A chest counts its viewers.
            return [&ctx, c, clicked] {
                if (detail::counts_viewers(clicked)) detail::start_viewing(ctx, ctx.player(c.player), c.pos);
                ctx.record(TraceKind::container_opened, c.pos, c.player.hi, c.player.lo);
            };
        }
        // An ender chest opens the player's ender inventory, but not under a
        // conductor (client/enderchest).
        if (clicked.is(BlockType::ender_chest)) {
            if (detail::is_conductor(ctx.block(c.pos.relative(Direction::up)))) return [] {};
            return [&ctx, c] {
                detail::start_viewing(ctx, ctx.player(c.player), c.pos);
                ctx.record(TraceKind::container_opened, c.pos, c.player.hi, c.player.lo);
            };
        }
        // A beacon opens its window (client/beacon).
        if (clicked.is(BlockType::beacon)) return [&ctx, c] { ctx.record(TraceKind::container_opened, c.pos, c.player.hi, c.player.lo); };
        if (is_crafting_table(clicked) || is_stonecutter(clicked) || is_smithing_table(clicked) || is_grindstone(clicked) || is_loom(clicked)
            || is_anvil(clicked) || is_enchanting_table(clicked) || is_cartography_table(clicked))
            return [&ctx, c] { ctx.record(TraceKind::container_opened, c.pos, c.player.hi, c.player.lo); };
        // A lectern with a book opens its window; one without takes a book
        // (the item tag lectern_books; used up outside creative mode), and
        // another item goes on to its own use.
        if (clicked.is(BlockType::lectern)) {
            if (clicked.extra() != 0) return [&ctx, c] { ctx.record(TraceKind::container_opened, c.pos, c.player.hi, c.player.lo); };
            if (detail::lectern_takes(ctx, held))
                return [&ctx, c, held] {
                    detail::put_lectern_book(ctx, c.pos, held);
                    if (!c.survival) return;
                    auto& inv = ctx.player(c.player);
                    auto& slot = inv.slots[c.slot];
                    if (--slot.count == 0) slot = {};
                    detail::record_slot(ctx, inv, c.slot);
                };
        }
    }
    // Chests, levers, hives and other block responses precede this
    // check. Item actions such as hoeing and placement need a ready hand.
    if (c.cooling) return std::unexpected(ErrorCode::not_usable);
    // Block interactions above remain available in adventure. Applying
    // the item to the block is a separate action with its own permissions.
    if (inventory && inventory->avatar && inventory->avatar->game_mode == 2 &&
        !adventure::can_place_on(ctx.bundle(), held, clicked, ctx.data()))
        return std::unexpected(ErrorCode::not_usable);
    if (live) {
        if (!held.empty() && spawn_egg_kind(held.item)) return detail::plan_spawn_egg(ctx, c, clicked);
        if (!held.empty() && held.item == items::powder_snow_bucket) return detail::plan_powder_snow(ctx, c, clicked);
        if (auto change = detail::block_tool(ctx, c, *inventory, clicked)) {
            if (!(c.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
            return [&ctx, c, action = *change] { detail::use_block_tool(ctx, c, action); };
        }
    }
    // Shears do nothing else to a block (shears_use).
    if (held.item == items::shears) return [] {};
    if (fire_item) {
        if ((c.reach & 3) == 0) return std::unexpected(ErrorCode::out_of_reach);
        return [&ctx, c, spend_fire_item, charge = *fire_item] {
            if (detail::light_with(ctx, c.pos, c.face, charge, c.player)) spend_fire_item(charge);
        };
    }
    if (held.item == items::ender_eye && contracts::has_player_rules(ctx.bundle().rules->id) &&
        detail::accepts_portal_eye(clicked)) {
        if ((c.reach & 1) == 0) return std::unexpected(ErrorCode::out_of_reach);
        return [&ctx, c, clicked] {
            detail::insert_eye(ctx, c.pos, clicked);
            if (!c.survival) return;
            auto& inv = ctx.player(c.player);
            if (--inv.slots[c.slot].count == 0) inv.slots[c.slot] = {};
            detail::record_slot(ctx, inv, c.slot);
        };
    }
    // Bone meal acts on the clicked block as a dispenser's does, used up in
    // survival when it acts (not compared with a client yet).
    static const auto bone_meal = items::by_name("minecraft:bone_meal");
    if (!held.empty() && bone_meal && held.item == *bone_meal) {
        if ((c.reach & 1) == 0) return std::unexpected(ErrorCode::out_of_reach);
        return [&ctx, c] {
            if (!detail::apply_bone_meal(ctx, c.pos) || !c.survival) return;
            auto& inv = ctx.player(c.player);
            auto& slot = inv.slots[c.slot];
            if (--slot.count == 0) slot = {};
            detail::record_slot(ctx, inv, c.slot);
        };
    }
    auto state = held.empty() ? std::nullopt : detail::placed_by(held.item, c);
    if (!state && held.item == items::tnt) state = detail::tnt_block(ctx);
    const bool current = ctx.bundle().rules->id == contracts::portal_rules;
    const bool container = state && (state->is(BlockType::shulker_box) || state->is(BlockType::chest) ||
                                      state->is(BlockType::barrel) || state->is(BlockType::hopper) || state->is(BlockType::dispenser));
    if (current && !container && detail::has_block_payload(held.components)) return std::unexpected(ErrorCode::unsupported);
    if (!state && !held.empty())
        if (const auto building = detail::building_block(ctx, held.item)) return plan_building(ctx, c, held, clicked, *building);
    if (!state) return std::unexpected(ErrorCode::not_usable);
    // A single snow layer is replaced as air is (place_snow).
    const auto replaced = [](BlockState s) { return replaceable(s) || detail::single_snow_layer(s); };
    const bool replace = replaced(clicked);
    const auto target = replace ? c.pos : c.pos.relative(c.face);
    const std::uint8_t bit = replace ? 1 : 2;
    if ((c.reach & bit) == 0) return std::unexpected(ErrorCode::out_of_reach);
    if (detail::has_collision(*state) && (c.free & bit) == 0) return std::unexpected(ErrorCode::occupied);
    if (auto ok = check_loaded(ctx, target); !ok) return std::unexpected(ok.error());
    if (!replaced(ctx.block(target))) return std::unexpected(ErrorCode::occupied);
    // The placed block must be able to stand where it goes.
    if ((state->is(BlockType::lever) || state->is(BlockType::button)) && (replace || !detail::face_sturdy(clicked, c.face)))
        return std::unexpected(ErrorCode::unsupported);
    if (!detail::can_survive(ctx, target, *state)) return std::unexpected(ErrorCode::unsupported);
    // A door needs room for its upper half.
    const auto above = target.relative(Direction::up);
    if (state->is(BlockType::door) && (!in_world(ctx.world(), above) || !replaceable(ctx.block(above))))
        return std::unexpected(ErrorCode::occupied);
    // States the placement takes from the surroundings.
    switch (state->type()) {
    case BlockType::chest: state = detail::placed_chest(ctx, target, *state, c.face, c.sneaking); break;
    case BlockType::redstone_wire: state = detail::fresh_wire_shape(ctx, target, *state, false); break;
    case BlockType::repeater: state = state->with_level(detail::repeater_locked_now(ctx, target, *state) ? 1 : 0); break;
    case BlockType::redstone_lamp: state = state->with_flag(detail::has_neighbor_signal(ctx, target)); break;
    case BlockType::door: case BlockType::trapdoor: case BlockType::fence_gate: state = detail::placed_opening(ctx, target, *state, c); break;
    case BlockType::note_block: state = detail::tuned_note_block(ctx, target, *state); break;
    default: break;
    }
    if (current && !held.components.empty()) {
        state = detail::item_placement(ctx, *state, held.components);
        if (!state) return std::unexpected(ErrorCode::unsupported);
    }
    std::optional<detail::ContainerContents> box;
    if (container && (current || state->is(BlockType::shulker_box)) && !held.components.empty()) {
        box = detail::prepare_container(ctx, held, state->type());
        // Historical replays without a codec placed the empty block
        // without issuing an extra comparator update.
        if (!box && current) return std::unexpected(ErrorCode::unsupported);
    }
    return [&ctx, target, s = *state, c, held, box = std::move(box)] {
        // In survival the item is used up.
        if (c.survival) {
            auto& inv = ctx.player(c.player);
            auto& slot = inv.slots[c.slot];
            if (--slot.count == 0) slot = {};
            detail::record_slot(ctx, inv, c.slot);
        }
        set_block(ctx, target, s);
        if (box) detail::fill_container(ctx, target, *box);
        // A beacon keeps its item's name (its components), which it drops with.
        if (s.is(BlockType::beacon) && !held.components.empty())
            if (auto* be = ctx.block_entity(target)) be->components = held.components;
        // A door's upper half follows its lower half.
        if (s.is(BlockType::door)) set_block(ctx, target.relative(Direction::up), s.with_level(static_cast<std::uint8_t>(s.level() | 1)));
        // A diode placed with its input on starts after one tick.
        const auto placed = ctx.block(target);
        if ((placed.is(BlockType::repeater) && detail::repeater_input(ctx, target, placed))
            || (placed.is(BlockType::comparator) && detail::comparator_output(ctx, target, placed) > 0))
            detail::schedule(ctx, TickList::block, target, placed.type(), 1, 0);
    };
}

Plan plan(RuleContext& ctx, const contracts::PlayerGive& c, const AvatarPoses* poses) {
    if (ctx.bundle().rules->id != contracts::portal_rules || c.unit.count != 1 || !c.count ||
        !item_wear::fits(c.unit, ctx.bundle().protocol))
        return std::unexpected(ErrorCode::invalid_argument);
    const int limit = items::max_stack(c.unit);
    if (c.count > 100 * limit)
        return std::unexpected(ErrorCode::invalid_argument);

    const auto* inv = ctx.peek_player(c.player);
    const auto presence = ctx.presence_of(c.player);
    if (!inv || !inv->avatar || !presence || inv->viewing || inv->drag_stage || !inv->cursor.empty())
        return std::unexpected(ErrorCode::not_usable);
    const auto& a = *inv->avatar;
    if (a.living.dead || a.living.health <= 0 || a.awaiting_credits || a.sleeping_at || a.dimension != ctx.dimension() ||
        a.position != presence->position || a.held > 8 || a.held != presence->held)
        return std::unexpected(ErrorCode::not_usable);
    if (auto ok = check_loaded(ctx, contracts::block_of(a.position)); !ok) return std::unexpected(ok.error());
    const auto stacks = static_cast<unsigned>((c.count + limit - 1) / limit);
    if (!ctx.final_ids() || !ctx.can_spawn_linked(stacks)) return std::unexpected(ErrorCode::not_usable);

    const auto pose = poses ? poses->get(c.player).pose.id() : 0;
    Vec3 origin = a.position;
    origin.y += pose == 3 ? 0.4f : (pose == 5 || c.crouching) ? 1.27f : 1.62f;
    origin.y -= 0.3f;
    const double radians = std::numbers::pi / 180.0;
    const auto yaw = a.yaw * radians, pitch = a.pitch * radians;
    const auto selected = static_cast<std::uint8_t>(contracts::hotbar_first + a.held);
    return [&ctx, c, limit, selected, origin, yaw, pitch] {
        // Keep the launch and feedback stream separate from level and tool draws.
        LevelRandom random(static_cast<std::int64_t>(c.stream));
        const double horizontal = 0.3 * std::cos(pitch);
        for (int remaining = c.count; remaining > 0; remaining -= limit) {
            auto part = c.unit;
            part.count = static_cast<std::uint8_t>(std::min(remaining, limit));
            const auto rest = detail::add_to_player(ctx, ctx.player(c.player), part, selected);
            Entity e;
            e.position = origin;
            const double angle = 2.0 * std::numbers::pi * random.next_double();
            const double spread = 0.02 * random.next_double();
            const auto vertical = random.next_float();
            e.velocity = {-std::sin(yaw) * horizontal + std::cos(angle) * spread,
                          0.1 - std::sin(pitch) * 0.3 + (vertical - random.next_float()) * 0.1,
                          std::cos(yaw) * horizontal + std::sin(angle) * spread};
            e.last_tick = ctx.now();
            auto& item = e.item();
            item.fire = ctx.bundle().protocol == 769 ? -1 : 0;
            item.rotation.yaw = random.next_float() * 360.f;
            float sound{};
            std::uint64_t seed{};
            if (rest.empty()) {
                // A successful insertion has a one-tick visual with the unit
                // stack. It cannot be picked up or merged with a real drop.
                item.stack = c.unit;
                item.age = item_despawn_age - 1;
                item.pickup_delay = item_pickup_never;
                const float first = random.next_float();
                sound = 2.f * (1.f + (first - random.next_float()) * 0.7f);
                seed = static_cast<std::uint64_t>(random.next_long());
            } else {
                item.stack = rest;
                if (!e.set_item_owner(c.player)) throw std::logic_error("invalid grant recipient");
            }
            detail::keep_random(e, random);
            const auto id = ctx.spawn_entity(e);
            detail::record_spawn(ctx, id, e);
            const auto cell = contracts::block_of(origin);
            ctx.record(TraceKind::player_give, cell, id.value, c.player.hi, c.player.lo);
            ctx.record(TraceKind::give_feedback, cell, std::bit_cast<std::uint32_t>(sound), seed, part.count - rest.count);
        }
    };
}

Plan plan(RuleContext& ctx, const contracts::SetPlayerSlot& c) {
    if (c.slot >= contracts::player_slots) return std::unexpected(ErrorCode::invalid_slot);
    const bool clear = c.stack.count == 0;
    if (!clear && !item_wear::fits(c.stack, ctx.bundle().protocol))
        return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, c, clear] {
        auto& inv = ctx.player(c.player);
        inv.slots[c.slot] = clear ? ItemStack{} : c.stack;
        detail::record_slot(ctx, inv, c.slot);
        if (c.slot <= 4) detail::update_crafting(ctx, inv);
    };
}

Plan plan(RuleContext& ctx, const contracts::PlayerBreak& c) {
    if (c.slot < contracts::hotbar_first || c.slot >= contracts::offhand_slot) return std::unexpected(ErrorCode::invalid_slot);
    if (auto ok = check_loaded(ctx, c.pos); !ok) return std::unexpected(ok.error());
    const auto s = ctx.block(c.pos);
    if (s.is_air() || s.is(BlockType::moving_piston) || s.is(BlockType::water) || is_lava(s)) return std::unexpected(ErrorCode::not_breakable);
    const auto* inventory = ctx.peek_player(c.player);
    const auto tool = inventory ? inventory->slots[c.slot] : ItemStack{};
    if (inventory && inventory->avatar && inventory->avatar->game_mode == 2 &&
        !adventure::can_break(ctx.bundle(), tool, s, ctx.data()))
        return std::unexpected(ErrorCode::not_breakable);
    return [&ctx, c, s, tool] {
        // A piston head takes its base along: a creative player's base goes
        // first and drops nothing; in survival the base breaks with its drop.
        const auto base_pos = c.pos.relative(contracts::opposite(s.facing()));
        const bool head_with_base = s.is(BlockType::piston_head) && detail::head_has_base(ctx, c.pos, s);
        if (head_with_base && !c.survival) set_block(ctx, base_pos, blocks::air());
        // Shears wear on every block, those broken at once too (client/shears_items);
        // a tool unbreaking spared does not (client/ench_unbreaking).
        const bool shears = tool.item == items::shears;
        if (c.survival && !c.spared && (hardness(s) != 0.0f || shears) && tool.item != 0 &&
            (!c.wear_stream || !spares_durability(tool, ctx.data(), *c.wear_stream))) {
            // Changing a stack's durability does not grant a mining action.
            if (const auto* info = items::info(tool.item); info && info->max_damage && item_wear::limit(tool)) {
                auto& inv = ctx.player(c.player);
                if (item_wear::one(inv.slots[c.slot])) detail::record_slot(ctx, inv, c.slot);
            }
        }
        // A shulker box's item takes its contents before it goes; it drops
        // after the block changes (shulker_boxes), also for a creative player
        // when it holds something (client/shulker; where it appears is not
        // compared).
        std::optional<ItemStack> box;
        if (s.is(BlockType::shulker_box) && detail::shulker_keeps_contents(ctx))
            box = detail::shulker_box_item(ctx, c.pos, s);
        const auto* held_contents = box ? ctx.peek_block_entity(c.pos) : nullptr;
        const bool filled = held_contents && std::ranges::any_of(held_contents->slots, [](const ItemStack& st) { return !st.empty(); });
        // Tripwire broken with shears is disarmed first (shears_break).
        if (const auto disarmed = shears ? detail::disarmed_tripwire(s) : std::nullopt) detail::set_block_quiet(ctx, c.pos, *disarmed);
        // A tall plant drops from the half broken before it goes (shears_break).
        const bool drops_first = c.survival && detail::tall_plant(s);
        if (drops_first) detail::drop_items(ctx, c.pos, s, tool, true);
        // A beacon's drop takes its name from the block entity before it
        // goes, and drops after (as the shulker box's).
        const auto beacon = c.survival && s.is(BlockType::beacon)
                                ? std::optional(detail::block_drops(ctx, c.pos, s, tool, false, true)) : std::nullopt;
        set_block(ctx, c.pos, blocks::air());
        if (box && (c.survival || filled)) {
            detail::pop_resource(ctx, c.pos, *box);
        } else if (c.survival) {
            if (beacon) {
                for (const auto& d : *beacon) detail::pop_resource(ctx, c.pos, d);
            } else if (!drops_first) {
                detail::drop_items(ctx, c.pos, s, tool, true);
            }
            // What the tool harvests gives experience too.
            if (harvests(s, tool, ctx.data())) detail::drop_experience(ctx, c.pos, s, tool);
            detail::ice_broken(ctx, c.pos, s, tool);
        }
        if (head_with_base && c.survival && is_piston(ctx.block(base_pos).type())) detail::destroy_block(ctx, base_pos);
        // The mining cost applies once per survival break, even when
        // unbreaking spares the tool (client/ench-unbreaking).
        if (c.survival && contracts::has_player_rules(ctx.bundle().rules->id)) {
            auto& avatar = *ctx.player(c.player).avatar;
            avatar.exhaustion = std::min(40.0f, avatar.exhaustion + 0.005f);
        }
    };
}

// The durability an orb's `points` repair on an item (minecraft:repair_with_xp):
// the points as a value through the repair effects of its enchantments that
// work in the slot, in order, each meeting its requirement (none met: the
// points themselves; client/ench_mending_pack), rounded down.
std::int64_t repair_of(RuleContext& ctx, const GameData& data, const contracts::ItemStack& stack, equipment::Slot slot, std::int32_t points) {
    const auto* info = items::info(stack.item);
    const std::function<float()> draw = [&ctx] { return ctx.random_float(); };
    float value = static_cast<float>(points);
    for (const auto& [id, level] : data.enchantments_of(stack.components, false)) {
        const auto e = data.enchantment_effects.find(id);
        if (e == data.enchantment_effects.end() || !(e->second.slots & enchantments::slot_bit(slot))) continue;
        for (const auto& r : e->second.repair_with_xp)
            if (!r.requirement || (info && r.requirement->matches(info->name))) value = r.operation.apply(value, level, draw);
    }
    if (std::isnan(value)) return 0;
    return static_cast<std::int64_t>(std::floor(std::clamp(value, -2147483648.0f, 2147483647.0f)));
}

// Mending (client/ench_mending, client/ench_mending_pack; both versions
// alike): an orb's points repair a damaged item whose enchantments have
// repair effects and work in its equipment slot (the selected hotbar slot,
// the off hand, the armor), one picked with equal chances (Circuit's draws
// from the level random): its durability to repair d, the repair the least
// of d and the item's damage, the points it uses the repair times the points
// over d (rounded down); what is left repairs another such item, picked
// again, and what is left when none is goes to the player. A durability or
// repair not above 0 repairs nothing and loses the orb's points. Returns the
// points left.
std::int32_t mend(RuleContext& ctx, const contracts::PlayerKey key, std::uint8_t selected, std::int32_t points) {
    const auto* data = ctx.data();
    if (!data || !data->enchantments_of) return points;
    while (points > 0) {
        const auto* inventory = ctx.peek_player(key);
        if (!inventory) return points;
        std::array<std::pair<std::uint8_t, equipment::Slot>, equipment::slot_count> damaged{};
        std::size_t count = 0;
        for (std::size_t s = 0; s < equipment::slot_count; ++s) {
            const auto slot = static_cast<equipment::Slot>(s);
            const auto at = equipment::inventory_slot(slot, static_cast<std::uint8_t>(selected - contracts::hotbar_first));
            const auto& stack = inventory->slots[at];
            if (stack.empty() || stack.damage == 0 || !item_wear::limit(stack)) continue;
            bool repairs = false;
            for (const auto& [id, level] : data->enchantments_of(stack.components, false)) {
                const auto e = data->enchantment_effects.find(id);
                if (e != data->enchantment_effects.end() && !e->second.repair_with_xp.empty() && (e->second.slots & enchantments::slot_bit(slot)))
                    repairs = true;
            }
            if (repairs) damaged[count++] = {at, slot};
        }
        if (count == 0) return points;
        const auto [at, slot] = damaged[count > 1 ? static_cast<std::size_t>(ctx.random_int(static_cast<std::int32_t>(count))) : 0];
        const auto durability = repair_of(ctx, *data, inventory->slots[at], slot, points);
        auto& player = ctx.player(key);
        auto& stack = player.slots[at];
        const auto repair = std::min<std::int64_t>(durability, stack.damage);
        if (repair <= 0) return 0;
        if (!items::set_damage(stack, static_cast<std::int32_t>(stack.damage - repair))) return points;
        detail::record_slot(ctx, player, at);
        points -= static_cast<std::int32_t>(repair * points / durability);
    }
    return points;
}

Plan plan(RuleContext& ctx, const contracts::PickUp& c) {
    if (c.selected < contracts::hotbar_first || c.selected >= contracts::offhand_slot) return std::unexpected(ErrorCode::invalid_slot);
    if (contracts::has_player_rules(ctx.bundle().rules->id)) {
        // The pickup request can follow a lethal hit, a disconnect or a
        // change of hand or game mode in the very same batch.
        const auto* inv = ctx.peek_player(c.player);
        if (!inv || !inv->avatar || !ctx.presence_of(c.player)) return std::unexpected(ErrorCode::not_usable);
        const auto& a = *inv->avatar;
        if (a.living.dead || a.game_mode == 3 || (a.game_mode == 1) != c.creative ||
            c.selected != contracts::hotbar_first + a.held) return std::unexpected(ErrorCode::not_usable);
    }
    const auto* e = ctx.peek_entity(c.entity);
    if (e && e->kind == EntityKind::arrow) return detail::plan_arrow_pickup(ctx, c, *e);
    // A player takes one orb from an experience entity every 2 ticks.
    // Its points mend their items first, and what is left
    // goes to them (the official servers' levels and progress, checked with
    // a protocol client); the last one is gone. An orb of no points or fewer
    // changes nothing (client/ench_mending: also with levels and points).
    if (e && e->kind == EntityKind::experience_orb) {
        const auto* inv = ctx.peek_player(c.player);
        if (inv && ctx.now() < inv->xp_ready) return std::unexpected(ErrorCode::not_usable);
        // Reserve the entire grant before mending can change any equipment.
        if (e->orb().experience > 0 && !experience::after_points(inv, e->orb().experience))
            return std::unexpected(ErrorCode::not_usable);
        return [&ctx, c] {
            ctx.player(c.player).xp_ready = ctx.now() + 2;
            auto* orb = ctx.entity(c.entity);
            const auto where = contracts::block_of(orb->position);
            if (const auto left = orb->orb().experience > 0 ? mend(ctx, c.player, c.selected, orb->orb().experience) : 0; left > 0) {
                auto& player = ctx.player(c.player);
                const auto level = player.xp_level;
                experience::give_points(player, left);
                ctx.record(TraceKind::player_experience_changed, where, c.player.hi, c.player.lo,
                           static_cast<std::uint64_t>(static_cast<std::uint32_t>(player.xp_total)));
                if (const auto reached = experience::level_reached(level, player.xp_level, false))
                    ctx.record(TraceKind::player_level_reached, {}, c.player.hi, c.player.lo, static_cast<std::uint64_t>(reached));
            }
            orb = ctx.entity(c.entity);
            if (--orb->orb().orbs > 0) return;
            ctx.record(TraceKind::entity_removed, contracts::block_of(orb->position), c.entity.value,
                       static_cast<std::uint64_t>(RemovalReason::picked_up));
            ctx.remove_entity(c.entity);
        };
    }
    if (!e || e->kind != EntityKind::item || e->item().stack.empty()) return std::unexpected(ErrorCode::unknown_entity);
    if (e->item().pickup_delay > 0) return std::unexpected(ErrorCode::not_usable);
    if (const auto owner = e->item_owner(); owner && *owner != c.player) return std::unexpected(ErrorCode::not_usable);
    // Nothing happens when the inventory has no room for any of it.
    if (const auto* inv = ctx.peek_player(c.player); inv && !c.creative) {
        const bool room = detail::player_has_room(*inv, e->item().stack, c.selected);
        if (!room) return std::unexpected(ErrorCode::occupied);
    }
    return [&ctx, c] {
        auto* entity = ctx.entity(c.entity);
        const auto before = entity->item().stack;
        const auto where = contracts::block_of(entity->position);
        auto left = detail::add_to_player(ctx, ctx.player(c.player), before, c.selected);
        if (c.creative) left = {};
        entity = ctx.entity(c.entity);
        if (left.empty()) {
            ctx.record(TraceKind::entity_removed, where, c.entity.value, static_cast<std::uint64_t>(RemovalReason::picked_up));
            ctx.remove_entity(c.entity);
        } else {
            entity->item().stack = left;
            ctx.record(TraceKind::entity_stack_changed, where, c.entity.value, contracts::pack_stack(before), contracts::pack_stack(left));
        }
    };
}

Plan plan(RuleContext& ctx, const contracts::DropItem& c) {
    if (c.slot >= contracts::player_slots) return std::unexpected(ErrorCode::invalid_slot);
    if (!contracts::within_border(c.position) || !ctx.world().contains_position_y(c.position.y))
        return std::unexpected(ErrorCode::out_of_bounds);
    const auto cell = contracts::block_of(c.position);
    if (auto ok = check_loaded(ctx, cell); !ok) return std::unexpected(ok.error());
    if (!valid_velocity(c.velocity)) return std::unexpected(ErrorCode::invalid_argument);
    const auto* inv = ctx.peek_player(c.player);
    if (!inv || inv->slots[c.slot].empty()) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, c, cell] {
        auto& player = ctx.player(c.player);
        auto& slot = player.slots[c.slot];
        auto dropped = slot;
        if (!c.whole_stack) dropped.count = 1;
        slot.count = static_cast<std::uint8_t>(slot.count - dropped.count);
        if (slot.count == 0) slot = {};
        detail::record_slot(ctx, player, c.slot);
        // Items a player throws wait 40 ticks before anyone picks them up.
        detail::spawn_dropped(ctx, cell, c.position, c.velocity, dropped, 40);
    };
}

Plan plan(RuleContext& ctx, const contracts::PlayerDeath& c) { return detail::plan_death(ctx, c); }
Plan plan(RuleContext& ctx, const contracts::ContainerClick& c) { return detail::plan_click(ctx, c); }
Plan plan(RuleContext& ctx, const contracts::CloseContainer& c) { return detail::plan_close(ctx, c); }
Plan plan(RuleContext& ctx, const contracts::ContainerButton& c) { return detail::plan_button(ctx, c); }
Plan plan(RuleContext& ctx, const contracts::SetBeacon& c) { return detail::plan_set_beacon(ctx, c); }
Plan plan(RuleContext& ctx, const contracts::SetSlotEnabled& c) { return detail::plan_slot_enabled(ctx, c); }
Plan plan(RuleContext& ctx, const contracts::PlaceRecipe& c) { return detail::plan_place_recipe(ctx, c); }

// The main hand's and the off hand's stacks swapped (the swap key; client/books).
Plan plan(RuleContext& ctx, const contracts::SwapHands& c) {
    if (c.slot < contracts::hotbar_first || c.slot >= contracts::hotbar_first + 9) return std::unexpected(ErrorCode::invalid_slot);
    return [&ctx, c] {
        auto& inv = ctx.player(c.player);
        if (inv.slots[c.slot] == inv.slots[contracts::offhand_slot]) return;
        std::swap(inv.slots[c.slot], inv.slots[contracts::offhand_slot]);
        detail::record_slot(ctx, inv, c.slot);
        detail::record_slot(ctx, inv, contracts::offhand_slot);
    };
}

// An item eaten or drunk (client/eat): outside creative mode one is used
// up, and what it leaves takes its place or, with some of the stack left,
// goes into the inventory (thrown from below the eyes without room, as a
// bucket's fill is).
Plan plan(RuleContext& ctx, const contracts::ConsumeItem& c) {
    if (c.with_components && !contracts::has_player_rules(ctx.bundle().rules->id)) return std::unexpected(ErrorCode::unknown_command);
    if (!(c.slot == contracts::offhand_slot || (c.slot >= contracts::hotbar_first && c.slot < contracts::hotbar_first + 9)))
        return std::unexpected(ErrorCode::invalid_slot);
    const auto* inventory = ctx.peek_player(c.player);
    if (!inventory) return std::unexpected(ErrorCode::not_usable);
    const auto& held = inventory->slots[c.slot];
    if (held.empty() || held.item != c.stack.item || held.damage != c.stack.damage || !(held.components == c.stack.components))
        return std::unexpected(ErrorCode::not_usable);
    GameData::ItemEffects levels;
    std::optional<food::Use> meal;
    if (c.resolved) {
        if (c.with_components || ctx.bundle().rules->id != contracts::portal_rules)
            return std::unexpected(ErrorCode::unknown_command);
        const auto* data = ctx.data();
        const auto& avatar = inventory->avatar;
        if (!avatar || avatar->living.dead || avatar->game_mode == 3 || avatar->sleeping_at ||
            c.creative != (avatar->game_mode == 1) || held.components.protocol() != ctx.bundle().protocol ||
            !food::modified(held.components) || !data || !data->consumption_of)
            return std::unexpected(ErrorCode::not_usable);
        meal = data->consumption_of(held);
        if (!meal || !meal->modified || meal->ticks < 0 ||
            (!meal->remainder.empty() && (!valid_stack(meal->remainder) ||
             (!meal->remainder.components.empty() && meal->remainder.components.protocol() != ctx.bundle().protocol))))
            return std::unexpected(ErrorCode::not_usable);
        // A zero-nutrition food still checks hunger and may add saturation.
        // Never admit a negative result that cannot survive a checkpoint.
        if (meal->food && ((!c.creative && !meal->always && avatar->food == 20) ||
                          meal->nutrition < 0 || !std::isfinite(meal->saturation) ||
                          avatar->saturation + meal->saturation < 0))
            return std::unexpected(ErrorCode::not_usable);
        using enum food::Special;
        if (meal->special == potion || meal->special == stew || meal->special == ominous) {
            if (!data->item_effects_of) return std::unexpected(ErrorCode::not_usable);
            levels = data->item_effects_of(held);
        }
    } else if (c.with_components) {
        const auto* data = ctx.data();
        const auto* consumable = food::of(held.item);
        using enum food::Special;
        if (!data || !data->item_effects_of || !inventory->avatar || inventory->avatar->living.dead || !consumable ||
            (consumable->special != potion && consumable->special != stew && consumable->special != ominous))
            return std::unexpected(ErrorCode::not_usable);
        levels = data->item_effects_of(held);
    }
    // What it leaves goes to the selected hotbar slot first.
    auto selected = c.slot == contracts::offhand_slot ? contracts::hotbar_first : c.slot;
    for (const auto& presence : ctx.presences())
        if (presence.player == c.player && presence.held < 9) selected = static_cast<std::uint8_t>(contracts::hotbar_first + presence.held);
    return [&ctx, c, selected, meal = std::move(meal), levels = std::move(levels)] {
        auto& inv = ctx.player(c.player);
        if (!meal && inv.avatar) player::consume(ctx, *inv.avatar, c.stack.item);
        if (!levels.empty()) {
            auto& life = inv.avatar->living;
            for (const auto& [id, level] : levels) living::give(life, id, level);
            if (!meal) living::finish_tick(life);
        }
        // Potion, stew and omen components have already taken effect
        // when the first explicit consumable action runs.
        if (meal) food::apply(ctx, *inv.avatar, *meal);
        if (c.creative) return;
        auto& slot = inv.slots[c.slot];
        ItemStack left;
        if (meal) left = meal->remainder;
        else if (const auto item = food::remainder(c.stack.item)) left = {*item, 1};
        if (--slot.count == 0) {
            slot = left;
            detail::record_slot(ctx, inv, c.slot);
            return;
        }
        detail::record_slot(ctx, inv, c.slot);
        if (left.empty()) return;
        if (const auto rest = detail::add_to_player(ctx, inv, left, selected); !rest.empty()) {
            const contracts::Vec3 at{c.eye.x, c.eye.y - 0.3, c.eye.z};
            detail::spawn_dropped(ctx, {static_cast<std::int32_t>(std::floor(at.x)), static_cast<std::int32_t>(std::floor(at.y)),
                                        static_cast<std::int32_t>(std::floor(at.z))},
                                  at, {}, rest, 40);
        }
    };
}

// Armor worn down by a hurt (client/fire: an iron helmet and a diamond
// chestplate lose one each by a hit of 1 or of 4, netherite boots none by
// fire; minecraft.wiki "Durability": a quarter of the damage, at least one,
// gone at the piece's durability), less the points unbreaking spared each
// piece (client/ench_unbreaking). Its breaking makes no sound here (as
// tools' breaking does not yet).
Plan plan(RuleContext& ctx, const contracts::WearArmor& c) {
    if (c.amount < 1 || c.amount > contracts::max_armor_wear) return std::unexpected(ErrorCode::invalid_argument);
    for (const auto spared : c.spared)
        if (spared < 0 || spared > c.amount) return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, c] {
        const auto* inventory = ctx.peek_player(c.player);
        if (!inventory) return;
        for (std::uint8_t slot = 5; slot <= 8; ++slot) {
            const auto after = equipment::worn_down(inventory->slots[slot], c.amount - c.spared[slot - 5], c.fire);
            if (!after) continue;
            auto& inv = ctx.player(c.player);
            inv.slots[slot] = *after;
            detail::record_slot(ctx, inv, slot);
        }
    };
}

// A held or worn item worn (client/combat: an iron sword loses one a hit
// that hurt; client/shield: a shield 1 + the damage it blocked;
// client/ench_thorns: thorns 2 on its piece). Its breaking makes no sound
// here (as tools' breaking does not yet; armor broken by a hurt gives its
// break event, which the server sends).
Plan plan(RuleContext& ctx, const contracts::WearHeld& c) {
    if ((c.slot < contracts::hotbar_first || c.slot >= contracts::hotbar_first + 9) && c.slot != contracts::offhand_slot
        && (c.slot < 5 || c.slot > 8))
        return std::unexpected(ErrorCode::invalid_slot);
    if (c.amount < 1 || c.amount > contracts::max_held_wear) return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, c] {
        const auto* inventory = ctx.peek_player(c.player);
        if (!inventory) return;
        const auto& stack = inventory->slots[c.slot];
        if (stack.item != c.item) return;
        auto worn = stack;
        if (!item_wear::apply(worn, c.amount)) return;
        auto& inv = ctx.player(c.player);
        inv.slots[c.slot] = std::move(worn);
        detail::record_slot(ctx, inv, c.slot);
    };
}

// A player's experience lost at death (client/xp_death): 7 points a level,
// at most 100 (none from a spectator or points alone), as orbs split as
// every award of experience is, where they died; then their levels, points
// and progress are gone.
Plan plan(RuleContext& ctx, const contracts::LoseExperience& c) {
    const auto* inv = ctx.peek_player(c.player);
    const auto amount = inv && c.drops ? static_cast<std::int32_t>(std::min<std::int64_t>(std::int64_t{inv->xp_level} * 7, contracts::max_death_experience)) : 0;
    const bool in_world = contracts::within_border(c.at) && ctx.world().contains_position_y(c.at.y)
                          && ctx.chunk_generation(contracts::chunk_of(contracts::block_of(c.at))).has_value();
    return [&ctx, c, amount, in_world] {
        if (!ctx.peek_player(c.player)) return; // nothing to lose
        if (amount > 0 && in_world) detail::award_experience(ctx, c.at, amount);
        auto& player = ctx.player(c.player);
        const auto before = player.xp_total;
        player.xp_level = 0;
        player.xp_total = 0;
        player.xp_progress = 0.0f;
        if (before != 0)
            ctx.record(TraceKind::player_experience_changed, {}, c.player.hi, c.player.lo, 0);
    };
}

// A book and quill edited or signed (the edit_book packet; client/books):
// its pages set, or with a title a written book made of it; another stack in
// the slot is left alone.
Plan plan(RuleContext& ctx, const contracts::EditBook& c) {
    if (!(c.slot == contracts::offhand_slot || (c.slot >= contracts::hotbar_first && c.slot < contracts::hotbar_first + 9)))
        return std::unexpected(ErrorCode::invalid_slot);
    return [&ctx, c] {
        const auto* data = ctx.data();
        static const auto writable = items::by_name("minecraft:writable_book"), written = items::by_name("minecraft:written_book");
        auto& inv = ctx.player(c.player);
        auto& slot = inv.slots[c.slot];
        if (!data || !writable || !written || slot.item != *writable || !data->with_book_pages || !data->signed_book) return;
        const auto components = c.title ? data->signed_book(slot.components, c.pages, *c.title, c.author) : data->with_book_pages(slot.components, c.pages);
        if (!components) return;
        if (c.title) slot.item = *written;
        slot.components = *components;
        detail::record_slot(ctx, inv, c.slot);
    };
}

// The crafting recipes a player knows (doLimitedCrafting): the grids'
// results follow them only once the grid changes, as on both official servers.
Plan plan(RuleContext& ctx, const contracts::KnowRecipes& c) {
    if (c.recipes.size() > contracts::max_known_recipes) return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, c] {
        auto& known = ctx.player(c.player).known_crafting;
        auto recipes = c.recipes;
        std::ranges::sort(recipes);
        const auto [first, last] = std::ranges::unique(recipes);
        recipes.erase(first, last);
        if (c.replace) {
            known = c.known ? std::move(recipes) : std::vector<std::uint32_t>{};
            return;
        }
        std::vector<std::uint32_t> out;
        if (c.known) std::ranges::set_union(known, recipes, std::back_inserter(out));
        else std::ranges::set_difference(known, recipes, std::back_inserter(out));
        known = std::move(out);
    };
}
Plan equip_player(RuleContext& ctx, const contracts::PlayerUseItem& use, const PlayerInventory& inv,
                  std::uint64_t admission) {
    const auto& avatar = *inv.avatar;
    const auto from = use.slot;
    const auto held = avatar.held;
    if (inv.slots[from].count == 1) {
        // The common case changes at most two slots, with no displaced stack.
        return [&ctx, actor = use.player, from, held, survival = use.survival] {
            auto& who = ctx.player(actor);
            const auto original = who.slots[from];
            if (const auto slot = equipment::swap_on_use(who.slots, from, survival, ctx.data(), held)) {
                if (who.slots[from] != original) detail::record_slot(ctx, who, from);
                detail::record_slot(ctx, who, equipment::inventory_slot(*slot, held));
            }
        };
    }
    auto slots = inv.slots;
    ItemStack left;
    const auto slot = equipment::swap_on_use(slots, from, use.survival, ctx.data(), held, &left);
    if (!slot) return [] {};
    const auto to = equipment::inventory_slot(*slot, held);
    const Vec3 at{use.eye.x, use.eye.y - 0.3f, use.eye.z};
    if (!left.empty()) {
        if (!ctx.world().contains_position_y(at.y)) return std::unexpected(ErrorCode::out_of_bounds);
        if (auto ok = check_loaded(ctx, contracts::block_of(at)); !ok) return std::unexpected(ok.error());
    }
    return [&ctx, actor = use.player, slots = std::move(slots), from, to, left, at, admission,
            yaw = avatar.yaw, pitch = avatar.pitch] {
        auto& who = ctx.player(actor);
        const auto update = [&](std::uint8_t i) {
            if (slots[i] == who.slots[i]) return;
            who.slots[i] = slots[i];
            detail::record_slot(ctx, who, i);
        };
        update(from);
        update(to);
        for (std::uint8_t i = 9; i < contracts::player_slots; ++i)
            if (i != from && i != to) update(i);
        if (!left.empty()) {
            const auto seed = Rng::derive_seed({ctx.now(), admission, actor.hi, actor.lo, from, to});
            drop_from_hand(ctx, at, yaw, pitch, seed, left);
        }
    };
}

Plan plan(RuleContext& ctx, const contracts::PlayerUseItem& c, const AvatarPoses* poses, std::uint64_t admission) {
    if (!c.trace_view) return detail::plan_use_item(ctx, c);
    const auto* inv = ctx.peek_player(c.player);
    const auto presence = ctx.presence_of(c.player);
    if (!poses || !inv || !inv->avatar || !presence || presence->spectator) return std::unexpected(ErrorCode::not_usable);
    const auto& a = *inv->avatar;
    if (a.living.dead || a.living.health <= 0 || a.dimension != ctx.dimension() || a.position != presence->position ||
        a.held > 8 || a.held != presence->held || (!survival_like(a.game_mode) && a.game_mode != 1))
        return std::unexpected(ErrorCode::not_usable);
    // Position and forced pose belong to the simulation. The use packet
    // supplies its own rotation, independent of the last movement packet.
    const auto pose = poses->get(c.player).pose.id();
    auto live = c;
    live.eye = a.position;
    live.eye.y += pose == 3 ? 0.4f : pose == 5 ? 1.27f : 1.62f;
    if (ctx.bundle().rules->id == contracts::portal_rules && equipment::on_use(inv->slots[c.slot], ctx.data()))
        return equip_player(ctx, live, *inv, admission);
    return detail::plan_use_item(ctx, live, admission);
}

// The name a player types into their anvil window: the result follows it.
Plan plan(RuleContext& ctx, const contracts::RenameItem& c) {
    if (!detail::valid_item_name(c.name)) return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, c] {
        auto& inv = ctx.player(c.player);
        if (inv.anvil_name == c.name) return;
        inv.anvil_name = c.name;
        detail::set_anvil_result(ctx, inv, c.creative);
    };
}

// The /xp command: levels set or added (below 0 none, and no experience at
// all), points added (taking levels away when negative) or set within the
// level (below what it needs).
Plan plan(RuleContext& ctx, const contracts::ChangeExperience& c) {
    const auto* inv = ctx.peek_player(c.player);
    if (c.set && c.amount < 0) return std::unexpected(ErrorCode::invalid_argument);
    std::optional<experience::Balance> points;
    if (!c.levels) {
        if (c.set) {
            const auto level = inv ? inv->xp_level : 0;
            if (level > experience::last_point_level || c.amount >= experience::needed(level))
                return std::unexpected(ErrorCode::invalid_argument);
        } else {
            points = experience::after_points(inv, c.amount);
            if (!points) return std::unexpected(ErrorCode::invalid_argument);
        }
    }
    return [&ctx, c, points] {
        auto& player = ctx.player(c.player);
        const auto before = player.xp_total;
        const auto level = player.xp_level;
        if (c.levels && c.set) player.xp_level = c.amount;
        else if (c.levels) experience::give_levels(player, c.amount);
        else if (c.set) experience::set_points(player, c.amount);
        else points->apply(player);
        if (player.xp_total != before)
            ctx.record(TraceKind::player_experience_changed, {}, c.player.hi, c.player.lo,
                       static_cast<std::uint64_t>(static_cast<std::uint32_t>(player.xp_total)));
        // Added levels or points (not set) may be the level-up sound's occasion.
        if (const auto reached = c.set ? 0 : experience::level_reached(level, player.xp_level, c.levels))
            ctx.record(TraceKind::player_level_reached, {}, c.player.hi, c.player.lo, static_cast<std::uint64_t>(reached));
    };
}

Plan plan(RuleContext&, const contracts::AddTicket&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::RemoveTicket&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerPresence&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerAttack&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerRespawn&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext& ctx, const contracts::SetPlayerSpawn& c) {
    if (ctx.bundle().rules->id != contracts::portal_rules) return std::unexpected(ErrorCode::unknown_command);
    const auto* target = ctx.peek_player(c.player);
    if (!target || !target->avatar || target->avatar->living.dead || target->avatar->awaiting_credits)
        return std::unexpected(ErrorCode::not_usable);
    const RespawnPoint point{ctx.dimension(), c.position, c.angle, true};
    return [&ctx, key = c.player, point] { ctx.player(key).avatar->respawn = point; };
}
Plan plan(RuleContext&, const contracts::PlayerMode&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerResume&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerEffect&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerHurt&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerSneak&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerAttackAnimal&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerShield&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerWake&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerMove&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::LevelsStarted&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::ScoreMutation&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::BossMutation&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::CommandStorage&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetGameRule&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetDayTime&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetWeather&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetDefaultGameMode&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetDifficulty&) { return std::unexpected(ErrorCode::unknown_command); }
} // namespace

void player_death(RuleContext& ctx, contracts::PlayerKey key, PlayerAvatar& a) {
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        a.portal = {};
        a.last_death = DeathLocation{a.dimension, contracts::block_of(a.position)};
        if (a.sleeping_at) detail::leave_bed(ctx, key, a, detail::WakeReason::death);
        a.sleep_timer = 0;
    }
    if (ctx.game_rule("keepInventory")) return;
    auto at = a.position;
    at.y += 1.32;
    detail::plan_death(ctx, {key, at}).value()();
    plan(ctx, contracts::LoseExperience{key, a.position, a.game_mode != 3}).value()();
}

void apply_command(RuleContext& ctx, const contracts::Command& command, const AvatarPoses* poses) {
    if (!contracts::supports_extension(command, ctx.bundle().rules->id, ctx.bundle().id)) {
        ctx.record(TraceKind::command_rejected, {}, command.admission, static_cast<std::uint64_t>(ErrorCode::unsupported));
        return;
    }
    if (contracts::has_player_rules(ctx.bundle().rules->id)) {
        // A stale click must not act as a creative hand after a mode or slot change.
        const auto matches = [&](auto& use, bool survival) {
            const auto* inv = ctx.peek_player(use.player);
            if (!inv || !inv->avatar || !ctx.presence_of(use.player)) return false;
            const auto& a = *inv->avatar;
            return a.game_mode != 3 && survival_like(a.game_mode) == survival &&
                   (use.slot == contracts::offhand_slot || use.slot == contracts::hotbar_first + a.held);
        };
        const auto* use = std::get_if<contracts::PlayerUse>(&command.body);
        const auto* item = std::get_if<contracts::PlayerUseItem>(&command.body);
        const auto* mine = std::get_if<contracts::PlayerBreak>(&command.body);
        const auto* eat = std::get_if<contracts::ConsumeItem>(&command.body);
        if ((use && !matches(*use, use->survival)) || (item && !matches(*item, item->survival)) ||
            (mine && !matches(*mine, mine->survival)) || (eat && !matches(*eat, !eat->creative))) {
            ctx.record(TraceKind::command_rejected, {}, command.admission, static_cast<std::uint64_t>(ErrorCode::not_usable));
            return;
        }
    }
    const auto planned = std::visit(overloaded{
        [&](const contracts::PlayerUseAnimal& body) { return plan(ctx, body, poses, command.admission); },
        [&](const contracts::PlayerFeedAnimal& body) { return plan(ctx, body, poses); },
        [&](const contracts::PlayerUse& body) { return plan(ctx, body, poses, command.admission); },
        [&](const contracts::PlayerUseItem& body) { return plan(ctx, body, poses, command.admission); },
        [&](const contracts::PlayerGive& body) { return plan(ctx, body, poses); },
        [&](const contracts::PlayerSplash& body) { return detail::plan_splash(ctx, body, poses); },
        [&](const contracts::PlayerPearl& body) { return detail::plan_pearl(ctx, body, poses); },
        [&](const contracts::PlayerBottle& body) { return detail::plan_bottle(ctx, body, poses); },
        [&](const contracts::PlayerEgg& body) { return detail::plan_egg(ctx, body, poses); },
        [&](const contracts::PlayerSnowball& body) { return detail::plan_snowball(ctx, body, poses); },
        [&](const contracts::PlayerBow& body) { return detail::plan_bow(ctx, body, poses); },
        [&](const auto& body) { return plan(ctx, body); }
    }, command.body);
    if (!planned) {
        ctx.record(TraceKind::command_rejected, {}, command.admission, static_cast<std::uint64_t>(planned.error()));
        return;
    }
    ctx.record(TraceKind::command_applied, {}, command.admission);
    (*planned)();
}

} // namespace circuit::gameplay

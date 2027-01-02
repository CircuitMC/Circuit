// SPDX-License-Identifier: AGPL-3.0-only
#include "block_clicks.hpp"
#include "block_items.hpp"
#include "block_output.hpp"
#include "growth.hpp"
#include "explorer_chart.hpp"
#include "pale_heart.hpp"
#include "hive.hpp"
#include <circuit/gameplay/actor_action.hpp>
#include "command_tick.hpp"
#include "editor_tick.hpp"
#include <circuit/gameplay/editor_cell.hpp>
#include "trial_rules.hpp"
#include "archaeology.hpp"
#include "cat.hpp"
#include "wild_care.hpp"
#include "stand.hpp"
#include "gifts.hpp"
#include "mount.hpp"
#include "leash.hpp"
#include "nether_mobs.hpp"
#include "catalyst.hpp"
#include "campfire_use.hpp"
#include "end_arena.hpp"
#include "sign_use.hpp"
#include "scaffolding.hpp"
#include "pottery.hpp"
#include "bell.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include "internal.hpp"
#include "criteria.hpp"
#include "wall_mount.hpp"
#include "companions.hpp"
#include "village_command.hpp"
#include <circuit/gameplay/copper_bulb.hpp>
#include "sensor.hpp"
#include "shrieker.hpp"
#include "loot_grant.hpp"
#include "mob_blocks.hpp"
#include "tripwire.hpp"
#include "sponge.hpp"
#include "wither_rose.hpp"
#include "statistics.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include "jukebox_use.hpp"
#include "flower_pot_use.hpp"
#include "fishing.hpp"
#include "firework.hpp"
#include "projectile_summon.hpp"
#include "trident_use.hpp"
#include "fish_bucket.hpp"
#include "fish_spawn.hpp"
#include "creeper.hpp"
#include <circuit/contracts/creeper_event.hpp>
#include "zombie.hpp"
#include <type_traits>
#include "bundle.hpp"
#include "cake.hpp"
#include "cart.hpp"
#include "boat.hpp"
#include "item_wear.hpp"
#include "block_tools.hpp"
#include "placement_cell.hpp"
#include "vessel_use.hpp"
#include "container_use.hpp"
#include "animal_internal.hpp"
#include "shearing.hpp"
#include "cow_breeding.hpp"
#include "passive_spawn.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/adventure.hpp>
#include <circuit/gameplay/rocket_use.hpp>
#include <circuit/gameplay/plain_placement.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/wool.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/experience.hpp>
#include <circuit/gameplay/equip_use.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include "food.hpp"
#include <circuit/gameplay/player.hpp>
#include "player_spawn.hpp"
#include "state_ward.hpp"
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

// Of an entity: only its column has to be loaded.
Result<void> check_point(RuleContext& ctx, contracts::Vec3 at) {
    if (!contracts::within_border(at) || !entity_level(ctx, at.y)) return std::unexpected(ErrorCode::out_of_bounds);
    if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(at)))) return std::unexpected(ErrorCode::unloaded_chunk);
    return {};
}

bool valid_stack(ItemStack s) {
    return items::valid(s.item) && s.count >= 1 && s.count <= items::max_stack(s) && items::valid_damage(s);
}

// Each command validates completely before its effect starts, so a rejected
// command never leaves a partial effect.
using Effect = std::function<void()>;
using Plan = Result<Effect>;

Plan plan(RuleContext& ctx, const contracts::SetBlock& c, bool* changed = nullptr) {
    if (auto ok = check_loaded(ctx, c.pos); !ok) return std::unexpected(ok.error());
    if (c.expected_generation && ctx.chunk_generation(contracts::chunk_of(c.pos)) != c.expected_generation)
        return std::unexpected(ErrorCode::stale_generation);
    const auto state = BlockState::decode(c.state);
    if (!state) return std::unexpected(state.error());
    if (c.heart || (ctx.bundle().rules->id == contracts::portal_rules && heart_block(*state)))
        return detail::hearts::place(ctx,c,*state,changed);
    if (c.hive || (ctx.bundle().rules->id == contracts::portal_rules && hive_block(*state)))
        return detail::hives::place(ctx, c, *state, changed);
    if (c.treasure || (ctx.bundle().rules->id == contracts::portal_rules && brushable(*state)))
        return detail::archaeology::place(ctx, c, *state, changed);
    if (c.trial || (ctx.bundle().rules->id == contracts::portal_rules && trial_cell::block(*state))) {
        if (ctx.bundle().rules->id != contracts::portal_rules || c.spawner || c.program ||
            (c.trial && (!c.command_placement || !trial_cell::matches(*state, c.trial))))
            return std::unexpected(ErrorCode::invalid_block_state);
        const auto old = ctx.block(c.pos);
        const bool same = same_block(old, *state);
        const auto* prior = same ? ctx.peek_block_entity(c.pos) : nullptr;
        if (prior && !prior->trial) return std::unexpected(ErrorCode::unsupported);
        if (!prior && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
        if (prior && old == *state && (!c.trial || c.trial == prior->trial)) return [] {};
        if (c.trial) {
            BlockEntity test{};
            test.kind = BlockType::other;
            test.trial = c.trial;
            if (!test.valid_trial() || !test.bound_protocol(ctx.bundle().protocol))
                return std::unexpected(ErrorCode::invalid_block_state);
        }
        return [&ctx, pos = c.pos, s = *state, data = c.trial, changed] {
            const bool placed = set_block(ctx, pos, s);
            if (ctx.block(pos) != s) return;
            if (!ctx.peek_block_entity(pos)) {
                ctx.create_block_entity(pos, BlockType::other);
                ctx.block_entity(pos)->trial = trial_cell::empty(trial_cell::kind(s));
            }
            if (data) ctx.block_entity(pos)->trial = data;
            if (!placed) ctx.record(TraceKind::trial_update, pos, s.raw());
            if (changed) *changed = true;
        };
    }
    if (c.program) return command_cell::place(ctx, c, *state, changed);
    if (c.editor || (ctx.bundle().rules->id == contracts::portal_rules && editor_cell::kind(*state) != editor_cell::Kind::none))
        return editor_cell::place(ctx, c, *state, changed);
    if (c.spawner) {
        if (c.spawner->mob == contracts::SpawnerMob::happy_ghast && ctx.bundle().protocol != 772)
            return std::unexpected(ErrorCode::unsupported);
        if (!is_passive_spawner(*state)) return std::unexpected(ErrorCode::invalid_block_state);
        if (c.plan) {
            BlockEntity test{};
            test.kind = BlockType::other;
            test.spawner = c.spawner;
            test.plan = c.plan;
            if (!test.valid_spawner() || !test.bound_protocol(ctx.bundle().protocol))
                return std::unexpected(ErrorCode::unsupported);
        }
        const bool same = ctx.block(c.pos) == *state;
        // The older operator command cannot replace a cage profile
        // without also replacing its block.
        if (same && ctx.bundle().protocol == 769) return std::unexpected(ErrorCode::not_usable);
        const auto* prior = same ? ctx.peek_block_entity(c.pos) : nullptr;
        // A profile cannot reinterpret opaque imported data. Explicitly
        // remove the legacy block first if its contents may be discarded.
        if (prior && !prior->spawner) return std::unexpected(ErrorCode::unsupported);
        if (!prior && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
        if (prior && prior->spawner == c.spawner && prior->plan == c.plan) return [] {};
        return [&ctx, pos = c.pos, s = *state, same, create = !prior, cage = *c.spawner, plan = c.plan, changed] {
            if (!same) set_block(ctx, pos, s);
            if (ctx.block(pos) != s) return;
            if (create) ctx.create_block_entity(pos, BlockType::other);
            ctx.block_entity(pos)->spawner = cage;
            ctx.block_entity(pos)->plan = plan;
            if (changed) *changed = true;
            if (same) ctx.record(TraceKind::spawner_reset, pos, 1, 2);
        };
    }
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        if ((is_sign(*state) || is_campfire(*state) || vibration::sensor(*state) || vibration::shrieker(*state) || catalyst::block(*state) || conduit::block(*state) || gateway::block(*state) || command_cell::mode(*state)) && !same_block(ctx.block(c.pos), *state) &&
            !ctx.available_block_entity_order())
            return std::unexpected(ErrorCode::counter_overflow);
        if (is_decorated_pot(*state) && !is_decorated_pot(ctx.block(c.pos)) && !ctx.available_block_entity_order())
            return std::unexpected(ErrorCode::counter_overflow);
        if (const auto full = jukebox_record(*state)) {
            const auto old = ctx.block(c.pos);
            if (old == *state) return [] {};
            // A state-only write cannot synthesize a disc. Nor may it
            // leave an existing disc concealed behind an empty state.
            if (*full) return std::unexpected(ErrorCode::invalid_block_state);
            if (jukebox_record(old)) {
                const auto* be = ctx.peek_block_entity(c.pos);
                if (be && (!be->jukebox_ticks || ctx.bundle().protocol != 769))
                    return std::unexpected(ErrorCode::unsupported);
                return [&ctx, pos = c.pos, s = *state, cleared = be != nullptr, changed] {
                    detail::music::clear(ctx, pos, false);
                    const auto placed = set_block(ctx, pos, s);
                    if (placed) detail::container_changed(ctx, pos);
                    // In 769 taking the disc out already empties the
                    // state, so a fill does not count the cell.
                    if (changed) *changed = placed && !cleared;
                };
            }
            if (!ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
        }
    }
    // A moving piston needs the block it carries, which only a piston's
    // action gives. Earlier rules refuse heads and extended bases too.
    if (state->is(BlockType::moving_piston) ||
        (ctx.bundle().rules->id != contracts::portal_rules &&
         (state->is(BlockType::piston_head) || (is_piston(state->type()) && state->flag()))))
        return std::unexpected(ErrorCode::invalid_block_state);
    if (c.command_placement && state->is(BlockType::observer)) {
        return [&ctx, pos = c.pos, s = *state, changed] {
            // Both command forms check the requested state even when
            // the block is unchanged. A fresh powered observer clears
            // without a pulse. Rewriting an existing one can hold it on.
            if (!s.flag()) detail::schedule(ctx, TickList::block, pos, BlockType::observer, 2, 0);
            const bool fresh = !ctx.block(pos).is(BlockType::observer);
            const bool placed = set_block(ctx, pos, fresh ? s.with_flag(false) : s);
            if (changed) *changed = placed;
        };
    }
    // A lightning rod or a target set with a signal that nothing will end
    // loses it as it is placed (comparator_blocks).
    if (c.command_placement && ctx.bundle().rules->id == contracts::portal_rules)
        if (const auto calm = detail::without_signal(*state); calm != *state)
            return [&ctx, pos = c.pos, s = *state, calm, changed] {
                const bool fresh = !same_block(ctx.block(pos), s);
                const bool placed = set_block(ctx, pos, fresh ? calm : s);
                if (changed) *changed = placed;
            };
    const bool joins = c.command_placement && detail::growth::live(ctx);
    return [&ctx, pos = c.pos, s = *state, changed, joins] {
        const bool placed = set_block(ctx, pos, joins ? detail::clicks::matched_door(ctx, pos, s) : s);
        if (placed && joins) detail::clicks::join_neighbors(ctx, pos);
        // Taking its shape from the neighbors also starts the water of a
        // waterlogged block (nav_cost slab_water and conduit).
        if (placed && joins)
            if (const auto now = ctx.block(pos); !now.is(BlockType::water) && detail::waterlogged(now))
                detail::schedule(ctx, TickList::fluid, pos, now.type(), 5, 0);
        if (changed) *changed = placed;
    };
}

Plan use_block(RuleContext& ctx, const contracts::UseBlock& c, contracts::PlayerKey actor) {
    if (auto ok = check_loaded(ctx, c.pos); !ok) return std::unexpected(ok.error());
    const auto s = ctx.block(c.pos);
    switch (s.type()) {
    case BlockType::lever:
        // A lever also updates around the block it hangs on.
        return [&ctx, pos = c.pos, s] {
            detail::play_block_sound(ctx, pos, contracts::SoundEvent::lever_click, s, s.flag() ? 0.5f : 0.6f);
            set_block(ctx, pos, s.with_flag(!s.flag()));
            detail::notify_neighbors(ctx, pos);
            detail::notify_neighbors(ctx, pos.relative(detail::lever_attachment(s)), std::nullopt, s);
            vibration::block(ctx, s.flag() ? vibration::Event::block_deactivate : vibration::Event::block_activate, pos);
        };
    // Using a pressed button does nothing.
    case BlockType::button: return [&ctx, pos = c.pos, s, actor] {
        detail::press_button(ctx, pos, s, actor);
        if (!s.flag()) vibration::block(ctx, vibration::Event::block_activate, pos, actor);
    };
    // A command uses blocks as a player facing south does; iron doors and
    // trapdoors do not move.
    case BlockType::door: case BlockType::trapdoor: case BlockType::fence_gate:
        return [&ctx, pos = c.pos, s, actor] {
            if (opens_by_hand(s)) detail::use_opening(ctx, pos, s, Direction::south, actor);
        };
    case BlockType::redstone_wire:
        if (!detail::is_dot(s) && !detail::is_cross(s)) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, pos = c.pos, s] { detail::toggle_wire(ctx, pos, s); };
    case BlockType::repeater:
        return [&ctx, pos = c.pos, s] { set_block(ctx, pos, s.with_delay(static_cast<std::uint8_t>(s.delay() % 4 + 1))); };
    case BlockType::comparator:
        return [&ctx, pos = c.pos, s, actor] {
            detail::play_block_sound(ctx, pos, contracts::SoundEvent::comparator_click, s, s.level() == 0 ? 0.55f : 0.5f, actor);
            const auto toggled = s.with_level(s.level() == 0 ? 1 : 0);
            detail::set_block_quiet(ctx, pos, toggled);
            detail::refresh_comparator(ctx, pos, toggled);
        };
    case BlockType::daylight_detector: return [&ctx, pos = c.pos, s, actor] {
        detail::use_daylight_detector(ctx, pos, s);
        vibration::block(ctx, vibration::Event::block_change, pos, actor);
    };
    case BlockType::note_block: return [&ctx, pos = c.pos, s, actor] {
        detail::use_note_block(ctx, pos, s, actor);
        if (actor != contracts::PlayerKey{} && ctx.peek_player(actor))
            statistics::award(ctx, ctx.player(actor), "minecraft:tune_noteblock");
    };
    // A ready composter gives its bone meal; another does nothing.
    case BlockType::composter:
        return [&ctx, pos = c.pos, s, actor] {
            if (!detail::composter_ready(s) || !detail::pop_bone_meal(ctx, pos)) return;
            vibration::block(ctx, vibration::Event::block_change, pos, actor);
        };
    default:
        if (detail::growth::live(ctx) && detail::growth::dragon_egg(s)) return [&ctx, pos = c.pos, s] { detail::growth::teleport_egg(ctx, pos, s); };
        return std::unexpected(ErrorCode::not_usable);
    }
}

Plan plan(RuleContext& ctx, const contracts::UseBlock& c) {
    return use_block(ctx, c, {});
}

Plan plan(RuleContext& ctx, const contracts::PlayerMount& c) {
    return detail::mounts::ride(ctx, c);
}

Plan plan(RuleContext& ctx, const contracts::PlayerBoat& c) {
    return detail::boats::interact(ctx, c);
}

Plan plan(RuleContext& ctx, const contracts::PlayerCart& c) {
    if (c.stoke) return detail::cart::stoke(ctx, c);
    if (c.attack || c.hand > 1 || c.charge_ticks || !detail::cart::accessible(ctx, c.player, c.target, true))
        return std::unexpected(ErrorCode::not_usable);
    return detail::cart::open(ctx, c.player, c.target);
}

Plan plan(RuleContext& ctx, const contracts::PlayerHorn& c) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !c.valid()) return std::unexpected(ErrorCode::invalid_argument);
    const auto* inv = ctx.peek_player(c.player);
    const auto* data = ctx.data();
    const auto who = ctx.presence_of(c.player);
    if (!inv || !inv->avatar || !who || who->spectator || inv->avatar->game_mode == 3 ||
        inv->avatar->living.dead || inv->avatar->sleeping_at || inv->avatar->awaiting_credits ||
        inv->avatar->dimension != ctx.dimension() || inv->avatar->position != who->position ||
        (c.slot != contracts::offhand_slot && c.slot != contracts::hotbar_first + who->held) ||
        !data || !data->instrument_of) return std::unexpected(ErrorCode::not_usable);
    const auto& hand = inv->slots[c.slot];
    if (hand.empty() || hand.item != items::goat_horn) return std::unexpected(ErrorCode::not_usable);
    const auto horn = data->instrument_of(hand);
    if (!horn || horn->duration < 0 || !std::isfinite(horn->range) || horn->range < 0)
        return std::unexpected(ErrorCode::not_usable);
    return [&ctx, user = c.player, at = who->position] {
        statistics::item(ctx, ctx.player(user), statistics::used, items::goat_horn);
        vibration::offer(ctx, {vibration::Event::instrument_play, at, {user.hi, user.lo}});
    };
}

Plan plan(RuleContext& ctx, const contracts::BindPlayerName& binding) {
    const auto* inventory = ctx.peek_player(binding.player);
    if (!binding.valid() || ctx.bundle().rules->id != contracts::portal_rules || !inventory || !inventory->avatar)
        return std::unexpected(ErrorCode::not_usable);
    if (inventory->profile.command_name == binding.name) return [] {};
    return [&ctx, binding] { ctx.player(binding.player).profile.command_name = binding.name; };
}

Plan plan(RuleContext& ctx, const contracts::ChangeBlockData& edit) {
    return command_cell::change(ctx, edit);
}

Plan plan(RuleContext& ctx, const contracts::EditEditor& edit) { return editor_cell::edit(ctx, edit); }

Plan plan(RuleContext& ctx, const contracts::EditCommandBlock& edit) {
    return command_cell::edit(ctx, edit);
}

Plan plan(RuleContext&, const contracts::PlayerTransport&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetWorldSpawn&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::WorldBorderChange&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetCommandBlocks&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetHostRules&) { return std::unexpected(ErrorCode::unknown_command); }

Plan plan(RuleContext& ctx, const contracts::PlayerSignUpdate& update) {
    return detail::signs::submit(ctx, update);
}

Plan plan(RuleContext& ctx, const contracts::PlayerStatistic& c) {
    using enum contracts::StatisticAction;
    if (ctx.bundle().rules->id != contracts::portal_rules || !c.valid())
        return std::unexpected(ErrorCode::invalid_argument);
    const auto* inv = ctx.peek_player(c.player);
    if (!inv || !inv->avatar || inv->avatar->dimension != ctx.dimension()) return std::unexpected(ErrorCode::not_usable);
    if (c.action == death_screen && !inv->avatar->living.dead)
        return std::unexpected(ErrorCode::not_usable);
    return [&ctx, c] { statistics::session(ctx, ctx.player(c.player), c.action); };
}

Plan plan(RuleContext& ctx, const contracts::PlayerHitBlock& c) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !c.valid())
        return std::unexpected(ErrorCode::invalid_argument);
    if (auto ok = check_loaded(ctx, c.pos); !ok) return std::unexpected(ok.error());
    const auto* inv = ctx.peek_player(c.player);
    if (!inv || !inv->avatar || inv->avatar->dimension != ctx.dimension() || inv->avatar->living.dead ||
        inv->avatar->game_mode == 3) return std::unexpected(ErrorCode::not_usable);
    const auto s = ctx.block(c.pos);
    if (!s.is(BlockType::note_block)) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, c, s] { detail::hit_note_block(ctx, c.pos, s, c.player); };
}

Plan plan(RuleContext& ctx, const contracts::ResolveLoot& c) {
    if (ctx.bundle().rules->id != contracts::portal_rules)
        return std::unexpected(ErrorCode::invalid_argument);
    if (auto ok = check_loaded(ctx, c.pos); !ok) return std::unexpected(ok.error());
    const auto* be = ctx.peek_block_entity(c.pos);
    if (!be || !ctx.block(c.pos).is(be->kind) || !be->loot || be->loot.seed != c.expected_seed)
        return std::unexpected(ErrorCode::not_usable);
    return [&ctx, pos = c.pos] { detail::open_bonus(ctx, pos); };
}

Plan plan(RuleContext& ctx, const contracts::InsertItem& c) {
    if (c.read && !detail::still_holds(ctx, *c.read)) return std::unexpected(ErrorCode::not_usable);
    if (auto ok = check_loaded(ctx, c.pos); !ok) return std::unexpected(ok.error());
    const auto* be = ctx.peek_block_entity(c.pos);
    const bool deck = be && ctx.bundle().rules->id == contracts::portal_rules && jukebox_matches(ctx.block(c.pos), *be);
    const bool pot = be && be->pot_sherds && is_decorated_pot(ctx.block(c.pos)) &&
                     ctx.bundle().rules->id == contracts::portal_rules;
    if (!be || (!deck && !pot && !is_container(ctx.block(c.pos).type()))) return std::unexpected(ErrorCode::not_a_container);
    if (c.slot >= be->slots.size()) return std::unexpected(ErrorCode::invalid_slot);
    // Preview without changing the chest. A rejected insert has no effects.
    detail::LootCharts charts;
    RewardContext env;
    if (be->loot) charts.bind(env, ctx, c.pos);
    auto opened = be->loot ? charts.open(ctx, be->loot, be->slots.size(), env) : std::vector<ItemStack>{};
    const auto existing = be->loot ? opened[c.slot] : be->slots[c.slot];
    auto after = c.stack;
    if (c.replace) {
        // The stand refreshes its bottles and checks for a changed
        // ingredient during its block entity tick.
        if (!deck && !pot && (ctx.bundle().rules->id != contracts::portal_rules ||
            !container_size(be->kind) || be->kind == BlockType::crafter || be->kind != ctx.block(c.pos).type() || be->slots.size() != container_size(be->kind)))
            return std::unexpected(ErrorCode::unsupported);
        if (after.empty() ? after != ItemStack{} :
            !valid_stack(after) ||
            (after.damage && items::max_stack(after) != 1) ||
            (!after.components.empty() && after.components.protocol() != ctx.bundle().protocol))
            return std::unexpected(ErrorCode::invalid_argument);
        if (be->kind == BlockType::chiseled_bookshelf && !after.empty() && !detail::is_bookshelf_book(ctx, after.item))
            return [] {};
        if (existing == after && !be->loot) return [] {};
    } else {
        if (!valid_stack(after)) return std::unexpected(ErrorCode::invalid_argument);
        if (!existing.empty() && !existing.same_kind(after)) return std::unexpected(ErrorCode::item_mismatch);
        const unsigned total = (existing.empty() ? 0u : existing.count) + after.count;
        if (total > std::min(contracts::max_stack_size, items::max_stack(after))) return std::unexpected(ErrorCode::stack_overflow);
        after.count = static_cast<std::uint8_t>(total);
    }
    if (pot && !after.components.empty() && after.components.protocol() != ctx.bundle().protocol)
        return std::unexpected(ErrorCode::invalid_argument);
    if (deck && after.count > 1) return std::unexpected(ErrorCode::stack_overflow);
    if (deck && !c.replace && !detail::music::accepts(ctx, after)) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, pos = c.pos, slot = c.slot, existing, after, deck, opened = std::move(opened),
            charts = std::move(charts)]() mutable {
        charts.publish(ctx);
        auto* target = ctx.block_entity(pos);
        if (!opened.empty()) {
            target->slots = std::move(opened);
            target->loot = {};
            if (existing == after) return;
        }
        target->slots[slot] = after;
        ctx.record(TraceKind::inventory_changed, pos, slot, contracts::pack_stack(existing), contracts::pack_stack(after));
        if (deck) {
            detail::music::changed(ctx, pos);
            detail::container_changed(ctx, pos);
            return;
        }
        // A furnace's new input takes its cooking time.
        if (ctx.block(pos).is(BlockType::furnace) && slot == 0) detail::furnace_input_set(ctx, pos, existing);
        // A bookshelf shows the book (comparator_containers).
        if (ctx.bundle().rules->id == contracts::portal_rules) detail::bookshelf_slot_changed(ctx, pos, slot);
        for (const auto part : detail::container_parts(ctx, pos)) detail::container_changed(ctx, part);
    };
}

Plan plan(RuleContext& ctx, const contracts::SpawnItem& c) {
    if (c.no_gravity && (!c.command_summon || ctx.bundle().rules->id != contracts::portal_rules))
        return std::unexpected(ErrorCode::invalid_argument);
    // The position is checked before it is narrowed to a block.
    if (auto ok = check_point(ctx, c.position); !ok) return std::unexpected(ok.error());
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

template<class Command>
Plan spawn_undead(RuleContext& ctx, const Command& c, EntityKind kind) {
    if (auto ok = check_point(ctx, c.position); !ok) return std::unexpected(ok.error());
    if (!c.valid() || !valid_velocity(c.velocity) || ctx.bundle().rules->id != contracts::portal_rules)
        return std::unexpected(ErrorCode::invalid_argument);
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
    Entity body{kind};
    body.position = c.position;
    body.velocity = c.velocity;
    auto& z = body.undead();
    z.health = c.health;
    z.yaw = z.head_yaw = c.yaw;
    z.pitch = c.pitch;
    z.activity.arrow_fire = c.fire;
    z.no_ai = c.no_ai;
    z.no_gravity = c.no_gravity;
    z.persistent = c.persistent;
    z.left_handed = c.left_handed;
    z.can_pick_up_loot = c.can_pick_up_loot;
    if constexpr (std::is_same_v<Command, contracts::SpawnZombie>) {
        body.zombie().baby = c.baby;
        body.zombie().can_break_doors = c.can_break_doors;
    } else {
        body.skeleton().sheared = c.sheared;
    }
    if (c.slots) {
        UndeadProfile profile;
        std::size_t next{};
        for (unsigned i = 0; i < profile.equipment.size(); ++i) {
            if (!(c.slots & (1U << i))) continue;
            profile.equipment[i] = c.equipment[next++];
            if (ctx.bundle().protocol == 772) profile.drop_chances[i] = .085f;
        }
        if (!z.loadout.set(std::move(profile))) return std::unexpected(ErrorCode::invalid_argument);
    }
    if (!body.supports_zombie(ctx.bundle()) || !body.supports_skeleton(ctx.bundle()))
        return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, body = std::move(body), natural = c.natural] {
        auto e = body;
        if (natural) detail::prepare_undead(ctx, e);
        detail::record_spawn(ctx, ctx.spawn_entity(e), e);
    };
}

template<class Command>
Plan spawn_hostile_mob(RuleContext& ctx, const Command& c, EntityKind kind) {
    Entity body{kind};
    if (!body.may_spawn_ground(ctx.bundle().rules->id)) return std::unexpected(ErrorCode::invalid_argument);
    if (auto ok = check_point(ctx, c.position); !ok) return std::unexpected(ok.error());
    if (!c.valid() || !valid_velocity(c.velocity)) return std::unexpected(ErrorCode::invalid_argument);
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
    body.position = c.position;
    body.velocity = c.velocity;
    auto& m = body.hostile_mob();
    m.yaw = m.head_yaw = c.yaw;
    m.pitch = c.pitch;
    m.health = c.health;
    m.activity.arrow_fire = c.fire;
    m.no_ai = c.no_ai;
    m.no_gravity = c.no_gravity;
    m.persistent = c.persistent;
    m.left_handed = c.left_handed;
    m.silent = c.silent;
    m.invulnerable = c.invulnerable;
    m.glowing = c.glowing;
    if constexpr (std::is_same_v<Command, contracts::SpawnCreeper>) {
        auto& creeper = body.creeper();
        creeper.fuse = c.fuse;
        creeper.explosion_radius = c.explosion_radius;
        creeper.powered = c.powered;
        creeper.ignited = c.ignited;
    } else if constexpr (std::is_same_v<Command, contracts::SpawnGroundMob>) {
        if (c.equipment) {
            const auto accepted = [&](const ItemStack& stack) {
                if (stack.empty()) return stack == ItemStack{};
                return items::valid(stack.item) && stack.count <= items::max_stack(stack) &&
                       items::valid_damage(stack) &&
                       (stack.components.empty() || stack.components.protocol() == ctx.bundle().protocol);
            };
            if (!std::ranges::all_of(c.equipment->gear, accepted) ||
                !std::ranges::all_of(c.equipment->inventory, accepted))
                return std::unexpected(ErrorCode::invalid_argument);
            body.mob().edit_equipped().profile = *c.equipment;
            if (const auto* h = std::get_if<contracts::HappyGhastData>(&c.equipment->data))
                body.mob().edit_equipped().standing_player = !c.equipment->young() && h->still != 0;
        }
        body.mob().player_created = c.player_created;
        if (kind == EntityKind::ghast && !c.natural) body.mob().edit_airborne().power = c.ghast_power;
        if (kind == EntityKind::witch && !c.natural) body.mob().edit_witch().can_join_raid = c.can_join_raid;
        if (kind == EntityKind::cat && !c.natural) {
            auto& cat = body.mob().edit_cat();
            cat.profile = c.cat;
            cat.sitting_pose = c.cat.sitting && c.cat.owner.has_value();
        }
        if (kind == EntityKind::warden && c.warden_dig)
            body.mob().warden.edit().dig_cooldown = c.warden_dig;
        if (kind == EntityKind::enderman) {
            auto& state = body.mob();
            state.anger_time = c.anger_time;
            state.angry_at = c.angry_at;
            if (c.carried) {
                const auto carried = BlockState::decode(c.carried);
                if (!carried || carried->is_air()) return std::unexpected(ErrorCode::invalid_argument);
                const auto block = registry_equivalent(*carried);
                if (!block || !registry::to_wire(ctx.bundle().schema.content_release, *block))
                    return std::unexpected(ErrorCode::invalid_argument);
                state.enderman.carried = *carried;
            }
        }
        if (body.slime_family()) {
            auto& state = body.mob().slime;
            state.size = c.slime_size;
            state.was_on_ground = c.was_on_ground;
            if (c.implicit_health && ctx.bundle().protocol == 769) m.health = 20.f;
        }
    }
    const auto tags = EntityTags::make(c.tags);
    if (!tags || !body.set_animal_name(c.name, c.name_visible) ||
        !body.supports_animal_name(ctx.bundle()) ||
        !(body.uses_mob_payload() ? body.mob().valid(kind) :
          body.spider_family() ? body.spider().valid(kind) : body.creeper().valid()))
        return std::unexpected(ErrorCode::invalid_argument);
    m.tags = *tags;
    return [&ctx, body = std::move(body), natural = c.natural] {
        auto e = body;
        if (natural) detail::prepare_hostile_mob(ctx, e);
        detail::record_spawn(ctx, ctx.spawn_entity(e), e);
    };
}

Plan plan(RuleContext& ctx, const contracts::SpawnResident& c) { return detail::plan_resident(ctx, c); }
Plan plan(RuleContext& ctx, const contracts::PlayerMerchant& c) { return detail::plan_merchant(ctx, c); }

Plan plan(RuleContext& ctx, const contracts::SpawnGroundMob& c) {
    if (c.species == contracts::GroundSpecies::happy_ghast && ctx.bundle().protocol != 772)
        return std::unexpected(ErrorCode::unsupported);
    if (c.species != contracts::GroundSpecies{})
        for (const auto& profile : ground_mobs)
            if (ground_species(profile.kind) == c.species) return spawn_hostile_mob(ctx, c, profile.kind);
    return std::unexpected(ErrorCode::invalid_argument);
}

Plan plan(RuleContext& ctx, const contracts::SpawnSpider& c) {
    return spawn_hostile_mob(ctx, c, c.cave ? EntityKind::cave_spider : EntityKind::spider);
}

Plan plan(RuleContext& ctx, const contracts::SpawnCreeper& c) {
    return spawn_hostile_mob(ctx, c, EntityKind::creeper);
}

Plan plan(RuleContext& ctx, const contracts::SpawnFish& c) {
    if (auto ok = check_point(ctx, c.position); !ok) return std::unexpected(ok.error());
    if (!c.valid() || !valid_velocity(c.velocity) || ctx.bundle().rules->id != contracts::portal_rules)
        return std::unexpected(ErrorCode::invalid_argument);
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
    Entity body{fish_kind(c.species)};
    body.position = c.position;
    body.velocity = c.velocity;
    auto& fish = body.fish();
    fish.yaw = fish.head_yaw = c.yaw;
    fish.pitch = c.pitch;
    fish.health = c.health;
    fish.variant = c.variant;
    fish.fire = static_cast<std::int16_t>(c.fire);
    fish.puff = c.puff;
    fish.from_bucket = c.from_bucket;
    fish.no_ai = c.no_ai;
    fish.no_gravity = c.no_gravity;
    fish.persistent = c.persistent;
    fish.left_handed = c.left_handed;
    fish.silent = c.silent;
    fish.invulnerable = c.invulnerable;
    fish.glowing = c.glowing;
    const auto tags = EntityTags::make(c.tags);
    if (!tags || !body.set_animal_name(c.name, c.name_visible) ||
        !body.supports_animal_name(ctx.bundle()) || !body.supports_fish(ctx.bundle()))
        return std::unexpected(ErrorCode::invalid_argument);
    fish.tags = *tags;
    return [&ctx, body = std::move(body), natural = c.natural] {
        auto e = body;
        if (natural) detail::prepare_fish(ctx, e, UINT32_MAX);
        detail::record_spawn(ctx, ctx.spawn_entity(e), e);
    };
}

Plan plan(RuleContext& ctx, const contracts::SpawnZombie& c) {
    const auto kind = c.zombified_piglin ? EntityKind::zombified_piglin :
                      c.husk ? EntityKind::husk :
                      c.drowned ? EntityKind::drowned : EntityKind::zombie;
    return spawn_undead(ctx, c, kind);
}

Plan plan(RuleContext& ctx, const contracts::SpawnSkeleton& c) {
    using enum contracts::SkeletonSpecies;
    switch (c.species) {
    case skeleton: return spawn_undead(ctx, c, EntityKind::skeleton);
    case stray: return spawn_undead(ctx, c, EntityKind::stray);
    case bogged: return spawn_undead(ctx, c, EntityKind::bogged);
    case wither_skeleton: return spawn_undead(ctx, c, EntityKind::wither_skeleton);
    default: return std::unexpected(ErrorCode::invalid_argument);
    }
}

Plan plan(RuleContext& ctx, const contracts::SpawnAnimal& c) {
    if (auto ok = check_point(ctx, c.position); !ok) return std::unexpected(ok.error());
    const auto kind = animal_kind(c.species);
    if (!kind || (!c.natural && !contracts::valid_animal(c.species, c.egg_lay_time.has_value())))
        return std::unexpected(ErrorCode::invalid_argument);
    if (c.pig && (!contracts::supports_extension({0, c, ctx.dimension()}, ctx.bundle().rules->id, ctx.bundle().id) ||
        (c.pig->saddled && !item_wear::fits({items::saddle, 1, 0, c.pig->components}, ctx.bundle().protocol))))
        return std::unexpected(ErrorCode::invalid_argument);
    const bool mobile = c.natural || c.mobile_cow || c.mobile_livestock;
    const bool has_variant = c.variant != contracts::AnimalVariant::temperate;
    if (has_variant && ctx.bundle().protocol != 772) return std::unexpected(ErrorCode::invalid_argument);
    if (has_variant || c.wool_color || c.controlled_cow || c.controlled_livestock || mobile ||
        c.species == contracts::AnimalSpecies::pig) {
        if (ctx.bundle().rules->id != contracts::portal_rules || !ctx.final_ids() ||
            !contracts::valid_player_extension(c, ctx.dimension()))
            return std::unexpected(ErrorCode::invalid_argument);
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
        if (c.pig) {
            const auto& p = *c.pig;
            auto& gear = payload.pig.edit();
            if (p.saddled) gear.saddle = {items::saddle, 1, 0, p.components};
            gear.silent = p.silent;
            gear.drop = p.drop;
            if (p.fixed_gravity) {
                payload.no_gravity = false;
                if (!e.set_animal_traits(AnimalTraits{.held_motion = true}))
                    throw std::logic_error("invalid pig gravity profile");
            }
        }
        detail::record_spawn(ctx, ctx.spawn_entity(e), e);
    };
}

Plan plan(RuleContext& ctx, const contracts::SummonEntity& c) {
    if (auto ok = check_point(ctx, c.position); !ok) return std::unexpected(ok.error());
    if (!valid_velocity(c.velocity) || c.fuse < -32768 || c.fuse > 32767 || c.fire < -32768 || c.fire > 32767)
        return std::unexpected(ErrorCode::invalid_argument);
    if (c.eye) {
        if (c.type != "minecraft:eye_of_ender" || !ctx.final_ids() || !ctx.can_spawn_linked(1) ||
            c.exhibit || c.hanging || c.fangs || c.ominous_item || c.crystal || c.cart || c.boat || c.projectile ||
            c.dragon || c.count != 1 || c.value || c.age || c.fuse != 80 || !c.eye->valid())
            return std::unexpected(ErrorCode::invalid_argument);
        const auto& raw = *c.eye;
        const auto tags = EntityTags::make(raw.tags);
        if (!tags) return std::unexpected(ErrorCode::invalid_argument);
        Entity e{EntityKind::eye_of_ender};
        e.position = c.position;
        e.velocity = c.velocity;
        e.on_ground = raw.on_ground;
        auto& d = e.eye();
        if (!raw.item.empty()) {
            d.item = raw.item;
            d.item.count = 1;
        }
        d.yaw = raw.yaw;
        d.pitch = raw.pitch;
        d.fire = static_cast<std::int16_t>(c.fire);
        d.tags = *tags;
        d.silent = raw.silent;
        d.glowing = raw.glowing;
        d.no_gravity = raw.no_gravity;
        d.invulnerable = raw.invulnerable;
        if (!e.supports_eye(ctx.bundle())) return std::unexpected(ErrorCode::invalid_argument);
        return [&ctx,e=std::move(e)]{
            const auto id = ctx.spawn_entity(e);
            detail::record_spawn(ctx,id,*ctx.peek_entity(id));
        };
    }
    if (c.exhibit) {
        const auto type = contracts::exhibit_type(c.type);
        if (!type || c.type != contracts::exhibit_types[std::to_underlying(*type)] || !ctx.final_ids() ||
            !ctx.can_spawn_linked(1) || c.hanging || c.fangs || c.ominous_item || c.crystal || c.cart ||
            c.boat || c.projectile || c.dragon || c.count != 1 || c.value || c.age || c.fuse != 80)
            return std::unexpected(ErrorCode::invalid_argument);
        const auto labels = EntityTags::make(c.exhibit->tags);
        if (!labels) return std::unexpected(ErrorCode::invalid_argument);
        Entity actor{static_cast<EntityKind>(std::to_underlying(EntityKind::interaction)+std::to_underlying(*type))};
        actor.position = c.position;
        actor.velocity = c.velocity;
        actor.on_ground = c.exhibit->object.flags & contracts::Exhibit::grounded;
        actor.exhibit().object = c.exhibit->object;
        actor.exhibit().tags = *labels;
        actor.exhibit().fire = static_cast<std::int16_t>(c.fire);
        if (!actor.supports_exhibit(ctx.bundle())) return std::unexpected(ErrorCode::invalid_argument);
        return [&ctx,actor = std::move(actor)] {
            const auto id = ctx.spawn_entity(actor);
            detail::record_spawn(ctx,id,*ctx.peek_entity(id));
        };
    }
    if (c.hanging) {
        const auto& d = c.hanging->object;
        const bool art = c.type == "minecraft:painting";
        const bool glow = c.type == "minecraft:glow_item_frame";
        const auto point = d.center(art);
        const int protocol = ctx.bundle().protocol;
        if (ctx.bundle().rules->id != contracts::portal_rules || (!art && !glow && c.type != "minecraft:item_frame") ||
            c.velocity != Vec3{} || !d.valid(art) || (art && d.variant == 14 && protocol != 772) ||
            (!d.item.empty() && (!items::valid(d.item.item) || !items::valid_damage(d.item) ||
              (!d.item.components.empty() && d.item.components.protocol() != protocol))) ||
            c.boat || c.fangs || c.ominous_item || c.projectile || c.dragon || c.crystal || c.cart ||
            c.value || c.count != 1 || c.age || c.fuse != 80)
            return std::unexpected(ErrorCode::invalid_argument);
        if (!ctx.world().contains_y(d.cell.y) || !ctx.world().contains_position_y(point.y) ||
            !contracts::within_border(point)) return std::unexpected(ErrorCode::out_of_bounds);
        if (auto ok = check_loaded(ctx,contracts::block_of(point)); !ok) return std::unexpected(ok.error());
        const auto names = EntityTags::make(c.hanging->tags);
        if (!names) return std::unexpected(ErrorCode::invalid_argument);
        Entity hanging{art ? EntityKind::painting : glow ? EntityKind::glow_item_frame : EntityKind::item_frame};
        hanging.position = point;
        auto& payload = hanging.wall();
        payload.object = d;
        payload.fire = static_cast<std::int16_t>(c.fire);
        payload.tags = *names;
        return [&ctx, hanging = std::move(hanging)] {
            const auto id = ctx.spawn_entity(hanging);
            detail::record_spawn(ctx,id,*ctx.peek_entity(id));
            if (hanging.kind != EntityKind::painting) detail::container_changed(ctx,hanging.wall().object.cell);
        };
    }
    if (c.fangs) {
        if (ctx.bundle().rules->id != contracts::portal_rules) return std::unexpected(ErrorCode::unknown_command);
        const auto& o = *c.fangs;
        if (!o.valid() || c.type != "minecraft:evoker_fangs" || c.crystal || c.projectile || c.cart || c.dragon ||
            c.value || c.count != 1 || c.age || c.fuse != 80 || c.boat || c.ominous_item)
            return std::unexpected(ErrorCode::invalid_argument);
        if (!ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
        auto names = EntityTags::make(o.tags);
        if (!names) return std::unexpected(ErrorCode::invalid_argument);
        return [&ctx, c, tags = std::move(*names)] {
            Entity actor(EntityKind::evoker_fangs);
            const auto& data = *c.fangs;
            actor.position = c.position;
            actor.velocity = c.velocity;
            actor.on_ground = data.on_ground;
            auto& payload = actor.fangs();
            payload.owner = {data.owner.hi, data.owner.lo};
            payload.tags = tags;
            payload.warmup = data.warmup;
            payload.yaw = data.yaw;
            payload.pitch = data.pitch;
            payload.fire = static_cast<std::int16_t>(c.fire);
            payload.silent = data.silent;
            payload.invulnerable = data.invulnerable;
            payload.no_gravity = data.no_gravity;
            payload.glowing = data.glowing;
            detail::record_spawn(ctx, ctx.spawn_entity(actor), actor);
        };
    }
    if (c.boat) return detail::boats::summon(ctx, c);
    if (c.ominous_item) {
        if (ctx.bundle().rules->id != contracts::portal_rules) return std::unexpected(ErrorCode::unknown_command);
        const auto& o = *c.ominous_item;
        if (!o.valid() || c.type != "minecraft:ominous_item_spawner" || c.crystal || c.projectile || c.cart || c.dragon ||
            c.value || c.count != 1 || c.age || c.fuse != 80 ||
            (!o.item.empty() && (!items::valid(o.item.item) || !items::valid_damage(o.item) ||
                                 o.item.count > items::max_stack(o.item))) ||
            (!o.item.components.empty() && o.item.components.protocol() != ctx.bundle().protocol))
            return std::unexpected(ErrorCode::invalid_argument);
        if (!ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
        auto names = EntityTags::make(o.tags);
        if (!names) return std::unexpected(ErrorCode::invalid_argument);
        return [&ctx, c, tags = std::move(*names)] {
            Entity actor(EntityKind::ominous_item_spawner);
            const auto& data = *c.ominous_item;
            actor.position = c.position;
            actor.velocity = c.velocity;
            actor.on_ground = data.on_ground;
            auto& payload = actor.ominous_item();
            payload.item = data.item;
            payload.tags = tags;
            payload.after = data.after;
            payload.yaw = data.yaw;
            payload.pitch = data.pitch;
            payload.fire = static_cast<std::int16_t>(c.fire);
            payload.silent = data.silent;
            payload.invulnerable = data.invulnerable;
            payload.no_gravity = data.no_gravity;
            payload.glowing = data.glowing;
            detail::record_spawn(ctx, ctx.spawn_entity(actor), actor);
        };
    }
    if (c.dragon) {
        if (ctx.bundle().rules->id != contracts::portal_rules) return std::unexpected(ErrorCode::unknown_command);
        if (!c.dragon->valid() || c.type != "minecraft:ender_dragon" || c.projectile || c.crystal || c.cart ||
            c.value || c.count != 1 || c.age || c.fire || c.fuse != 80)
            return std::unexpected(ErrorCode::invalid_argument);
        if (!ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, c] {
            Entity actor(EntityKind::ender_dragon);
            actor.position = c.position;
            actor.velocity = c.velocity;
            auto& d = actor.dragon();
            d.yaw = c.dragon->yaw;
            d.pitch = c.dragon->pitch;
            d.health = c.dragon->health;
            d.phase = static_cast<DragonPhase>(c.dragon->phase);
            d.invulnerable = c.dragon->invulnerable;
            d.no_ai = c.dragon->no_ai;
            d.silent = c.dragon->silent;
            d.zero_drops = ctx.bundle().protocol == 769;
            detail::record_spawn(ctx, ctx.spawn_entity(actor), actor);
        };
    }
    if (c.cart) return detail::cart::summon(ctx, c);
    if (c.crystal) {
        if (ctx.bundle().rules->id != contracts::portal_rules) return std::unexpected(ErrorCode::unknown_command);
        if (!c.crystal->valid() || c.type != "minecraft:end_crystal" || c.projectile ||
            c.value || c.count != 1 || c.age || c.fire || c.fuse != 80)
            return std::unexpected(ErrorCode::invalid_argument);
        if (!ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, c] {
            Entity gem{EntityKind::end_crystal};
            gem.position = c.position;
            gem.velocity = c.velocity;
            gem.crystal() = *c.crystal;
            detail::record_spawn(ctx, ctx.spawn_entity(gem), gem);
        };
    }
    if (c.projectile) return detail::plan_projectile_summon(ctx, c);
    if (c.type == "minecraft:lightning_bolt") {
        if (ctx.bundle().rules->id != contracts::portal_rules) return std::unexpected(ErrorCode::unknown_command);
        if (c.velocity != contracts::Vec3{} || c.value || c.count != 1 || c.age || c.fire || c.fuse != 80)
            return std::unexpected(ErrorCode::invalid_argument);
        return [&ctx, at = c.position] { detail::spawn_lightning(ctx, at, true); };
    }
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
    if (ctx.bundle().rules->id == contracts::portal_rules && detail::cart::inventory(*e)) {
        if (!detail::cart::can_break(ctx, *e, false)) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, id = c.id] {
            detail::cart::destroy(ctx, *ctx.peek_entity(id), false, RemovalReason::command);
        };
    }
    if (e->hanging())
        return [&ctx, id = c.id, pos = e->wall().object.cell, cell = contracts::block_of(e->position),
                art = e->kind == EntityKind::painting] {
            ctx.record(TraceKind::entity_removed, cell, id.value, std::to_underlying(RemovalReason::command));
            ctx.remove_entity(id);
            if (!art) detail::container_changed(ctx,pos);
        };
    if (e->kind == EntityKind::end_crystal || e->kind == EntityKind::ender_dragon)
        return [&ctx, id = c.id] {
            const auto actor = *ctx.peek_entity(id);
            if (actor.kind == EntityKind::ender_dragon) detail::arena::defeated(ctx, actor);
            ctx.record(TraceKind::entity_removed, contracts::block_of(actor.position), id.value,
                       static_cast<std::uint64_t>(RemovalReason::command));
            ctx.remove_entity(id);
            if (actor.kind == EntityKind::end_crystal) detail::arena::broken(ctx, actor, {});
        };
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
// Whether the block of `item` goes into a cell: with the v15 rules into every
// block both official servers report as replaceable (placement_replaces), but
// not into its own kind; snow layers, vines, lichen and resin have rules of
// their own for that.
bool goes_into(RuleContext& ctx, BlockState s, std::uint16_t item) {
    if (replaceable(s)) return true;
    if (!detail::growth::live(ctx) || !block_replaceable(s)) return false;
    const auto name = detail::growth::name_of(s);
    if (name == "snow") return false;
    const auto own = items::by_name("minecraft:" + std::string(name));
    return !own || *own != item;
}
// What stands where a door's or tall plant's upper half goes leaves first,
// without a word to its neighbors (placement_replaces: tall grass under a door).
void clear_upper(RuleContext& ctx, BlockPos above) {
    const auto s = ctx.block(above);
    if (!detail::growth::live(ctx) || replaceable(s)) return;
    const auto left = detail::growth::sea_plant(s) ? blocks::water_source() : blocks::air();
    ctx.write_block(above, left);
    ctx.record(TraceKind::block_changed, above, s.raw(), left.raw());
}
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
    const bool sponge = held.item == items::sponge || held.item == items::wet_sponge;
    if (held.item == items::campfire || held.item == items::soul_campfire ||
        bulb::present(BlockState::registered(registry::block(block).default_state)) ||
        cake_or_candle || sponge || held.item == items::dried_ghast || held.item == items::conduit || held.item == items::bell || held.item == items::flower_pot ||
        held.item == items::string || held.item == items::tripwire_hook) {
        const auto* inv = ctx.peek_player(c.player);
        if (!inv || !detail::cake::active(ctx, c, *inv)) return std::unexpected(ErrorCode::not_usable);
    }
    const auto vein_target = [&](BlockState s) {
        // What gives way to every item is asked for below: deep snow does not.
        const bool gives_way = !detail::growth::live(ctx) && block_replaceable(s);
        if (held.item == items::resin_clump) return detail::hearts::resin(s) || gives_way;
        return held.item == items::sculk_vein && (detail::catalysts::vein(s) || gives_way);
    };
    // Lichen, vines, petals and the like take one more of their kind.
    const auto joins = [&](BlockState s) { return detail::growth::live(ctx) && detail::block_items::joins(block, s, c); };
    const bool extra_egg = held.item == items::turtle_egg && !c.sneaking && detail::nests::stack(clicked);
    const bool replace = extra_egg || goes_into(ctx, clicked, held.item) || vein_target(clicked) || joins(clicked) || detail::doubles_slab(block, clicked, c, true) ||
                         detail::snow_replaced(block, clicked, c.face, true) ||
                         (cake_or_candle && detail::cake::stacks(block, clicked, c));
    const auto target = replace ? c.pos : c.pos.relative(c.face);
    const std::uint8_t bit = replace ? 1 : 2;
    if ((c.reach & bit) == 0) return std::unexpected(ErrorCode::out_of_reach);
    if (auto ok = check_loaded(ctx, target); !ok) return std::unexpected(ok.error());
    const auto here = ctx.block(target);
    if (!goes_into(ctx, here, held.item) && !vein_target(here) && !joins(here) &&
        !(held.item == items::conduit && conduit::replaces_plant(here))
        && !(target == c.pos ? replace : detail::doubles_slab(block, here, c, false) ||
                                        detail::snow_replaced(block, here, c.face, false) ||
                                        (cake_or_candle && detail::cake::stacks(block, here, c))))
        return std::unexpected(ErrorCode::occupied);
    const auto placed = detail::placed_building(ctx, block, c, target);
    if (!placed) return std::unexpected(ErrorCode::unsupported);
    if (is_sign(*placed) && ctx.bundle().rules->id == contracts::portal_rules) {
        const auto* inv = ctx.peek_player(c.player);
        if (!inv || !detail::cake::active(ctx, c, *inv)) return std::unexpected(ErrorCode::not_usable);
    }
    const bool pot = ctx.bundle().rules->id == contracts::portal_rules && is_decorated_pot(*placed);
    std::optional<BlockEntity> pottery;
    if (pot && !held.components.empty()) {
        pottery = detail::pottery::prepare(ctx, held);
        if (!pottery) return std::unexpected(ErrorCode::unsupported);
    }
    const bool banner = ctx.bundle().rules->id == contracts::portal_rules && is_banner(*placed);
    std::optional<contracts::Blob> layers;
    if (banner && ctx.data() && ctx.data()->place_banner) {
        layers = ctx.data()->place_banner(held.components);
        if (!layers) return std::unexpected(ErrorCode::unsupported);
    }
    const bool empty_entity = !layers && !pot && !held.components.empty() && placed->is(BlockType::other) &&
                              !registry::block_entity_type(placed->registry_state()).empty();
    const bool keeps = empty_entity && detail::growth::live(ctx);
    if (keeps && detail::has_block_payload(held.components)) return std::unexpected(ErrorCode::unsupported);
    std::optional<detail::ContainerContents> food;
    if (keeps && is_campfire(*placed)) {
        food = detail::prepare_container(ctx, held, *placed);
        if (!food) return std::unexpected(ErrorCode::unsupported);
    }
    contracts::apiary::Record hive;
    const auto projected = detail::item_placement(ctx, *placed, held.components, empty_entity, &hive);
    if (!projected) return std::unexpected(ErrorCode::unsupported);
    const auto state = *projected;
    if (c.place_item && !plain_placement_matches(c.place_item, state))
        return std::unexpected(ErrorCode::not_usable);
    const bool fan = detail::growth::live(ctx) && (state.is(BlockType::coral_fan) || state.is(BlockType::coral_wall_fan));
    if (detail::has_collision(state) && !fan && (c.free & bit) == 0) return std::unexpected(ErrorCode::occupied);
    if (detail::body_in_way(ctx, target, state)) return std::unexpected(ErrorCode::occupied);
    if ((c.barred || (c.survival && detail::growth::live(ctx))) &&
        (editor_cell::kind(state) != editor_cell::Kind::none || command_cell::mode(state)))
        return std::unexpected(ErrorCode::not_usable);
    // No record is behind this state, and none can be made up for it.
    if (jukebox_record(state) == true) return std::unexpected(ErrorCode::unsupported);
    // A tall flower needs room for its upper half, a bed for its head.
    const auto second = detail::second_part(ctx, state, target);
    if (second) {
        if (!in_world(ctx.world(), second->first)) return std::unexpected(ErrorCode::occupied);
        if (auto ok = check_loaded(ctx, second->first); !ok) return std::unexpected(ok.error());
        if (!goes_into(ctx, ctx.block(second->first), held.item)) return std::unexpected(ErrorCode::occupied);
        // A bed looks for room where the player looks, also when its item
        // turns it another way (clicking_keepsakes).
        if (detail::growth::live(ctx) && !detail::growth::value_of(state, "part").empty()) {
            const auto ahead = target.relative(c.horizontal);
            if (ahead != second->first) {
                if (auto ok = check_loaded(ctx, ahead); !ok) return std::unexpected(ok.error());
                if (!goes_into(ctx, ctx.block(ahead), held.item)) return std::unexpected(ErrorCode::occupied);
            }
        }
    }
    // Both halves of a bed have records. Check the whole placement before
    // spending the item or writing the first half.
    if (detail::growth::live(ctx) && state.is(BlockType::other) && !registry::block_entity_type(state.registry_state()).empty() &&
        !ctx.available_block_entity_order(second ? 2 : 1))
        return std::unexpected(ErrorCode::counter_overflow);
    // A block entity of a block without rules of its own starts empty
    // (written out as its type's defaults).
    const auto with_entity = [&ctx, c](BlockPos pos, BlockState s) {
        detail::place_by_player(ctx, pos, s, c.player);
        // A creature may have come of it at once. Before v15 a block that broke
        // at once still took a number for its block entity.
        if (s.is(BlockType::other) && (!detail::growth::live(ctx) || ctx.block(pos).is(BlockType::other)) &&
            !registry::block_entity_type(s.registry_state()).empty() && !ctx.peek_block_entity(pos))
            ctx.create_block_entity(pos, BlockType::other);
    };
    return [&ctx, target, state, second, with_entity, c, held, cake_or_candle, sponge, keeps, food = std::move(food),
            hive = std::move(hive), layers = std::move(layers), pottery = std::move(pottery)] {
        if (cake_or_candle) detail::cake::placement(ctx, c, target, state);
        if (c.survival) {
            auto& inv = ctx.player(c.player);
            auto& slot = inv.slots[c.slot];
            if (--slot.count == 0) slot = {};
            detail::record_slot(ctx, inv, c.slot);
        }
        // A pitcher plant does not clear the cell of its upper half: put into
        // tall grass it is gone with the grass (placement scenes).
        const bool pitcher = detail::growth::live(ctx) && detail::growth::name_of(state) == "pitcher_plant";
        if (second && second->first == target.relative(Direction::up) && !pitcher) clear_upper(ctx, second->first);
        with_entity(target, state);
        if (layers && ctx.block(target) == state) {
            if (auto* box = ctx.block_entity(target)) box->saved = *layers;
        }
        if (keeps && ctx.block(target) == state) {
            if (food) detail::fill_container(ctx, target, *food);
            else detail::keep_components(ctx.block_entity(target), held.components);
        }
        if (hive && ctx.block(target) == state) {
            if (auto* box = ctx.block_entity(target); box && box->hive) box->hive = hive;
        }
        if (editor_cell::kind(state) == editor_cell::Kind::structure && ctx.block(target) == state)
            editor_cell::placed_by(ctx, target, c.player);
        // Those with a record of their own are heard by that.
        if (!(cake_or_candle || sponge || is_sign(state) || bulb::present(state) || held.item == items::campfire || held.item == items::soul_campfire ||
              held.item == items::dried_ghast || held.item == items::conduit || held.item == items::bell))
            detail::play_block_sound(ctx, target, contracts::SoundEvent::block_placed,
                                     // A golem has taken it: that is heard as stone (clicking_operator).
                                     ctx.block(target).is_air() ? blocks::stone() : state, 1.0f, c.player);
        if (!vibration::dampens(state)) vibration::block(ctx, vibration::Event::block_place, target, c.player);
        if (ctx.bundle().rules->id == contracts::portal_rules)
            statistics::item(ctx, ctx.player(c.player), statistics::used, held.item);
        ctx.credit(c.player, {.trigger = "minecraft:placed_block", .at = target, .stack = held,
                              .block_state = ctx.block(target).raw()});
        if (sponge) detail::sponge::placement(ctx, target, c.player);
        if (detail::is_dried_ghast(state))
            ctx.record(TraceKind::ghast_hydration, target, detail::waterlogged(state) ? 5 : 4, c.player.hi, c.player.lo);
        if (is_sign(state) && ctx.bundle().rules->id == contracts::portal_rules)
            detail::signs::placed(ctx, target, state, c);
        if (is_campfire(state) && ctx.bundle().rules->id == contracts::portal_rules)
            ctx.record(TraceKind::campfire_sound, target, 1, c.player.hi, c.player.lo);
        if (ctx.bundle().rules->id == contracts::portal_rules && conduit::block(state))
            ctx.record(TraceKind::conduit_place, target, state.raw(), c.player.hi, c.player.lo);
        if (ctx.bundle().rules->id == contracts::portal_rules && bulb::present(state))
            ctx.record(TraceKind::copper_bulb_sound, target, 2, c.player.hi, c.player.lo);
        if (ctx.bundle().rules->id == contracts::portal_rules && bell::present(state))
            ctx.record(TraceKind::bell_sound, target, 1, c.player.hi, c.player.lo);
        if (pottery && ctx.block(target) == state) detail::pottery::install(ctx, target, *pottery);
        if (ctx.bundle().rules->id == contracts::portal_rules && detail::hooks::hook(state)) detail::hooks::link(ctx, target, state);
        if (second && (!pitcher || ctx.block(target) == state)) with_entity(second->first, second->second);
        // An item whose state says that it is a bed's head puts down two
        // heads. The second has no foot behind it (clicking_keepsakes).
        if (second && detail::growth::live(ctx) && state.is(BlockType::other) && detail::growth::value_of(state, "part") == "head" &&
            ctx.block(second->first) == second->second)
            detail::destroy_block(ctx, second->first);
        if (detail::growth::live(ctx)) detail::block_items::raise_carpet(ctx, target);
    };
}

enum class AnimalAction { milk, feed, shear, dye, offspring, name, capture, ignite, repair, cat, visit, equipped, inspect_hand };

struct AnimalContact {
    const Entity& target;
    const PlayerInventory& inventory;
    Vec3 eye;
    std::uint8_t slot;
    AnimalAction action;
    std::optional<Plan> lead{};
};

Result<AnimalContact> animal_contact(RuleContext& ctx, const auto& c, const AvatarPoses* poses, AnimalAction requested) {
    if (!poses) return std::unexpected(ErrorCode::not_usable);
    const auto presence = ctx.presence_of(c.player);
    if (!presence || presence->spectator) return std::unexpected(ErrorCode::not_usable);
    const auto pose = poses->get(c.player).pose.id();
    if (pose != 0 && pose != 5) return std::unexpected(ErrorCode::unsupported);
    const auto* animal = ctx.peek_entity(c.target);
    if (!animal || (!((animal->kind == EntityKind::boat || animal->kind == EntityKind::interaction || animal->hanging()) && requested == AnimalAction::inspect_hand) &&
                    !gameplay::animal::melee_candidate(*animal, ctx.bundle(), ctx.dimension())))
        return std::unexpected(ErrorCode::not_usable);
    const bool adult_cow = animal->kind == EntityKind::cow && animal->animal().timers.age >= 0;
    if (requested == AnimalAction::milk && !adult_cow) return std::unexpected(ErrorCode::not_usable);
    // A creature above or below the blocks of the level can be used as well.
    if (!contracts::within_border(animal->position) ||
        (ctx.bundle().rules->id != contracts::portal_rules && !ctx.world().contains_position_y(animal->position.y)))
        return std::unexpected(ErrorCode::out_of_bounds);
    if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(animal->position)))) return std::unexpected(ErrorCode::unloaded_chunk);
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
    // Eye height and actor dimensions are widened from floats. Exact
    // equality at the nearest point is out of reach in both modes.
    const Vec3 eye{a.position.x, a.position.y + player::tall(pose == 5 ? 1.27f : 1.62f, pose), a.position.z};
    const auto dx = eye.x - std::clamp(eye.x, box.min_x, box.max_x);
    const auto dy = eye.y - std::clamp(eye.y, box.min_y, box.max_y);
    const auto dz = eye.z - std::clamp(eye.z, box.min_z, box.max_z);
    if (dx * dx + dy * dy + dz * dz >= (creative ? 64.0 : 36.0)) return std::unexpected(ErrorCode::not_usable);

    if constexpr (std::is_same_v<std::remove_cvref_t<decltype(c)>, contracts::PlayerUseAnimal>) {
        if ((animal->hanging() || animal->kind == EntityKind::interaction) && ctx.bundle().rules->id == contracts::portal_rules)
            return AnimalContact{*animal,*inv,eye,slot,requested};
        if (c.inspect_hand && !a.sleeping_at && !a.awaiting_credits && (held == ItemStack{} || valid_stack(held))) {
            auto plan = detail::leads::use(ctx, c, *animal, slot, held, creative);
            if (plan) return AnimalContact{*animal, *inv, eye, slot, requested, std::move(plan)};
        }
        if (animal->kind == EntityKind::boat) return std::unexpected(ErrorCode::not_usable);
    }
    const bool coat = requested == AnimalAction::inspect_hand && animal->kind == EntityKind::sheep &&
                      ctx.bundle().rules->id == contracts::portal_rules;
    const bool bogged = animal->kind == EntityKind::bogged;
    const bool snow = animal->kind == EntityKind::snow_golem;
    const bool shear = (coat || ((bogged || snow) && requested == AnimalAction::inspect_hand)) && held.item == items::shears;
    if ((bogged || snow) && (a.sleeping_at || a.awaiting_credits)) return std::unexpected(ErrorCode::not_usable);
    const bool dye = coat && !animal->animal().sheared && wool::dye_color(held.item).has_value();
    const bool offspring = requested == AnimalAction::inspect_hand && ctx.bundle().rules->id == contracts::portal_rules &&
                           spawn_egg_kind(held.item).has_value(); // The resolved id must match in plan_spawn_offspring.
    const bool name = requested == AnimalAction::inspect_hand && ctx.bundle().rules->id == contracts::portal_rules &&
                      held.item == items::name_tag && !a.sleeping_at && !a.awaiting_credits;
    const bool capture = requested == AnimalAction::inspect_hand &&
                         (animal->fish_family() || bucket_amphibian(animal->kind)) &&
                         held.item == items::water_bucket && !a.sleeping_at && !a.awaiting_credits;
    const bool repair = requested == AnimalAction::inspect_hand && animal->kind == EntityKind::iron_golem &&
                        held.item == items::iron_ingot && animal->mob().health < 100.f &&
                        !a.sleeping_at && !a.awaiting_credits;
    const bool cat = requested == AnimalAction::inspect_hand && animal->kind == EntityKind::cat &&
                     !a.sleeping_at && !a.awaiting_credits && !name && !offspring;
    const bool visit = requested == AnimalAction::visit && (animal->village_family() || animal->merchant_actor()) &&
                       !a.sleeping_at && !a.awaiting_credits;
    if (requested == AnimalAction::visit && !visit) return std::unexpected(ErrorCode::not_usable);
    const bool pig = animal->kind == EntityKind::pig && !detail::breeding_food(animal->kind, held.item);
    const bool gear = requested == AnimalAction::inspect_hand && (equipped_kind(animal->kind) || pig) &&
                      !a.sleeping_at && !a.awaiting_credits && !name;
    if (animal->uses_mob_payload() && !name && !repair && !cat && !visit && !gear &&
        !(offspring && animal->kind == EntityKind::cat))
        return std::unexpected(ErrorCode::not_usable);
    const bool ignite = requested == AnimalAction::ignite;
    if (ignite && (animal->kind != EntityKind::creeper || a.sleeping_at || a.awaiting_credits ||
                   (held.item != items::fire_charge && held.item != items::flint_and_steel) ||
                   !item_wear::fits(held, ctx.bundle().protocol)))
        return std::unexpected(ErrorCode::not_usable);
    if (animal->kind == EntityKind::creeper && !ignite && !name) return std::unexpected(ErrorCode::not_usable);
    if (animal->fish_family() && !capture && !name) return std::unexpected(ErrorCode::not_usable);
    if (animal->undead_family() && !name && !visit && !(animal->zombie_family() && offspring) && !shear)
        return std::unexpected(ErrorCode::not_usable);
    if (animal->kind == EntityKind::endermite && !name) return std::unexpected(ErrorCode::not_usable);
    const bool empty = (gear || visit || cat) && held == ItemStack{};
    if ((!empty && !valid_stack(held)) || (!gear && !visit && !cat && !ignite && !shear && !repair &&
        (held.damage || (!offspring && !name && !capture && !held.components.empty()))))
        return std::unexpected(ErrorCode::not_usable);
    const bool milk = requested != AnimalAction::feed && adult_cow && held.item == items::bucket;
    const bool feed = requested != AnimalAction::milk && detail::breeding_food(animal->kind, held.item);
    if (!milk && !feed && !shear && !dye && !offspring && !name && !capture && !ignite && !repair && !cat && !visit && !gear)
        return std::unexpected(ErrorCode::not_usable);

    const auto action = visit ? AnimalAction::visit : ignite ? AnimalAction::ignite : capture ? AnimalAction::capture :
                        repair ? AnimalAction::repair :
                        cat ? AnimalAction::cat :
                        gear && !shear && (!offspring || animal->kind == EntityKind::armor_stand) ? AnimalAction::equipped :
                        name ? AnimalAction::name :
                        offspring ? AnimalAction::offspring :
                        shear ? AnimalAction::shear : dye ? AnimalAction::dye :
                        milk ? AnimalAction::milk : AnimalAction::feed;
    return AnimalContact{*animal, *inv, eye, slot, action};
}

Plan plan(RuleContext& ctx, const contracts::PlayerVisit& c, const AvatarPoses* poses) {
    if (c.hand > 1 || !c.target.value || c.player == contracts::PlayerKey{} ||
        ctx.bundle().rules->id != contracts::portal_rules) return std::unexpected(ErrorCode::invalid_argument);
    const auto contact = animal_contact(ctx, c, poses, AnimalAction::visit);
    if (!contact) return std::unexpected(contact.error());
    return detail::plan_visit(ctx, c);
}

Plan plan(RuleContext& ctx, const contracts::PlayerIgniteCreeper& c, const AvatarPoses* poses,
          std::uint64_t admission) {
    const auto contact = animal_contact(ctx, c, poses, AnimalAction::ignite);
    if (!contact) return std::unexpected(contact.error());
    const auto slot = contact->slot;
    const auto& held = contact->inventory.slots[slot];
    const auto charge = held.item == items::fire_charge;
    const auto creative = contact->inventory.avatar->game_mode == 1;
    auto next = held;
    if (!creative) {
        if (charge) {
            if (!--next.count) next = {};
        } else {
            const auto stream = Rng::derive_seed({ctx.now(), admission, c.player.hi, c.player.lo, c.target.value, c.hand});
            if (!spares_durability(held, ctx.data(), stream)) item_wear::one(next);
        }
    }
    return [&ctx, c, slot, next, charge] {
        namespace event = contracts::creeper_event;
        auto& entity = *ctx.entity(c.target);
        entity.creeper().ignited = true;
        const auto feet = entity.position;
        // Tool use is audible to observers on every successful interaction,
        // including repeated uses on an already ignited or silent body.
        const auto pitch = ctx.random_draws([](auto& r) { return .8f + .4f * r.next_float(); });
        const auto detail_bits = std::bit_cast<std::uint32_t>(pitch) |
                                 (c.hand ? event::offhand : 0) | (!charge && next.empty() ? event::broken : 0);
        ctx.record(contracts::TraceKind::creeper_igniter, block_of(feet), c.target.value, c.player.hi, c.player.lo);
        ctx.record(contracts::TraceKind::creeper_fuse, block_of(feet), c.target.value, detail_bits,
                   event::payload(charge ? event::Action::charge : event::Action::flint, feet));
        auto& inv = ctx.player(c.player);
        if (inv.slots[slot] != next) {
            detail::criteria::worn(ctx, c.player, inv.slots[slot], next);
            inv.slots[slot] = next;
            detail::record_slot(ctx, inv, slot);
        }
    };
}

Plan feed_animal(RuleContext&, contracts::PlayerKey, const AnimalContact&);

Plan plan(RuleContext& ctx, const contracts::PlayerUseAnimal& c, const AvatarPoses* poses, std::uint64_t admission) {
    if (c.knot) return detail::leads::knot(ctx, c);
    const auto requested = c.inspect_hand ? AnimalAction::inspect_hand : AnimalAction::milk;
    auto contact = animal_contact(ctx, c, poses, requested);
    if (!contact) return std::unexpected(contact.error());
    if (contact->target.kind == EntityKind::interaction) {
        if (c.hit_height || !c.inspect_hand || contact->inventory.avatar->sleeping_at || contact->inventory.avatar->awaiting_credits)
            return std::unexpected(ErrorCode::not_usable);
        return [&ctx,c] {
            auto* actor = ctx.entity(c.target);
            auto& d = actor->exhibit().object;
            d.use = {c.player,static_cast<std::int64_t>(ctx.now())};
            if (d.flags & contracts::Exhibit::response)
                ctx.record(TraceKind::interact_use,contracts::block_of(actor->position),actor->id.value,c.player.hi,c.player.lo);
        };
    }
    if (contact->target.hanging()) {
        const auto& d = contact->target.wall().object;
        if (contact->target.kind == EntityKind::painting || d.fixed ||
            (d.item.empty() && contact->inventory.slots[contact->slot].empty()))
            return std::unexpected(ErrorCode::not_usable);
        return [&ctx,c,slot = contact->slot,creative = contact->inventory.avatar->game_mode == 1] {
            detail::walls::use(ctx,c.target,c.player,slot,creative);
        };
    }
    if (contact->lead) return std::move(*contact->lead);
    if ((c.hit_height && contact->target.kind != EntityKind::armor_stand) ||
        (c.sneaking && contact->target.kind != EntityKind::armor_stand &&
         ctx.bundle().protocol != 772 && !detail::mounts::rideable(contact->target.kind)))
        return std::unexpected(ErrorCode::not_usable);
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
    if (contact->action == AnimalAction::equipped) {
        if (wild_kind(contact->target.kind))
            return detail::care::interact(ctx, c, contact->target, slot, held, creative, eye, admission);
        if (detail::mounts::rideable(contact->target.kind) || contact->target.kind == EntityKind::hoglin)
            return detail::mounts::use(ctx, c, contact->target, slot, held, creative);
        if (contact->target.kind == EntityKind::allay || contact->target.kind == EntityKind::piglin)
            return detail::gifts::exchange(ctx, c, contact->target, slot, held, creative);
        if (contact->target.kind == EntityKind::armor_stand && c.hit_height)
            return detail::stand::exchange(ctx, c.player, contact->target, slot, held, creative, *c.hit_height);
        return std::unexpected(ErrorCode::not_usable);
    }
    if (contact->action == AnimalAction::cat)
        return detail::care_for_cat(ctx, c.player, contact->target, slot, held, creative);
    if (contact->action == AnimalAction::repair) {
        return [&ctx, actor = c.player, id = c.target, slot, creative] {
            auto& golem = *ctx.entity(id);
            auto& mob = golem.mob();
            mob.health = std::min(golem.maximum_health(), mob.health + 25.f);
            if (!mob.silent) {
                auto random = detail::own_random(golem);
                const auto first = random.next_float();
                const auto pitch = 1.f + (first - random.next_float()) * .2f;
                detail::keep_random(golem, random);
                detail::projectile_sound(ctx, TraceKind::iron_golem_repair, id, golem.position, pitch);
            }
            if (creative) return;
            auto& inventory = ctx.player(actor);
            auto& stack = inventory.slots[slot];
            if (!--stack.count) stack = {};
            detail::record_slot(ctx, inventory, slot);
        };
    }
    if (contact->action == AnimalAction::capture)
        return detail::plan_capture(ctx, {c.player, slot, !creative, eye, admission}, contact->target);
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
        // A shorn adult still answers a player holding shears. Leave
        // the tool and the sheep alone (progress/interaction_items).
        const auto& target = contact->target;
        if (target.kind == EntityKind::sheep && target.animal().sheared && target.animal().timers.age >= 0 &&
            held.count == 1 && item_wear::fits(held, ctx.bundle().protocol))
            return [] {};
        const auto cut = detail::plan_shearing(ctx, contact->target, held);
        if (!cut) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, actor = c.player, cut = *cut, creative, slot] {
            detail::shear(ctx, cut, actor);
            if (creative) return;
            auto& inventory = ctx.player(actor);
            // Shearing a sheep counts a broken pair, but no item use.
            if (detail::criteria::wear_slot(ctx, inventory, slot) && inventory.slots[slot].empty())
                statistics::item(ctx, inventory, statistics::broken, items::shears);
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
        if (auto ok = check_point(ctx, at); !ok) return std::unexpected(ok.error());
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

std::string_view opened_statistic(BlockState block) {
    if (is_crafting_table(block)) return "minecraft:interact_with_crafting_table";
    if (is_stonecutter(block)) return "minecraft:interact_with_stonecutter";
    if (is_smithing_table(block)) return "minecraft:interact_with_smithing_table";
    if (is_grindstone(block)) return "minecraft:interact_with_grindstone";
    if (is_loom(block)) return "minecraft:interact_with_loom";
    if (is_anvil(block)) return "minecraft:interact_with_anvil";
    if (is_cartography_table(block)) return "minecraft:interact_with_cartography_table";
    switch (block.type()) {
    case BlockType::chest: return block.variant() == 1 ? "minecraft:trigger_trapped_chest" : "minecraft:open_chest";
    case BlockType::ender_chest: return "minecraft:open_enderchest";
    case BlockType::barrel: return "minecraft:open_barrel";
    case BlockType::shulker_box: return "minecraft:open_shulker_box";
    case BlockType::hopper: return "minecraft:inspect_hopper";
    case BlockType::dispenser: return block.variant() == 1 ? "minecraft:inspect_dropper" : "minecraft:inspect_dispenser";
    case BlockType::furnace: {
        constexpr std::string_view machines[]{"minecraft:interact_with_furnace", "minecraft:interact_with_smoker",
                                              "minecraft:interact_with_blast_furnace"};
        return machines[block.variant() % 3];
    }
    case BlockType::brewing_stand: return "minecraft:interact_with_brewingstand";
    case BlockType::beacon: return "minecraft:interact_with_beacon";
    case BlockType::lectern: return "minecraft:interact_with_lectern";
    default: return {};
    }
}

void opened_menu(RuleContext& ctx, const contracts::PlayerUse& c) {
    detail::end_drag(ctx, c.player);
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        detail::nether::guard(ctx, c.player, ctx.block(c.pos), true);
        const auto statistic = opened_statistic(ctx.block(c.pos));
        if (!statistic.empty()) statistics::award(ctx, ctx.player(c.player), statistic);
    }
    ctx.record(TraceKind::container_opened, c.pos, c.player.hi, c.player.lo);
}

Plan plan_use(RuleContext& ctx, const contracts::PlayerUse& c, const AvatarPoses* poses, std::uint64_t admission) {
    if (c.slot < contracts::hotbar_first || c.slot >= contracts::player_slots) return std::unexpected(ErrorCode::invalid_slot);
    if (auto ok = check_loaded(ctx, c.pos); !ok) return std::unexpected(ok.error());
    const auto* inventory = ctx.peek_player(c.player);
    const auto held = inventory ? inventory->slots[c.slot] : ItemStack{};
    const bool off_hand = c.slot == contracts::offhand_slot;
    const bool holding = !held.empty() || (inventory && !inventory->slots[contracts::offhand_slot].empty());
    const auto clicked = ctx.block(c.pos);
    const bool live = ctx.bundle().rules->id == contracts::portal_rules && inventory && inventory->avatar;
    const auto item_allowed = [&] {
        return !c.cooling && (!inventory || !inventory->avatar || inventory->avatar->game_mode != 2 ||
            adventure::can_place_on(ctx.bundle(), held, clicked, ctx.data()));
    };
    if (live && !c.restricted() && held.item == items::filled_map && !held.empty() &&
        !c.cooling && item_allowed() && detail::banner_block(clicked)) {
        const auto* data = ctx.data();
        if (!data || !data->int_component) return std::unexpected(ErrorCode::not_usable);
        const auto id = data->int_component(held.components, "map_id");
        const auto* map = id ? ctx.peek_map(*id) : nullptr;
        const auto banner = detail::map_banner(ctx, c.pos);
        if (!map || map->dimension != ctx.dimension() || !banner || !detail::can_pin(*map, *banner))
            return std::unexpected(ErrorCode::not_usable);
        return [&ctx, number = *id, flag = *banner, player = c.player] {
            if (auto* target = ctx.map(number)) {
                detail::pin_banner(*target, flag);
                statistics::item(ctx, ctx.player(player), statistics::used, items::filled_map);
            }
        };
    }
    if (c.brush_only) {
        if (!live || !item_allowed()) return std::unexpected(ErrorCode::not_usable);
        return detail::archaeology::stroke(ctx, c, *inventory, clicked);
    }
    if (live && c.survival && !c.restricted() && held.item == items::brush && !clicked.is_air() &&
        (c.sneaking || !answers_click(clicked))) {
        if (!(c.reach & 1) || !item_allowed() || !detail::cake::active(ctx, c, *inventory))
            return std::unexpected(ErrorCode::not_usable);
        // progress/event_facts records one block use on ordinary sand too.
        // The use counter was measured on a suspicious block.
        return [&ctx, player = c.player, clicked] {
            if (brushable(clicked)) statistics::item(ctx, ctx.player(player), statistics::used, items::brush);
        };
    }
    if (live && !c.restricted() && !c.cooling)
        if (auto plan = detail::leads::fence(ctx, c, clicked)) return std::move(*plan);
    if (c.trial_egg_only || c.vault_key_only || (live && !c.restricted() && !c.sneaking && !held.empty() &&
        trial_cell::block(clicked))) {
        const auto kind = trial_cell::read(clicked);
        const bool egg = kind.kind == trial_cell::Kind::spawner && spawn_egg_kind(held.item).has_value();
        const bool key = kind.kind == trial_cell::Kind::vault && kind.phase == trial_cell::Phase::active;
        if (!live || (c.trial_egg_only && !egg) || (c.vault_key_only && !key))
            return std::unexpected(ErrorCode::not_usable);
        if (egg || key) {
            if (egg && !item_allowed()) return std::unexpected(ErrorCode::not_usable);
            return detail::trial_rules::interact(ctx, c, *inventory, clicked);
        }
    }
    if (c.cart_only) {
        if (!live || !item_allowed()) return std::unexpected(ErrorCode::not_usable);
        return detail::cart::place(ctx, c, held);
    }
    if (c.sign_only || (!c.restricted() && live && is_sign(clicked))) {
        if (!live || inventory->avatar->held > 8) return std::unexpected(ErrorCode::not_usable);
        const bool secondary = c.sneaking &&
            (holding || !inventory->slots[contracts::hotbar_first + inventory->avatar->held].empty());
        if (live && is_sign(clicked) && !secondary && !detail::signs::extend(clicked, c.face, held))
            return detail::signs::interact(ctx, c, *inventory, clicked);
        if (c.sign_only) return std::unexpected(ErrorCode::not_usable);
    }
    if (c.scaffold_only) {
        if (!live || !item_allowed() || (!scaffold::present(clicked) && !frozen_plain_surface(clicked)))
            return std::unexpected(ErrorCode::not_usable);
        return scaffold::place(ctx, c, *inventory, clicked);
    }
    if (c.decorated_pot_only) {
        if (!live || c.tripwire_only || c.launch_only || c.flower_pot_only || c.jukebox_only)
            return std::unexpected(ErrorCode::not_usable);
        if (auto action = detail::pottery::interact(ctx, c, *inventory, clicked)) return std::move(*action);
        return std::unexpected(ErrorCode::not_usable);
    }
    if ((!c.restricted() || c.ring_bell_only) && live && !off_hand && !(c.sneaking && holding) &&
        bell::strikeable(clicked, c.face, c.cursor_y)) {
        if (!(c.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
        if (!detail::cake::active(ctx, c, *inventory)) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, pos = c.pos, face = c.face, actor = c.player] {
            bell::ring(ctx, pos, face, actor);
            statistics::award(ctx, ctx.player(actor), "minecraft:bell_ring");
        };
    }
    if (c.ring_bell_only) return std::unexpected(ErrorCode::not_usable);
    if (c.cook_only || !c.restricted()) {
        if (live && item_allowed() && is_campfire(clicked))
            if (auto action = detail::camp::interact(ctx, c, *inventory, clicked)) return std::move(*action);
        if (c.cook_only) return std::unexpected(ErrorCode::not_usable);
    }
    if (c.tripwire_only || c.sponge_only || c.mount_bell_only || c.place_campfire_only ||
        c.place_sign_only || c.place_item) {
        if (!live || c.launch_only || c.flower_pot_only || c.jukebox_only || !item_allowed() ||
            !frozen_plain_surface(clicked) || held.empty() || detail::has_block_payload(held.components))
            return std::unexpected(ErrorCode::not_usable);
        if (c.place_item && (held.item != c.place_item || !plain_placement_item(c.place_item)))
            return std::unexpected(ErrorCode::not_usable);
        if (c.place_sign_only && !sign_item(held.item)) return std::unexpected(ErrorCode::not_usable);
        if (c.place_campfire_only && held.item != items::campfire && held.item != items::soul_campfire)
            return std::unexpected(ErrorCode::not_usable);
        if (c.mount_bell_only && held.item != items::bell) return std::unexpected(ErrorCode::not_usable);
        if (c.tripwire_only && held.item != items::string && held.item != items::tripwire_hook)
            return std::unexpected(ErrorCode::not_usable);
        if (c.sponge_only && held.item != items::sponge && held.item != items::wet_sponge)
            return std::unexpected(ErrorCode::not_usable);
        const auto target = c.pos.relative(c.face);
        if (auto ok = check_loaded(ctx, target); !ok) return std::unexpected(ok.error());
        if (!(c.place_item == items::turtle_egg && !c.sneaking && detail::nests::stack(clicked)) &&
            !plain_placement_destination(c.place_item, ctx.block(target)))
            return std::unexpected(ErrorCode::occupied);
        const auto block = detail::building_block(ctx, held.item);
        if (!block) return std::unexpected(ErrorCode::unsupported);
        return plan_building(ctx, c, held, clicked, *block);
    }
    if (c.flower_pot_only) {
        if (c.launch_only || c.jukebox_only || !live) return std::unexpected(ErrorCode::not_usable);
        if (auto action = detail::flower_pot_use(ctx, c, *inventory, clicked, poses, admission)) return std::move(*action);
        return std::unexpected(ErrorCode::not_usable);
    }
    if (c.jukebox_only) {
        if (c.launch_only || !live) return std::unexpected(ErrorCode::not_usable);
        const auto full = jukebox_record(clicked);
        if (full && (*full || !c.cooling))
            if (auto action = detail::music::interact(ctx, c, *inventory, clicked)) return std::move(*action);
        return std::unexpected(ErrorCode::not_usable);
    }
    if (c.launch_only) {
        // Earlier commands can replace the held stack or the target.
        // A stale launch must not become a placement or a block action.
        if (!live || held.empty() || held.item != items::firework_rocket ||
            !frozen_plain_surface(clicked) || !item_allowed()) return std::unexpected(ErrorCode::not_usable);
        return detail::plan_rocket(ctx, c);
    }
    if (live && clicked.is(BlockType::other)) {
        if (auto action = detail::pottery::interact(ctx, c, *inventory, clicked)) return std::move(*action);
        if (auto action = detail::flower_pot_use(ctx, c, *inventory, clicked, poses, admission)) return std::move(*action);
        // A disc goes in under every player's hand, in adventure mode too.
        if (auto full = jukebox_record(clicked); full && (*full || !c.cooling))
            if (auto action = detail::music::interact(ctx, c, *inventory, clicked)) return std::move(*action);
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
        if (!charge) {
            detail::criteria::wear_slot(ctx, inv, c.slot);
            return;
        }
        if (--slot.count == 0) slot = {};
        detail::record_slot(ctx, inv, c.slot);
    };
    std::optional<bool> fire_item;
    if (!held.empty()) fire_item = detail::fire_item(held.item);
    if (live && !c.sneaking && held.item == items::shears && detail::full_hive(clicked))
        return detail::plan_shear_hive(ctx, c, *inventory);
    // A non-sneaking player can use shears with either hand. Older histories
    // only activate the block with the main hand.
    if (!c.sneaking && (!off_hand || contracts::has_player_rules(ctx.bundle().rules->id)) &&
        held.item == items::shears && (detail::shears_carve(clicked) || detail::full_hive(clicked)))
        return [&ctx, c, clicked] {
            if (detail::shears_carve(clicked)) {
                detail::carve_pumpkin(ctx, c.pos, c.face, c.horizontal);
                vibration::block(ctx, vibration::Event::shear, c.pos, c.player);
                if (c.survival) statistics::item(ctx, ctx.player(c.player), statistics::used, items::shears);
            } else detail::harvest_hive(ctx, c.pos);
            if (!c.survival || c.spared) return;
            auto& inv = ctx.player(c.player);
            auto& slot = inv.slots[c.slot];
            if (c.wear_stream && spares_durability(slot, ctx.data(), *c.wear_stream)) return;
            if (detail::criteria::wear_slot(ctx, inv, c.slot) && slot.empty())
                statistics::item(ctx, inv, statistics::broken, items::shears);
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
                at.y += player::tall(pose == 3 ? 0.4f : pose == 5 ? 1.27f : 1.62f, pose);
                at.y -= 0.3f;
                if (auto ok = check_point(ctx, at); !ok) return std::unexpected(ok.error());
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
                using enum contracts::VesselUse;
                const std::string_view done = event.action == pour_water ? "minecraft:fill_cauldron" :
                                              event.action == fill_bottle ? "minecraft:use_cauldron" :
                                              event.action == wash_dye ? "minecraft:clean_armor" :
                                              event.action == wash_banner ? "minecraft:clean_banner" :
                                              event.action == wash_box ? "minecraft:clean_shulker_box" : "";
                if (!done.empty()) statistics::award(ctx, ctx.player(c.player), done);
                if (event.action == fill_bottle || event.action == take_water || event.action == take_lava || event.action == take_snow)
                    vibration::block(ctx, vibration::Event::fluid_pickup, c.pos);
                if (event.action == empty_bottle || event.action == pour_water || event.action == pour_lava || event.action == pour_snow)
                    vibration::block(ctx, vibration::Event::fluid_place, c.pos);
            };
        }
    }
    if (!c.sneaking && live && !held.empty() && held.item == items::glass_bottle && detail::full_hive(clicked)) {
        if (!(c.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
        if (!poses) return std::unexpected(ErrorCode::not_usable);
        const auto pose = poses->get(c.player).pose.id();
        auto eye = inventory->avatar->position;
        eye.y += player::tall(pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f, pose);
        return detail::plan_collection(ctx, {c.player, c.slot, c.survival, eye, admission}, c.pos,
                                       contracts::ContainerUse::bottle_honey, {items::honey_bottle, 1});
    }
    if (!c.sneaking && (!off_hand || live) && fire_item && detail::is_tnt(clicked))
        return [&ctx, c, spend_fire_item, charge = *fire_item] {
            if (detail::prime_used(ctx, c.pos, {c.player.hi, c.player.lo})) spend_fire_item(charge);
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
                return [&ctx, c, held, clicked] {
                    detail::compost(ctx, c.pos, held);
                    if (ctx.block(c.pos) != clicked) vibration::block(ctx, vibration::Event::block_change, c.pos, c.player);
                    if (!c.survival) return;
                    auto& inv = ctx.player(c.player);
                    auto& slot = inv.slots[c.slot];
                    if (--slot.count == 0) slot = {};
                    detail::record_slot(ctx, inv, c.slot);
                };
            }
        }
        if (is_opening(clicked.type()) && opens_by_hand(clicked))
            return [&ctx, c, clicked] { detail::use_opening(ctx, c.pos, clicked, c.horizontal, c.player); };
        const bool adventure = live && inventory->avatar->game_mode == 2;
        if (live)
            if (auto picked = detail::clicks::pick(ctx, c, held, clicked)) return std::move(*picked);
        if (live && !c.survival && !c.barred && detail::clicks::test_window(clicked)) return [] {};
        const bool changes = !(adventure && detail::clicks::sealed(clicked)) && !(live && detail::clicks::tops_note_block(c, held, clicked));
        if ((usable(clicked) && changes) || (detail::growth::live(ctx) && detail::growth::dragon_egg(clicked))) return use_block(ctx, contracts::UseBlock{c.pos}, c.player);
        // A chiseled bookshelf's front: a book into the slot clicked, or its
        // book out; another item does nothing at an empty slot. Elsewhere the
        // held item has its own use (client/bookshelf).
        if (clicked.is(BlockType::chiseled_bookshelf)) {
            const auto slot = detail::bookshelf_slot_at(clicked, c.face, c.cursor_x, c.cursor_y, c.cursor_z);
            const auto* be = ctx.peek_block_entity(c.pos);
            const bool full = slot && be && be->slots.size() == 6 && !be->slots[*slot].empty();
            if (slot && (full || (!held.empty() && detail::is_bookshelf_book(ctx, held.item))))
                return [&ctx, c, slot] { (void)detail::use_bookshelf(ctx, ctx.player(c.player), c.pos, *slot, c.slot, c.survival); };
            if (live && slot && !held.empty()) return [] {};
        }
        // A light block answers the click itself: an operator in creative mode
        // turns its level up by one, from 15 to 0. For others nothing happens
        // and nothing is placed.
        if (live && detail::growth::name_of(clicked) == "light") {
            if (c.survival || c.barred) return std::unexpected(ErrorCode::not_usable);
            if (!(c.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
            const auto lit = (std::stoi(detail::growth::value_of(clicked, "level")) + 1) % 16;
            return [&ctx, at = c.pos, next = detail::growth::with(clicked, "level", std::to_string(lit))] { set_block(ctx, at, next); };
        }
        const auto reveal = [&ctx, player = c.player](BlockPos part) {
            const auto* box = ctx.peek_block_entity(part);
            if (!box || !box->loot) return;
            const std::string table(box->loot.id());
            detail::open_bonus(ctx, part);
            ctx.credit(player, {.trigger = "minecraft:player_generates_container_loot", .at = part, .id = table});
        };
        // A shulker box opens when its lid can rise (client/shulker).
        if (clicked.is(BlockType::shulker_box)) {
            if (!detail::lid_can_rise(ctx, c.pos, clicked)) return [] {};
            return [&ctx, c, reveal] {
                reveal(c.pos);
                detail::start_viewing(ctx, ctx.player(c.player), c.pos);
                opened_menu(ctx, c);
            };
        }
        if (is_container(clicked.type()) && !clicked.is(BlockType::chiseled_bookshelf)) {
            // A chest under a solid block does not open.
            for (const auto part : detail::container_parts(ctx, c.pos))
                if (ctx.block(part).is(BlockType::chest) && detail::is_conductor(ctx.block(part.relative(Direction::up))))
                    return std::unexpected(ErrorCode::not_usable);
            // A chest counts its viewers.
            return [&ctx, c, clicked, reveal] {
                for (const auto part : detail::container_parts(ctx, c.pos)) reveal(part);
                if (detail::counts_viewers(clicked)) detail::start_viewing(ctx, ctx.player(c.player), c.pos);
                opened_menu(ctx, c);
            };
        }
        // An ender chest opens the player's ender inventory, but not under a
        // conductor (client/enderchest).
        if (clicked.is(BlockType::ender_chest)) {
            if (detail::is_conductor(ctx.block(c.pos.relative(Direction::up)))) return [] {};
            return [&ctx, c] {
                detail::start_viewing(ctx, ctx.player(c.player), c.pos);
                opened_menu(ctx, c);
            };
        }
        // A beacon opens its window (client/beacon).
        if (clicked.is(BlockType::beacon)) return [&ctx, c] { opened_menu(ctx, c); };
        if (is_crafting_table(clicked) || is_stonecutter(clicked) || is_smithing_table(clicked) || is_grindstone(clicked) || is_loom(clicked)
            || is_anvil(clicked) || is_enchanting_table(clicked) || is_cartography_table(clicked))
            return [&ctx, c] { opened_menu(ctx, c); };
        // A lectern with a book opens its window; one without takes a book
        // (the item tag lectern_books; used up outside creative mode), and
        // another item does nothing.
        if (clicked.is(BlockType::lectern)) {
            if (clicked.extra() != 0) return [&ctx, c] { opened_menu(ctx, c); };
            if (detail::lectern_takes(ctx, held))
                return [&ctx, c, held, clicked] {
                    detail::put_lectern_book(ctx, c.pos, held);
                    vibration::block(ctx, vibration::Event::block_change, c.pos, c.player);
                    detail::play_block_sound(ctx, c.pos, contracts::SoundEvent::book_put, clicked);
                    if (!c.survival) return;
                    auto& inv = ctx.player(c.player);
                    auto& slot = inv.slots[c.slot];
                    if (--slot.count == 0) slot = {};
                    detail::record_slot(ctx, inv, c.slot);
                };
            if (live && !held.empty()) return [] {};
        }
    }
    // Chests, levers, hives and other block responses precede this
    // check. Item actions such as hoeing and placement need a ready hand.
    // Block interactions above remain available in adventure. Applying
    // the item to the block is a separate action with its own permissions.
    if (!item_allowed()) return std::unexpected(ErrorCode::not_usable);
    if (live) {
        if (!held.empty() && held.item == items::scaffolding) return scaffold::place(ctx, c, *inventory, clicked);
        if (poses && inventory->avatar) {
            const auto pose = poses->get(c.player).pose.id();
            auto eyes = inventory->avatar->position;
            eyes.y += player::tall(pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f, pose);
            if (auto locked = detail::clicks::lock_compass(ctx, c, held, clicked, eyes, admission)) return std::move(*locked);
        }
        if (!held.empty() && held.item == items::end_crystal) return detail::plan_end_crystal(ctx, c, clicked);
        if (!held.empty() && held.item == items::armor_stand) return detail::stand::place(ctx, c, clicked);
        if (!held.empty() && spawn_egg_kind(held.item)) return detail::plan_spawn_egg(ctx, c, clicked);
        if (!held.empty() && held.item == items::firework_rocket) return detail::plan_rocket(ctx, c);
        if (!held.empty() && held.item == items::powder_snow_bucket) return detail::plan_powder_snow(ctx, c, clicked);
        if (auto change = detail::block_tool(ctx, c, *inventory, clicked)) {
            if (!(c.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
            return [&ctx, c, action = *change] { detail::use_block_tool(ctx, c, action); };
        }
    }
    // Shears do nothing else to a block (shears_use).
    if (held.item == items::shears) {
        if (live)
            if (auto trimmed = detail::clicks::trim(ctx, c, clicked)) return std::move(*trimmed);
        return [] {};
    }
    if (fire_item) {
        if ((c.reach & 3) == 0) return std::unexpected(ErrorCode::out_of_reach);
        return [&ctx, c, spend_fire_item, charge = *fire_item] {
            if (!detail::light_with(ctx, c.pos, c.face, charge, c.player)) return;
            spend_fire_item(charge);
            if (charge || !c.survival) return;
            auto& inv = ctx.player(c.player);
            statistics::item(ctx, inv, statistics::used, items::flint_and_steel);
            if (inv.slots[c.slot].empty()) statistics::item(ctx, inv, statistics::broken, items::flint_and_steel);
        };
    }
    if (ctx.bundle().rules->id == contracts::portal_rules &&
        (held.item == items::painting || held.item == items::item_frame || held.item == items::glow_item_frame)) {
        if (!(c.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
        const auto actor = detail::walls::placement(ctx,c.pos.relative(c.face),c.face,held);
        if (!actor) return std::unexpected(ErrorCode::not_usable);
        return [&ctx,c,actor = *actor] {
            detail::walls::place(ctx,actor);
            vibration::player_event(ctx, vibration::Event::entity_place, actor.actor.position, c.player);
            if (!c.survival) return;
            auto& inv = ctx.player(c.player);
            if (inv.slots[c.slot].item == items::item_frame)
                statistics::item(ctx, inv, statistics::used, items::item_frame);
            if (!--inv.slots[c.slot].count) inv.slots[c.slot] = {};
            detail::record_slot(ctx,inv,c.slot);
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
            if (!detail::use_bone_meal(ctx, c.pos, c.face)) return;
            vibration::block(ctx, vibration::Event::item_interact_finish, c.pos, c.player);
            if (c.survival) statistics::item(ctx, ctx.player(c.player), statistics::used, items::bone_meal);
            if (detail::growth::live(ctx)) ctx.record(TraceKind::level_event, c.pos, 1505, 15);
            if (!c.survival) return;
            auto& inv = ctx.player(c.player);
            auto& slot = inv.slots[c.slot];
            if (--slot.count == 0) slot = {};
            detail::record_slot(ctx, inv, c.slot);
        };
    }
    auto state = held.empty() ? std::nullopt : detail::placed_by(held.item, c);
    if (!state && held.item == items::tnt) state = detail::tnt_block(ctx);
    const bool current = ctx.bundle().rules->id == contracts::portal_rules;
    const bool container = state && is_container(state->type());
    if (current && !container && detail::has_block_payload(held.components)) return std::unexpected(ErrorCode::unsupported);
    if (!state && !held.empty())
        if (const auto building = detail::building_block(ctx, held.item)) {
            auto put = plan_building(ctx, c, held, clicked, *building);
            // Under a sneaking player's click a redstone ore lights up when a
            // block is placed; for other clicks see plan(PlayerUse).
            if (put && detail::growth::live(ctx) && c.sneaking && detail::is_dark_ore(clicked))
                return [&ctx, at = c.pos, clicked, put = std::move(*put)] {
                    detail::light_ore(ctx, at, clicked);
                    put();
                };
            return put;
        }
    if (!state) return std::unexpected(ErrorCode::not_usable);
    // A single snow layer is replaced as air is (place_snow).
    const auto replaced = [&](BlockState s) { return goes_into(ctx, s, held.item) || detail::single_snow_layer(s); };
    const bool replace = replaced(clicked);
    const auto target = replace ? c.pos : c.pos.relative(c.face);
    const std::uint8_t bit = replace ? 1 : 2;
    if ((c.reach & bit) == 0) return std::unexpected(ErrorCode::out_of_reach);
    if (detail::has_collision(*state) && (c.free & bit) == 0) return std::unexpected(ErrorCode::occupied);
    if (auto ok = check_loaded(ctx, target); !ok) return std::unexpected(ok.error());
    if (!replaced(ctx.block(target))) return std::unexpected(ErrorCode::occupied);
    // The placed block must be able to stand where it goes.
    if (current && (state->is(BlockType::lever) || state->is(BlockType::button) || state->is(BlockType::redstone_torch) ||
                    state->is(BlockType::redstone_wall_torch))) {
        state = detail::block_items::mounted(ctx, *state, c, target);
        if (!state) return std::unexpected(ErrorCode::unsupported);
    } else if ((state->is(BlockType::lever) || state->is(BlockType::button)) && (replace || !detail::face_sturdy(ctx, clicked, c.face)))
        return std::unexpected(ErrorCode::unsupported);
    if (!detail::can_survive(ctx, target, *state)) return std::unexpected(ErrorCode::unsupported);
    // A door needs room for its upper half.
    const auto above = target.relative(Direction::up);
    if (state->is(BlockType::door) && (!in_world(ctx.world(), above) || !goes_into(ctx, ctx.block(above), held.item)))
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
    if (detail::growth::live(ctx) && detail::block_items::in_water(ctx.block(target)))
        if (const auto wet = detail::with_water(*state, true)) state = *wet;
    const auto oriented = *state;
    if (current && !held.components.empty()) {
        state = detail::item_placement(ctx, *state, held.components);
        if (!state) return std::unexpected(ErrorCode::unsupported);
    }
    if (detail::body_in_way(ctx, target, *state)) return std::unexpected(ErrorCode::occupied);
    if (current && has_block_entity(state->type()) && !ctx.available_block_entity_order())
        return std::unexpected(ErrorCode::counter_overflow);
    std::optional<detail::ContainerContents> box;
    if (container && (current || state->is(BlockType::shulker_box)) && !held.components.empty()) {
        box = detail::prepare_container(ctx, held, *state);
        // Historical replays without a codec placed the empty block
        // without issuing an extra comparator update.
        if (!box && current) return std::unexpected(ErrorCode::unsupported);
    }
    // The initial neighbor check precedes the item's chest type and hopper
    // enable flag (clicking_contents). Leave a changed shape or a replacement alone.
    auto first = *state;
    if (held.item == items::chest && oriented.level() == static_cast<std::uint8_t>(blocks::ChestType::single))
        first = first.with_level(oriented.level());
    if (held.item == items::hopper) first = first.with_flag(oriented.flag());
    return [&ctx, target, first, s = *state, c, held, box = std::move(box)] {
        // In survival the item is used up.
        if (c.survival) {
            auto& inv = ctx.player(c.player);
            auto& slot = inv.slots[c.slot];
            if (--slot.count == 0) slot = {};
            detail::record_slot(ctx, inv, c.slot);
        }
        if (s.is(BlockType::door)) clear_upper(ctx, target.relative(Direction::up));
        detail::place_by_player(ctx, target, first, c.player);
        if (first != s && ctx.block(target) == first) detail::set_block_quiet(ctx, target, s);
        detail::play_block_sound(ctx, target, contracts::SoundEvent::block_placed, s, 1.0f, c.player);
        if (!vibration::dampens(s)) vibration::block(ctx, vibration::Event::block_place, target, c.player);
        if (ctx.bundle().rules->id == contracts::portal_rules)
            statistics::item(ctx, ctx.player(c.player), statistics::used, held.item);
        ctx.credit(c.player, {.trigger = "minecraft:placed_block", .at = target, .stack = held,
                              .block_state = ctx.block(target).raw()});
        if (box) detail::fill_container(ctx, target, *box);
        else if (!held.components.empty() && has_block_entity(s.type())) {
            if (detail::growth::live(ctx)) detail::keep_components(ctx.block_entity(target), held.components);
            else if (s.is(BlockType::beacon))
                if (auto* be = ctx.block_entity(target)) be->components = held.components;
        }
        // A door's upper half follows its lower half.
        if (s.is(BlockType::door)) set_block(ctx, target.relative(Direction::up), s.with_level(static_cast<std::uint8_t>(s.level() | 1)));
        // A diode placed with its input on starts after one tick.
        const auto placed = ctx.block(target);
        if ((placed.is(BlockType::repeater) && detail::repeater_input(ctx, target, placed))
            || (placed.is(BlockType::comparator) && detail::comparator_output(ctx, target, placed) > 0))
            detail::schedule(ctx, TickList::block, target, placed.type(), 1, 0);
    };
}

Plan plan(RuleContext& ctx, const contracts::PlayerUse& c, const AvatarPoses* poses, std::uint64_t admission) {
    auto use = plan_use(ctx, c, poses, admission);
    // A click that is not a sneaking player's use of an item lights redstone
    // ore up, and the held item is still used.
    if (c.restricted() || !detail::growth::live(ctx) || !(c.reach & 1) || !check_loaded(ctx, c.pos)) return use;
    const auto* inventory = ctx.peek_player(c.player);
    const auto clicked = ctx.block(c.pos);
    if (!inventory || !inventory->avatar || inventory->avatar->held > 8 || inventory->avatar->game_mode == 3 ||
        !detail::is_dark_ore(clicked)) return use;
    if (c.sneaking && (!inventory->slots[contracts::hotbar_first + inventory->avatar->held].empty() ||
                       !inventory->slots[contracts::offhand_slot].empty())) return use;
    return [&ctx, at = c.pos, clicked, use = std::move(use)] {
        detail::light_ore(ctx, at, clicked);
        if (use) (*use)();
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
    if (!inv || !inv->avatar || !presence)
        return std::unexpected(ErrorCode::not_usable);
    const auto& a = *inv->avatar;
    if (a.living.dead || a.living.health <= 0 || a.awaiting_credits || a.sleeping_at || a.dimension != ctx.dimension() ||
        a.position != presence->position || a.held > 8 || a.held != presence->held)
        return std::unexpected(ErrorCode::not_usable);
    if (auto ok = check_point(ctx, a.position); !ok) return std::unexpected(ok.error());
    const auto stacks = static_cast<unsigned>((c.count + limit - 1) / limit);
    if (!ctx.final_ids() || !ctx.can_spawn_linked(stacks)) return std::unexpected(ErrorCode::not_usable);

    const auto pose = poses ? poses->get(c.player).pose.id() : ctx.player_pose(c.player);
    Vec3 origin = a.position;
    origin.y += player::tall(pose == 3 ? 0.4f : (pose == 5 || c.crouching) ? 1.27f : 1.62f, pose);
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
    if (c.guarded) {
        const auto* inv = ctx.peek_player(c.player);
        if (!inv || !inv->avatar || (c.read && !detail::still_holds(ctx, *c.read)) ||
            (!c.ender && (inv->avatar->living.dead || inv->avatar->awaiting_credits)))
            return std::unexpected(ErrorCode::not_usable);
    }
    if (c.ender) {
        const auto* inv = ctx.peek_player(c.player);
        if (ctx.bundle().rules->id != contracts::portal_rules || c.extra || !inv ||
            c.slot < contracts::ender_first || c.slot >= contracts::ender_first + contracts::ender_slots)
            return std::unexpected(ErrorCode::invalid_slot);
    } else if (c.extra) {
        const auto* inv = ctx.peek_player(c.player);
        if (ctx.bundle().rules->id != contracts::portal_rules || ctx.bundle().protocol != 772 ||
            !inv || !inv->avatar || !equipment::accepts_extra(c.slot, c.stack))
            return std::unexpected(ErrorCode::invalid_slot);
    } else if (c.slot > contracts::player_slots || (c.slot == contracts::player_slots && ctx.bundle().rules->id != contracts::portal_rules)) {
        return std::unexpected(ErrorCode::invalid_slot);
    }
    const bool clear = c.stack.count == 0;
    if (!clear && !item_wear::fits(c.stack, ctx.bundle().protocol))
        return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, c, clear] {
        auto& inv = ctx.player(c.player);
        if (c.ender) inv.ender[c.slot - contracts::ender_first] = clear ? ItemStack{} : c.stack;
        else if (c.extra) inv.extra_equipment[c.slot - contracts::extra_equipment_first] = c.stack;
        else (c.slot == contracts::player_slots ? inv.cursor : inv.slots[c.slot]) = clear ? ItemStack{} : c.stack;
        detail::record_slot(ctx, inv, c.slot);
        if (c.slot <= 4) detail::update_crafting(ctx, inv);
    };
}

void mining_statistics(RuleContext& ctx, const contracts::PlayerBreak& c, BlockState state, const ItemStack& tool) {
    if (!c.survival || ctx.bundle().rules->id != contracts::portal_rules) return;
    detail::nether::guard(ctx, c.player, state, false);
    const auto id = physics::registry_state_of(state);
    const auto block = id ? registry::block_of(*id) : std::nullopt;
    const auto name = block ? registry::game_name(*block) : std::string_view{};
    auto& inv = ctx.player(c.player);
    if (!name.empty() && harvests(state, tool, ctx.data()))
        statistics::count(ctx, inv, statistics::mined, std::string{"minecraft:"}.append(name));

    // The tool can complete a use even if it cannot harvest the block,
    // or if the durability roll saved it. Shears changed between releases.
    const bool sheared = tool.item == items::shears && (ctx.bundle().protocol == 772 ||
        name.ends_with("_leaves") || name.ends_with("_wool") || name == "cobweb" || name == "vine" ||
        name == "short_grass" || name == "fern" || name == "dead_bush" || name == "tripwire" ||
        name == "hanging_roots");
    if (sheared || equipment::weapon(tool.item)) statistics::item(ctx, inv, statistics::used, tool.item);
}

Plan plan(RuleContext& ctx, const contracts::PlayerBreak& c) {
    if (c.slot < contracts::hotbar_first || c.slot >= contracts::offhand_slot) return std::unexpected(ErrorCode::invalid_slot);
    if (auto ok = check_loaded(ctx, c.pos); !ok) return std::unexpected(ok.error());
    const auto s = ctx.block(c.pos);
    if (s.is_air() || s.is(BlockType::moving_piston) || s.is(BlockType::water) || is_lava(s)) return std::unexpected(ErrorCode::not_breakable);
    if (c.survival && ctx.bundle().rules->id == contracts::portal_rules &&
        (editor_cell::kind(s) != editor_cell::Kind::none || command_cell::mode(s)))
        return std::unexpected(ErrorCode::not_breakable);
    // The time spent was for the block that stood here when the tick began.
    if (c.survival && detail::growth::live(ctx) && hardness(s) != 0.0f)
        if (const auto* before = ctx.replaced().before(ctx.dimension(), c.pos); before && !same_block(*before, s))
            return std::unexpected(ErrorCode::not_breakable);
    const auto* inventory = ctx.peek_player(c.player);
    const auto tool = inventory ? inventory->slots[c.slot] : ItemStack{};
    if (inventory && inventory->avatar && inventory->avatar->game_mode == 2 &&
        !adventure::can_break(ctx.bundle(), tool, s, ctx.data()))
        return std::unexpected(ErrorCode::not_breakable);
    const bool pot = ctx.bundle().rules->id == contracts::portal_rules && is_decorated_pot(s);
    const auto broken = pot ? detail::pottery::struck(ctx, s, tool) : s;
    std::vector<ItemStack> pieces;
    if (pot) {
        const auto* be = ctx.peek_block_entity(c.pos);
        if (be && !be->pot_sherds) return std::unexpected(ErrorCode::unsupported);
        if (c.survival && ctx.game_rule("doTileDrops")) {
            pieces = detail::pottery::drops(ctx, c.pos, broken);
            if (pieces.empty()) return std::unexpected(ErrorCode::unsupported);
        }
        const auto count = detail::pottery::content_count(ctx, c.pos, be);
        const auto needed = static_cast<unsigned>(pieces.size()) + (count + 9u) / 10u;
        if (needed && (!ctx.final_ids() || !ctx.can_spawn_linked(needed)))
            return std::unexpected(ErrorCode::counter_overflow);
    }
    std::optional<detail::hives::Harvest> harvest;
    if (ctx.bundle().rules->id == contracts::portal_rules && hive_block(s)) {
        const auto plan = detail::hives::prepare_break(ctx,c,s,tool);
        if (!plan) return std::unexpected(plan.error());
        harvest = *plan;
    }
    return [&ctx, c, s, tool, pot, broken, harvest, pieces = std::move(pieces)] {
        // A piston head takes its base along: a creative player's base goes
        // first and drops nothing; in survival the base breaks with its drop.
        const auto base_pos = c.pos.relative(contracts::opposite(s.facing()));
        const bool head_with_base = s.is(BlockType::piston_head) && detail::head_has_base(ctx, c.pos, s);
        if (head_with_base && !c.survival) set_block(ctx, base_pos, blocks::air());
        mining_statistics(ctx, c, s, tool);
        // Shears wear on every block, those broken at once too (client/shears_items);
        // a tool unbreaking spared does not (client/ench_unbreaking).
        const bool shears = tool.item == items::shears;
        if (c.survival && !c.spared && (hardness(s) != 0.0f || shears) && tool.item != 0 &&
            (!c.wear_stream || !spares_durability(tool, ctx.data(), *c.wear_stream))) {
            // Changing a stack's durability does not grant a mining action.
            if (const auto* info = items::info(tool.item); info && info->max_damage && item_wear::limit(tool)) {
                auto& inv = ctx.player(c.player);
                if (detail::criteria::wear_slot(ctx, inv, c.slot) && inv.slots[c.slot].empty())
                    statistics::item(ctx, inv, statistics::broken, tool.item);
            }
        }
        // A shulker box's item takes its contents before it goes; it drops
        // after the block changes (shulker_boxes), also for a creative player
        // when it holds something (client/shulker; where it appears is not
        // compared).
        std::optional<ItemStack> box;
        std::vector<ItemStack> spilled;
        const bool live = ctx.bundle().rules->id == contracts::portal_rules;
        if ((!live || !c.survival) && s.is(BlockType::shulker_box) && detail::shulker_keeps_contents(ctx))
            box = detail::shulker_box_item(ctx, c.pos, s, spilled);
        const auto* held_contents = box ? ctx.peek_block_entity(c.pos) : nullptr;
        const bool filled = held_contents && (held_contents->loot ||
            std::ranges::any_of(held_contents->slots, [](const ItemStack& st) { return !st.empty(); }));
        // Tripwire broken with shears is disarmed first (shears_break).
        if (const auto disarmed = shears ? detail::disarmed_tripwire(s) : std::nullopt) detail::set_block_quiet(ctx, c.pos, *disarmed);
        // A tall plant drops from the half broken before it goes (shears_break).
        const bool drops_first = c.survival && detail::tall_plant(s);
        if (drops_first) detail::drop_items(ctx, c.pos, s, tool, true);
        // Copy names and components while the block entity exists. Ordinary container
        // slots scatter separately on removal, before the block item drops.
        const auto kept = c.survival && (s.is(BlockType::beacon) || detail::keeps_name(ctx, c.pos, s) ||
            (live && (is_banner(s) || is_container(s.type()))))
                                ? std::optional(detail::block_drops(ctx, c.pos, s, tool, false, true)) : std::nullopt;
        if (pot) {
            if (broken != s) detail::set_block_quiet(ctx, c.pos, broken);
        }
        // In creative mode the other half of a door, a bed or a tall plant
        // goes without its item. A lower half or the head of a bed is taken
        // before the half struck, which then breaks by itself (clicking_digs).
        auto partner = !c.survival && live ? detail::partner_half(c.pos, s) : std::nullopt;
        // A single half can stand at the edge of loaded terrain or come
        // from a state-only write. Only its actual partner breaks with it.
        if (partner) {
            const auto other = ctx.block(*partner);
            if (!same_block(s, other) || detail::partner_half(*partner, other) != c.pos ||
                (partner->y == c.pos.y && detail::growth::value_of(s, "part") == detail::growth::value_of(other, "part")))
                partner.reset();
        }
        const bool partner_first = partner && (partner->y < c.pos.y || detail::growth::value_of(s, "part") == "foot");
        const bool egg = live && c.survival && detail::growth::name_of(s) == "turtle_egg";
        if (live && (detail::is_fire(s) || detail::is_soul_fire(s))) ctx.record(TraceKind::level_event, c.pos, 1009);
        else if (live || pot) {
            if (partner_first) ctx.record(TraceKind::level_event, *partner, 2001, ctx.block(*partner).raw(), 4);
            if (partner_first || (egg && detail::growth::value_of(s, "eggs") != "1")) ctx.record(TraceKind::level_event, c.pos, 2001, s.raw());
            ctx.record(TraceKind::level_event, c.pos, 2001, broken.raw(), 4);
        }
        const bool listener = ctx.bundle().rules->id == contracts::portal_rules &&
                              (vibration::sensor(s) || vibration::shrieker(s) || detail::catalysts::vein(s));
        if (listener && vibration::shrieker(s)) detail::shriek::removed(ctx, c.pos, s, true);
        const bool core = ctx.bundle().rules->id == contracts::portal_rules && conduit::block(s);
        const bool wet = detail::growth::live(ctx) ? detail::waterlogged(s) || detail::growth::sea_plant(s)
                                                   : (pot || listener || core || detail::hearts::resin(s)) && detail::waterlogged(s);
        if (harvest)
            ctx.credit(c.player, {.trigger = "minecraft:bee_nest_destroyed", .at = c.pos, .stack = tool, .block_state = s.raw(),
                                  .numbers = {{"num_bees_inside", harvest->bees}}});
        if (harvest && harvest->free) detail::hives::broken(ctx,c.pos,s,c.player);
        if (ctx.bundle().rules->id == contracts::portal_rules && heart_block(s))
            detail::hearts::remove(ctx,c.pos,true);
        if (partner) ctx.updater().dropless = *partner;
        if (partner_first) ctx.updater().unheard = *partner;
        set_block(ctx, c.pos, wet ? blocks::water_source() : blocks::air());
        if (partner) ctx.updater().dropless.reset(), ctx.updater().unheard.reset();
        // One egg of several breaks at a time.
        if (egg) {
            detail::play_block_sound(ctx, c.pos, contracts::SoundEvent::turtle_egg_break, s, detail::free_pitch(ctx, c.pos, 0.9f, 1.1f));
            const auto count = detail::growth::value_of(s, "eggs");
            if (count > "1") set_block(ctx, c.pos, detail::growth::with(s, "eggs", std::string(1, static_cast<char>(count.front() - 1))));
        }
        if (!vibration::dampens(s)) vibration::block(ctx, vibration::Event::block_destroy, c.pos, c.player);
        if (harvest) {
            if (!harvest->drop.empty()) detail::pop_resource(ctx, c.pos, harvest->drop);
        } else if (pot) {
            for (const auto& item : pieces) detail::pop_resource(ctx, c.pos, item);
        } else if (box && (c.survival || filled)) {
            detail::pop_resource(ctx, c.pos, *box);
            for (const auto& stack : spilled) detail::pop_resource(ctx, c.pos, stack);
        } else if (c.survival) {
            if (kept) {
                for (const auto& d : *kept) detail::pop_resource(ctx, c.pos, d);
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
    if (e && (e->kind == EntityKind::arrow || e->kind == EntityKind::trident))
        return detail::plan_arrow_pickup(ctx, c, *e);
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
                if (player.avatar && ctx.bundle().rules->id == contracts::portal_rules)
                    player.profile.add_score(left);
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
        if (left.count < before.count) detail::criteria::received(ctx, *ctx.peek_entity(c.entity), c.player);
        // Only the one who empties an item entity counts it, and only what the
        // entity still held then (progress/pickup, "four spaces then a free slot").
        if (left.empty()) statistics::item(ctx, ctx.player(c.player), statistics::picked_up, before.item, before.count);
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
    if (auto ok = check_point(ctx, c.position); !ok) return std::unexpected(ok.error());
    const auto cell = contracts::block_of(c.position);
    if (!valid_velocity(c.velocity)) return std::unexpected(ErrorCode::invalid_argument);
    const auto* inv = ctx.peek_player(c.player);
    if (!inv || inv->slots[c.slot].empty()) return std::unexpected(ErrorCode::not_usable);
    if (c.bundle_index != -1) return detail::bundle::drop(ctx, c, *inv);
    return [&ctx, c, cell] {
        auto& player = ctx.player(c.player);
        auto& slot = player.slots[c.slot];
        auto dropped = slot;
        if (!c.whole_stack) dropped.count = 1;
        slot.count = static_cast<std::uint8_t>(slot.count - dropped.count);
        if (slot.count == 0) slot = {};
        detail::record_slot(ctx, player, c.slot);
        // Items a player throws wait 40 ticks before anyone picks them up.
        detail::spawn_dropped(ctx, cell, c.position, c.velocity, dropped, 40, c.player);
    };
}

Plan plan(RuleContext& ctx, const contracts::PlayerDeath& c) { return detail::plan_death(ctx, c); }
Plan plan(RuleContext& ctx, const contracts::ContainerClick& c) {
    return detail::plan_click(ctx, c);
}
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

Plan plan(RuleContext& ctx, const contracts::PlayerPick& c) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !c.valid()) return std::unexpected(ErrorCode::invalid_argument);
    const auto* inv = ctx.peek_player(c.player);
    if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->awaiting_credits)
        return std::unexpected(ErrorCode::not_usable);
    const auto hand = static_cast<std::uint8_t>(contracts::hotbar_first + c.hotbar);
    if (inv->slots[hand] != c.old) return std::unexpected(ErrorCode::not_usable);
    if (c.source != c.none) {
        if (inv->slots[c.source] != c.stack) return std::unexpected(ErrorCode::not_usable);
    } else if (inv->avatar->game_mode != 1 || !item_wear::fits(c.stack, ctx.bundle().protocol) ||
               (c.spare != c.none && !inv->slots[c.spare].empty())) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, c, hand] {
        auto& inv = ctx.player(c.player);
        inv.slots[hand] = c.stack;
        const auto other = c.source != c.none ? c.source : c.spare;
        if (other != c.none) inv.slots[other] = c.old;
        detail::record_slot(ctx, inv, hand);
        if (other != c.none) detail::record_slot(ctx, inv, other);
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
            (!food::modified(held) && held.item != items::potion) || !data || !data->consumption_of)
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
        if (meal->component_effects) {
            levels = std::move(meal->component_effects->effects);
        } else if (meal->special == potion || meal->special == stew || meal->special == ominous) {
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
        statistics::item(ctx, inv, statistics::used, c.stack.item);
        ctx.credit(c.player, {"minecraft:consume_item", {}, {}, c.stack});
        if (inv.avatar && ctx.bundle().rules->id == contracts::portal_rules) {
            const auto* ordinary = food::of(c.stack.item);
            const bool drink = meal ? meal->animation == 2 : ordinary && ordinary->drink();
            vibration::player_event(ctx, drink ? vibration::Event::drink : vibration::Event::eat,
                                    inv.avatar->position, c.player);
        }
        if (!meal && inv.avatar) player::consume(ctx, *inv.avatar, c.stack.item);
        if (!levels.empty()) {
            auto& life = inv.avatar->living;
            for (const auto& [id, level] : levels) {
                if (meal && meal->instant_potion && effects::instant(id)) {
                    food::instant(ctx, inv, id, level.amplifier);
                    if (life.dead) break;
                } else living::give(life, id, level);
            }
            if (!meal) living::finish_tick(life);
        }
        // Potion, stew and omen components have already taken effect
        // when the first explicit consumable action runs.
        if (meal && inv.avatar->living.dead) {
            // Without keepInventory the death drop contains only unspent
            // items. The transient bottle on the death screen is absent
            // from both drops and the inventory restored at respawn.
            const bool keep = ctx.game_rule("keepInventory");
            if (!keep && !c.creative) {
                auto& slot = inv.slots[c.slot];
                if (--slot.count == 0) slot = {};
                detail::record_slot(ctx, inv, c.slot);
            }
            player_death(ctx, c.player, *inv.avatar);
            ctx.remove_dead_player(c.player);
            if (!keep) return;
        } else if (meal) food::apply(ctx, *inv.avatar, *meal);
        if (c.creative) return;
        auto& slot = inv.slots[c.slot];
        ItemStack left;
        if (meal) left = meal->remainder;
        else if (const auto item = food::remainder(c.stack.item)) left = {*item, 1};
        // A lethal potion can spend the hand that is finishing the
        // drink. Its last unit may already have protected the player.
        if (slot.empty() || --slot.count == 0) {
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
            // The historical input distinguishes only fire from ordinary wear.
            const auto after = equipment::worn_down(inventory->slots[slot], c.amount - c.spared[slot - 5], ctx,
                                                     c.fire ? "minecraft:in_fire" : "");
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
        if (inventory->slots[c.slot].item != c.item) return;
        detail::criteria::wear_slot(ctx, ctx.player(c.player), c.slot, c.amount);
    };
}

// A player's experience lost at death (client/xp_death): 7 points a level,
// at most 100 (none from a spectator or points alone), as orbs split as
// every award of experience is, where they died; then their levels, points
// and progress are gone.
Plan plan(RuleContext& ctx, const contracts::LoseExperience& c) {
    const auto* inv = ctx.peek_player(c.player);
    const auto amount = inv && c.drops ? static_cast<std::int32_t>(std::min<std::int64_t>(std::int64_t{inv->xp_level} * 7, contracts::max_death_experience)) : 0;
    const Vec3 at{c.at.x, entity_height(ctx.world(), c.at.y), c.at.z};
    return [&ctx, c, amount, at] {
        if (!ctx.peek_player(c.player)) return; // nothing to lose
        if (amount > 0 && detail::holds_drops(ctx, c.at)) detail::award_experience(ctx, at, amount);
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
    if (c.journal && (ctx.bundle().rules->id != contracts::portal_rules || c.player == contracts::PlayerKey{}))
        return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, c] {
        auto& inventory = ctx.player(c.player);
        if (c.journal) inventory.knowledge = *c.journal;
        if (c.recipes.empty() && !c.replace) return;
        auto& known = inventory.known_crafting;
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
    if (!use.extra && inv.slots[from].count == 1) {
        // The common case changes at most two slots, with no displaced stack.
        return [&ctx, actor = use.player, from, held, survival = use.survival] {
            auto& who = ctx.player(actor);
            const auto original = who.slots[from];
            if (const auto slot = equipment::swap_on_use(who.slots, from, survival, ctx.data(), held)) {
                if (survival && who.slots[from].empty() && equipment::wearable(original.item))
                    statistics::item(ctx, who, statistics::used, original.item);
                if (who.slots[from] != original) detail::record_slot(ctx, who, from);
                detail::record_slot(ctx, who, equipment::inventory_slot(*slot, held));
            }
        };
    }
    auto slots = inv.slots;
    ItemStack left;
    auto extra = inv.extra_equipment;
    std::uint8_t to{};
    if (use.extra) {
        const auto slot = equipment::swap_extra_on_use(slots, extra, from, use.survival, ctx.data(), held, &left);
        if (!slot) return [] {};
        to = *slot;
    } else {
        const auto slot = equipment::swap_on_use(slots, from, use.survival, ctx.data(), held, &left);
        if (!slot) return [] {};
        to = equipment::inventory_slot(*slot, held);
    }
    const Vec3 at{use.eye.x, use.eye.y - 0.3f, use.eye.z};
    if (!left.empty()) {
        if (auto ok = check_point(ctx, at); !ok) return std::unexpected(ok.error());
    }
    return [&ctx, actor = use.player, slots = std::move(slots), extra = std::move(extra), from, to, left, at, admission,
            yaw = avatar.yaw, pitch = avatar.pitch] {
        auto& who = ctx.player(actor);
        if (who.avatar) vibration::player_event(ctx, vibration::Event::equip, who.avatar->position, actor);
        const auto update = [&](std::uint8_t i) {
            if (slots[i] == who.slots[i]) return;
            who.slots[i] = slots[i];
            detail::record_slot(ctx, who, i);
        };
        update(from);
        if (to >= contracts::extra_equipment_first) {
            who.extra_equipment = extra;
            detail::record_slot(ctx, who, to);
        } else update(to);
        for (std::uint8_t i = 9; i < contracts::player_slots; ++i)
            if (i != from && i != to) update(i);
        if (!left.empty()) {
            const auto seed = Rng::derive_seed({ctx.now(), admission, actor.hi, actor.lo, from, to});
            drop_from_hand(ctx, at, yaw, pitch, seed, left);
        }
    };
}

Plan plan(RuleContext& ctx, const contracts::PlayerUseItem& c, const AvatarPoses* poses, std::uint64_t admission) {
    if (c.extra && (!c.trace_view || c.fish_bucket || ctx.bundle().rules->id != contracts::portal_rules ||
                    ctx.bundle().protocol != 772)) return std::unexpected(ErrorCode::not_usable);
    if (c.fish_bucket && (!c.trace_view || ctx.bundle().rules->id != contracts::portal_rules))
        return std::unexpected(ErrorCode::not_usable);
    if (!c.trace_view) return detail::plan_use_item(ctx, c);
    const auto* inv = ctx.peek_player(c.player);
    const auto presence = ctx.presence_of(c.player);
    if (!poses || !inv || !inv->avatar || !presence || presence->spectator) return std::unexpected(ErrorCode::not_usable);
    const auto& a = *inv->avatar;
    if (a.living.dead || a.living.health <= 0 || a.dimension != ctx.dimension() || a.position != presence->position ||
        a.held > 8 || a.held != presence->held || (!survival_like(a.game_mode) && a.game_mode != 1))
        return std::unexpected(ErrorCode::not_usable);
    if (c.fish_bucket && (c.slot >= contracts::player_slots || !fish_bucket_kind(inv->slots[c.slot].item)))
        return std::unexpected(ErrorCode::not_usable);
    const auto held = c.slot < contracts::player_slots ? inv->slots[c.slot] : ItemStack{};
    // Opening the book or raising the glass is one use, independent of
    // the session's hand animation and its eventual release.
    if (!c.extra && c.survival && ctx.bundle().rules->id == contracts::portal_rules && !held.empty() &&
        (c.slot == contracts::offhand_slot || c.slot == contracts::hotbar_first + a.held) &&
        (held.item == items::written_book || held.item == items::spyglass)) {
        if (a.sleeping_at || a.awaiting_credits) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, player = c.player, item = held.item] {
            statistics::item(ctx, ctx.player(player), statistics::used, item);
        };
    }
    // Position and forced pose belong to the simulation. The use packet
    // supplies its own rotation, independent of the last movement packet.
    const auto pose = poses->get(c.player).pose.id();
    auto live = c;
    live.eye = a.position;
    live.eye.y += player::tall(pose == 3 ? 0.4f : pose == 5 ? 1.27f : 1.62f, pose);
    if (c.extra) {
        if (c.slot >= contracts::player_slots || !equipment::extra_on_use(inv->slots[c.slot], ctx.data()) ||
            fish_bucket_kind(inv->slots[c.slot].item)) return std::unexpected(ErrorCode::not_usable);
        return equip_player(ctx, live, *inv, admission);
    }
    // The release takes precedence over a custom equippable component.
    if (!c.fish_bucket && ctx.bundle().rules->id == contracts::portal_rules &&
        equipment::on_use(inv->slots[c.slot], ctx.data()))
        return equip_player(ctx, live, *inv, admission);
    // Lily pads and frogspawn go on the water in view.
    static const auto pad = items::by_name("minecraft:lily_pad"), spawn = items::by_name("minecraft:frogspawn");
    if (!held.empty() && (held.item == *pad || held.item == *spawn) && detail::growth::live(ctx)) {
        const auto surface = detail::surface_in_view(ctx, live);
        if (!surface || (c.guard && c.guard->covers(surface->cell)) ||
            (a.game_mode == 2 && !adventure::can_place_on(ctx.bundle(), held, ctx.block(surface->cell), ctx.data())))
            return std::unexpected(ErrorCode::not_usable);
        // A wall behind the water takes the pad in front of itself.
        auto above = surface->cell.relative(Direction::up);
        if (auto ok = check_loaded(ctx, above); !ok) return std::unexpected(ok.error());
        if (surface->side && !block_replaceable(ctx.block(above))) above = above.relative(*surface->side);
        if (auto ok = check_loaded(ctx, above); !ok) return std::unexpected(ok.error());
        if (!block_replaceable(ctx.block(above))) return std::unexpected(ErrorCode::occupied);
        const auto block = registry::find_block(ctx.bundle().schema.content_release, held.item == *pad ? "lily_pad" : "frogspawn");
        constexpr Direction facing[]{Direction::south, Direction::west, Direction::north, Direction::east};
        const auto front = facing[static_cast<int>(std::floor(c.yaw / 90.0 + 0.5)) & 3];
        // The player's own body can be in the way of a lily pad.
        const bool clear = a.position.x + 0.3 <= above.x || a.position.x - 0.3 >= above.x + 1 || a.position.z + 0.3 <= above.z ||
                           a.position.z - 0.3 >= above.z + 1 || a.position.y >= above.y + 0.09375 || live.eye.y + 0.18 <= above.y;
        const contracts::PlayerUse use{c.player, c.slot, above, Direction::up, front, front, false, c.survival, 3,
                                       static_cast<std::uint8_t>(clear ? 3 : 0), 0.5f, 0.0f, 0.5f, c.yaw};
        return plan_building(ctx, use, held, ctx.block(above), *block);
    }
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
    const auto points = experience::command_balance(ctx.peek_player(c.player), c);
    if (!points) return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, c, points] {
        auto& player = ctx.player(c.player);
        const auto before = player.xp_total;
        const auto level = player.xp_level;
        points->apply(player);
        if (!c.levels && !c.set && player.avatar && ctx.bundle().rules->id == contracts::portal_rules)
            player.profile.add_score(c.amount);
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
Plan plan_spawn(RuleContext& ctx, const contracts::SetPlayerSpawn& c, contracts::DimensionId level) {
    if (ctx.bundle().rules->id != contracts::portal_rules) return std::unexpected(ErrorCode::unknown_command);
    const auto* target = ctx.peek_player(c.player);
    if (!target || !target->avatar || target->avatar->living.dead || target->avatar->awaiting_credits)
        return std::unexpected(ErrorCode::not_usable);
    const RespawnPoint point{level, c.position, c.angle, true};
    return [&ctx, key = c.player, point] { ctx.player(key).avatar->respawn = point; };
}
Plan plan(RuleContext& ctx, const contracts::WaypointChange& c) {
    if (ctx.bundle().protocol != 772 || ctx.bundle().rules->id != contracts::portal_rules)
        return std::unexpected(ErrorCode::unknown_command);
    if (!c.valid()) return std::unexpected(ErrorCode::invalid_argument);
    if (c.entity.value) {
        const auto* target = ctx.peek_entity(c.entity);
        if (!target || !target->waypoint_source()) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, c] { c.apply(ctx.entity(c.entity)->locator.edit()); };
    }
    const auto* target = ctx.peek_player(c.player);
    if (!target || !target->avatar || target->avatar->dimension != ctx.dimension() || target->avatar->living.dead)
        return std::unexpected(ErrorCode::not_usable);
    return [&ctx, c] { c.apply(ctx.player(c.player).avatar->locator.edit()); };
}
Plan plan(RuleContext& ctx, const contracts::SetPlayerSpawn& c) {
    return plan_spawn(ctx, c, ctx.dimension());
}
Plan plan(RuleContext&, const contracts::PlayerMode&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerResume&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerFrozenTick&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::PlayerGlide&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext& ctx, const contracts::PlayerBoost& boost) { return detail::plan_boost(ctx, boost); }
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
Plan plan(RuleContext&, const contracts::StoredPlacement&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetGameRule&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetDayTime&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetWeather&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetDefaultGameMode&) { return std::unexpected(ErrorCode::unknown_command); }
Plan plan(RuleContext&, const contracts::SetDifficulty&) { return std::unexpected(ErrorCode::unknown_command); }
} // namespace

contracts::Result<bool> detail::placement_cell(RuleContext& ctx, const contracts::SetBlock& input, bool preflight) {
    bool changed{};
    const auto effect = plan(ctx, input, &changed);
    if (!effect) {
        // In 769 a cage or a command block with data cannot replace the
        // same state. A fill leaves such a cell alone and does not count it.
        if ((input.spawner || input.program) && effect.error() == ErrorCode::not_usable) return false;
        return std::unexpected(effect.error());
    }
    if (preflight) return false;
    const auto previous = ctx.block(input.pos);
    const auto replacement = BlockState::decode(input.state).value();
    const bool replacing = !same_block(previous, replacement);
    // Ordinary operator replacement does not spill inventory. A same-kind
    // write also clears the contents in 769, even on a zero block result.
    if (replacing && ctx.bundle().rules->id == contracts::portal_rules && jukebox_record(previous))
        music::clear(ctx, input.pos, false);
    if ((is_container(previous.type()) || previous.is(BlockType::lectern) ||
         (ctx.bundle().rules->id == contracts::portal_rules && is_decorated_pot(previous))) &&
        (replacing || ctx.bundle().protocol == 769)) {
        if (auto* box = ctx.block_entity(input.pos)) {
            // A 769 operator replacement clears ordinary slots but leaves
            // a pending table for the removal hook. 772 discards it.
            if (replacing && ctx.bundle().protocol == 772) box->loot = {};
            bool dirty{};
            for (std::size_t i = 0; i < box->slots.size(); ++i) {
                auto& slot = box->slots[i];
                if (slot.empty()) continue;
                ctx.record(TraceKind::inventory_changed, input.pos, i, contracts::pack_stack(slot), 0);
                slot = {};
                dirty = true;
            }
            if (replacing) box->recipes_used.clear();
            else if (dirty) container_changed(ctx, input.pos);
        }
    }
    (*effect)();
    return changed;
}

void player_death(RuleContext& ctx, contracts::PlayerKey key, PlayerAvatar& a) {
    const auto feet = a.position;
    const bool planted = ctx.bundle().rules->id == contracts::portal_rules && detail::roses::claimed(ctx, ctx.player(key));
    if (a.vehicle.value) detail::boats::detach(ctx, key);
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        auto& inv = ctx.player(key);
        if (inv.merchant.read().open()) detail::check_merchant(ctx, inv);
        if (inv.shoulder_mask) detail::pets::release(ctx, inv);
        statistics::award(ctx, inv, "minecraft:deaths");
        statistics::reset(ctx, inv, "minecraft:time_since_death");
        statistics::reset(ctx, inv, "minecraft:time_since_rest");
        a.portal = {};
        // A live boost still sees the old gliding body until respawn.
        const auto flight = a.glide;
        a.clear_motion();
        a.glide = flight;
        a.last_death = DeathLocation{a.dimension, contracts::block_of(a.position)};
        if (a.sleeping_at) detail::leave_bed(ctx, key, a, detail::WakeReason::death);
        a.sleep_timer = 0;
    }
    // A spectator keeps everything, as under the rule.
    const bool keep = ctx.game_rule("keepInventory") ||
                      (ctx.bundle().rules->id == contracts::portal_rules && a.game_mode == 3);
    bool absorbed = false;
    if (ctx.bundle().rules->id == contracts::portal_rules && a.game_mode != 3) {
        const auto xp = keep ? 0 : static_cast<int>(std::min<std::int64_t>(
            std::int64_t{ctx.player(key).xp_level} * 7, contracts::max_death_experience));
        absorbed = detail::catalysts::absorb(ctx, a.position, xp);
    }
    const auto plant = [&] { if (planted) detail::roses::grow(ctx, feet); };
    if (keep) return plant();
    auto at = a.position;
    at.y += 1.32;
    detail::plan_death(ctx, {key, at}).value()();
    plan(ctx, contracts::LoseExperience{key, a.position, !absorbed && a.game_mode != 3}).value()();
    plant();
}

bool detail::still_holds(RuleContext& ctx, const contracts::SlotRead& read) {
    const auto* inv = ctx.peek_player(read.player);
    if (!inv || !contracts::owned_slot(read.slot)) return false;
    if (read.slot == contracts::player_slots) return read.still(inv->cursor);
    return read.still(read.slot >= contracts::extra_equipment_first ? inv->extra_equipment[read.slot - contracts::extra_equipment_first]
                    : read.slot >= contracts::ender_first ? inv->ender[read.slot - contracts::ender_first] : inv->slots[read.slot]);
}

bool apply_spawnpoint(RuleContext& ctx, const contracts::SetPlayerSpawn& spawn, contracts::DimensionId level) {
    auto effect = plan_spawn(ctx, spawn, level);
    if (!effect) return false;
    (*effect)();
    return true;
}

bool apply_inventory(RuleContext& ctx, const contracts::CommandBody& body) {
    const auto commit = [](Plan effect) {
        if (!effect) return false;
        (*effect)();
        return true;
    };
    if (const auto* xp = contracts::get_if<contracts::ChangeExperience>(&body))
        return ctx.presence_of(xp->player) && commit(plan(ctx, *xp));
    if (const auto* give = contracts::get_if<contracts::PlayerGive>(&body))
        return commit(plan(ctx, *give, nullptr));
    if (const auto* slot = contracts::get_if<contracts::SetPlayerSlot>(&body)) {
        if (!ctx.presence_of(slot->player)) return false;
        return commit(plan(ctx, *slot));
    }
    if (const auto* insert = contracts::get_if<contracts::InsertItem>(&body)) return commit(plan(ctx, *insert));
    return false;
}

contracts::Result<std::function<void()>> detail::plan_discard(RuleContext& ctx, EntityId id) {
    return plan(ctx, contracts::RemoveEntity{id});
}

contracts::Result<std::function<void()>> plan_summon(RuleContext& ctx, const contracts::CommandBody& body) {
    if (const auto* actor = contracts::get_if<contracts::SpawnItem>(&body)) return plan(ctx, *actor);
    if (const auto* actor = contracts::get_if<contracts::SpawnResident>(&body)) return plan(ctx, *actor);
    if (const auto* actor = contracts::get_if<contracts::SpawnGroundMob>(&body)) return plan(ctx, *actor);
    if (const auto* actor = contracts::get_if<contracts::SpawnSpider>(&body)) return plan(ctx, *actor);
    if (const auto* actor = contracts::get_if<contracts::SpawnCreeper>(&body)) return plan(ctx, *actor);
    if (const auto* actor = contracts::get_if<contracts::SpawnFish>(&body)) return plan(ctx, *actor);
    if (const auto* actor = contracts::get_if<contracts::SpawnZombie>(&body)) return plan(ctx, *actor);
    if (const auto* actor = contracts::get_if<contracts::SpawnSkeleton>(&body)) return plan(ctx, *actor);
    if (const auto* actor = contracts::get_if<contracts::SpawnAnimal>(&body)) return plan(ctx, *actor);
    if (const auto* actor = contracts::get_if<contracts::SummonEntity>(&body)) return plan(ctx, *actor);
    return std::unexpected(contracts::ErrorCode::unknown_command);
}

bool apply_summon(RuleContext& ctx, const contracts::CommandBody& body) {
    auto effect = plan_summon(ctx, body);
    if (!effect) return false;
    (*effect)();
    return true;
}

namespace {
// What a player wears before a click or a command may change it.
struct Worn {
    contracts::PlayerKey player{};
    std::array<std::uint16_t, 4> items{};
};
std::array<std::uint16_t, 4> worn_items(const PlayerInventory& inv) {
    std::array<std::uint16_t, 4> out{};
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = inv.slots[5 + i].empty() ? std::uint16_t{} : inv.slots[5 + i].item;
    return out;
}
std::optional<Worn> dressing(RuleContext& ctx, const contracts::Command& command) {
    if (ctx.bundle().rules->id != contracts::portal_rules) return {};
    contracts::PlayerKey player{};
    if (const auto* click = contracts::get_if<contracts::ContainerClick>(&command.body)) player = click->player;
    else if (const auto* set = contracts::get_if<contracts::SetPlayerSlot>(&command.body)) player = set->player;
    else if (const auto* use = contracts::get_if<contracts::PlayerUseItem>(&command.body)) player = use->player;
    const auto* inv = player == contracts::PlayerKey{} ? nullptr : ctx.peek_player(player);
    if (!inv || !inv->avatar) return {};
    return Worn{player, worn_items(*inv)};
}
// Putting a thing on and taking one off are heard (survival/vibrations).
void dressed(RuleContext& ctx, const Worn& before) {
    const auto* inv = ctx.peek_player(before.player);
    if (!inv || !inv->avatar) return;
    const auto now = worn_items(*inv);
    for (std::size_t i = 0; i < now.size(); ++i)
        if (now[i] != before.items[i])
            vibration::player_event(ctx, now[i] == std::uint16_t{} ? vibration::Event::unequip : vibration::Event::equip,
                                    inv->avatar->position, before.player);
}
} // namespace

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
        const auto* use = contracts::get_if<contracts::PlayerUse>(&command.body);
        const auto* item = contracts::get_if<contracts::PlayerUseItem>(&command.body);
        const auto* mine = contracts::get_if<contracts::PlayerBreak>(&command.body);
        const auto* eat = contracts::get_if<contracts::ConsumeItem>(&command.body);
        if ((use && !matches(*use, use->survival)) || (item && !matches(*item, item->survival)) ||
            (mine && !matches(*mine, mine->survival)) || (eat && !matches(*eat, !eat->creative))) {
            ctx.record(TraceKind::command_rejected, {}, command.admission, static_cast<std::uint64_t>(ErrorCode::not_usable));
            return;
        }
    }
    const auto planned = contracts::visit(overloaded{
        [&](const contracts::PlayerVisit& body) { return plan(ctx, body, poses); },
        [&](const contracts::PlayerIgniteCreeper& body) { return plan(ctx, body, poses, command.admission); },
        [&](const contracts::PlayerUseAnimal& body) { return plan(ctx, body, poses, command.admission); },
        [&](const contracts::PlayerFeedAnimal& body) { return plan(ctx, body, poses); },
        [&](const contracts::PlayerUse& body) { return plan(ctx, body, poses, command.admission); },
        [&](const contracts::PlayerUseItem& body) { return plan(ctx, body, poses, command.admission); },
        [&](const contracts::LootGrant& body) { return detail::plan_loot_grant(ctx, body); },
        [&](const contracts::PlayerGive& body) { return plan(ctx, body, poses); },
        [&](const contracts::PlayerLingering& body) { return detail::plan_lingering(ctx, body, poses); },
        [&](const contracts::PlayerWindCharge& body) { return detail::plan_wind_charge(ctx, body, poses); },
        [&](const contracts::PlayerSplash& body) { return detail::plan_splash(ctx, body, poses); },
        [&](const contracts::PlayerFishing& body) { return detail::plan_fishing(ctx, body, poses); },
        [&](const contracts::PlayerPearl& body) { return detail::plan_pearl(ctx, body, poses); },
        [&](const contracts::PlayerBottle& body) { return detail::plan_bottle(ctx, body, poses); },
        [&](const contracts::PlayerEgg& body) { return detail::plan_egg(ctx, body, poses); },
        [&](const contracts::PlayerSnowball& body) { return detail::plan_snowball(ctx, body, poses); },
        [&](const contracts::PlayerBow& body) { return detail::plan_bow(ctx, body, poses); },
        [&](const contracts::PlayerCrossbow& body) { return detail::plan_crossbow(ctx, body, poses); },
        [&](const contracts::PlayerSpinTick& body) { return detail::plan_spin_tick(ctx, body.player, poses, command.admission); },
        [&](const contracts::PlayerTrident& body) { return detail::plan_trident(ctx, body, poses); },
        [&](const auto& body) { return plan(ctx, body); }
    }, command.body);
    if (!planned) {
        ctx.record(TraceKind::command_rejected, {}, command.admission, static_cast<std::uint64_t>(planned.error()));
        return;
    }
    ctx.record(TraceKind::command_applied, {}, command.admission);
    // Resolve the actual hand here. It can be changed by an earlier
    // command in this very tick, or emptied when the action commits.
    std::optional<Criterion> interaction;
    EntityId touched{};
    std::optional<std::pair<contracts::PlayerKey, bool>> seat;
    bool tied{};
    std::optional<detail::criteria::BlockUse> block_use;
    Vec3 stood{};
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        if (const auto* use = contracts::get_if<contracts::PlayerUse>(&command.body)) {
            const auto* before = ctx.peek_player(use->player);
            if (before && before->avatar && !(use->brush_only && use->survival)) {
                block_use = detail::criteria::before_use(ctx, *use, *before);
            }
        }
        const auto touch = [&](const auto& input, std::uint8_t hand) {
            const auto* player = ctx.peek_player(input.player);
            const auto* target = ctx.peek_entity(input.target);
            if (!player || !player->avatar || player->avatar->game_mode == 3 || !target) return;
            touched = input.target;
            seat = detail::criteria::seat(*target);
            tied = target->leash() != nullptr;
            stood = target->position;
            auto& fact = interaction.emplace(detail::criteria::about("minecraft:player_interacted_with_entity", *target));
            fact.player = input.player;
            fact.stack = player->slots[hand ? contracts::offhand_slot : contracts::hotbar_first + player->avatar->held];
        };
        if (const auto* action = contracts::get_if<contracts::PlayerUseAnimal>(&command.body)) touch(*action, action->hand);
        if (const auto* feed = contracts::get_if<contracts::PlayerFeedAnimal>(&command.body)) touch(*feed, feed->hand);
        if (const auto* visit = contracts::get_if<contracts::PlayerVisit>(&command.body)) touch(*visit, visit->hand);
        if (const auto* ignite = contracts::get_if<contracts::PlayerIgniteCreeper>(&command.body)) touch(*ignite, ignite->hand);
        if (const auto* cart = contracts::get_if<contracts::PlayerCart>(&command.body); cart && !cart->attack)
            touch(*cart, cart->hand);
        // A boat answers the interaction even when a lead keeps the
        // player from boarding. A passenger cart only grants the ride.
        if (const auto* ride = contracts::get_if<contracts::PlayerBoat>(&command.body);
            ride && ride->action == contracts::PlayerBoat::Action::board) {
            const auto* target = ctx.peek_entity(ride->target);
            if (target && target->kind == EntityKind::boat) touch(*ride, ride->data);
        }
    }
    ctx.replaced().open = contracts::holds_alternative<contracts::PlayerUse>(command.body);
    const auto worn = dressing(ctx, command);
    StateWard ward(ctx);
    (*planned)();
    ctx.replaced().open = false;
    if (!ward.settle()) return;
    if (worn) dressed(ctx, *worn);
    if (block_use) detail::criteria::used_block(ctx, *contracts::get_if<contracts::PlayerUse>(&command.body), *block_use);
    if (interaction) {
        // The conditions see the creature as the use left it. Untying it or
        // telling it to sit is the creature's own answer to a hand, whatever
        // the hand holds (probe progress/interaction_items).
        const auto key = interaction->player;
        // A creature that is led, untied or told to sit stays unheard, and so
        // do stands, frames, carts and boats (survival/vibrations).
        bool heard = true;
        if (const auto* after = ctx.peek_entity(touched)) {
            const auto now = detail::criteria::seat(*after);
            heard = tied == (after->leash() != nullptr) && !(seat && now && seat->first == now->first && seat->second != now->second) &&
                    !after->is_vehicle() && !after->hanging() && after->kind != EntityKind::armor_stand &&
                    after->kind != EntityKind::interaction;
            if ((tied && !after->leash()) || (seat && now && seat->first == now->first && seat->second != now->second))
                interaction->stack = {};
            detail::criteria::name(*interaction, *after);
        }
        ctx.credit(key, std::move(*interaction));
        if (heard) vibration::player_event(ctx, vibration::Event::entity_interact, stood, key);
    }
}

} // namespace circuit::gameplay

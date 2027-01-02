// SPDX-License-Identifier: AGPL-3.0-only
#include "explorer_chart.hpp"
#include "pale_heart.hpp"
#include "hive.hpp"
#include "command_tick.hpp"
#include "editor_tick.hpp"
#include <circuit/gameplay/editor_cell.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include "sensor.hpp"
#include "shrieker.hpp"
#include "catalyst.hpp"
#include "campfire_use.hpp"
#include "sign_use.hpp"
#include "scaffolding.hpp"
#include "pottery.hpp"
#include "bell.hpp"
#include "village_life.hpp"
#include "village_site.hpp"
#include "growth.hpp"
#include "internal.hpp"
#include "dust.hpp"
#include "wire_inputs.hpp"
#include <circuit/gameplay/copper_bulb.hpp>
#include "mob_blocks.hpp"
#include "tripwire.hpp"
#include "sponge.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include "jukebox_use.hpp"
#include "cake.hpp"
#include "block_output.hpp"
#include <algorithm>
#include <array>

namespace circuit::gameplay {
using namespace detail;

bool set_block(RuleContext& ctx, BlockPos pos, BlockState next) {
    return detail::place_by_player(ctx, pos, next, {});
}

// The empty block entity of a block that was just written.
void detail::create_contents(RuleContext& ctx, BlockPos pos, BlockState next) {
    if (has_block_entity(next.type())) return void(ctx.create_block_entity(pos, next.type()));
    if (ctx.bundle().rules->id != contracts::portal_rules || !ctx.available_block_entity_order()) return;
    const auto plain = [&]() -> BlockEntity& {
        ctx.create_block_entity(pos, BlockType::other);
        return *ctx.block_entity(pos);
    };
    if (heart_block(next)) plain().heart.edit();
    else if (hive_block(next)) plain().hive.edit();
    else if (brushable(next)) plain().treasure = contracts::Brushable{contracts::Excavation{}};
    else if (trial_cell::block(next)) plain().trial = trial_cell::empty(trial_cell::kind(next));
    else if (command_cell::mode(next)) command_cell::create(ctx, pos, next);
    else if (gateway::block(next)) plain().gateway.emplace();
    else if (editor_cell::kind(next) != editor_cell::Kind::none) plain().editor = editor_cell::initial(next);
    else if (conduit::block(next)) plain().conduit = conduit::Record::idle();
    else if (catalyst::block(next)) catalysts::create(ctx, pos);
    else if (vibration::shrieker(next)) shriek::create(ctx, pos);
    else if (jukebox_record(next) == false) music::create(ctx, pos);
    else if (is_decorated_pot(next)) pottery::create(ctx, pos);
    else if (vibration::sensor(next)) vibration::create(ctx, pos, next);
    else if (is_sign(next)) signs::create(ctx, pos);
    else if (is_campfire(next)) camp::create(ctx, pos);
    else if (bell::present(next)) plain();
}

bool detail::place_by_player(RuleContext& ctx, BlockPos pos, BlockState next, contracts::PlayerKey builder) {
    const auto prev = ctx.block(pos);
    if (prev.is_unloaded() || next.is_unloaded() || prev == next) return false;
    const bool replaced = !same_block(prev, next);
    if (ctx.replaced().open && replaced) ctx.replaced().note(ctx.dimension(), pos, prev);
    std::vector<contracts::ItemStack> contents;
    const auto take = [&](const BlockEntity& box, std::size_t capacity) {
        LootCharts charts;
        RewardContext env;
        charts.bind(env, ctx, pos);
        auto items = charts.open(ctx, box.loot, capacity, env);
        charts.publish(ctx);
        return items;
    };
    std::vector<std::pair<std::string, std::int32_t>> cooked;
    contracts::ItemStack book;
    if (replaced && has_block_entity(prev.type())) {
        // A shulker box's contents go with its item (shulker_box_item), when
        // the server encodes them; else they drop as a chest's.
        if (is_container(prev.type()) && !(prev.is(BlockType::shulker_box) && shulker_keeps_contents(ctx)))
            if (const auto* be = ctx.peek_block_entity(pos)) {
                contents = be->loot ? take(*be, be->slots.size()) : be->slots;
                cooked = be->recipes_used;
            }
        if (prev.is(BlockType::lectern))
            if (const auto* be = ctx.peek_block_entity(pos); be && !be->slots.empty()) book = be->slots[0];
        if (prev.is(BlockType::beacon)) beacon_removed(ctx, pos);
        ctx.remove_block_entity(pos);
    } else if (replaced && prev.is(BlockType::other) && ctx.peek_block_entity(pos)) {
        if (ctx.bundle().rules->id == contracts::portal_rules && heart_block(prev))
            hearts::remove(ctx,pos,false);
        if (ctx.bundle().rules->id == contracts::portal_rules && vibration::shrieker(prev))
            shriek::removed(ctx, pos, prev, false);
        if (ctx.bundle().rules->id == contracts::portal_rules && jukebox_record(prev))
            music::clear(ctx, pos, true);
        const auto* be = ctx.peek_block_entity(pos);
        if (be->pot_sherds && be->loot) contents = take(*be, 1);
        else if (be->campfire || (be->pot_sherds && !be->slots.front().empty())) contents = be->slots;
        ctx.remove_block_entity(pos);
    }
    ctx.write_block(pos, next);
    ctx.record(TraceKind::block_changed, pos, prev.raw(), next.raw());
    // A rail in the place of another kind takes its shape before the one
    // that went tells the neighbors (setting_rails).
    const bool rails = replaced && prev.is(BlockType::rail) && next.is(BlockType::rail) && ctx.bundle().rules->id == contracts::portal_rules;
    // Removal and placement reactions come first, then the neighbor updates,
    // then the shape updates (the target version's order). A removed
    // container drops its contents.
    if (replaced) {
        drop_contents(ctx, pos, contents);
        // Comparators that read it through a block hear that it is gone
        // (comparator_containers).
        if (is_container(prev.type()) && ctx.bundle().rules->id == contracts::portal_rules) container_changed(ctx, pos);
        // A removed lectern's book pops out on top.
        if (!book.empty()) drop_lectern_book(ctx, pos, prev, book);
        // A removed furnace gives the experience of what it cooked.
        if (!cooked.empty()) award_cooked(ctx, cooked, {pos.x + 0.5, pos.y + 0.5, pos.z + 0.5});
        if (!rails) on_removed(ctx, pos, prev);
    }
    if (replaced) create_contents(ctx, pos, next);
    if (replaced && next.is(BlockType::other) && ctx.bundle().rules->id == contracts::portal_rules &&
        assemble_golem(ctx, pos, next, builder)) return true;
    on_placed(ctx, pos, next, prev, builder != contracts::PlayerKey{});
    if (rails) on_removed(ctx, pos, prev);
    // A block that took another state as it was placed has told its neighbors
    // what there is to tell (random machines: a rail over a lightning rod set powered).
    if (ctx.bundle().rules->id == contracts::portal_rules && ctx.block(pos) != next) return true;
    notify_neighbors(ctx, pos, std::nullopt, prev);
    if (next.is(BlockType::rail) && !replaced && next.level() != prev.level() && ctx.bundle().rules->id == contracts::portal_rules &&
        ctx.block(pos) == next) {
        rail_turned(ctx, pos, next);
        if (ctx.block(pos) != next) return true;
    }
    if (ctx.bundle().rules->id == contracts::portal_rules && vibration::sensor(prev) &&
        (replaced || !vibration::sensor(next))) {
        if (vibration::read(prev).power) notify_neighbors(ctx, pos.relative(Direction::down), std::nullopt, prev);
        container_changed(ctx, pos);
    }
    // A comparator can also read a block through a neighboring conductor. One
    // whose block goes away keeps its signal until something else updates it
    // (comparator_blocks).
    if ((prev.is(BlockType::other) || next.is(BlockType::other)) && ctx.bundle().rules->id == contracts::portal_rules &&
        ((state_output(next) && state_output(prev) != state_output(next)) ||
         (replaced && (command_cell::mode(prev) || heart_block(prev) || jukebox_record(prev) || is_decorated_pot(prev)))))
        container_changed(ctx, pos);
    shape_updates(ctx, pos, prev, next);
    return true;
}

std::uint8_t received_power(RuleContext& ctx, BlockPos pos) { return best_neighbor_signal(ctx, pos, true); }

namespace detail {

namespace {
constexpr std::array<Direction, 6> shape_order{
    Direction::west, Direction::east, Direction::north, Direction::south, Direction::down, Direction::up};
constexpr std::uint32_t shape_depth_limit = 512;

using Kind = NeighborUpdater::Kind;

// Building blocks with no neighbor or shape reaction. All other blocks
// go through the full handlers, even those that usually do nothing.
bool inert(BlockState s) {
    switch (s.type()) {
    case BlockType::air: case BlockType::stone: case BlockType::glass:
    case BlockType::obsidian: case BlockType::redstone_block: return true;
    case BlockType::other: {
        const auto block = registry::block_of(s.registry_state());
        if (!block) return false;
        const auto name = registry::game_name(*block);
        return name.ends_with("_wool") || name.ends_with("_planks") || name.ends_with("_concrete");
    }
    default: return false;
    }
}

void enqueue(RuleContext& ctx, NeighborUpdater::Entry entry) {
    auto& u = ctx.updater();
    const auto chain = ctx.host_rules().chain;
    const auto limit = chain == contracts::HostRules::default_chain ? ctx.bundle().limits.max_chained_neighbor_updates
                     : chain < 0 ? UINT32_MAX : static_cast<std::uint32_t>(chain);
    if (u.running) {
        if (u.count >= limit) {
            // Version rule: entries beyond the limit are dropped; queued ones still run.
            if (!u.truncated) ctx.record(TraceKind::chain_truncated, entry.source, u.count);
            u.truncated = true;
            return;
        }
        ++u.count;
        u.layer.push_back(entry);
        return;
    }
    if (!limit) {
        ctx.record(TraceKind::chain_truncated, entry.source, 0);
        return;
    }
    u.running = true;
    u.truncated = false;
    u.count = 1;
    u.stack.push_back(entry);
    // Keep the delivery order and count even on repeated visits. Only
    // ordinary wire updates can borrow inputs across deliveries. A reaction
    // that could change a source, a support or the wiring ends that run.
    std::optional<WireInputs> inputs;
    const auto neighbor = [&](BlockPos target, BlockPos from, BlockState cause) {
        const auto s = ctx.block(target);
        if (inert(s)) return;
        if (s.is(BlockType::redstone_wire) && !dust::enabled(ctx) && can_survive(ctx, target, s)) {
            if (!inputs) inputs.emplace();
            return inputs->update(ctx, target, s);
        }
        inputs.reset();
        on_neighbor_changed(ctx, target, from, cause);
    };
    while (!u.stack.empty()) {
        auto& top = u.stack.back();
        if (top.kind == Kind::neighbors) {
            if (top.next == update_order.size()) {
                u.stack.pop_back();
                continue;
            }
            const auto dir = update_order[top.next++];
            if (top.skip == static_cast<std::int8_t>(dir)) continue;
            const auto from = top.source;
            neighbor(from.relative(dir), from, top.cause);
        } else {
            const auto e = top;
            u.stack.pop_back();
            if (e.kind == Kind::single) {
                neighbor(e.target, e.source, e.cause);
            } else {
                if (inputs) {
                    const auto s = ctx.block(e.target);
                    if (inert(s)) continue;
                    // Only a shape update from below can break a wire.
                    if (!s.is(BlockType::redstone_wire) || e.source.y < e.target.y) inputs.reset();
                }
                u.shape_depth = e.depth;
                on_shape_changed(ctx, e.target, e.source);
                u.shape_depth = 0;
            }
        }
        for (auto it = u.layer.rbegin(); it != u.layer.rend(); ++it) u.stack.push_back(*it);
        u.layer.clear();
    }
    u.running = false;
}

// Direction from `target` to its neighbor `from`.
std::optional<Direction> direction_to(BlockPos target, BlockPos from) {
    for (const auto d : contracts::all_directions)
        if (target.relative(d) == from) return d;
    return std::nullopt;
}

// A block that can no longer stand breaks with its drops; diodes also update
// around the cell they left.
void break_unsupported(RuleContext& ctx, BlockPos pos, BlockState s) {
    destroy_block(ctx, pos);
    if (s.is(BlockType::repeater) || s.is(BlockType::comparator))
        for (const auto d : {Direction::down, Direction::up, Direction::north, Direction::south, Direction::west, Direction::east})
            notify_neighbors(ctx, pos.relative(d), std::nullopt, s);
}
} // namespace

void notify_neighbors(RuleContext& ctx, BlockPos source, std::optional<Direction> except, std::optional<BlockState> cause) {
    enqueue(ctx, {.kind = Kind::neighbors, .source = source, .target = source, .next = 0,
                  .skip = except ? static_cast<std::int8_t>(*except) : std::int8_t{-1}, .depth = 0,
                  .cause = cause ? *cause : ctx.block(source)});
}

void notify_single(RuleContext& ctx, BlockPos target, BlockPos from, std::optional<BlockState> cause) {
    enqueue(ctx, {.kind = Kind::single, .source = from, .target = target, .next = 0, .skip = -1, .depth = 0,
                  .cause = cause ? *cause : ctx.block(from)});
}

void notify_shape(RuleContext& ctx, BlockPos target, BlockPos from) {
    const auto depth = static_cast<std::uint16_t>(ctx.updater().shape_depth + 1);
    if (depth > shape_depth_limit) return;
    enqueue(ctx, {.kind = Kind::shape, .source = from, .target = target, .next = 0, .skip = -1, .depth = depth});
}

void notify_shapes(RuleContext& ctx, BlockPos source) {
    for (auto d : shape_order) notify_shape(ctx, source.relative(d), source);
}

void shape_updates(RuleContext& ctx, BlockPos pos, BlockState prev, BlockState next) {
    indirect_shapes(ctx, pos, prev);
    notify_shapes(ctx, pos);
    indirect_shapes(ctx, pos, next);
}

void set_block_quiet(RuleContext& ctx, BlockPos pos, BlockState next) {
    const auto prev = ctx.block(pos);
    if (prev.is_unloaded() || prev == next) return;
    ctx.write_block(pos, next);
    ctx.record(TraceKind::block_changed, pos, prev.raw(), next.raw());
    // A diode's front is updated before the shape updates (vertical_slice).
    on_placed(ctx, pos, next, prev);
    shape_updates(ctx, pos, prev, next);
}

namespace {
void destroy(RuleContext& ctx, BlockPos pos, void (*drop)(RuleContext&, BlockPos, BlockState)) {
    const auto s = ctx.block(pos);
    if (s.is_air() || s.is_unloaded()) return;
    if (ctx.bundle().rules->id == contracts::portal_rules && vibration::shrieker(s))
        shriek::removed(ctx, pos, s, true);
    // Drops first, then the block goes with full updates, leaving its water
    // when waterlogged.
    if (ctx.updater().dropless != pos) drop(ctx, pos, s);
    // Sea grass and kelp stand in water that they leave too (attached_support,
    // bamboo_support).
    const bool wet = waterlogged(s) || (growth::live(ctx) && growth::sea_plant(s));
    set_block(ctx, pos, wet ? blocks::water_source() : blocks::air());
}

void destroy_and_notify(RuleContext& ctx, BlockPos pos, bool told, void (*drop)(RuleContext&, BlockPos, BlockState), bool loose = false) {
    const auto gone = ctx.block(pos);
    // Dust, repeaters, comparators and rails go without a word, unless only
    // the shape of the block below changed (shaken_loose).
    const bool silent = !loose && (gone.is(BlockType::redstone_wire) || gone.is(BlockType::repeater) || gone.is(BlockType::comparator) || gone.is(BlockType::rail));
    if (told && growth::live(ctx) && !silent && !gone.is_air() && !gone.is_unloaded() && ctx.updater().unheard != pos)
        ctx.record(TraceKind::level_event, pos, 2001, gone.raw());
    destroy(ctx, pos, drop);
    // Nor do sensors hear these, or wool and carpets (sensor_breaks).
    if (!gone.is_air() && !gone.is_unloaded() && !vibration::dampens(gone) && !silent)
        vibration::block(ctx, vibration::Event::block_destroy, pos);
}
} // namespace

void destroy_block(RuleContext& ctx, BlockPos pos, bool told) {
    destroy_and_notify(ctx, pos, told, [](RuleContext& level, BlockPos at, BlockState s) { drop_items(level, at, s); });
}

void break_loose(RuleContext& ctx, BlockPos pos) {
    destroy_and_notify(ctx, pos, true, [](RuleContext& level, BlockPos at, BlockState s) { drop_items(level, at, s); }, growth::live(ctx));
}

void growth::lose_support(RuleContext& ctx, BlockPos pos) {
    destroy_and_notify(ctx, pos, true, drop_unsupported);
}

void destroy_by_command(RuleContext& ctx, BlockPos pos) {
    const auto gone = ctx.block(pos);
    destroy(ctx, pos, drop_without_tool);
    if (!gone.is_air() && !gone.is_unloaded() && !vibration::dampens(gone)) vibration::block(ctx, vibration::Event::block_destroy, pos);
}

bool head_has_base(RuleContext& ctx, BlockPos pos, BlockState head) {
    const auto base = ctx.block(pos.relative(contracts::opposite(head.facing())));
    if (is_piston(base.type())) return base.flag() && base.facing() == head.facing();
    return base.is(BlockType::moving_piston) && base.facing() == head.facing();
}

void update_front(RuleContext& ctx, BlockPos pos, Direction output, std::optional<BlockState> cause) {
    const auto front = pos.relative(output);
    const auto from = cause ? *cause : ctx.block(pos);
    notify_single(ctx, front, pos, from);
    notify_neighbors(ctx, front, contracts::opposite(output), from);
}

void on_shape_changed(RuleContext& ctx, BlockPos target, BlockPos from) {
    const auto s = ctx.block(target);
    const auto d = direction_to(target, from);
    if (!d) return;
    // The water of a waterlogged block moves after any shape update, before
    // the block takes its new shape (waterlogged_flow). Tall sea grass leaves
    // its water alone until it goes itself (attached_support).
    if (!s.is(BlockType::water) && (waterlogged(s) || (growth::live(ctx) && growth::sea_plant(s) && !growth::tall_sea_grass(s)))) schedule(ctx, TickList::fluid, target, s.type(), 5, 0);
    switch (s.type()) {
    // Flowing water flows again when a block that holds a source changes
    // beside it, though that block tells only shapes (random machines).
    case BlockType::water:
        if (growth::live(ctx) && waterlogged(ctx.block(from))) schedule(ctx, TickList::fluid, target, BlockType::water, 5, 0);
        break;
    case BlockType::observer:
        // One that still shines misses the change, even in the tick that ends
        // its pulse (piston_arrivals).
        if (s.facing() == *d && !(s.flag() && growth::live(ctx))) schedule(ctx, TickList::block, target, BlockType::observer, 2, 0);
        break;
    case BlockType::chest: check_chest(ctx, target); break;
    case BlockType::redstone_wire: wire_shape_update(ctx, target, *d); break;
    case BlockType::repeater: repeater_shape_update(ctx, target, *d); break;
    case BlockType::comparator:
        if (*d == Direction::down && !can_survive(ctx, target, s)) break_loose(ctx, target);
        break;
    case BlockType::lever: case BlockType::button: case BlockType::redstone_torch: case BlockType::redstone_wall_torch:
        if (*d == attachment(s) && !can_survive(ctx, target, s)) destroy_block(ctx, target);
        break;
    case BlockType::pressure_plate: case BlockType::weighted_plate:
        if (*d == Direction::down && !can_survive(ctx, target, s)) destroy_block(ctx, target);
        break;
    case BlockType::door: case BlockType::fence_gate: opening_shape_update(ctx, target, *d); break;
    case BlockType::note_block: note_block_shape_update(ctx, target, s, *d); break;
    case BlockType::coral_fan: case BlockType::coral_wall_fan: coral_shape_update(ctx, target, s, *d); break;
    // Wheat off its farmland breaks with its drops, on an update from any side (loot_rolls).
    case BlockType::wheat:
        if (!can_survive(ctx, target, s) || growth::too_dark(ctx, target, s)) destroy_block(ctx, target);
        break;
    case BlockType::piston_head:
        // A head without its base disappears.
        if (*d == contracts::opposite(s.facing()) && !head_has_base(ctx, target, s)) set_block(ctx, target, blocks::air());
        break;
    case BlockType::other:
        if (ctx.bundle().rules->id == contracts::portal_rules && (hooks::hook(s) || hooks::strand(s)))
            hooks::shape(ctx, target, s, *d);
        else if (ctx.bundle().rules->id == contracts::portal_rules && heart_block(s))
            hearts::shape(ctx,target,s);
        else if (ctx.bundle().rules->id == contracts::portal_rules && hearts::resin(s))
            hearts::support(ctx,target,s);
        else if (ctx.bundle().rules->id == contracts::portal_rules && hive_block(s) &&
                 (is_fire(ctx.block(from)) || is_soul_fire(ctx.block(from))))
            hives::broken(ctx,target,s);
        else if (ctx.bundle().rules->id == contracts::portal_rules && catalysts::vein(s))
            catalysts::support(ctx, target, s, *d);
        else if (ctx.bundle().rules->id == contracts::portal_rules && is_sign(s))
            signs::support_change(ctx, target, s, *d);
        else if (ctx.bundle().rules->id == contracts::portal_rules && scaffold::present(s))
            schedule(ctx, TickList::block, target, s.type(), 1, 0);
        else if (ctx.bundle().rules->id == contracts::portal_rules && bell::present(s))
            bell::adjust(ctx, target, s, *d);
        else if (*d == Direction::down && ctx.bundle().rules->id == contracts::portal_rules && is_campfire(s))
            camp::adjust(ctx, target, s);
        else if (is_bubble_column(s) || is_bubble_base(s)) bubble_shape_update(ctx, target, s, *d);
        else if (falls(s) || (ctx.bundle().rules->id == contracts::portal_rules && (brushable(s) || growth::dragon_egg(s)))) {
            if (const auto wet = growth::live(ctx) ? growth::wet_concrete(ctx, target, s) : std::nullopt) set_block_quiet(ctx, target, *wet);
            else schedule_fall(ctx, target);
        }
        else if (is_connector(s)) connector_shape_update(ctx, target, s, *d);
        else if (is_stairs(s)) stairs_shape_update(ctx, target, s, *d);
        else if (is_attached_stem(s) && attached_stem_shape_update(ctx, target, s, *d)) {}
        else if (is_bamboo(s) && bamboo_shape_update(ctx, target, s, *d)) {}
        else if (*d == Direction::down && ctx.bundle().rules->id == contracts::portal_rules &&
                 cake::signal(s) && !cake::supported(ctx, target, s)) destroy_block(ctx, target);
        else if (needs_support(s)) support_shape_update(ctx, target, s, *d);
        else if (is_farmland(s)) farmland_shape_update(ctx, target, *d);
        else if (is_fire(s) || is_soul_fire(s)) fire_shape_update(ctx, target, s);
        else if (is_snowy_dirt(s)) snowy_shape_update(ctx, target, s, *d);
        else if (is_leaves(s)) leaves_shape_update(ctx, target, s, *d);
        else if (is_pointed_dripstone(s)) dripstone_shape_update(ctx, target, s, *d);
        else if (growth::live(ctx) && growth::shape_update(ctx, target, s, *d)) {}
        else portal_shape_update(ctx, target, s, *d);
        break;
    default: break;
    }
}

void on_placed(RuleContext& ctx, BlockPos pos, BlockState state, BlockState previous, bool by_player) {
    const bool fresh = previous.type() != state.type();
    const bool moved_in = previous.is(BlockType::moving_piston);
    switch (state.type()) {
    case BlockType::redstone_wire:
        if (fresh) wire_placed(ctx, pos);
        break;
    // Every state change of a diode updates the block in front.
    case BlockType::repeater: case BlockType::comparator: update_front(ctx, pos, state.facing()); break;
    // A block a piston moved here reacts to its new neighbors.
    case BlockType::redstone_lamp:
        if (moved_in) check_lamp(ctx, pos);
        break;
    case BlockType::piston: case BlockType::sticky_piston:
        if (fresh) check_piston(ctx, pos);
        break;
    case BlockType::hopper:
        if (fresh) check_hopper(ctx, pos);
        break;
    // Every change of water schedules its next fluid tick.
    case BlockType::water: schedule(ctx, TickList::fluid, pos, BlockType::water, 5, 0); break;
    case BlockType::chest:
        if (fresh) check_chest(ctx, pos);
        break;
    // Every full composter, however it came to be, gets ready 20 ticks later
    // (composter_break: one set full).
    case BlockType::composter:
        if (state.level() == 7) schedule(ctx, TickList::block, pos, BlockType::composter, 20, 0);
        break;
    // Every state of a torch updates around it.
    case BlockType::redstone_torch: case BlockType::redstone_wall_torch: torch_updates(ctx, pos, state); break;
    case BlockType::observer:
        // A piston move starts a pulse here. Explicit operator placements
        // schedule their check before the write in the command handler.
        if (moved_in) {
            // One moved in the middle of its pulse ends it on arrival, seen
            // only by the block behind it, and starts none (piston_arrivals).
            if (state.flag() && growth::live(ctx)) {
                const auto dark = state.with_flag(false);
                ctx.write_block(pos, dark);
                ctx.record(TraceKind::block_changed, pos, state.raw(), dark.raw());
                update_front(ctx, pos, contracts::opposite(state.facing()), state);
                break;
            }
            schedule(ctx, TickList::block, pos, BlockType::observer, 2, 0);
        }
        break;
    case BlockType::coral_fan: case BlockType::coral_wall_fan:
        if (!same_block(previous, state)) coral_placed(ctx, pos, state);
        break;
    // A rail of another block or moved in takes its shape.
    case BlockType::rail:
        if (!same_block(previous, state)) rail_placed(ctx, pos, by_player && state.flag());
        break;
    case BlockType::other:
        if (ctx.bundle().rules->id == contracts::portal_rules && nests::pending(state)) {
            if (!same_block(previous, state)) {
                nests::arm(ctx, pos, state);
                // A sniffer egg is heard wherever it comes from (sensor_sources).
                if (registry::game_name(*registry::block_of(state.registry_state())) == "sniffer_egg")
                    vibration::block(ctx, vibration::Event::block_place, pos);
            }
            break;
        }
        if (ctx.bundle().rules->id == contracts::portal_rules && bulb::present(state)) {
            if (!same_block(previous, state)) bulb::update(ctx, pos, state);
            break;
        }
        if (ctx.bundle().rules->id == contracts::portal_rules && heart_block(state)) {
            // A player's heart already checked its logs before the item's block_state
            // was applied. Checking again here would erase an explicit awake state.
            if (!by_player && !same_block(state, previous)) hearts::shape(ctx, pos, state);
            break;
        }
        if (ctx.bundle().rules->id == contracts::portal_rules && scaffold::present(state)) {
            // It looks again after each of its own changes, before its neighbors do (left_cells).
            schedule(ctx, TickList::block, pos, state.type(), 1, 0);
            break;
        }
        if (ctx.bundle().rules->id == contracts::portal_rules && hooks::strand(state) && !same_block(previous, state)) {
            hooks::placed(ctx, pos, state);
            break;
        }
        if (ctx.bundle().rules->id == contracts::portal_rules && !same_block(state, previous))
            sponge::update(ctx, pos, state, true);
        // Every change of lava hardens it or schedules its next fluid tick.
        if (is_lava(state)) lava_changed(ctx, pos, state);
        else if (is_bubble_base(state)) schedule(ctx, TickList::block, pos, state.type(), 20, 0);
        else if (falls(state) || (ctx.bundle().rules->id == contracts::portal_rules &&
                                  (brushable(state) || growth::dragon_egg(state)) && !same_block(state, previous))) schedule_fall(ctx, pos);
        // TNT placed or moved in where redstone reaches it is primed.
        else if (is_tnt(state) && !is_tnt(previous)) check_tnt(ctx, pos);
        else if (is_fire(state) || is_soul_fire(state)) fire_placed(ctx, pos, state, previous);
        else if (is_frosted_ice(state)) frosted_ice_placed(ctx, pos);
        // Sugar cane or a cactus moved in where it cannot stay breaks a tick later.
        else if (moved_in) check_support_later(ctx, pos, state);
        if (growth::live(ctx)) growth::placed(ctx, pos, state);
        break;
    default: break;
    }
}

void on_removed(RuleContext& ctx, BlockPos pos, BlockState previous) {
    if (!previous.is_air() && ctx.bundle().rules->id == contracts::portal_rules &&
        village::site_kind(previous) == village::SiteKind::job)
        village::release_work(ctx, pos);
    switch (previous.type()) {
    case BlockType::redstone_wire: wire_removed(ctx, pos, previous); break;
    case BlockType::repeater: case BlockType::comparator: update_front(ctx, pos, previous.facing(), previous); break;
    case BlockType::observer:
        if (previous.flag()) update_front(ctx, pos, contracts::opposite(previous.facing()), previous);
        break;
    case BlockType::lever:
        if (previous.flag()) {
            notify_neighbors(ctx, pos, std::nullopt, previous);
            notify_neighbors(ctx, pos.relative(lever_attachment(previous)), std::nullopt, previous);
        }
        break;
    case BlockType::button: button_removed(ctx, pos, previous); break;
    // A head removed by anything but its piston takes its extended base,
    // which drops (an explosion: honey_more).
    case BlockType::piston_head: {
        const auto base = pos.relative(contracts::opposite(previous.facing()));
        if (head_has_base(ctx, pos, previous) && is_piston(ctx.block(base).type())) destroy_block(ctx, base);
        break;
    }
    case BlockType::pressure_plate: case BlockType::weighted_plate: plate_removed(ctx, pos, previous); break;
    case BlockType::redstone_torch: case BlockType::redstone_wall_torch: torch_updates(ctx, pos, previous); break;
    case BlockType::rail: rail_removed(ctx, pos, previous); break;
    case BlockType::other:
        if (ctx.bundle().rules->id == contracts::portal_rules) hooks::removed(ctx, pos, previous);
        break;
    default: break;
    }
}

namespace {
bool is_head(BlockState s) {
    const auto name = growth::name_of(s);
    return name.ends_with("_head") || name.ends_with("_skull");
}

// A mob's head shows whether power reaches it, without telling its neighbors
// (drained_blocks).
void check_head(RuleContext& ctx, BlockPos pos, BlockState s) {
    const bool powered = has_neighbor_signal(ctx, pos);
    if ((growth::value_of(s, "powered") == "true") != powered)
        set_block_quiet(ctx, pos, growth::with(s, "powered", powered ? "true" : "false"));
}
} // namespace

void on_neighbor_changed(RuleContext& ctx, BlockPos target, BlockPos from, BlockState cause) {
    const auto s = ctx.block(target);
    if (ctx.bundle().rules->id == contracts::portal_rules && nests::pending(s)) {
        nests::neighbor(ctx, target, s);
        return;
    }
    switch (s.type()) {
    case BlockType::redstone_wire:
        if (!can_survive(ctx, target, s)) destroy_block(ctx, target);
        else update_wire(ctx, target, direction_to(from, target));
        break;
    case BlockType::repeater:
        if (!can_survive(ctx, target, s)) break_unsupported(ctx, target, s);
        else check_repeater(ctx, target);
        break;
    case BlockType::comparator:
        if (!can_survive(ctx, target, s)) break_unsupported(ctx, target, s);
        else check_comparator(ctx, target);
        break;
    case BlockType::redstone_lamp: check_lamp(ctx, target); break;
    case BlockType::redstone_torch: case BlockType::redstone_wall_torch: check_torch(ctx, target, s); break;
    case BlockType::door: case BlockType::trapdoor: case BlockType::fence_gate: check_opening(ctx, target, from); break;
    case BlockType::note_block: check_note_block(ctx, target, s); break;
    case BlockType::rail: check_rail(ctx, target, cause); break;
    case BlockType::piston: case BlockType::sticky_piston: check_piston(ctx, target); break;
    // A head passes what it hears on to its base (piston_heads).
    case BlockType::piston_head:
        if (ctx.bundle().rules->id == contracts::portal_rules && head_has_base(ctx, target, s))
            notify_single(ctx, target.relative(contracts::opposite(s.facing())), target, cause);
        break;
    case BlockType::hopper: check_hopper(ctx, target); break;
    case BlockType::dispenser: check_dispenser(ctx, target); break;
    case BlockType::crafter: check_crafter(ctx, target); break;
    case BlockType::water: schedule(ctx, TickList::fluid, target, BlockType::water, 5, 0); break;
    case BlockType::other:
        if (is_lava(s)) lava_changed(ctx, target, s);
        else if (is_tnt(s)) check_tnt(ctx, target);
        else if (is_big_dripleaf(s)) dripleaf_neighbor_changed(ctx, target, s);
        else if (is_frosted_ice(s)) frosted_ice_neighbor_changed(ctx, target, cause);
        else if (ctx.bundle().rules->id == contracts::portal_rules) {
            if (bell::present(s)) bell::power(ctx, target, s);
            else if (command_cell::mode(s)) command_cell::neighbor(ctx, target, s);
            else if (editor_cell::kind(s) != editor_cell::Kind::none) editor_cell::neighbor(ctx, target, s);
            else if (bulb::present(s)) bulb::update(ctx, target, s);
            else if (is_head(s)) check_head(ctx, target, s);
            else sponge::update(ctx, target, s, false);
        }
        break;
    default: break;
    }
}

bool schedule(RuleContext& ctx, TickList list, BlockPos pos, BlockType block, std::uint32_t delay, std::int8_t priority) {
    if (ctx.has_tick(list, pos, block)) return false;
    const Tick due = ctx.now() + delay;
    const auto seq = ctx.record(TraceKind::tick_scheduled, pos, tick_code(list, block), due,
                                static_cast<std::uint64_t>(priority + 128));
    ctx.add_tick(list, pos, block, due, priority, seq);
    return true;
}

bool queue_block_event(RuleContext& ctx, const BlockEvent& event) {
    if (ctx.has_block_event(event)) return false;
    const auto seq = ctx.record(TraceKind::block_event_queued, event.pos, static_cast<std::uint64_t>(event.block),
                                event.event, event.param);
    ctx.add_block_event(event, seq);
    return true;
}

} // namespace detail
} // namespace circuit::gameplay

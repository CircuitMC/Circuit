// SPDX-License-Identifier: AGPL-3.0-only
#include "pale_heart.hpp"
#include "hive.hpp"
#include "block_jobs.hpp"
#include "command_tick.hpp"
#include "sensor.hpp"
#include "shrieker.hpp"
#include "catalyst.hpp"
#include "conduit_tick.hpp"
#include "trial_rules.hpp"
#include "campfire_use.hpp"
#include "sign_use.hpp"
#include "scaffolding.hpp"
#include "pottery.hpp"
#include "bell.hpp"
#include "growth.hpp"
#include "internal.hpp"
#include "gateway.hpp"
#include "tripwire.hpp"
#include "jukebox_use.hpp"
#include "passive_spawn.hpp"

namespace circuit::gameplay {
using namespace detail;

void run_scheduled_tick(RuleContext& ctx, TickList list, const ScheduledTick& tick) {
    const auto s = ctx.block(tick.pos);
    // A precise job follows the fluid, including a water source held
    // inside another block. Coarse jobs retain their original rules.
    const bool matches = list == TickList::fluid && tick.registry_target
        ? tick.registry_target == fluid_ticks::target(s)
        : (list == TickList::fluid && tick.block == BlockType::water && is_bubble_column(s)) ||
          (matches_tick_target(tick, s) &&
           (list != TickList::fluid || tick.block != BlockType::other || is_lava(s) || waterlogged(s) || (growth::live(ctx) && growth::sea_plant(s))));
    ctx.record(TraceKind::tick_executed, tick.pos, tick_code(list, tick.block), matches);
    if (!matches) return;
    if (list == TickList::fluid) {
        if (tick.block == BlockType::water || waterlogged(s) || (growth::live(ctx) && growth::sea_plant(s))) tick_water(ctx, tick.pos, s);
        else if (is_lava(s)) tick_lava(ctx, tick.pos, s);
        return;
    }
    switch (tick.block) {
    case BlockType::repeater: tick_repeater(ctx, tick.pos, s); break;
    case BlockType::redstone_lamp: tick_lamp(ctx, tick.pos, s); break;
    case BlockType::observer: tick_observer(ctx, tick.pos, s); break;
    case BlockType::comparator: tick_comparator(ctx, tick.pos, s); break;
    case BlockType::redstone_torch: case BlockType::redstone_wall_torch: tick_torch(ctx, tick.pos, s); break;
    case BlockType::button: tick_button(ctx, tick.pos, s); break;
    case BlockType::pressure_plate: case BlockType::weighted_plate: tick_plate(ctx, tick.pos, s); break;
    case BlockType::target: tick_target(ctx, tick.pos, s); break;
    case BlockType::rail: tick_rail(ctx, tick.pos, s); break;
    case BlockType::coral_fan: case BlockType::coral_wall_fan: tick_coral(ctx, tick.pos, s); break;
    case BlockType::dispenser: tick_dispenser(ctx, tick.pos, s); break;
    case BlockType::crafter: tick_crafter(ctx, tick.pos, s); break;
    case BlockType::lectern: tick_lectern(ctx, tick.pos, s); break;
    case BlockType::chest: case BlockType::barrel: case BlockType::ender_chest: tick_viewers(ctx, tick.pos); break;
    case BlockType::composter: tick_composter(ctx, tick.pos, s); break;
    case BlockType::other:
        switch (block_job(s, ctx.bundle().rules->id == contracts::portal_rules)) {
        case BlockJob::none: break;
        case BlockJob::tripwire: hooks::tick(ctx, tick.pos, s); break;
        case BlockJob::command: command_cell::tick(ctx, tick.pos, s); break;
        case BlockJob::scaffold: scaffold::tick(ctx, tick.pos, s); break;
        case BlockJob::sensor: vibration::expire(ctx, tick.pos, s); break;
        case BlockJob::shrieker: shriek::expire(ctx, tick.pos, s); break;
        case BlockJob::catalyst: catalysts::expire(ctx, tick.pos, s); break;
        case BlockJob::rod: reset_rod(ctx, tick.pos, s); break;
        case BlockJob::bubble: tick_bubble_column(ctx, tick.pos, s); break;
        case BlockJob::support: support_tick(ctx, tick.pos, s); break;
        case BlockJob::dripleaf: tick_dripleaf(ctx, tick.pos, s); break;
        case BlockJob::farmland: tick_farmland(ctx, tick.pos); break;
        case BlockJob::fire: tick_fire(ctx, tick.pos, s); break;
        case BlockJob::nest: nests::tick(ctx, tick.pos, s); break;
        case BlockJob::dried_ghast: tick_dried_ghast(ctx, tick.pos, s); break;
        case BlockJob::frosted_ice: tick_frosted_ice(ctx, tick.pos, s); break;
        case BlockJob::leaves: tick_leaves(ctx, tick.pos, s); break;
        case BlockJob::dripstone: tick_dripstone(ctx, tick.pos, s); break;
        case BlockJob::cauldron: tick_cauldron(ctx, tick.pos, s); break;
        case BlockJob::eyeblossom: (void)turn_eyeblossom(ctx, tick.pos, s); break;
        case BlockJob::falling: tick_falling_block(ctx, tick.pos, s); break;
        case BlockJob::growth: growth::block_tick(ctx, tick.pos, s); break;
        }
        break;
    default: break;
    }
}

void run_block_event(RuleContext& ctx, const BlockEvent& event) {
    const auto s = ctx.block(event.pos);
    const bool matches = s.type() == event.block;
    ctx.record(TraceKind::block_event_executed, event.pos, static_cast<std::uint64_t>(event.block), event.event, matches);
    if (!matches) return;
    if (is_piston(event.block)) run_piston_event(ctx, event, s);
    else if (event.block == BlockType::note_block) run_note_event(ctx, s);
    else if (event.block == BlockType::other && event.event == 4 && !event.param &&
             ctx.bundle().rules->id == contracts::portal_rules && gateway::block(s))
        ctx.record(TraceKind::gateway_pulse, event.pos);
    else if (event.block == BlockType::other && event.event == 3 && event.param >= 2 && event.param <= 5 &&
             ctx.bundle().rules->id == contracts::portal_rules && bell::present(s))
        ctx.record(TraceKind::bell_swing, event.pos, event.param);
    else if (event.block == BlockType::other && event.event == 2 && event.param <= 1 &&
             ctx.bundle().rules->id == contracts::portal_rules && is_decorated_pot(s))
        ctx.record(TraceKind::decorated_pot_wobble, event.pos, event.param);
    else if (event.block == BlockType::other && event.event == 1 && !event.param &&
             ctx.bundle().rules->id == contracts::portal_rules && is_passive_spawner(s)) {
        if (const auto* cage = ctx.peek_block_entity(event.pos); cage && cage->spawner)
            ctx.record(TraceKind::spawner_reset, event.pos, 1, 1);
    }
}

void run_block_entity(RuleContext& ctx, BlockPos pos) {
    const auto s = ctx.block(pos);
    if (s.is(BlockType::hopper)) tick_hopper(ctx, pos, s);
    else if (s.is(BlockType::moving_piston)) tick_moving_piston(ctx, pos);
    else if (s.is(BlockType::daylight_detector)) tick_daylight_detector(ctx, pos, s);
    else if (s.is(BlockType::furnace)) tick_furnace(ctx, pos, s);
    else if (s.is(BlockType::crafter)) tick_crafter_entity(ctx, pos, s);
    else if (s.is(BlockType::brewing_stand)) tick_brewing_stand(ctx, pos, s);
    else if (s.is(BlockType::beacon)) tick_beacon(ctx, pos);
    else if (ctx.bundle().rules->id == contracts::portal_rules && jukebox_record(s)) detail::music::tick(ctx, pos);
    else if (ctx.bundle().rules->id == contracts::portal_rules && vibration::sensor(s)) vibration::tick(ctx, pos, s);
    else if (ctx.bundle().rules->id == contracts::portal_rules && vibration::shrieker(s)) detail::shriek::tick(ctx, pos, s);
    else if (ctx.bundle().rules->id == contracts::portal_rules && conduit::block(s)) detail::tick_conduit(ctx, pos);
    else if (ctx.bundle().rules->id == contracts::portal_rules && trial_cell::kind(s) == trial_cell::Kind::vault)
        detail::trial_rules::tick_vault(ctx, pos, s);
    else if (ctx.bundle().rules->id == contracts::portal_rules && trial_cell::kind(s) == trial_cell::Kind::spawner)
        detail::trial_rules::tick_spawner(ctx, pos, s);
    else if (ctx.bundle().rules->id == contracts::portal_rules && gateway::block(s)) detail::gates::tick(ctx, pos);
    else if (ctx.bundle().rules->id == contracts::portal_rules && catalyst::block(s)) detail::catalysts::tick(ctx, pos);
    else if (ctx.bundle().rules->id == contracts::portal_rules && is_sign(s)) detail::signs::tick(ctx, pos);
    else if (ctx.bundle().rules->id == contracts::portal_rules && heart_block(s)) detail::hearts::tick(ctx, pos, s);
    else if (ctx.bundle().rules->id == contracts::portal_rules && hive_block(s)) detail::hives::tick(ctx, pos, s);
    else if (ctx.bundle().rules->id == contracts::portal_rules && is_campfire(s)) detail::camp::tick(ctx, pos, s);
    else if (is_passive_spawner(s)) animal::tick_spawner(ctx, pos);
}

} // namespace circuit::gameplay

// SPDX-License-Identifier: AGPL-3.0-only
#include "pale_heart.hpp"
#include "command_tick.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/decorated_pot.hpp>
#include "internal.hpp"
#include "wall_mount.hpp"
#include <circuit/gameplay/copper_bulb.hpp>
#include "cart.hpp"
#include "jukebox_use.hpp"
#include "cake.hpp"
#include "block_output.hpp"
#include <charconv>
#include <vector>
#include <algorithm>

namespace circuit::gameplay::detail {
namespace {
constexpr std::uint32_t comparator_delay = 2;
constexpr std::uint8_t no_output = 255;

// The outputs of all registry states.
const std::vector<std::uint8_t>& outputs() {
    static const auto table = [] {
        std::vector<std::uint8_t> out;
        for (std::uint32_t i = 0; i < registry::block_count(); ++i) {
            const auto block = registry::block(i);
            if (out.size() < block.first_state + block.state_count) out.resize(block.first_state + block.state_count, no_output);
            const auto name = registry::game_name(i);
            const bool layered = name == "water_cauldron" || name == "powder_snow_cauldron";
            const bool hive = name == "beehive" || name == "bee_nest", anchor = name == "respawn_anchor";
            for (std::uint32_t n = 0; n < block.state_count; ++n) {
                const auto s = BlockState::registered(block.first_state + n);
                auto& value = out[block.first_state + n];
                if (const auto lit = bulb::signal(s)) value = *lit;
                else if (const auto food = cake::signal(s)) value = *food;
                else if (name == "cauldron") value = 0;
                else if (name == "lava_cauldron") value = 3;
                if (!layered && !hive && !anchor) continue;
                for (const auto& [key, text] : registry::properties(block.first_state + n)) {
                    if (key != "level" && key != "honey_level" && key != "charges") continue;
                    std::from_chars(text.data(), text.data() + text.size(), value);
                    if (anchor) value = static_cast<std::uint8_t>(value * 15 / 4); // full at 4 charges
                }
            }
        }
        return out;
    }();
    return table;
}

// Rear input: a container, lectern or composter (its level) behind, or the
// power behind (dust whatever its shape); one of them behind a conductor
// replaces a weaker signal.
std::int32_t rear_input(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto back = contracts::opposite(s.facing());
    const auto behind = pos.relative(back);
    const auto b = ctx.block(behind);
    // A chiseled bookshelf gives the last slot touched, plus one.
    const auto shelf = [&](BlockPos at) {
        const auto* be = ctx.peek_block_entity(at);
        return be ? be->signal : 0;
    };
    if (b.is(BlockType::chiseled_bookshelf)) return shelf(behind);
    if (is_container(b.type())) return container_signal(ctx, behind, b);
    if (b.is(BlockType::lectern)) return lectern_signal(ctx, behind);
    if (b.is(BlockType::composter)) return b.level();
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        if (vibration::sensor(b)) return vibration::analog(ctx, behind, b);
        if (command_cell::mode(b)) return command_cell::strength(ctx, behind);
        if (is_decorated_pot(b)) return container_signal(ctx, behind, b);
        if (jukebox_record(b)) return music::signal(ctx, behind);
        if (heart_block(b)) return hearts::signal(ctx,behind);
        if (const auto output = state_output(b)) return *output;
    }
    if (contracts::has_player_rules(ctx.bundle().rules->id) && has_portal_eye(b)) return 15;
    if (is_detector_rail(b)) return cart::detector(ctx, behind);
    auto power = diode_input(ctx, behind, b, s.facing());
    if (power < 15 && is_conductor(b)) {
        const auto further = behind.relative(back);
        const auto source = ctx.block(further);
        const bool current = ctx.bundle().rules->id == contracts::portal_rules;
        if (current && source.is_air())
            if (const int frame = walls::output(ctx, further, back); frame >= 0) return frame;
        if (source.is(BlockType::chiseled_bookshelf)) power = shelf(further);
        else if (is_container(source.type()) || (current && is_decorated_pot(source)))
            power = container_signal(ctx, further, source);
        else if (source.is(BlockType::lectern)) power = lectern_signal(ctx, further);
        else if (source.is(BlockType::composter)) power = source.level();
        else if (contracts::has_player_rules(ctx.bundle().rules->id) && has_portal_eye(source)) power = 15;
        else if (current && command_cell::mode(source)) power = command_cell::strength(ctx, further);
        else if (current && vibration::sensor(source)) power = vibration::analog(ctx, further, source);
        else if (is_detector_rail(source)) power = cart::detector(ctx, further);
        else if (current) {
            if (jukebox_record(source)) power = music::signal(ctx, further);
            else if (heart_block(source)) power = hearts::signal(ctx, further);
            else if (const auto value = state_output(source)) power = *value;
        }
    }
    return power;
}

// Side inputs: redstone blocks, dust of any shape, and the strong power of
// diodes and observers facing in. No power through blocks.
std::int32_t side_input(RuleContext& ctx, BlockPos pos, BlockState s) {
    std::int32_t best = 0;
    for (auto d : {contracts::clockwise(s.facing()), contracts::counter_clockwise(s.facing())}) {
        const auto at = pos.relative(d);
        const auto n = ctx.block(at);
        std::int32_t v = 0;
        if (n.is(BlockType::redstone_block)) v = 15;
        else if (n.is(BlockType::redstone_wire)) v = n.level();
        else v = direct(ctx, at, n, contracts::opposite(d), true);
        best = std::max(best, v);
    }
    return best;
}

} // namespace

std::optional<std::uint8_t> state_output(BlockState s) {
    if (!s.is(BlockType::other)) return std::nullopt;
    const auto value = outputs().at(s.registry_state());
    return value == no_output ? std::nullopt : std::optional(value);
}

std::int32_t comparator_output(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto rear = rear_input(ctx, pos, s);
    if (!rear) return 0;
    const auto side = side_input(ctx, pos, s);
    if (s.level() == 1) return rear > side ? rear - side : 0; // subtract
    return rear >= side ? rear : 0;                                                      // compare
}

void check_comparator(RuleContext& ctx, BlockPos pos) {
    const auto s = ctx.block(pos);
    if (!s.is(BlockType::comparator)) return;
    const auto* be = ctx.peek_block_entity(pos);
    if (!be) return;
    const auto target = comparator_output(ctx, pos, s);
    // A comparator feeding another diode schedules at -1, otherwise at 0.
    if (target != be->signal || (target > 0) != s.flag())
        schedule(ctx, TickList::block, pos, BlockType::comparator, comparator_delay, feeds_diode(ctx, pos, s) ? -1 : 0);
}

void refresh_comparator(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be) return;
    const auto next = comparator_output(ctx, pos, s);
    const auto previous = be->signal;
    if (next != previous) {
        ctx.block_entity(pos)->signal = next;
        ctx.record(TraceKind::signal_changed, pos, previous, next);
    }
    // In compare mode the front is updated even when the signal stays; a
    // change of the powered state updates it once more (see on_placed).
    if (next == previous && s.level() == 1) return;
    if ((next > 0) != s.flag()) set_block_quiet(ctx, pos, s.with_flag(next > 0));
    update_front(ctx, pos, s.facing());
}

void tick_comparator(RuleContext& ctx, BlockPos pos, BlockState s) { refresh_comparator(ctx, pos, s); }

void container_changed(RuleContext& ctx, BlockPos pos) {
    // A comparator that lost its support breaks when it hears of the
    // container (hopper_comparators).
    const auto hear = [&](BlockPos at) {
        if (ctx.bundle().rules->id == contracts::portal_rules && !can_survive(ctx, at, ctx.block(at))) notify_single(ctx, at, pos);
        else check_comparator(ctx, at);
    };
    for (auto d : spread_order) {
        const auto n = pos.relative(d);
        const auto ns = ctx.block(n);
        if (ns.is(BlockType::comparator)) {
            hear(n);
        } else if (is_conductor(ns)) {
            const auto m = n.relative(d);
            if (ctx.block(m).is(BlockType::comparator)) hear(m);
        }
    }
}

} // namespace circuit::gameplay::detail

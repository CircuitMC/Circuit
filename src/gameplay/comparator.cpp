// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "cake.hpp"
#include <algorithm>

namespace circuit::gameplay::detail {
namespace {
constexpr std::uint32_t comparator_delay = 2;

// Rear input: a container, lectern or composter (its level) behind, or the
// power behind (dust whatever its shape); one of them behind a conductor
// replaces a weaker signal.
std::uint8_t rear_input(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto back = contracts::opposite(s.facing());
    const auto behind = pos.relative(back);
    const auto b = ctx.block(behind);
    // A chiseled bookshelf gives the last slot touched, plus one.
    const auto shelf = [&](BlockPos at) {
        const auto* be = ctx.peek_block_entity(at);
        return be ? be->signal : std::uint8_t{0};
    };
    if (b.is(BlockType::chiseled_bookshelf)) return shelf(behind);
    if (is_container(b.type())) return container_signal(ctx, behind);
    if (b.is(BlockType::lectern)) return lectern_signal(ctx, behind);
    if (b.is(BlockType::composter)) return b.level();
    if (ctx.bundle().rules->id == contracts::portal_rules)
        if (const auto output = cake::signal(b)) return *output;
    if (contracts::has_player_rules(ctx.bundle().rules->id) && has_portal_eye(b)) return 15;
    // A detector rail is read too: 0, as no minecart has contents.
    if (is_detector_rail(b)) return 0;
    auto power = diode_input(ctx, pos, s);
    if (power < 15 && is_conductor(b)) {
        const auto further = behind.relative(back);
        if (ctx.block(further).is(BlockType::chiseled_bookshelf)) power = shelf(further);
        else if (is_container(ctx.block(further).type())) power = container_signal(ctx, further);
        else if (ctx.block(further).is(BlockType::lectern)) power = lectern_signal(ctx, further);
        else if (ctx.block(further).is(BlockType::composter)) power = ctx.block(further).level();
        else if (contracts::has_player_rules(ctx.bundle().rules->id) && has_portal_eye(ctx.block(further))) power = 15;
        else if (is_detector_rail(ctx.block(further))) power = 0;
        else if (ctx.bundle().rules->id == contracts::portal_rules)
            power = cake::signal(ctx.block(further)).value_or(power);
    }
    return power;
}

// Side inputs: redstone blocks, dust of any shape, and the strong power of
// diodes and observers facing in. No power through blocks.
std::uint8_t side_input(RuleContext& ctx, BlockPos pos, BlockState s) {
    std::uint8_t best = 0;
    for (auto d : {contracts::clockwise(s.facing()), contracts::counter_clockwise(s.facing())}) {
        const auto at = pos.relative(d);
        const auto n = ctx.block(at);
        std::uint8_t v = 0;
        if (n.is(BlockType::redstone_block)) v = 15;
        else if (n.is(BlockType::redstone_wire)) v = n.level();
        else v = direct(ctx, at, n, contracts::opposite(d), true);
        best = std::max(best, v);
    }
    return best;
}

} // namespace

std::uint8_t comparator_output(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto rear = rear_input(ctx, pos, s);
    const auto side = side_input(ctx, pos, s);
    if (s.level() == 1) return rear > side ? static_cast<std::uint8_t>(rear - side) : 0; // subtract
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
    auto* be = ctx.block_entity(pos);
    if (!be) return;
    const auto next = comparator_output(ctx, pos, s);
    const auto previous = be->signal;
    if (next != previous) {
        be->signal = next;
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
    for (auto d : spread_order) {
        const auto n = pos.relative(d);
        const auto ns = ctx.block(n);
        if (ns.is(BlockType::comparator)) {
            check_comparator(ctx, n);
        } else if (is_conductor(ns)) {
            const auto m = n.relative(d);
            if (ctx.block(m).is(BlockType::comparator)) check_comparator(ctx, m);
        }
    }
}

} // namespace circuit::gameplay::detail

// SPDX-License-Identifier: AGPL-3.0-only
#include "scaffolding.hpp"
#include "cake.hpp"
#include "internal.hpp"
#include "growth.hpp"
#include "block_items.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>

namespace circuit::gameplay::scaffold {
namespace {
using contracts::Direction;
using contracts::ErrorCode;

struct State {
    unsigned distance{};
    bool bottom{}, water{};

    unsigned key() const { return distance * 4 + 2 * bottom + water; }
};

struct Layout {
    std::uint32_t base{};
    std::array<State, 32> states{};
    std::array<std::uint32_t, 32> ids{};

    Layout() {
        const auto id = registry::find_block(registry::releases().front(), "scaffolding").value();
        const auto block = registry::block(id);
        base = block.first_state;
        for (unsigned i = 0; i < block.state_count; ++i) {
            State& s = states.at(i);
            for (const auto& [name, value] : registry::properties(base + i)) {
                if (name == "bottom") s.bottom = value == "true";
                else if (name == "waterlogged") s.water = value == "true";
                else if (name == "distance") s.distance = static_cast<unsigned>(value.front() - '0');
            }
            ids.at(s.key()) = base + i;
        }
    }

    State read(BlockState state) const { return states.at(state.registry_state() - base); }
    BlockState state(State s) const { return BlockState::registered(ids.at(s.key())); }
};

const Layout& layout() {
    static const Layout value;
    return value;
}

// A column carries its distance straight up. Each horizontal step
// consumes one more block of the span, up to the unstable value seven.
State support(RuleContext& ctx, BlockPos pos, bool water) {
    const auto below = ctx.block(pos.relative(Direction::down));
    const bool column = present(below);
    unsigned distance = 7;
    if (column) distance = layout().read(below).distance;
    else if (const auto id = physics::registry_state_of(below);
             id && registry::sturdy_face(*id, Direction::up, ctx.bundle().schema.content_release))
        distance = 0;
    if (distance > 1) {
        for (const auto side : detail::spread_order) {
            const auto neighbor = ctx.block(pos.relative(side));
            if (present(neighbor)) distance = std::min(distance, layout().read(neighbor).distance + 1);
        }
    }
    return {distance, distance != 0 && !column, water};
}
} // namespace

bool present(BlockState s) {
    return s.is(BlockType::other) && s.registry_state() - layout().base < layout().states.size();
}

Plan place(RuleContext& ctx, const contracts::PlayerUse& use, const PlayerInventory& inv, BlockState clicked) {
    const auto& held = inv.slots[use.slot];
    if (held.empty() || held.item != items::scaffolding || !detail::cake::active(ctx, use, inv) ||
        detail::has_block_payload(held.components))
        return std::unexpected(ErrorCode::not_usable);
    const bool extending = present(clicked);
    const bool replace = !extending && block_replaceable(clicked);
    if (!(use.reach & (replace || extending ? 1 : 2))) return std::unexpected(ErrorCode::out_of_reach);
    const auto direction = extending ? extension(use) : use.face;
    const bool horizontal = direction != Direction::up && direction != Direction::down;
    auto target = use.pos;
    for (unsigned steps = 1;; ++steps) {
        if (horizontal && steps > 7) return std::unexpected(ErrorCode::out_of_reach);
        if (!replace) target = target.relative(direction);
        if (!in_world(ctx.world(), target)) return std::unexpected(ErrorCode::out_of_bounds);
        if (!ctx.chunk_generation(contracts::chunk_of(target))) return std::unexpected(ErrorCode::unloaded_chunk);
        if (!extending || !present(ctx.block(target))) break;
    }
    const auto here = ctx.block(target);
    if (!block_replaceable(here)) return std::unexpected(ErrorCode::occupied);
    const auto next = support(ctx, target, detail::growth::live(ctx) ? detail::block_items::in_water(here) : here == blocks::water_source());
    if (!extending && next.distance == 7) return std::unexpected(ErrorCode::not_usable);
    // Support decides if the item fits. Its block_state then sets the
    // initial distance, before the scheduled support check (clicking_contents).
    const auto placed = detail::item_placement(ctx, layout().state(next), held.components);
    if (!placed) return std::unexpected(ErrorCode::unsupported);
    return [&ctx, use, held, target, state = *placed] {
        if (use.survival) {
            auto& inventory = ctx.player(use.player);
            auto& slot = inventory.slots[use.slot];
            if (--slot.count == 0) slot = {};
            detail::record_slot(ctx, inventory, use.slot);
        }
        set_block(ctx, target, state);
        ctx.credit(use.player, {.trigger = "minecraft:placed_block", .at = target, .stack = held,
                                 .block_state = ctx.block(target).raw()});
        ctx.record(contracts::TraceKind::scaffold_place, target, state.raw(), use.player.hi, use.player.lo);
    };
}

std::optional<BlockState> landing(RuleContext& ctx, BlockPos pos, BlockState carried, BlockState here) {
    if (support(ctx, pos, false).distance == 7) return std::nullopt;
    auto state = layout().read(carried);
    state.water = here.is(BlockType::water);
    // Landing leaves the old distance in place until the scheduled tick.
    return layout().state(state);
}

void tick(RuleContext& ctx, BlockPos pos, BlockState state) {
    const auto old = layout().read(state);
    auto next = support(ctx, pos, old.water);
    if (next.distance < 7) {
        const auto updated = layout().state(next);
        if (updated != state) set_block(ctx, pos, updated);
    } else if (old.distance == 7) {
        next.water = false;
        detail::spawn_falling_block(ctx, pos, layout().state(next), old.water ? blocks::water_source() : blocks::air());
    } else {
        ctx.record(contracts::TraceKind::level_event, pos, 2001, state.raw());
        detail::destroy_block(ctx, pos, false);
    }
}
} // namespace circuit::gameplay::scaffold

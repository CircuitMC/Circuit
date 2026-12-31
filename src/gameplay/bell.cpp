// SPDX-License-Identifier: AGPL-3.0-only
#include "bell.hpp"
#include "village_life.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/items.hpp>
#include <array>
#include <string_view>

namespace circuit::gameplay::bell {
namespace {
using contracts::Direction;
using contracts::opposite;

enum class Mount : unsigned { floor, ceiling, single_wall, double_wall };
struct State {
    Mount mount{};
    Direction facing{Direction::north};
    bool powered{};

    unsigned key() const {
        return (std::to_underlying(mount) * 4 + std::to_underlying(facing) - 2) * 2 + powered;
    }
    bool on_wall() const { return mount == Mount::single_wall || mount == Mount::double_wall; }
};

struct Layout {
    std::uint32_t base{};
    std::array<State, 32> states{};
    std::array<std::uint32_t, 32> ids{};

    Layout() {
        const auto id = registry::find_block(registry::releases().front(), "bell").value();
        const auto block = registry::block(id);
        base = block.first_state;
        for (unsigned i = 0; i < block.state_count; ++i) {
            State& s = states.at(i);
            for (const auto& [name, v] : registry::properties(base + i)) {
                if (name == "attachment") {
                    if (v == "ceiling") s.mount = Mount::ceiling;
                    else if (v == "single_wall") s.mount = Mount::single_wall;
                    else if (v == "double_wall") s.mount = Mount::double_wall;
                } else if (name == "facing") {
                    if (v == "south") s.facing = Direction::south;
                    else if (v == "west") s.facing = Direction::west;
                    else if (v == "east") s.facing = Direction::east;
                } else if (name == "powered") s.powered = v == "true";
            }
            ids.at(s.key()) = base + i;
        }
    }

    State read(BlockState block) const { return states.at(block.registry_state() - base); }
    BlockState state(State s) const { return BlockState::registered(ids.at(s.key())); }
};

const Layout& layout() {
    static const Layout result;
    return result;
}

bool support(RuleContext& ctx, BlockPos pos, Direction side) {
    const auto state = physics::registry_state_of(ctx.block(pos.relative(side)));
    if (!state) return false;
    const auto release = ctx.bundle().schema.content_release;
    if (side == Direction::up) return registry::supports_middle(*state, Direction::down, release);
    return registry::sturdy_face(*state, opposite(side), release);
}
} // namespace

bool present(BlockState s) {
    return s.is(BlockType::other) && s.registry_state() - layout().base < layout().states.size();
}

bool rising(BlockState previous, BlockState current) {
    if (!present(previous) || !present(current)) return false;
    auto next = layout().read(previous);
    if (next.powered) return false;
    next.powered = true;
    return layout().state(next) == current;
}

bool strikeable(BlockState s, Direction face, double height) {
    if (face < Direction::north || face > Direction::east || !(height >= 0 && height <= .8124) || !present(s))
        return false;
    const auto body = layout().read(s);
    const bool parallel = face == body.facing || opposite(face) == body.facing;
    return body.mount == Mount::ceiling || (body.on_wall() ? !parallel : parallel);
}

std::optional<BlockState> mount(RuleContext& ctx, BlockPos pos, const contracts::PlayerUse& use) {
    if (!contracts::is_horizontal(use.face)) {
        if (!support(ctx, pos, opposite(use.face))) return {};
        return layout().state({use.face == Direction::up ? Mount::floor : Mount::ceiling, use.horizontal});
    }
    // If the clicked side cannot carry a bell, retain its direction
    // while trying a base or hanging support.
    const auto facing = opposite(use.face);
    if (support(ctx, pos, facing))
        return layout().state({support(ctx, pos, use.face) ? Mount::double_wall : Mount::single_wall, facing});
    if (support(ctx, pos, Direction::down)) return layout().state({Mount::floor, facing});
    if (support(ctx, pos, Direction::up)) return layout().state({Mount::ceiling, facing});
    return {};
}

void adjust(RuleContext& ctx, BlockPos pos, BlockState s, Direction side) {
    auto next = layout().read(s);
    if (next.on_wall()) {
        if (side != next.facing && side != opposite(next.facing)) return;
        if (support(ctx, pos, side)) {
            if (next.mount == Mount::single_wall && side != next.facing) {
                next.mount = Mount::double_wall;
                set_block(ctx, pos, layout().state(next));
            }
            return;
        }
        if (next.mount == Mount::double_wall) {
            next.mount = Mount::single_wall;
            next.facing = opposite(side);
            set_block(ctx, pos, layout().state(next));
            return;
        }
        if (side != next.facing) return;
    } else {
        if (side != (next.mount == Mount::floor ? Direction::down : Direction::up) || support(ctx, pos, side)) return;
    }
    // Losing the support drops the bell even without a pickaxe.
    ctx.record(TraceKind::level_event, pos, 2001, ctx.block(pos).raw()); // clicking_pops
    if (ctx.game_rule("doTileDrops")) detail::pop_resource(ctx, pos, {items::bell, 1});
    set_block(ctx, pos, blocks::air());
    vibration::block(ctx, vibration::Event::block_destroy, pos); // sensor_breaks
}

void ring(RuleContext& ctx, BlockPos pos, Direction face, contracts::PlayerKey actor) {
    // Several hits on the same face make distinct sounds but share a
    // single block action while the level is paused.
    detail::queue_block_event(ctx, {pos, BlockType::other, 3, std::to_underlying(face)});
    ctx.record(TraceKind::bell_sound, pos, 0);
    detail::village::hear_bell(ctx, pos);
    vibration::block(ctx, vibration::Event::block_change, pos, actor);
}

void power(RuleContext& ctx, BlockPos pos, BlockState s) {
    auto next = layout().read(s);
    const bool signal = detail::has_neighbor_signal(ctx, pos);
    if (next.powered == signal) return;
    if (signal) ring(ctx, pos, next.facing);
    next.powered = signal;
    set_block(ctx, pos, layout().state(next));
}

void impact(RuleContext& ctx, BlockPos pos, contracts::Vec3 hit, int axis, contracts::Vec3 velocity) {
    if (ctx.bundle().rules->id != contracts::portal_rules || (axis != 0 && axis != 2)) return;
    const auto face = axis == 0 ? (velocity.x > 0 ? Direction::west : Direction::east)
                               : (velocity.z > 0 ? Direction::north : Direction::south);
    if (strikeable(ctx.block(pos), face, hit.y - pos.y)) ring(ctx, pos, face);
}
} // namespace circuit::gameplay::bell

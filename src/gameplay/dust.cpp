// SPDX-License-Identifier: AGPL-3.0-only
#include "dust.hpp"
#include <map>

namespace circuit::gameplay::detail::dust {
namespace {
struct Change {
    BlockPos pos;
    BlockState before;
    Direction travel;
    std::uint8_t power;
};

// Dust already sees the entire computed graph. Relay block updates only
// towards actual output faces, and once more through a solid receiver.
void outputs(RuleContext& ctx, BlockPos pos, BlockState wire, Direction travel) {
    const auto directions = order(travel);
    auto send = [&](BlockPos to, BlockPos from) {
        const auto state = ctx.block(to);
        if (!state.is_unloaded() && !state.is_air() && !state.is(BlockType::redstone_wire))
            notify_single(ctx, to, from, wire);
    };
    for (const auto d : directions) {
        if (d == Direction::up || (d != Direction::down && !wire.wire_connected(d))) continue;
        const auto adjacent = pos.relative(d);
        send(adjacent, pos);
        if (!is_conductor(ctx.block(adjacent))) continue;
        for (const auto out : directions) {
            const auto receiver = adjacent.relative(out);
            if (receiver != pos) send(receiver, adjacent);
        }
    }
}

class Wave {
public:
    explicit Wave(RuleContext& ctx) : world(ctx) {}

    void start(BlockPos pos, BlockState wire, std::uint8_t power, Direction travel) {
        if (power < wire.level()) {
            remember(pos, wire, travel, 0);
            restore();
        } else {
            remember(pos, wire, travel, power);
        }
        finish();
    }

    void remove(BlockPos pos, BlockState wire, Direction travel) {
        invalidate({pos, wire, travel, 0});
        restore();
        finish();
        outputs(world, pos, wire, travel);
    }

private:
    RuleContext& world;
    // Iteration always uses discovery order. Coordinates are only a lookup.
    std::map<BlockPos, std::size_t> index;
    std::vector<Change> changes;
    std::array<std::vector<std::size_t>, 16> pending;

    void remember(BlockPos p, BlockState state, Direction travel, std::uint8_t power) {
        const auto [it, fresh] = index.try_emplace(p, changes.size());
        if (fresh) changes.push_back({p, state, travel, power});
        else changes[it->second].power = power;
        if (power > 1) pending[power].push_back(it->second);
    }

    std::uint8_t read(BlockPos pos, BlockState s) const {
        const auto it = index.find(pos);
        return it == index.end() ? s.level() : changes[it->second].power;
    }

    // A falling signal can only invalidate a cell that used to be
    // exactly one level lower. Do not follow arbitrarily long unlit lines.
    void invalidate(Change source) {
        if (source.before.level() <= 1) return;
        downstream(world, source.pos, source.travel, [&](BlockPos p, BlockState s, Direction d) {
            if (s.level() + 1 == source.before.level() && !index.contains(p))
                remember(p, s, d, 0);
        });
    }

    void restore() {
        for (std::size_t i = 0; i < changes.size(); ++i) invalidate(changes[i]);
        // All former dependent wires now read as dark. Independent sources
        // and still-powered boundary cells seed the same rising pass.
        for (std::size_t i = 0; i < changes.size(); ++i) {
            auto& item = changes[i];
            item.power = strength(world, item.pos, [&](BlockPos pos, BlockState s) { return read(pos, s); });
            if (item.power > 1) pending[item.power].push_back(i);
        }
    }

    void finish() {
        // Each edge costs one. A brighter bucket is final before any of
        // its dimmer successors and can only enqueue a lower bucket.
        for (int level = 15; level > 1; --level) {
            for (const auto i : pending[level]) {
                const auto source = changes[i];
                if (source.power != level) continue;
                downstream(world, source.pos, source.travel, [&](BlockPos p, BlockState s, Direction d) {
                    if (read(p, s) < level - 1)
                        remember(p, s, d, static_cast<std::uint8_t>(level - 1));
                });
            }
        }
        // No observer, piston, or other receiver can see a transient zero
        // or a half-written branch. Unchanged cells produce no events.
        for (const auto& c : changes) {
            if (c.before.level() == c.power) continue;
            const auto next = c.before.with_level(c.power);
            world.write_block(c.pos, next);
            world.record(TraceKind::block_changed, c.pos, c.before.raw(), next.raw());
        }
        for (const auto& c : changes) {
            if (c.before.level() == c.power) continue;
            // Observers see it; other dust keeps the shape it has, also an
            // unfinished one (c_dust_shape, c_dust_steps, wire_watchers).
            for (const auto d : {Direction::west, Direction::east, Direction::north, Direction::south, Direction::down, Direction::up})
                if (const auto n = c.pos.relative(d); !world.block(n).is(BlockType::redstone_wire)) notify_shape(world, n, c.pos);
        }
        for (const auto& c : changes) {
            if (c.before.level() == c.power) continue;
            const auto wire = world.block(c.pos);
            if (wire.is(BlockType::redstone_wire) && wire.level() == c.power)
                outputs(world, c.pos, wire, c.travel);
        }
    }
};
} // namespace

void propagate(RuleContext& ctx, BlockPos pos, BlockState s, std::uint8_t power, std::optional<Direction> entry) {
    if (s.level() != power) Wave(ctx).start(pos, s, power, heading(ctx, entry));
}

void disconnect(RuleContext& ctx, BlockPos pos, BlockState previous) {
    if (previous.level()) Wave(ctx).remove(pos, previous, heading(ctx, std::nullopt));
}
} // namespace circuit::gameplay::detail::dust

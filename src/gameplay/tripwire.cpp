// SPDX-License-Identifier: AGPL-3.0-only
#include "sensor.hpp"
#include "tripwire.hpp"
#include <circuit/contracts/tripwire.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <bit>

namespace circuit::gameplay::detail::hooks {
namespace {
using contracts::opposite;
using contracts::tripwire::Action;

std::string_view name_of(BlockState s) {
    if (!s.is(BlockType::other)) return {};
    const auto id = registry::block_of(s.registry_state());
    return id ? registry::game_name(*id) : std::string_view{};
}

constexpr std::string_view side(Direction d) {
    switch (d) {
    case Direction::north: return "north";
    case Direction::south: return "south";
    case Direction::west: return "west";
    case Direction::east: return "east";
    default: return {};
    }
}

// Resolve the two registry layouts once. The bit positions below are local
// keys for this lookup, independent of the registration order of the states.
constexpr unsigned attached = 1, powered = 2, disarmed = 4;
constexpr unsigned connection(Direction d) { return 8u << (std::to_underlying(d) - 2); }

struct Shape {
    std::uint32_t base;
    std::array<unsigned, 128> bits{};
    std::array<std::uint32_t, 128> ids{};

    explicit Shape(std::string_view name) {
        const auto block = registry::block(registry::find_block(registry::releases().front(), name).value());
        base = block.first_state;
        for (unsigned i = 0; i < block.state_count; ++i) {
            unsigned value = 0;
            for (const auto& [key, v] : registry::properties(base + i)) {
                if (key == "attached" && v == "true") value |= attached;
                else if (key == "powered" && v == "true") value |= powered;
                else if (key == "disarmed" && v == "true") value |= disarmed;
                else for (const auto d : contracts::horizontal_directions)
                    if ((key == "facing" && v == side(d)) || (key == side(d) && v == "true"))
                        value |= connection(d);
            }
            bits.at(i) = value;
            ids.at(value) = base + i;
        }
    }

    unsigned read(BlockState s) const { return bits.at(s.registry_state() - base); }
    BlockState state(unsigned flags) const { return BlockState::registered(ids.at(flags)); }
};

const Shape& lines() {
    static const Shape table{"tripwire"};
    return table;
}

const Shape& anchors() {
    static const Shape table{"tripwire_hook"};
    return table;
}

Direction facing(unsigned flags) {
    for (auto d : contracts::horizontal_directions) if (flags & connection(d)) return d;
    return Direction::north;
}

unsigned connected(BlockState n, Direction d) {
    return strand(n) || (hook(n) && facing(anchors().read(n)) == opposite(d)) ? connection(d) : 0;
}

void sound(RuleContext& ctx, BlockPos pos, unsigned old, unsigned next) {
    Action action;
    if ((old ^ next) & powered) action = next & powered ? Action::power_on : Action::power_off;
    else if ((old ^ next) & attached) action = next & attached ? Action::attach : Action::detach;
    else return;
    using enum vibration::Event;
    vibration::block(ctx, action == Action::power_on ? block_activate : action == Action::power_off ? block_deactivate
                        : action == Action::attach ? block_attach : block_detach, pos);
    std::uint32_t bits{};
    if (action == Action::detach) {
        // Replayable pitch in the observed range. Isolate this cosmetic
        // draw from drops and from the level random used by other blocks.
        LevelRandom audio(static_cast<std::int64_t>(Rng::derive_seed({ctx.now(), static_cast<std::uint32_t>(pos.x),
                          static_cast<std::uint32_t>(pos.y), static_cast<std::uint32_t>(pos.z), old})));
        bits = std::bit_cast<std::uint32_t>(1.2f / (.9f + .2f * audio.next_float()));
    }
    ctx.record(TraceKind::tripwire_sound, pos, std::to_underlying(action), bits);
}

// A replaced strand can still participate in this evaluation. Cutting
// without shears supplies one last powered sample until the hook recheck.
struct Sample {
    int distance;
    unsigned flags;
};

void evaluate(RuleContext& ctx, BlockPos origin, BlockState s, bool removed,
              std::optional<Sample> sample = std::nullopt) {
    const auto before = anchors().read(s);
    const auto d = facing(before);
    bool complete = !removed, active = false;
    int length = 0;
    for (int i = 1; i <= 41; ++i) {
        const auto here = ctx.block(origin.relative(d, i));
        if (hook(here)) {
            if (facing(anchors().read(here)) == opposite(d)) length = i;
            break;
        }
        const bool changed = sample && sample->distance == i;
        if (!changed && !strand(here)) {
            complete = false;
            if (here.is_unloaded()) break;
            continue;
        }
        const auto flags = changed ? sample->flags : lines().read(here);
        if (changed) {
            schedule(ctx, TickList::block, origin, BlockType::other, 10, 0);
            if (flags & disarmed) complete = false;
        }
        if ((flags & powered) && !(flags & disarmed)) active = true;
    }
    complete = complete && length >= 2;
    const unsigned result = complete ? attached | (active ? powered : 0) : 0;
    const auto apply = [&](BlockPos pos, Direction facing, bool gone) {
        // A previous notification may already have replaced the hook.
        const auto actual = ctx.block(pos);
        if (!gone) {
            if (!hook(actual) || !(anchors().read(actual) & connection(facing))) return;
            const auto updated = anchors().state(connection(facing) | result);
            if (set_block(ctx, pos, updated))
                notify_neighbors(ctx, pos.relative(opposite(facing)), std::nullopt, updated);
        } else if (before & powered) {
            notify_neighbors(ctx, pos, std::nullopt, s);
            notify_neighbors(ctx, pos.relative(opposite(facing)), std::nullopt, s);
        }
        sound(ctx, pos, before, result);
    };
    if (length) apply(origin.relative(d, length), opposite(d), false);
    apply(origin, d, removed);
    if ((before ^ result) & attached) {
        for (int i = 1; i < length; ++i) {
            const auto p = origin.relative(d, i);
            const auto wire = ctx.block(p);
            if (!strand(wire)) continue;
            const auto flags = (lines().read(wire) & ~attached) | (result & attached);
            set_block(ctx, p, lines().state(flags));
        }
    }
}

void inspect(RuleContext& ctx, BlockPos pos, unsigned flags) {
    // At a crossing both axes see the same contact. The north hook is
    // notified before the south, then east before west.
    for (const auto d : {Direction::south, Direction::west}) {
        for (int i = 1; i <= 41; ++i) {
            const auto p = pos.relative(d, i);
            const auto s = ctx.block(p);
            if (strand(s)) continue;
            if (hook(s) && facing(anchors().read(s)) == opposite(d))
                evaluate(ctx, p, s, false, Sample{i, flags});
            break;
        }
    }
}

physics::Aabb sensor(BlockPos p, unsigned flags) {
    const bool taut = flags & attached;
    return physics::Aabb{0., taut ? .0625 : 0., 0., 1., taut ? .15625 : .5, 1.}.move(p.x, p.y, p.z);
}

void set_contact(RuleContext& ctx, BlockPos p, unsigned flags, bool occupied) {
    if (static_cast<bool>(flags & powered) != occupied) {
        flags ^= powered;
        set_block(ctx, p, lines().state(flags));
        inspect(ctx, p, flags);
    }
    if (occupied && strand(ctx.block(p))) schedule(ctx, TickList::block, p, BlockType::other, 10, 0);
}

} // namespace

bool hook(BlockState s) { return name_of(s) == "tripwire_hook"; }
bool strand(BlockState s) { return name_of(s) == "tripwire"; }

std::uint8_t signal(BlockState s, std::optional<Direction> direct) {
    if (!hook(s)) return 0;
    const auto flags = anchors().read(s);
    return (flags & powered) && (!direct || *direct == opposite(facing(flags))) ? 15 : 0;
}

std::optional<BlockState> place(RuleContext& ctx, BlockPos p, BlockState s, Direction face) {
    if (strand(s)) {
        unsigned flags = 0;
        for (auto d : contracts::horizontal_directions) flags |= connected(ctx.block(p.relative(d)), d);
        return lines().state(flags);
    }
    if (!contracts::is_horizontal(face) || !face_sturdy(ctx, ctx.block(p.relative(opposite(face))), face)) return {};
    return anchors().state(connection(face));
}

void link(RuleContext& ctx, BlockPos p, BlockState s) {
    // A hand placement joins an existing line immediately. A raw state
    // write only changes local shape until a strand updates.
    if (hook(s) && ctx.block(p) == s) evaluate(ctx, p, s, false);
}

void placed(RuleContext& ctx, BlockPos p, BlockState s) {
    if (strand(s)) inspect(ctx, p, lines().read(s));
}

void removed(RuleContext& ctx, BlockPos p, BlockState s) {
    if (strand(s)) inspect(ctx, p, lines().read(s) | powered);
    else if (hook(s) && (anchors().read(s) & (powered | attached))) evaluate(ctx, p, s, true);
}

void shape(RuleContext& ctx, BlockPos p, BlockState s, Direction d) {
    if (!contracts::is_horizontal(d)) return;
    const auto n = ctx.block(p.relative(d));
    if (n.is_unloaded()) return;
    if (strand(s)) {
        const auto flags = (lines().read(s) & ~connection(d)) | connected(n, d);
        set_block_quiet(ctx, p, lines().state(flags));
    } else if (hook(s) && facing(anchors().read(s)) == opposite(d) && !face_sturdy(ctx, n, opposite(d))) {
        destroy_block(ctx, p);
    }
}

void touch(RuleContext& ctx, BlockPos p, BlockState s, const physics::Aabb& box) {
    const auto flags = lines().read(s);
    if (!(flags & powered) && sensor(p, flags).intersects(box)) set_contact(ctx, p, flags, true);
}

void tick(RuleContext& ctx, BlockPos p, BlockState s) {
    if (hook(s)) return evaluate(ctx, p, s, false);
    const auto flags = lines().read(s);
    if (!(flags & powered)) return;
    const auto area = sensor(p, flags);
    const bool occupied = !entities_intersecting(ctx, area).empty() ||
        std::ranges::any_of(ctx.presences(), [&](const auto& entry) {
            return !entry.spectator && player::body(entry.position, {0, ctx.player_pose(entry.player).scale}).intersects(area);
        });
    set_contact(ctx, p, flags, occupied);
}
} // namespace circuit::gameplay::detail::hooks

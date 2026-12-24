// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "creeper.hpp"
#include "sensor.hpp"
#include <string>

namespace circuit::gameplay::detail::nests {
using namespace contracts;
namespace {
std::string_view name(BlockState s) {
    if (!s.is(BlockType::other)) return {};
    const auto part = registry::block_of(s.registry_state());
    return part ? registry::game_name(*part) : std::string_view{};
}

int stage(BlockState s, std::string_view field) {
    for (const auto& [key, v] : registry::properties(s.registry_state()))
        if (key == field && !v.empty()) return v.front() - '0';
    return 0;
}

BlockState set(BlockState s, std::string_view field, int v) {
    auto props = registry::properties(s.registry_state());
    for (auto& [k, value] : props) if (k == field) value = std::to_string(v);
    return BlockState::registered(registry::state_of(*registry::block_of(s.registry_state()), props).value());
}

void emerge(RuleContext& ctx, EntityKind kind, BlockPos pos, Vec3 feet) {
    Entity baby{kind};
    baby.position = feet;
    prepare_hostile_mob(ctx, baby);
    auto& p = baby.mob().edit_equipped().profile;
    if (kind == EntityKind::turtle) {
        wildlife::as<wildlife::Turtle>(p).home = pos;
        p.age = -24000;
    } else if (kind == EntityKind::sniffer) {
        p.age = -48000;
    } else {
        baby.mob().persistent = true;
        wildlife::as<wildlife::Tadpole>(p).from_bucket = false;
    }
    const auto id = ctx.spawn_entity(baby);
    record_spawn(ctx, id, baby);
}
} // namespace

bool stack(BlockState s) { return name(s) == "turtle_egg" && stage(s, "eggs") < 4; }
BlockState add(BlockState s) { return set(s, "eggs", stage(s, "eggs") + 1); }
bool pending(BlockState s) {
    const auto n = name(s);
    return n == "sniffer_egg" || n == "frogspawn";
}

bool surface(RuleContext& ctx, BlockPos pos) {
    // A water source, or a block that holds water (attached_grounds).
    const auto below = ctx.block(pos.relative(Direction::down));
    return below.is(BlockType::water) ? below == blocks::water_source() : holds_water_fluid(below);
}

void neighbor(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (name(s) == "frogspawn" && !surface(ctx, pos)) {
        set_block(ctx, pos, blocks::air());
        vibration::block(ctx, vibration::Event::block_destroy, pos); // sensor_breaks
    }
}

void arm(RuleContext& ctx, BlockPos pos, BlockState s) {
    // FP: all 300 offsets occur for both substrates on each release.
    const bool frog = name(s) == "frogspawn";
    const auto base = name(ctx.block(pos.relative(Direction::down)));
    const bool fast = base == "moss_block";
    const auto delay = frog ? 3600 + ctx.random_int(8400) : (fast ? 4000 : 8000) + ctx.random_int(300);
    schedule(ctx, TickList::block, pos, BlockType::other, delay, 0);
}

void tick(RuleContext& ctx, BlockPos pos, BlockState s) {
    const bool frog = name(s) == "frogspawn";
    if (frog) {
        if (!surface(ctx, pos)) {
            set_block(ctx, pos, blocks::air());
            return;
        }
    } else {
        const auto current = stage(s, "hatch");
        if (current < 2) {
            ctx.record(TraceKind::sniffer_crack, pos);
            const auto next = set(s, "hatch", current + 1);
            if (set_block(ctx, pos, next)) arm(ctx, pos, next);
            return;
        }
    }
    if (!ctx.final_ids() || !ctx.can_spawn_linked(frog ? 5 : 1)) {
        schedule(ctx, TickList::block, pos, BlockType::other, 1, 0);
        return;
    }
    const auto count = frog ? 2 + ctx.random_int(4) : 1;
    ctx.record(frog ? TraceKind::frog_hatch : TraceKind::sniffer_hatch, pos);
    set_block(ctx, pos, blocks::air());
    for (int i = 0; i < count; ++i) {
        if (frog) {
            const auto x = .2 + .6 * ctx.random_double();
            const auto z = .2 + .6 * ctx.random_double();
            emerge(ctx, EntityKind::tadpole, pos, {pos.x + x, pos.y - .5, pos.z + z});
        } else {
            emerge(ctx, EntityKind::sniffer, pos, {pos.x + .5, double(pos.y), pos.z + .5});
        }
    }
}

void turtles(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto count = stage(s, "eggs");
    if (!ctx.final_ids() || count < 1 || count > 4 || !ctx.can_spawn_linked(count)) return;
    ctx.record(TraceKind::turtle_hatch, pos);
    set_block(ctx, pos, blocks::air());
    for (int i = 0; i < count; ++i)
        emerge(ctx, EntityKind::turtle, pos, {pos.x + .3 + i * .2, double(pos.y), pos.z + .3});
}
} // namespace circuit::gameplay::detail::nests

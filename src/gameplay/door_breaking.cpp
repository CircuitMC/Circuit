// SPDX-License-Identifier: AGPL-3.0-only
#include "door_breaking.hpp"
#include "internal.hpp"
#include <circuit/gameplay/animal_motion.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

// Times and sounds from tools/probe/topics/creatures/breakers, doors and
// door_controls and villages/raid_doors, the same on both releases.
namespace circuit::gameplay::detail::door_breaking {
using namespace contracts;
namespace {
constexpr std::uint32_t falls = 240, cracks_go = 243;
// Without a victim four creatures gave up in about 3500 ticks at a door. Of 27
// that were after a villager one did, which is left out.
constexpr std::uint32_t patience = 860;
constexpr int knock = 1019, broken = 1021;

void keep(Entity& e, GroundRoam trip) {
    if (!e.set_ground_roam(trip)) throw std::logic_error("invalid beating at a door");
}

bool closed(RuleContext& ctx, BlockPos pos) {
    if (!ctx.world().contains_y(pos.y)) return false;
    const auto s = ctx.block(pos);
    return s.is(BlockType::door) && !s.flag() && opens_by_hand(s);
}

// Asked when it begins. mobGriefing turned off later does not save the door.
bool may_break(RuleContext& ctx, const Entity& e) {
    return e.breaks_doors() && ctx.game_rule("mobGriefing") && ctx.difficulty() == 3;
}

void crack(RuleContext& ctx, const Entity& e, BlockPos lower, std::uint32_t stage) {
    ctx.record(TraceKind::door_crack, lower.relative(Direction::up), e.id.value, stage);
}
} // namespace

void meet(RuleContext& ctx, Entity& e, Vec3 feet) {
    const auto trip = e.ground_roam();
    if (!trip || !trip->heading || trip->at_door() || !may_break(ctx, e)) return;
    const auto at = block_of(feet);
    const int code = trip->heading - 1;
    for (auto p : {at, BlockPos{at.x + code % 3 - 1, at.y, at.z + code / 3 - 1}}) {
        if (!closed(ctx, p)) continue;
        if (upper_half(ctx.block(p))) --p.y;
        return keep(e, {p, e.tick_count, GroundRoam::beating});
    }
}

void leave(RuleContext& ctx, Entity& e) {
    const auto trip = e.ground_roam();
    if (!trip || !trip->at_door()) return;
    crack(ctx, e, trip->goal, 0);
    (void)e.set_ground_roam({});
}

void turn(RuleContext& ctx, EntityId id, const GroundWalker& walker, bool able, std::optional<Vec3> target) {
    auto& e = *ctx.entity(id);
    auto trip = e.ground_roam();
    if (!trip || !trip->at_door()) return;
    const auto door = trip->goal;
    const auto passed = e.tick_count - trip->started;
    if (!able) {
        // A dead one leaves its cracks, which each client drops in time.
        (void)e.set_ground_roam({});
        return;
    }
    const auto stop = [&] {
        leave(ctx, e);
        // It looks for its way again after eight more turns.
        if (target) keep(e, {block_of(*target), e.tick_count - 12, 0});
    };
    const double x = e.position.x - door.x - .5, z = e.position.z - door.z - .5;
    if (passed >= cracks_go || x*x + z*z > 1.5 * 1.5) return stop();
    if (passed <= falls && !closed(ctx, door)) return stop();
    if (target && passed < falls && passed % 20 == 0) {
        // Its victim can have gone where the door is not on the way.
        const auto body = path_body(ctx, e, walker);
        const auto way = find_way(ctx, body, path_anchor(e.position, body.wide), block_of(*target));
        if (way.cells.size() > 1 && !std::ranges::contains(way.cells, door)) return stop();
    }
    auto arm = trip->heading == GroundRoam::beating ? 0 : trip->heading - 9;
    if (arm) --arm;
    auto random = own_random(e);
    if (!random.next_int(20)) {
        ctx.record(TraceKind::level_event, door.relative(Direction::up), knock);
        // A new knock does not move an arm that is still swinging.
        if (!arm) {
            ctx.record(TraceKind::hostile_attack, block_of(e.position), id.value);
            arm = GroundRoam::arm_ticks;
        }
    }
    const bool bored = !target && passed < falls && !random.next_int(patience);
    keep_random(e, random);
    if (bored) return stop();
    trip->heading = static_cast<std::uint8_t>(arm ? 9 + arm : GroundRoam::beating);
    keep(e, *trip);
    const auto stage = passed * 10 / falls;
    if (passed > falls) return;
    if (passed == 1 || stage != (passed - 1) * 10 / falls) crack(ctx, e, door, stage + 1);
    if (passed < falls) return;
    // The upper half goes without a word and takes the lower one with it.
    const auto top = door.relative(Direction::up);
    set_block(ctx, top, blocks::air());
    ctx.record(TraceKind::level_event, top, broken);
    ctx.record(TraceKind::level_event, top, 2001, ctx.block(top).raw());
}

} // namespace circuit::gameplay::detail::door_breaking

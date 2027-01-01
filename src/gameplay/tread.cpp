// SPDX-License-Identifier: AGPL-3.0-only
#include "tread.hpp"
#include "boat.hpp"
#include "growth.hpp"
#include "internal.hpp"
#include "sensor.hpp"
#include <vector>

namespace circuit::gameplay::detail::tread {
using namespace contracts;
namespace {
constexpr double raised = 1. / 16;

void crack(RuleContext& ctx, BlockPos pos, BlockState s) {
    play_block_sound(ctx, pos, SoundEvent::turtle_egg_break, s, free_pitch(ctx, pos, 0.9f, 1.1f));
    const auto count = growth::value_of(s, "eggs");
    if (count > "1") {
        set_block(ctx, pos, growth::with(s, "eggs", std::string(1, static_cast<char>(count.front() - 1))));
        vibration::block(ctx, vibration::Event::block_destroy, pos);
        ctx.record(TraceKind::level_event, pos, 2012, 15);
        ctx.record(TraceKind::level_event, pos, 2001, s.raw());
        return;
    }
    ctx.record(TraceKind::level_event, pos, 2001, s.raw());
    set_block(ctx, pos, blocks::air());
    vibration::block(ctx, vibration::Event::block_destroy, pos);
}
} // namespace

void land(RuleContext& ctx, BlockPos floor, double distance, PlayerKey who) {
    const auto s = ctx.block(floor);
    if (is_farmland(s)) {
        if (ctx.random_float() >= distance - .5) return;
        to_dirt(ctx, floor, who);
    } else if (growth::name_of(s) == "turtle_egg" && ctx.random_int(3) == 0) crack(ctx, floor, s);
}

namespace {
// survival/egg_creatures: a bat spares the eggs, a turtle only under its feet.
// The zombies crack none by falling; they take eggs on purpose.
bool falls_on_eggs(const Entity& body) { return body.kind != EntityKind::bat && !body.zombie_family(); }
bool stands_on_eggs(EntityKind kind) { return kind != EntityKind::turtle && kind != EntityKind::bat; }

std::optional<BlockPos> creature_floor(RuleContext& ctx, const Entity& body) {
    const auto& feet = body.position;
    const auto cell = block_of({feet.x, feet.y - .2, feet.z});
    if (ctx.bundle().rules->id != portal_rules || !within_border(cell) || !ctx.world().contains_y(cell.y)) return {};
    return cell;
}
} // namespace

void land(RuleContext& ctx, EntityId id, double distance) {
    const auto& body = *ctx.peek_entity(id);
    const auto floor = creature_floor(ctx, body);
    if (!floor) return;
    const auto s = ctx.block(*floor);
    const bool soil = is_farmland(s);
    if ((!soil && growth::name_of(s) != "turtle_egg") || !ctx.game_rule("mobGriefing")) return;
    if (!soil) {
        if (falls_on_eggs(body) && ctx.random_int(3) == 0) crack(ctx, *floor, s);
        return;
    }
    const auto box = entity_box(body);
    const double width = box.max_x - box.min_x;
    if (ctx.random_float() < distance - .5 && width * width * (box.max_y - box.min_y) > .512) to_dirt(ctx, *floor);
}

void stand(RuleContext& ctx, const Entity& body) {
    const auto floor = creature_floor(ctx, body);
    if (!floor) return;
    const auto s = ctx.block(*floor);
    if (growth::name_of(s) == "turtle_egg" && stands_on_eggs(body.kind) && ctx.game_rule("mobGriefing") && ctx.random_int(100) == 0)
        crack(ctx, *floor, s);
}

void stand(RuleContext& ctx, BlockPos floor, bool sneaking) {
    if (sneaking) return;
    const auto s = ctx.block(floor);
    if (growth::name_of(s) == "turtle_egg" && ctx.random_int(100) == 0) crack(ctx, floor, s);
}

std::optional<BlockPos> field(RuleContext& ctx, Vec3 feet) {
    if (ctx.bundle().rules->id != portal_rules) return {};
    const auto cell = block_of({feet.x, feet.y - .2, feet.z});
    if (!within_border(cell) || !ctx.world().contains_y(cell.y) || !is_farmland(ctx.block(cell))) return {};
    return cell;
}

void lift(RuleContext& ctx, BlockPos pos, PlayerKey key, Vec3 feet) {
    const auto* inv = ctx.peek_player(key);
    if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->game_mode == 3) return;
    const auto box = player::body(feet, ctx.player_pose(key));
    const auto top = pos.y + 1.;
    if (feet.y >= top || feet.y < top - raised || box.max_x <= pos.x || box.min_x >= pos.x + 1. || box.max_z <= pos.z ||
        box.min_z >= pos.z + 1.) return;
    PlayerTransport move;
    move.player = key;
    move.position = {feet.x, top, feet.z};
    move.relative = 31;
    (void)ctx.transport_player(move, ctx.dimension());
}

void lift(RuleContext& ctx, BlockPos pos, PlayerKey except) {
    const double top = pos.y + 1.;
    for (const auto id : entities_intersecting(ctx, {double(pos.x), top - raised, double(pos.z), pos.x + 1., top, pos.z + 1.})) {
        const auto& e = *ctx.peek_entity(id);
        if (e.hanging() || ctx.vehicle_of(id).value || e.position.y < top - raised) continue;
        ctx.relocate_entity(id, {e.position.x, top, e.position.z});
        boats::moved(ctx, id);
    }
    std::vector<Presence> standing;
    for (const auto& p : ctx.presences())
        if (!p.spectator && p.player != except) standing.push_back(p);
    for (const auto& p : standing) lift(ctx, pos, p.player, p.position);
}

} // namespace circuit::gameplay::detail::tread

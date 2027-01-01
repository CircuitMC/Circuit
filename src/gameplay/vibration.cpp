// SPDX-License-Identifier: AGPL-3.0-only
#include "sensor.hpp"
#include "warden.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::gameplay::vibration {
namespace {
using namespace contracts;

std::string_view name(BlockState state) {
    if (!state.is(BlockType::other)) return {};
    const auto id = registry::block_of(state.registry_state());
    return id ? registry::game_name(*id) : std::string_view{};
}

// The source and destination are both voxel centers for obstruction.
// At an exact edge or corner, a ray on either side can still get through.
bool blocked(RuleContext& ctx, BlockPos from, BlockPos to, Vec3 offset) {
    const std::array<int, 3> finish{to.x, to.y, to.z};
    std::array<int, 3> cell{from.x, from.y, from.z};
    const std::array<double, 3> epsilon{offset.x, offset.y, offset.z};
    std::array<double, 3> crossing{}, increment{};
    std::array<int, 3> step{};
    for (int i = 0; i < 3; ++i) {
        const auto n = finish[i] - cell[i];
        if (!n) {
            crossing[i] = std::numeric_limits<double>::infinity();
            continue;
        }
        step[i] = n > 0 ? 1 : -1;
        increment[i] = 1 / std::abs(n - epsilon[i]);
        crossing[i] = (.5 - epsilon[i] * step[i]) * increment[i];
    }
    while (cell != finish) {
        const double first = std::min({crossing[0], crossing[1], crossing[2]});
        for (int i = 0; i < 3; ++i) if (crossing[i] <= first) {
            cell[i] += step[i];
            crossing[i] += increment[i];
        }
        if (cell == finish) break;
        const auto state = ctx.block({cell[0], cell[1], cell[2]});
        if (state.is_unloaded() || name(state).ends_with("_wool")) return true;
    }
    return false;
}

} // namespace

bool occluded(RuleContext& ctx, BlockPos from, BlockPos to) {
    for (const auto d : detail::update_order) {
        const auto delta = offset(d);
        if (!blocked(ctx, from, to, {delta.dx * 1.e-6, delta.dy * 1.e-6, delta.dz * 1.e-6})) return false;
    }
    return true;
}

namespace {
void consider(RuleContext& ctx, BlockPos at, const Signal& signal, BlockPos origin, Tick time) {
    const auto* be = ctx.peek_block_entity(at);
    if (!be || !be->sensor) return;
    const auto& old = *be->sensor;
    if (old.pending && (old.pending->delay || old.pending->tick != time)) return;
    if (at == origin && (signal.event == Event::block_place || signal.event == Event::block_destroy)) return;
    const auto dx = at.x + .5 - signal.origin.x;
    const auto dy = at.y + .5 - signal.origin.y;
    const auto dz = at.z + .5 - signal.origin.z;
    const auto squared = dx * dx + dy * dy + dz * dz;
    if (squared > old.radius() * old.radius()) return;
    const auto distance = static_cast<float>(std::sqrt(squared));
    if (old.pending && (distance > old.pending->distance ||
        (distance == old.pending->distance && frequency(signal.event) <= frequency(old.pending->signal.event)))) return;
    const auto state = ctx.block(at);
    if (!sensor(state)) return;
    const auto shape = read(state);
    if (shape.stage != Stage::inactive) return;
    if (old.calibrated) {
        const auto filter = detail::signal_from(ctx, at.relative(shape.input), opposite(shape.input), true);
        if (filter && filter != frequency(signal.event)) return;
    }
    if (occluded(ctx, origin, at)) return;
    auto selected = old;
    selected.pending = Pending{signal, distance, time};
    ctx.block_entity(at)->sensor = SensorRecord(std::move(selected));
}
} // namespace

void stepped(RuleContext& ctx, BlockPos at, const Entity& source, Vec3 feet) {
    if (source.kind == EntityKind::warden || !sensor(ctx.block(at)) || read(ctx.block(at)).stage != Stage::inactive) return;
    const auto* be = ctx.peek_block_entity(at);
    if (!be || !be->sensor || (be->sensor->pending &&
        (be->sensor->pending->delay || be->sensor->pending->tick != ctx.now()))) return;
    const auto dx = at.x + .5 - feet.x, dy = at.y + .5 - feet.y, dz = at.z + .5 - feet.z;
    auto next = *be->sensor;
    next.pending = Pending{{Event::step, feet, source.uuid}, static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz)), ctx.now()};
    ctx.block_entity(at)->sensor = SensorRecord(std::move(next));
}

// Only the player responsible for a signal can alert a shrieker. A
// projectile can already have been removed by the time its wave arrives.
void tendrils(RuleContext& ctx, BlockPos origin, const Signal& activation) {
    const auto actor = activation.projectile_owner != entity::Uuid{} ? activation.projectile_owner : activation.source;
    if (actor == entity::Uuid{}) return;
    const auto who = ctx.presence_of({actor.high, actor.low});
    if (!who || who->spectator) return;
    for (const auto at : ctx.vibration_listeners(origin)) {
        const auto* be = ctx.peek_block_entity(at);
        if (!be || !be->shrieker) continue;
        const auto& old = be->shrieker->pending;
        if (old && (old->delay || old->tick != ctx.now())) continue;
        const int x = at.x - origin.x, y = at.y - origin.y, z = at.z - origin.z;
        const auto square = x * x + y * y + z * z;
        if (square > 64) continue;
        const auto distance = static_cast<float>(std::sqrt(square));
        if ((old && old->distance <= distance) || occluded(ctx, origin, at)) continue;
        const auto state = ctx.block(at);
        if (!shrieker(state)) continue;
        const auto properties = registry::properties(state.registry_state());
        if (std::ranges::any_of(properties, [](const auto& e) {
            return e.first == "shrieking" && e.second == "true";
        })) continue;
        auto listener = *be->shrieker;
        const Vec3 center{origin.x + .5, origin.y + .5, origin.z + .5};
        listener.pending = Pending{{Event::tendrils, center, actor}, distance, ctx.now()};
        ctx.block_entity(at)->shrieker = ShriekerRecord(std::move(listener));
    }
}

bool dampens(BlockState s) {
    const auto id = name(s);
    return id.ends_with("_wool") || (id.ends_with("_carpet") && id != "moss_carpet" && id != "pale_moss_carpet");
}

void offer(RuleContext& ctx, Signal signal) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !frequency(signal.event) ||
        !contracts::within_border(signal.origin) || signal.origin.y < -4096 || signal.origin.y >= 4096) return;
    detail::warden_vibration(ctx, signal);
    const auto origin = block_of(signal.origin);
    // now() already refers to the previous level tick during a command.
    // This also keeps its offers in the same round as late events from that tick.
    const auto tick = ctx.now();
    for (const auto pos : ctx.vibration_listeners(origin)) consider(ctx, pos, signal, origin, tick);
}

void avoided(RuleContext& ctx, Vec3 at, PlayerKey player) {
    if (ctx.bundle().rules->id != contracts::portal_rules) return;
    for (const auto pos : ctx.vibration_listeners(block_of(at))) {
        const auto* be = ctx.peek_block_entity(pos);
        if (!be || !be->sensor) continue;
        const auto x = pos.x + .5 - at.x, y = pos.y + .5 - at.y, z = pos.z + .5 - at.z;
        if (x * x + y * y + z * z > be->sensor->radius() * be->sensor->radius()) continue;
        ctx.credit(player, {.trigger = "minecraft:avoid_vibration"});
        return;
    }
}
namespace {
// What is left of a creature: nothing of one that is gone, no value for what has no health.
std::optional<float> health_of(const Entity* body) {
    if (!body) return 0.f;
    if (body->fish_family()) return body->fish().health;
    if (body->undead_family()) return body->undead().health;
    if (body->has_ground_body()) return body->hostile_mob().health;
    if (body->kind == EntityKind::endermite) return body->endermite().health;
    if (animal_species(body->kind)) return body->animal_health();
    return {};
}
} // namespace

void harmed(RuleContext& ctx, contracts::EntityId id, Vec3 feet, PlayerKey source) {
    const auto health = health_of(ctx.peek_entity(id));
    player_event(ctx, health && *health <= 0 ? Event::entity_die : Event::entity_damage, feet, source);
}

HarmWatch::HarmWatch(RuleContext& ctx, contracts::EntityId id) : ctx_(ctx), id_(id) {
    const auto* body = ctx.peek_entity(id);
    if (!body || ctx.bundle().rules->id != contracts::portal_rules) return;
    feet_ = body->position;
    before_ = health_of(body);
}

HarmWatch::~HarmWatch() {
    if (before_ && *before_ > 0 && health_of(ctx_.peek_entity(id_)).value_or(*before_) < *before_) harmed(ctx_, id_, feet_);
}

} // namespace circuit::gameplay::vibration

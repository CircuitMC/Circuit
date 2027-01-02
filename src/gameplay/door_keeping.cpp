// SPDX-License-Identifier: AGPL-3.0-only
#include "door_keeping.hpp"
#include "internal.hpp"
#include "raid.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

// The rules fit every opening and closing of creatures/closing, door_rows,
// door_company and door_memory on both releases to the tick.
namespace circuit::gameplay::detail::door_keeping {
using namespace contracts;
namespace {
// The cell that a creature has reached last and the next one on its way.
struct Way {
    BlockPos from, to;
    bool passes(BlockPos p) const { return from == p || to == p; }
};

std::optional<Way> way(const Entity& e) {
    const auto trip = e.ground_roam();
    if (!trip || !trip->heading || trip->at_door()) return {};
    const int code = trip->heading - 1, dx = code % 3 - 1, dz = code / 3 - 1;
    const auto at = block_of(e.position);
    // It reaches a cell less than .45 from its middle.
    const double x = e.position.x - at.x - .5, z = e.position.z - at.z - .5;
    if (std::max(std::abs(x), std::abs(z)) < .45 || x * dx + z * dz > 0) return Way{at, {at.x + dx, at.y, at.z + dz}};
    const auto outer = [](double d) { return std::abs(d) < .45 ? 0 : d < 0 ? -1 : 1; };
    return Way{{at.x + outer(x), at.y, at.z + outer(z)}, at};
}

const DoorKeeping& mind(const Entity& e) {
    return e.kind == EntityKind::villager ? e.resident().doors : e.mob().equipped().doors;
}
void keep(Entity& e, const DoorKeeping& next) {
    if (!next.valid()) throw std::logic_error("invalid door in mind");
    if (next == mind(e)) return;
    (e.kind == EntityKind::villager ? e.edit_resident().doors : e.mob().edit_equipped().doors) = next;
}

std::optional<BlockState> door_at(RuleContext& ctx, BlockPos p) {
    if (!ctx.world().contains_y(p.y)) return {};
    const auto s = ctx.block(p);
    return s.is(BlockType::door) && opens_by_hand(s) ? std::optional(s) : std::nullopt;
}

// Only the ways of others count. Company that stands in the door does not.
bool awaited(RuleContext& ctx, const Entity& e, BlockPos door) {
    const physics::Aabb near{door.x - 1., door.y - 1., door.z - 1., door.x + 2., door.y + 3., door.z + 2.};
    return std::ranges::any_of(entities_intersecting(ctx, near), [&](EntityId id) {
        const auto* other = ctx.peek_entity(id);
        if (!other || id == e.id || !keeps_doors(other->kind) || other->hostile_mob().health <= 0.f) return false;
        const auto route = way(*other);
        return route && route->passes(door);
    });
}

void close(RuleContext& ctx, const Entity& e, BlockPos door) {
    const auto s = door_at(ctx, door);
    if (!s || !s->flag()) return;
    const double x = e.position.x - door.x - .5, y = e.position.y - door.y - .5, z = e.position.z - door.z - .5;
    if (x*x + y*y + z*z >= 9. || awaited(ctx, e, door)) return;
    use_opening(ctx, door, *s, Direction::south, {});
}

void remember(DoorKeeping& m, BlockPos door) {
    if (!std::ranges::contains(m.doors, std::optional(door))) m.doors[m.doors[0] ? 1 : 0] = door;
}

// It forgets the doors off its way, also those that it does not close.
void leave(RuleContext& ctx, Entity& e, DoorKeeping m, const Way& route) {
    const auto before = mind(e).doors;
    for (const auto& door : before)
        if (door && route.passes(*door)) remember(m, *door);
    keep(e, m);
    for (const auto& door : before)
        if (door && !route.passes(*door)) close(ctx, e, *door);
}
} // namespace

bool keeps_doors(EntityKind kind) noexcept {
    return kind == EntityKind::villager || kind == EntityKind::piglin || kind == EntityKind::piglin_brute;
}

void look(RuleContext& ctx, Entity& e) {
    const auto route = way(e);
    if (!route) return;
    auto m = mind(e);
    if (m.ahead != route->to && m.wait > 1) {
        --m.wait;
        return keep(e, m);
    }
    m = {.ahead = route->to, .wait = DoorKeeping::pause};
    for (const auto p : {route->from, route->to}) {
        const auto s = door_at(ctx, p);
        // One that it finds open on its way in is not its business.
        if (!s || (s->flag() && p == route->to)) continue;
        if (!s->flag()) use_opening(ctx, p, *s, Direction::south, {});
        remember(m, p);
    }
    leave(ctx, e, m, *route);
}

// The times of a raid are those of villages/raid_doors and villages/raid_openers
// on every difficulty, with mobGriefing on or off. Pillagers, evokers,
// illusioners and witches of a raid stay before the door, and so does a
// vindicator outside of one.
bool storms(RuleContext& ctx, const Entity& e) {
    if (e.kind != EntityKind::vindicator) return false;
    const auto* raid = raids::joined(ctx, e);
    return raid && raid->active && raid->status == RaidStatus::ongoing;
}

// `ahead` is the door it will open when `wait` comes to two, `doors` the one
// that it holds open until `wait` comes to zero.
void meet(RuleContext& ctx, Entity& e, Vec3 feet, bool stopped) {
    auto m = mind(e);
    // It decides in every second turn.
    if (m.wait == 2 || (!m.doors[0] && m.wait == 3 && stopped)) return;
    const auto trip = e.ground_roam();
    if (!stopped || !trip || !trip->heading || !storms(ctx, e)) {
        if (m.ahead && !m.doors[0]) keep(e, {});
        return;
    }
    const auto at = block_of(feet);
    const int code = trip->heading - 1, dx = code % 3 - 1, dz = code / 3 - 1;
    for (const BlockPos p : {at, BlockPos{at.x + dx, at.y, at.z + dz}, BlockPos{at.x - dx, at.y, at.z - dz}}) {
        const auto s = door_at(ctx, p);
        const double x = feet.x - p.x - .5, z = feet.z - p.z - .5;
        if (!s || x*x + z*z > 1.5 * 1.5 || (s->flag() && m.doors[0] != p)) continue;
        m.ahead = p;
        m.wait = m.doors[0] || (e.tick_count + e.id.value) % 2 ? 3 : 4;
        return keep(e, m);
    }
}

void storm(RuleContext& ctx, Entity& e) {
    auto m = mind(e);
    if (!m.wait) return;
    const auto shut = [&] {
        if (const auto s = m.doors[0] ? door_at(ctx, *m.doors[0]) : std::nullopt; s && s->flag())
            use_opening(ctx, *m.doors[0], *s, Direction::south, {});
        m.doors = {};
    };
    if (--m.wait == 2) {
        shut();
        if (const auto s = door_at(ctx, *m.ahead); s && !s->flag()) {
            use_opening(ctx, *m.ahead, *s, Direction::south, {});
            m.doors[0] = m.ahead;
        } else m = {};
    } else if (!m.wait) {
        shut();
        m = {};
    }
    keep(e, m);
}

void rest(RuleContext& ctx, Entity& e) {
    auto m = mind(e);
    if (!m.doors[0]) return;
    m.doors = {};
    const auto at = block_of(e.position);
    leave(ctx, e, m, way(e).value_or(Way{at, at}));
}

} // namespace circuit::gameplay::detail::door_keeping

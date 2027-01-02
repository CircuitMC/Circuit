// SPDX-License-Identifier: AGPL-3.0-only
#include "crowding.hpp"
#include "animal_environment.hpp"
#include "body_candidates.hpp"
#include "boat.hpp"
#include "internal.hpp"
#include "mount.hpp"
#include "team_rules.hpp"
#include <algorithm>
#include <array>
#include <circuit/gameplay/player.hpp>
#include <functional>
#include <optional>
#include <span>
#include <utility>

namespace circuit::gameplay::detail {
using namespace contracts;
namespace {

struct Contact {
    EntityId id;
    double x, z;
};

EntityId lowest(RuleContext& ctx, EntityId id) {
    for (auto carrier = ctx.vehicle_of(id); carrier.value; carrier = ctx.vehicle_of(id)) id = carrier;
    return id;
}

// What carries somebody pushes but is not pushed.
bool carries(const Entity& e) {
    if (e.jockey().value) return true;
    if (!mounts::rideable(e.kind)) return false;
    const auto riders = mounts::passengers(e);
    return std::ranges::any_of(riders, [](PlayerKey p) { return p != PlayerKey{}; });
}

void add(Entity& e, double x, double z) {
    const Vec3 v{e.velocity.x + x, e.velocity.y, e.velocity.z + z};
    if (valid_velocity(v)) e.velocity = v;
}

// Each takes 0.05 (in single precision) along the line between them, less
// when they are closer than one block: by the root of the longer axis.
std::optional<std::pair<double, double>> shove(const Contact& other) {
    double d = std::max(std::abs(other.x), std::abs(other.z));
    if (d < static_cast<double>(0.01f)) return {};
    d = std::sqrt(d);
    const double scale = std::min(1.0, 1.0 / d);
    return std::pair{other.x / d * scale * static_cast<double>(0.05f), other.z / d * scale * static_cast<double>(0.05f)};
}

void push_others(RuleContext& ctx, EntityId id) {
    const auto* self = ctx.peek_entity(id);
    // A dying body still pushes. A vex passes through the others in its own turn.
    if (!self || self->returns || !animal::woundable(*self) || self->kind == EntityKind::bat || self->kind == EntityKind::armor_stand ||
        self->kind == EntityKind::shulker || self->kind == EntityKind::vex) return;
    const auto at = self->position;
    const auto box = entity_box(*self);
    // Half of the width of the widest body: a ghast, or a slime of any size
    // that spawns on its own. Twice that is their height.
    // The scale attribute makes any of them larger.
    const double reach = ctx.has_scaled_bodies() ? widest_reach : ctx.has_wide_bodies(false) ? 3 : 2;
    const auto low = block_of({box.min_x - reach, box.min_y - 2 * reach, box.min_z - reach});
    const auto high = block_of({box.max_x + reach, box.max_y, box.max_z + reach});
    std::array<Contact, 48> few;
    std::vector<Contact> many; // only in a larger crowd
    std::size_t count{};
    const auto meet = [&](const Entity& e) {
        if (e.id == id || e.kind == EntityKind::shulker || !boats::pushable(e) || !entity_box(e).intersects(box)) return false;
        const Contact c{e.id, e.position.x - at.x, e.position.z - at.z};
        if (count < few.size()) few[count] = c;
        else {
            if (many.empty()) many.assign(few.begin(), few.end());
            many.push_back(c);
        }
        ++count;
        return false;
    };
    (void)ctx.count_in_cells(low, high, 1, std::cref(meet));
    if (!count) return;
    const auto met = many.empty() ? std::span(few).first(count) : std::span(many);
    if (count > 1) std::ranges::sort(met, {}, [&](const Contact& c) { return section_order(*ctx.peek_entity(c.id)); });
    const auto uuid = self->uuid;
    const auto group = lowest(ctx, id);
    const auto* board = ctx.active_scores();
    const bool teams = board && !board->teams().empty();
    // On a ladder a body pushes the others and stays where it is.
    auto* pushed = boats::pushable(*self) && !carries(*self) && !player::on_ladder(ctx, at) ? ctx.entity(id) : nullptr;
    for (const auto& c : met) {
        const auto& other = *ctx.peek_entity(c.id);
        if (player::on_ladder(ctx, other.position) || (teams && !team_rules::collides(ctx, uuid, other.uuid)) || lowest(ctx, c.id) == group) continue;
        const auto push = shove(c);
        if (!push) continue;
        const auto [x, z] = *push;
        if (pushed) add(*pushed, -x, -z);
        if (!carries(other)) add(*ctx.entity(c.id), x, z);
    }
}
} // namespace

void press(RuleContext& ctx, EntityId id) {
    push_others(ctx, id);
    // A squid out of water stops at the end of its turn.
    if (const auto* e = ctx.peek_entity(id); e && (e->kind == EntityKind::squid || e->kind == EntityKind::glow_squid) &&
        (e->velocity.x != 0. || e->velocity.z != 0.) && !e->returns && !water_at(ctx, entity_box(*e)).inside) {
        auto& v = ctx.entity(id)->velocity;
        v.x = v.z = 0.;
    }
}
} // namespace circuit::gameplay::detail

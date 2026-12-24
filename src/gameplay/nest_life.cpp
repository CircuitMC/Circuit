// SPDX-License-Identifier: AGPL-3.0-only
#include "wild_care.hpp"
#include "creeper.hpp"
#include "internal.hpp"
#include "leash.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/items.hpp>
#include <array>
#include <string>

namespace circuit::gameplay::detail::care {
using namespace contracts;
using namespace contracts::wildlife;
namespace {
bool metamorphosis(RuleContext& ctx, const Entity& old) {
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return false;
    const auto cell = block_of(old.position);
    const auto id = old.id;
    Entity frog{EntityKind::frog};
    frog.position = old.position;
    frog.velocity = old.velocity;
    frog.last_tick = ctx.now();
    prepare_hostile_mob(ctx, frog);
    auto& m = frog.mob();
    m.persistent = true;
    m.no_ai = old.mob().no_ai;
    m.no_gravity = old.mob().no_gravity;
    m.silent = old.mob().silent;
    m.invulnerable = old.mob().invulnerable;
    m.yaw = m.head_yaw = old.mob().yaw;
    m.pitch = old.mob().pitch;
    if (old.animal_display().present() && !frog.set_animal_name(old.animal_name(), old.animal_name_visible())) return false;
    if (!old.animal_effects().empty() && !frog.set_splash_effects(old.animal_effects())) return false;
    leads::carry(old, frog);
    if (!frog.set_tags(old.tags())) return false;
    if (!m.silent) ctx.record(TraceKind::tadpole_grow, cell, id.value);
    leads::let_go(ctx, old);
    const auto child = ctx.spawn_entity(frog);
    record_spawn(ctx, child, frog);
    ctx.record(TraceKind::entity_removed, cell, id.value, static_cast<std::uint64_t>(RemovalReason::despawned), 0);
    ctx.remove_entity(id);
    return true;
}

bool sand(BlockState s) {
    const auto state = physics::registry_state_of(s);
    const auto block = state ? registry::block_of(*state) : std::nullopt;
    if (!block) return false;
    const auto n = registry::game_name(*block);
    return n == "sand" || n == "red_sand" || n == "suspicious_sand";
}

std::optional<BlockPos> bank(RuleContext& ctx, BlockPos pos) {
    if (!ctx.block(pos).is_air() || !supports_dust(ctx, ctx.block(pos.relative(Direction::down)))) return {};
    for (auto dir : {Direction::north, Direction::south, Direction::west, Direction::east}) {
        const auto beside = pos.relative(dir);
        if (ctx.block(beside).is_air() && nests::surface(ctx, beside)) return beside;
    }
    return {};
}

BlockState eggs(RuleContext& ctx, bool turtle) {
    const auto block = registry::find_block(ctx.bundle().schema.content_release, turtle ? "turtle_egg" : "frogspawn").value();
    auto state = BlockState::registered(registry::block(block).default_state);
    if (turtle) for (int i = ctx.random_int(4); i > 0; --i) state = nests::add(state);
    return state;
}
} // namespace

// Called before the turn takes a long-lived reference into the entity store.
// Growth and scute spawns can reallocate the backing array.
bool mature(RuleContext& ctx, EntityId id) {
    auto& body = *ctx.entity(id);
    const auto kind = body.kind;
    if (kind != EntityKind::tadpole && kind != EntityKind::armadillo && kind != EntityKind::turtle) return false;
    auto& m = body.mob();
    if (!m.health) return false;
    auto& p = m.edit_equipped().profile;
    if (kind == EntityKind::tadpole) {
        if (p.age < 24000) ++p.age;
        return p.age >= 24000 && metamorphosis(ctx, body);
    }
    const bool turtle = kind == EntityKind::turtle;
    if (turtle) {
        if (p.age != -1 || !ctx.game_rule("doMobLoot")) return false;
    } else {
        if (p.age < 0 || m.no_ai) return false;
        auto& delay = as<Armadillo>(p).scute_time;
        if (delay > 0 && --delay) return false;
    }
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return false;
    if (!turtle) {
        auto r = own_random(body);
        as<Armadillo>(p).scute_time = 6000 + r.next_int(6000);
        keep_random(body, r);
    }
    const auto pos = body.position;
    if (!m.silent) ctx.record(turtle ? TraceKind::turtle_shed : TraceKind::armadillo_shed, block_of(pos), id.value);
    const auto x = ctx.random_double() * .2 - .1;
    const auto z = ctx.random_double() * .2 - .1;
    spawn_dropped(ctx, block_of(pos), pos, {x, .2, z}, {turtle ? items::turtle_scute : items::armadillo_scute, 1}, 10);
    return false;
}

std::optional<Vec3> site(RuleContext& ctx, Entity& body) {
    using enum Direction;
    const bool turtle = body.kind == EntityKind::turtle;
    if (!turtle && body.kind != EntityKind::frog) return {};
    auto& p = body.mob().edit_equipped().profile;
    const auto here = block_of(body.position);
    const auto center = [](BlockPos b) -> Vec3 { return {b.x + .5, double(b.y), b.z + .5}; };
    const auto dry = [&](BlockPos b) { return ctx.block(b).is_air() && sand(ctx.block(b.relative(Direction::down))); };
    std::optional<BlockPos> at;
    if (turtle) {
        auto& nest = as<Turtle>(p);
        if (!nest.egg) return {};
        const auto origin = center(nest.home);
        const auto dx = body.position.x - origin.x;
        const auto dz = body.position.z - origin.z;
        if (dx*dx + dz*dz >= 81.) {
            nest.digging = 0;
            return origin;
        }
        if (dry(here) && body.on_ground) {
            if (nest.digging < 200) {
                ++nest.digging;
                return body.position;
            }
            at = here;
        } else nest.digging = 0;
    } else {
        const auto& f = as<Frog>(p);
        if (!f.pregnant) return {};
        if (body.on_ground && !f.in_water) at = bank(ctx, here);
    }
    if (at) {
        const auto cell = *at;
        const auto kind = turtle ? TraceKind::turtle_lay : TraceKind::frog_lay;
        const auto id = body.id;
        const bool sound = !body.mob().silent;
        const auto clutch = eggs(ctx, turtle);
        if (set_block(ctx, cell, clutch)) {
            auto& after = ctx.entity(id)->mob().edit_equipped().profile;
            if (turtle) {
                auto& nest = as<Turtle>(after);
                nest.egg = false;
                nest.digging = 0;
            } else as<Frog>(after).pregnant = false;
            if (sound) ctx.record(kind, cell, id.value);
            vibration::block(ctx, vibration::Event::block_place, cell);
        }
        return center(here);
    }
    // Examine loaded cells only. Search outward, with a stable tie order.
    for (int radius = 1; radius <= 6; ++radius) {
        for (int dx = -radius; dx <= radius; ++dx) for (int dz = -radius; dz <= radius; ++dz) {
            if (std::max(std::abs(dx), std::abs(dz)) != radius) continue;
            for (int dy : {0, 1, -1}) {
                const BlockPos b{here.x + dx, here.y + dy, here.z + dz};
                if (turtle ? dry(b) : bank(ctx, b).has_value()) return center(b);
            }
        }
    }
    return {};
}
} // namespace circuit::gameplay::detail::care

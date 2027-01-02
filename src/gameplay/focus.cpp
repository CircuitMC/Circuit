// SPDX-License-Identifier: AGPL-3.0-only
#include "focus.hpp"
#include "block_ray.hpp"
#include "cow_breeding.hpp"
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "sight_range.hpp"
#include "team_rules.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::focus {
using namespace contracts;

bool monster(const Entity& e) {
    using enum EntityKind;
    return e.undead_family() || e.kind == endermite ||
        (e.has_ground_body() && !peaceful_equipped(e.kind) && e.kind != villager && e.kind != iron_golem &&
         e.kind != cat && e.kind != snow_golem);
}

namespace {
bool eligible(const Entity& source, const Entity& other) {
    using enum EntityKind;
    if (source.id == other.id || other.kind == armor_stand || other.uuid == entity::Uuid{} ||
        !animal::accepts_arrow(other)) return false;
    if ((other.has_ground_body() && other.hostile_mob().invulnerable) ||
        (other.undead_family() && other.undead().invulnerable) ||
        (other.fish_family() && other.fish().invulnerable)) return false;
    switch (source.kind) {
    case wither: return !other.undead_effects();
    case snow_golem: return monster(other);
    case goat: return other.kind != goat;
    case panda: return source.mob().victim == other.uuid && other.kind != panda;
    case polar_bear: return other.kind == fox || (other.kind != polar_bear && source.mob().victim == other.uuid);
    case rabbit: return other.kind == wolf && wildlife::as<wildlife::Rabbit>(source.mob().equipped().profile).variant == 99;
    case fox:
        return other.kind == chicken || other.kind == rabbit || other.fish_family() ||
               (other.kind == turtle && other.on_ground && other.mob().equipped().profile.young()) ||
               (other.kind != fox && source.mob().victim == other.uuid);
    case guardian: case elder_guardian:
        return other.kind == squid || other.kind == glow_squid || (other.kind == axolotl &&
               !wildlife::as<wildlife::Axolotl>(other.mob().equipped().profile).playing);
    case wolf: {
        const auto& p = source.mob().equipped().profile;
        const auto& dog = wildlife::as<wildlife::Wolf>(p);
        if (other.kind == creeper || other.kind == ghast || other.kind == armor_stand) return false;
        if (other.kind == wolf && wildlife::as<wildlife::Wolf>(other.mob().equipped().profile).owner == dog.owner)
            return false;
        if (source.mob().victim == other.uuid) return true;
        if (other.skeleton_family()) return true;
        if (dog.owner != PlayerKey{}) return false;
        return other.kind == rabbit || other.kind == fox || other.kind == sheep ||
               (other.kind == turtle && other.on_ground && other.mob().equipped().profile.young());
    }
    case ocelot:
        return other.kind == chicken || (other.kind == turtle && other.on_ground && other.mob().equipped().profile.young());
    case frog: return other.slime_family() && other.mob().slime.size == 1;
    case axolotl:
        if (other.kind == drowned || other.kind == guardian || other.kind == elder_guardian) return true;
        return wildlife::as<wildlife::Axolotl>(source.mob().equipped().profile).hunting < 0 &&
               (other.fish_family() || other.kind == squid || other.kind == glow_squid || other.kind == tadpole);
    case bee: return source.mob().victim == other.uuid && other.kind != bee;
    case shulker: return source.mob().victim == other.uuid && other.kind != shulker;
    default: return false;
    }
}
} // namespace

std::optional<Target> select(RuleContext& ctx, const Entity& source, AimTarget previous, double radius, bool search) {
    using enum EntityKind;
    if (!previous && !search) return {};
    const auto start = source.position;
    const Vec3 eye{start.x, start.y + entity_eye_height(source).value_or(0.), start.z};
    const bool high = source.kind == phantom;
    const bool hunting = source.kind == axolotl || source.kind == frog || source.kind == ocelot;
    const bool fish = source.kind == guardian || source.kind == elder_guardian;
    std::optional<Target> best;
    const auto consider = [&](Target t) {
        const auto x = t.feet.x - start.x, y = t.feet.y - start.y, z = t.feet.z - start.z;
        t.square = x*x + y*y + z*z;
        if (t.square > radius*radius || (fish && t.square <= 9.)) return;
        if (best) {
            if (high && best->feet.y != t.feet.y) {
                if (best->feet.y > t.feet.y) return;
            } else if (t.square != best->square) {
                if (t.square > best->square) return;
            } else if (t.identity.player != best->identity.player) {
                if (!t.identity.player) return;
            } else if (t.identity.player ? t.identity.identity >= best->identity.identity : t.actor >= best->actor) return;
        }
        if (!first_block(ctx, eye, t.at(t.eyes), RayPurpose::item)) best = t;
    };
    const auto user = [&](const Presence& p) {
        if ((source.kind == wolf || source.kind == bee || source.kind == panda ||
             source.kind == polar_bear || source.kind == fox) && source.mob().activity.target != p.player) return;
        if (hunting || p.spectator || source.kind == snow_golem || !ctx.difficulty() ||
            team_rules::allied(ctx, source.uuid, p.player)) return;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar) return;
        const auto& a = *inv->avatar;
        if (a.living.dead || a.living.health <= 0 || !survival_like(a.game_mode) || a.awaiting_credits ||
            a.dimension != ctx.dimension() || a.position != p.position) return;
        const auto pose = ctx.player_pose(p.player);
        if (!previous || previous.identity != p.player) {
            const auto dx = p.position.x - start.x, dy = p.position.y - start.y, dz = p.position.z - start.z;
            const auto reach = sight::range(source.kind, radius, *inv, pose);
            if (dx*dx + dy*dy + dz*dz > reach*reach) return;
        }
        const auto bounds = player::body(p.position, pose);
        consider({{p.player, true}, {}, p.position, player::tall(pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f, pose),
                  bounds.max_y - bounds.min_y});
    };
    const auto creature = [&](const Entity* other) {
        if (!other || !eligible(source, *other) || team_rules::allied(ctx, source.uuid, other->uuid)) return;
        if (source.kind == axolotl && !water_at(ctx, entity_box(*other)).inside) return;
        if (auto eyes = entity_eye_height(*other)) {
            const auto box = entity_box(*other);
            consider({{{other->uuid.high, other->uuid.low}, false}, other->id, other->position, *eyes,
                      box.max_y - box.min_y});
        }
    };
    if (previous) {
        if (previous.player) {
            if (const auto p = ctx.presence_of(previous.identity)) user(*p);
        } else creature(ctx.find_leash_holder(previous.mob()));
        if (best || !search) return best;
    }
    if (source.kind != snow_golem)
        for (const auto& p : ctx.presences()) user(p);
    if (source.kind == polar_bear || source.kind == fox || source.kind == rabbit ||
        fish || hunting || source.kind == goat || source.kind == wolf || source.kind == wither || source.kind == snow_golem) {
        const double vertical = source.kind == wither ? 8. : 4.;
        for (const auto id : entities_intersecting(ctx, entity_box(source).inflate(radius, vertical, radius)))
            creature(ctx.peek_entity(id));
    } else if (source.kind == shulker && source.mob().victim != entity::Uuid{}) {
        creature(ctx.find_leash_holder(source.mob().victim));
    }
    return best;
}

void look(Entity& actor, const Target& target, double eyes) {
    const auto dx = target.feet.x - actor.position.x, dz = target.feet.z - actor.position.z;
    const auto dy = target.feet.y + target.eyes - actor.position.y - eyes;
    auto& m = actor.mob();
    if (dx || dz) m.head_yaw = arrow_angle(dx, dz) - 90.f;
    m.pitch = std::clamp(-arrow_angle(std::hypot(dx, dz), dy), -90.f, 90.f);
}

} // namespace circuit::gameplay::detail::focus

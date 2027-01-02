// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/entity_bounds.hpp>
#include "internal.hpp"
#include "wall_mount.hpp"
#include "hive.hpp"
#include "sensor.hpp"
#include "creeper_hit.hpp"
#include "wither.hpp"
#include "cart.hpp"
#include "fireball_actor.hpp"
#include "wind_charge.hpp"
#include "bell.hpp"
#include "splash_contact.hpp"
#include "stand.hpp"
#include "guided.hpp"
#include "fishing.hpp"
#include "animal_environment.hpp"
#include "end_arena.hpp"
#include "dragon_hit.hpp"
#include <stdexcept>
#include "player_internal.hpp"
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/shifted_shapes.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <unordered_set>
#include <vector>

// Explosions, as both official servers run TNT's (checked against their
// traces; minecraft.wiki "Explosion").
//
// Rays leave the center towards the 1,352 points on the surface of a 16x16x16
// grid. Each starts with an intensity of the power times 0.7 to 1.3 (one
// draw of the level random, in single precision) and steps 0.3 blocks at a
// time: a cell that is not empty (its block or fluid) takes (resistance +
// 0.3) * 0.3 from the intensity, a cell reached with intensity left joins
// the explosion (air too), and each step takes 0.22500001 more. The cells
// are visited in the order a Java hash set of them iterates, shuffled by the
// level random. Before that, entities within twice the power are hurt and
// pushed in proportion to their distance and to how much of them the center
// sees; then each cell is cleared in order: TNT becomes primed TNT with a
// short random fuse, other blocks drop their items (merged by kind into
// stacks of at most 16, which fall at the first cell of their kind once
// every cell is cleared) and become air with the usual updates.
namespace circuit::gameplay {
namespace {
// Blast resistance of the registry block a modeled type stands for.
float modeled_resistance(BlockType t) {
    static const auto table = [] {
        std::array<float, 256> out{};
        for (std::size_t i = 1; i < static_cast<std::size_t>(BlockType::count_); ++i) {
            const auto type = static_cast<BlockType>(i);
            if (type == BlockType::other) continue;
            const auto text = block_notation(BlockState::of(type));
            if (!text.starts_with("minecraft:")) continue;
            const auto open = text.find('[');
            const auto name = text.substr(10, open == std::string::npos ? std::string::npos : open - 10);
            if (const auto block = registry::find_block("1.21.8", name)) out[i] = registry::block(*block).resistance;
        }
        return out;
    }();
    return table[static_cast<std::uint8_t>(t)];
}

float material_resistance(BlockState s) {
    // Kinds of one type may resist differently (iron and oak doors).
    if (s.is(BlockType::other) || has_variant(s.type()))
        if (const auto state = physics::registry_state_of(s))
            if (const auto block = registry::block_of(*state)) return registry::block(*block).resistance;
    return modeled_resistance(s.type());
}
} // namespace

float blast_resistance(BlockState s, bool modeled_water) {
    // Modeled blocks hold the same water as their registry states.
    const auto material = material_resistance(s);
    const bool held = modeled_water ? waterlogged_block(s)
                                    : s.is(BlockType::other) && registry::property_value(s.registry_state(), "waterlogged") == "true";
    return held ? std::max(material, 100.f) : material;
}
} // namespace circuit::gameplay

namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;

struct PosHash {
    std::size_t operator()(BlockPos p) const noexcept {
        return std::hash<std::int64_t>{}((static_cast<std::int64_t>(p.x) * 73856093) ^ (static_cast<std::int64_t>(p.y) * 19349663)
                                         ^ (static_cast<std::int64_t>(p.z) * 83492791));
    }
};

bool empty_cell(BlockState s) { return s.is_air(); }

// The cells the rays reach, in the order first reached.
std::vector<BlockPos> reached(RuleContext& ctx, Vec3 center, float power, bool flooded, bool protect_rails, bool wind, bool blue) {
    const bool live = ctx.bundle().rules->id == contracts::portal_rules;
    return ctx.random_draws([&](LevelRandom& random) {
        std::vector<BlockPos> out;
        std::unordered_set<BlockPos, PosHash> seen;
        for (int j = 0; j < 16; ++j)
            for (int k = 0; k < 16; ++k)
                for (int l = 0; l < 16; ++l) {
                    if (j != 0 && j != 15 && k != 0 && k != 15 && l != 0 && l != 15) continue;
                    double dx = j / 15.0 * 2.0 - 1.0, dy = k / 15.0 * 2.0 - 1.0, dz = l / 15.0 * 2.0 - 1.0;
                    const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
                    dx /= length, dy /= length, dz /= length;
                    float intensity = power * (0.7f + random.next_float() * 0.6f);
                    // An anchor flooded at the source spends all the
                    // ray's energy in that cell. Keep its random draw.
                    if (flooded) continue;
                    double x = center.x, y = center.y, z = center.z;
                    while (intensity > 0.0f) {
                        const BlockPos p{static_cast<std::int32_t>(std::floor(x)), static_cast<std::int32_t>(std::floor(y)),
                                         static_cast<std::int32_t>(std::floor(z))};
                        if (!ctx.world().contains_y(p.y)) break;
                        const auto s = ctx.block(p);
                        if (s.is_unloaded()) break;
                        // Only a primed TNT cart preserves the rail and its
                        // supporting cell. Neither shields the surrounding blocks.
                        const auto above = p.relative(contracts::Direction::up);
                        const bool safe = protect_rails && (s.is(BlockType::rail) ||
                            (ctx.world().contains_y(above.y) && ctx.block(above).is(BlockType::rail)));
                        if (wind && !empty_cell(s)) {
                            // A wind pulse passes through ordinary material.
                            // Indestructible barriers still terminate the ray.
                            if (blast_resistance(s, live) >= 3600000.f) break;
                        } else if (!empty_cell(s)) {
                            float material = safe ? 0.f : blast_resistance(s, live);
                            if (blue && wither::can_break(s)) material = std::min(.8f, material);
                            intensity -= (material + .3f) * .3f;
                        }
                        if (!safe && intensity > 0.0f && seen.insert(p).second) out.push_back(p);
                        x += dx * 0.30000001192092896;
                        y += dy * 0.30000001192092896;
                        z += dz * 0.30000001192092896;
                        intensity -= 0.22500001f;
                    }
                }
        return out;
    });
}

// Whether the segment from `a` to `b` passes through the inside of a box
// (touching a face, or starting on one and leaving, does not count).
bool crosses(Vec3 a, Vec3 b, const physics::Aabb& box) {
    double t0 = 0.0, t1 = 1.0;
    const std::array<std::array<double, 4>, 3> axes{{{a.x, b.x - a.x, box.min_x, box.max_x},
                                                     {a.y, b.y - a.y, box.min_y, box.max_y},
                                                     {a.z, b.z - a.z, box.min_z, box.max_z}}};
    for (const auto& [start, delta, low, high] : axes) {
        if (delta == 0.0) {
            if (start <= low || start >= high) return false;
            continue;
        }
        double ta = (low - start) / delta, tb = (high - start) / delta;
        if (ta > tb) std::swap(ta, tb);
        t0 = std::max(t0, ta);
        t1 = std::min(t1, tb);
        if (t0 >= t1) return false;
    }
    return true;
}

// Whether a block's collision shape stands between `from` and `to`: the
// cells the segment passes through, each with its block's whole shape.
bool obstructed(RuleContext& ctx, Vec3 from, Vec3 to) {
    const Vec3 d{to.x - from.x, to.y - from.y, to.z - from.z};
    std::array<std::int32_t, 3> cell{static_cast<std::int32_t>(std::floor(from.x)), static_cast<std::int32_t>(std::floor(from.y)),
                                     static_cast<std::int32_t>(std::floor(from.z))};
    const std::array<std::int32_t, 3> last{static_cast<std::int32_t>(std::floor(to.x)), static_cast<std::int32_t>(std::floor(to.y)),
                                           static_cast<std::int32_t>(std::floor(to.z))};
    const std::array<double, 3> start{from.x, from.y, from.z}, delta{d.x, d.y, d.z};
    std::array<int, 3> step{};
    std::array<double, 3> t_max{}, t_delta{};
    for (int i = 0; i < 3; ++i) {
        step[i] = delta[i] > 0.0 ? 1 : delta[i] < 0.0 ? -1 : 0;
        if (step[i] == 0) {
            t_max[i] = t_delta[i] = 2.0;
            continue;
        }
        const double boundary = step[i] > 0 ? std::floor(start[i]) + 1.0 : std::floor(start[i]);
        t_max[i] = (boundary - start[i]) / delta[i];
        t_delta[i] = static_cast<double>(step[i]) / delta[i];
    }
    for (int guard = 0; guard < 4096; ++guard) {
        const BlockPos p{cell[0], cell[1], cell[2]};
        if (ctx.world().contains_y(p.y)) {
            const auto s = ctx.block(p);
            if (!s.is_unloaded() && !s.is_air())
                for (const auto& b : physics::collision_boxes(s, p, ctx.bundle())) {
                    const physics::Aabb box{p.x + b.min_x, p.y + b.min_y, p.z + b.min_z, p.x + b.max_x, p.y + b.max_y, p.z + b.max_z};
                    if (crosses(from, to, box)) return true;
                }
        }
        if (cell == last) return false;
        const int axis = t_max[0] <= t_max[1] ? (t_max[0] <= t_max[2] ? 0 : 2) : (t_max[1] <= t_max[2] ? 1 : 2);
        if (t_max[axis] > 1.0) return false;
        cell[axis] += step[axis];
        t_max[axis] += t_delta[axis];
    }
    return false;
}

// The share of sample points in an entity's box that the center sees
// (minecraft.wiki "Explosion": a grid of about 2 * size + 1 points per
// axis, offset on the horizontal axes).
float exposure(RuleContext& ctx, Vec3 center, const physics::Aabb& box) {
    const double dx = 1.0 / ((box.max_x - box.min_x) * 2.0 + 1.0);
    const double dy = 1.0 / ((box.max_y - box.min_y) * 2.0 + 1.0);
    const double dz = 1.0 / ((box.max_z - box.min_z) * 2.0 + 1.0);
    const double ox = (1.0 - std::floor(1.0 / dx) * dx) / 2.0;
    const double oz = (1.0 - std::floor(1.0 / dz) * dz) / 2.0;
    int seen = 0, total = 0;
    for (double a = 0.0; a <= 1.0; a += dx)
        for (double b = 0.0; b <= 1.0; b += dy)
            for (double c = 0.0; c <= 1.0; c += dz) {
                const Vec3 p{box.min_x + a * (box.max_x - box.min_x) + ox, box.min_y + b * (box.max_y - box.min_y),
                             box.min_z + c * (box.max_z - box.min_z) + oz};
                if (!obstructed(ctx, p, center)) ++seen;
                ++total;
            }
    return total == 0 ? 0.0f : static_cast<float>(seen) / static_cast<float>(total);
}

// The height of an entity's eyes above its feet.
double eye_height(const Entity& e) {
    const auto box = entity_box(e);
    const auto height = static_cast<float>(box.max_y - box.min_y);
    return static_cast<double>(height * 0.85f);
}

// The first eligible death consumes the charged explosion's single
// head drop. Strays, bogged and drowned do not consume this allowance.
bool drop_head(RuleContext& ctx, const Entity& victim) {
    std::uint16_t item{};
    switch (victim.kind) {
    case EntityKind::zombie: item = items::zombie_head; break;
    case EntityKind::skeleton: item = items::skeleton_skull; break;
    case EntityKind::wither_skeleton: item = items::wither_skeleton_skull; break;
    case EntityKind::creeper: item = items::creeper_head; break;
    default: return false;
    }
    const float health = victim.kind == EntityKind::creeper ? victim.creeper().health : victim.undead().health;
    if (health || !ctx.game_rule("doMobLoot")) return false;
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) throw std::overflow_error("no space for a charged kill drop");
    auto local = own_random(victim);
    Entity head;
    head.position = victim.position;
    head.item().stack = {item, 1};
    head.item().pickup_delay = 10;
    head.item().fire = ctx.bundle().protocol == 769 ? -1 : 0;
    head.item().rotation.yaw = local.next_float() * 360.f;
    head.velocity = {local.next_double() * .2 - .1, .2, local.next_double() * .2 - .1};
    keep_random(head, local);
    record_spawn(ctx, ctx.spawn_entity(head), head);
    return true;
}

// Both official servers push a body of any kind away from its own eyes.
double blast_eye(const Entity& e) {
    const auto known = entity_eye_height(e);
    return known ? *known : eye_height(e);
}

// A resting animal says in its record that it is moving.
void blow(RuleContext& ctx, Entity& e, Vec3 velocity) {
    if (ctx.bundle().rules->id == contracts::portal_rules && animal_species(e.kind) && e.animal().fixed_profile()) {
        auto moved = e;
        if (hook_motion(moved, velocity)) e = std::move(moved);
    } else e.velocity = velocity;
}

// A bed or a respawn anchor is no entity: the wound names the block instead.
void hurt_by_block(RuleContext& ctx, const Entity& e, Vec3 center, float damage) {
    if (ctx.bundle().rules->id != contracts::portal_rules) return;
    if (e.kind == EntityKind::armor_stand) {
        (void)stand::blasted(ctx, e);
        return;
    }
    const auto wound = animal::named_wound("minecraft:bad_respawn_point").value();
    if (!animal::woundable(e) || !animal::vulnerable(ctx, e, wound, damage)) return;
    ctx.record(TraceKind::command_wound, contracts::block_of(center), std::to_underlying(Harm::bad_respawn_point));
    animal::wound(ctx, e.id, wound, damage);
}

// Entities within twice the power: hurt and pushed.
void hurt_entities(RuleContext& ctx, Vec3 center, float power, bool respawn, const Entity* detonator,
                   contracts::PlayerKey owner, EntityId initiator, float gust) {
    const bool creeper = detonator && detonator->kind == EntityKind::creeper;
    bool charged = creeper && detonator->creeper().powered;
    const bool cast = detonator && (detonator->kind == EntityKind::fireball || detonator->kind == EntityKind::wither_skull) &&
                      fireball_actor(ctx, detonator->fireball().owner, center).living();
    const bool wither = detonator && detonator->kind == EntityKind::wither;
    // Where creatures may not break blocks, the blast of a creeper, a skull or
    // a fireball leaves things alone, and vehicles if a living creature is
    // behind it (creatures/blast_and_griefing).
    const bool gentle = ctx.bundle().rules->id == contracts::portal_rules && detonator && !ctx.game_rule("mobGriefing") &&
                        (creeper || detonator->kind == EntityKind::fireball || detonator->kind == EntityKind::wither_skull);
    const auto source = (creeper || wither || cast || initiator.value || owner != contracts::PlayerKey{}) ? "minecraft:player_explosion" :
                        respawn ? "minecraft:bad_respawn_point" : "minecraft:explosion";
    const double reach = static_cast<double>(power) * 2.0;
    const physics::Aabb area{std::floor(center.x - reach - 1.0), std::floor(center.y - reach - 1.0), std::floor(center.z - reach - 1.0),
                             std::floor(center.x + reach + 1.0), std::floor(center.y + reach + 1.0), std::floor(center.z + reach + 1.0)};
    for (const auto id : entities_in_section_order(ctx, entities_intersecting(ctx, area),
                                                   ctx.bundle().rules->id == contracts::portal_rules)) {
        auto* e = ctx.entity(id);
        if (!e || (detonator && id == detonator->id)) continue;
        const Vec3 at = e->position;
        const double distance = std::sqrt((at.x - center.x) * (at.x - center.x) + (at.y - center.y) * (at.y - center.y)
                                          + (at.z - center.z) * (at.z - center.z))
                              / reach;
        if (distance > 1.0) continue;
        const bool wind = gust > 0 || (detonator && detonator->wind_charge());
        if (wind && (e->kind == EntityKind::end_crystal || e->kind == EntityKind::ender_dragon)) continue;
        // A cloud and a lightning bolt stay where they are. Both official
        // releases store the impulse without ever applying it, so there is
        // nothing to keep. A wind charge does not even take the impulse.
        if (e->kind == EntityKind::area_effect_cloud || e->kind == EntityKind::lightning_bolt || e->wind_charge()) continue;
        if (gentle && (e->kind == EntityKind::item || e->kind == EntityKind::armor_stand || e->hanging() ||
                       ((creeper || cast) && (e->kind == EntityKind::minecart || e->kind == EntityKind::boat)))) continue;
        if (e->exhibition()) continue;
        if (e->hanging()) {
            if (!wind) walls::strike(ctx,id,false,true);
            continue;
        }
        if (e->kind == EntityKind::end_crystal) {
            // Blast damage removes other crystals without propagating
            // another blast. It never consumes a protected crystal.
            if (!e->crystal().invulnerable) {
                const auto crystal = *e;
                ctx.record(TraceKind::entity_removed, contracts::block_of(at), id.value,
                           static_cast<std::uint64_t>(RemovalReason::exploded));
                ctx.remove_entity(id);
                arena::broken(ctx, crystal, owner);
            }
            continue;
        }
        // Primed TNT is pushed away from its feet, everything else from its eyes.
        Vec3 direction{at.x - center.x, (e->kind == EntityKind::primed_tnt ? at.y : at.y + (ctx.bundle().rules->id == contracts::portal_rules ? blast_eye(*e) : eye_height(*e))) - center.y, at.z - center.z};
        const double length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
        if (length == 0.0) continue;
        direction = {direction.x / length, direction.y / length, direction.z / length};
        const double impact = (1.0 - distance) * static_cast<double>(exposure(ctx, center, entity_box(*e)));
        if (!wind && ctx.bundle().rules->id == contracts::portal_rules && guided::intercept(ctx, id)) continue;
        // A shulker holds on to its block. Blast Protection steadies the
        // others, unlike ordinary knockback resistance.
        const bool held = e->kind == EntityKind::shulker;
        if (wind) {
            if (held) continue;
            // Wind moves a body without inflicting radial damage, even
            // when the travelling charge already struck it directly.
            const auto push = impact * (1. - blast_footing(ctx.data(), *e)) * (gust > 0 ? gust : detonator->kind == EntityKind::wind_charge ? 1.22f : 1.f);
            const Vec3 v{e->velocity.x + direction.x * push, e->velocity.y + direction.y * push,
                         e->velocity.z + direction.z * push};
            if (valid_velocity(v)) blow(ctx, *e, v);
            continue;
        }
        const auto damage = static_cast<float>((impact * impact + impact) / 2.0 * 7.0 * reach + 1.0);
        if (e->kind == EntityKind::ender_dragon) {
            damage_dragon(ctx, id, damage, false, DragonImpact::explosion, owner, detonator ? detonator->id : EntityId{});
            continue;
        }
        if ((e->kind == EntityKind::minecart || e->kind == EntityKind::boat) && ctx.bundle().rules->id == contracts::portal_rules) {
            cart::damage(ctx, id, damage, cart::Impact::explosion);
            e = ctx.entity(id);
            if (!e) continue;
        }
        if (respawn) {
            hurt_by_block(ctx, *e, center, damage);
            e = ctx.entity(id);
            if (!e) continue;
        }
        if (detonator) {
            const bool hurt = hit_blast_creature(ctx, *e, *detonator, damage, owner, initiator);
            // Death orbs, stacks and a teleport can invalidate the current
            // reference. The push still points away from the old place.
            e = ctx.entity(id);
            if (!e) continue;
            if (hurt && charged && drop_head(ctx, *e)) {
                charged = false;
                e = ctx.entity(id);
                if (!e) continue;
            }
        }
        if ((e->kind == EntityKind::item && !item_resists(ctx, e->item().stack, source)) || e->kind == EntityKind::experience_orb) {
            // Items and experience orbs have 5 health, kept in whole points;
            // the explosion destroys one left with none.
            e->health() = static_cast<std::int32_t>(static_cast<float>(e->health()) - damage);
            if (e->health() <= 0) {
                ctx.record(TraceKind::entity_removed, contracts::block_of(at), id.value, static_cast<std::uint64_t>(RemovalReason::exploded));
                ctx.remove_entity(id);
                continue;
            }
        }
        if (held) continue;
        const double push = impact * (1. - blast_footing(ctx.data(), *e));
        const auto pushed = [push](double v, double axis) {
            return std::clamp(v + axis * push, -max_entity_speed, max_entity_speed);
        };
        blow(ctx, *e, {pushed(e->velocity.x, direction.x), pushed(e->velocity.y, direction.y), pushed(e->velocity.z, direction.z)});
    }
}

struct Push {
    contracts::PlayerKey key;
    Vec3 impulse;
};

// Players are keyed independently of entities. Take a copy of the
// presences before any lethal hit removes a victim from the live level.
std::vector<Push> hurt_players(RuleContext& ctx, Vec3 center, double reach, const Entity* detonator,
                               contracts::PlayerKey owner, bool rebuilding, EntityId initiator, float gust) {
    std::vector<Push> pushes;
    for (const auto& p : ctx.presences()) {
        if (p.spectator) continue;
        const auto at = p.position;
        const double x = at.x - center.x, y = at.y - center.y, z = at.z - center.z;
        const double range = std::sqrt(x * x + y * y + z * z) / reach;
        if (range > 1) continue;
        auto& inv = ctx.player(p.player);
        auto& avatar = inv.avatar.value();
        const auto pose = ctx.player_pose(p.player);
        const bool low = pose == 1 || pose == 3 || pose == 4; // gliding, crawling or spinning
        const double eye = y + (avatar.sleeping_at ? 0.2f : player::tall(low ? 0.4f : pose == 5 ? 1.27f : 1.62f, pose));
        const double length = std::sqrt(x * x + eye * eye + z * z);
        if (length == 0) continue;
        const auto box = avatar.sleeping_at ? physics::box_at(at, 0.2, 0.2) : player::body(at, pose);
        const double impact = (1 - range) * exposure(ctx, center, box);
        const auto attrs = player::attributes(inv, ctx.data());
        const auto resistance = attributes::value(attrs[static_cast<unsigned>(attributes::Attribute::explosion_knockback_resistance)]);
        const bool wind = gust > 0 || (detonator && detonator->wind_charge());
        const double speed = impact * (1 - resistance) *
            (gust > 0 ? gust : wind && detonator->kind == EntityKind::wind_charge ? 1.22f : 1.f);
        pushes.push_back({p.player, {x / length * speed, eye / length * speed, z / length * speed}});
        if (wind) continue;

        // Difficulty scales the raw amount before armor, cooldown and
        // absorption. Even a completely shielded target takes one point
        // on normal, and receives an explicit zero impulse.
        auto amount = static_cast<float>((impact * impact + impact) / 2.0 * 7.0 * reach + 1.0);
        switch (ctx.difficulty()) {
        case 0: continue;
        case 1: amount = std::min(amount, amount * 0.5f + 1.0f); break;
        case 3: amount *= 1.5f; break;
        default: break;
        }
        if (detonator) {
            hit_player_blast(ctx, inv, *detonator, amount, pushes.back().impulse, owner, initiator);
            continue;
        }
        const auto cause = rebuilding ? Harm::explosion : Harm::bad_respawn_point;
        const auto hit = player::hit(ctx, inv, avatar, cause, amount, false, 0, contracts::block_of(center));
        if (hit.lethal) {
            player_death(ctx, p.player, avatar);
            ctx.remove_dead_player(p.player);
        }
    }
    return pushes;
}

// A stack an explosion drops, merged with earlier ones of its kind.
struct Drop {
    ItemStack stack;
    BlockPos pos;
};
void add_drop(std::vector<Drop>& drops, ItemStack stack, BlockPos pos) {
    constexpr std::uint8_t limit = 16;
    for (auto& d : drops) {
        if (stack.empty()) return;
        if (d.stack.item != stack.item || d.stack.damage != stack.damage || d.stack.components != stack.components
            || items::max_stack(stack) <= 1 || d.stack.count >= limit)
            continue;
        const auto moved = static_cast<std::uint8_t>(std::min<int>(stack.count, limit - d.stack.count));
        d.stack.count = static_cast<std::uint8_t>(d.stack.count + moved);
        stack.count = static_cast<std::uint8_t>(stack.count - moved);
    }
    if (!stack.empty()) drops.push_back({std::move(stack), pos});
}
void wind_action(RuleContext& ctx, EntityId id, BlockPos p) {
    const auto s = ctx.block(p);
    if (s.is(BlockType::lever)) {
        set_block(ctx, p, s.with_flag(!s.flag()));
        notify_neighbors(ctx, p);
        notify_neighbors(ctx, p.relative(lever_attachment(s)), std::nullopt, s);
        vibration::block(ctx, s.flag() ? vibration::Event::block_deactivate : vibration::Event::block_activate, p);
    } else if (s.is(BlockType::button) && !s.flag()) {
        press_button(ctx, p, s);
        vibration::block(ctx, vibration::Event::block_activate, p);
    } else if (is_opening(s.type()) && opens_by_hand(s) && !s.extra()) {
        if (s.is(BlockType::door) && upper_half(s)) return;
        use_opening(ctx, p, s, s.facing(), {});
    } else if (s.is(BlockType::other)) {
        if (bell::present(s)) {
            bell::ring(ctx, p, Direction::north);
            return;
        }
        const auto block = registry::block_of(s.registry_state());
        if (!block) return;
        const auto name = registry::game_name(*block);
        if (!name.ends_with("candle") && !name.ends_with("candle_cake")) return;
        extinguish_splash(ctx, p);
        if (ctx.block(p) == s) return;
        vibration::block(ctx, vibration::Event::block_change, p);
    } else return;
    ctx.record(id.value ? TraceKind::wind_block : TraceKind::weapon_wind_block, p, id.value, s.raw());
}

void detonate(RuleContext& ctx, Vec3 center, float power, bool respawn, bool flooded, const Entity* detonator = nullptr,
              contracts::PlayerKey owner = {}, bool rebuilding = false, bool keep_blocks = false,
              EntityId initiator = {}, float gust = 0) {
    const bool bomb = detonator && detonator->kind == EntityKind::primed_tnt;
    vibration::offer(ctx, {vibration::Event::explode, center, detonator && !bomb ? detonator->uuid : entity::Uuid{}});
    const auto cell = contracts::block_of(center);
    const bool skull = detonator && detonator->kind == EntityKind::wither_skull;
    const bool minecart = detonator && detonator->kind == EntityKind::minecart;
    const auto emit = [&] {
        if (gust > 0)
            ctx.record(TraceKind::weapon_burst, cell, owner.hi, owner.lo);
        else if (minecart || bomb)
            ctx.record(TraceKind::cart_blast_source, cell, detonator->id.value, std::bit_cast<std::uint32_t>(power), 1);
        else if (detonator && detonator->wind_charge())
            ctx.record(TraceKind::wind_burst, cell, detonator->id.value, detonator->kind == EntityKind::breeze_wind_charge);
        else if (skull || (detonator && detonator->kind == EntityKind::fireball))
            ctx.record(TraceKind::fireball_detonation, cell, detonator->id.value, skull ? 1 : detonator->fireball().power,
                       ctx.game_rule("mobGriefing") != 0);
        else if (detonator) record_blast_source(ctx, *detonator, cell, owner);
        ctx.record(TraceKind::explosion, cell, contracts::double_bits(center.x), contracts::double_bits(center.y),
                   contracts::double_bits(center.z));
    };
    if (!respawn && !detonator && !rebuilding && !gust) emit();
    if (detonator && !power) {
        emit();
        return;
    }
    const bool crystal = detonator && detonator->kind == EntityKind::end_crystal;
    const bool breaks = !keep_blocks && (!detonator || crystal || minecart || bomb || ctx.game_rule("mobGriefing"));
    const auto protect_rails = minecart &&
        std::get<contracts::ExplosiveCart>(detonator->minecart().load->device).fuse >= 0;
    const bool wind = gust > 0 || (detonator && detonator->wind_charge());
    const bool trigger = gust > 0 || (wind && (detonator->kind == EntityKind::wind_charge || ctx.game_rule("mobGriefing")));
    const bool blue = skull && detonator->fireball().power;
    auto cells = (breaks || trigger) ? reached(ctx, center, power, flooded, protect_rails, wind, blue) :
                                        std::vector<BlockPos>{};
    const auto shuffle = [&] {
        cells = hash_order(cells, cells.size());
        ctx.random_draws([&](LevelRandom& random) {
            for (auto i = static_cast<std::int32_t>(cells.size()); i > 1; --i)
                std::swap(cells[static_cast<std::size_t>(i - 1)], cells[static_cast<std::size_t>(random.next_int(i))]);
            return 0;
        });
    };
    hurt_entities(ctx, center, power, respawn, detonator, owner, initiator, gust);
    if (respawn || detonator || rebuilding || gust > 0) {
        // Emit the damage before the explosion packet. Keep each
        // recipient and velocity adjacent even when the hit killed them.
        const auto pushes = hurt_players(ctx, center, 2.0 * power, detonator, owner, rebuilding, initiator, gust);
        if (trigger) {
            shuffle();
            for (const auto p : cells) wind_action(ctx, detonator ? detonator->id : EntityId{}, p);
        }
        emit();
        for (const auto& [key, v] : pushes) {
            // Both servers fired the fall that follows for a wind charge and
            // not for TNT.
            if (const auto who = ctx.presence_of(key); who && detonator && detonator->wind_charge())
                ctx.credit(key, {.trigger = "minecraft:fall_after_explosion",
                                 .actors = {{.role = "cause", .type = entity_kind_name(detonator->kind), .position = center}},
                                 .start = Criterion::Start{ctx.dimension(), who->position}});
            ctx.record(TraceKind::player_blast, cell, key.hi, key.lo);
            ctx.record(TraceKind::player_impulse, cell, contracts::double_bits(v.x), contracts::double_bits(v.y),
                       contracts::double_bits(v.z));
        }
    }
    if (!breaks) return;
    const bool decay = minecart || bomb ? ctx.game_rule("tntExplosionDropDecay") :
                       crystal ? ctx.game_rule("blockExplosionDropDecay") :
                       detonator && ctx.game_rule("mobExplosionDropDecay");
    shuffle();
    const bool ignite_after = respawn || (detonator && detonator->kind == EntityKind::fireball);
    std::vector<Drop> drops;
    for (const auto p : cells) {
        const auto s = ctx.block(p);
        if (s.is_air() || s.is_unloaded()) continue;
        if (is_tnt(s)) {
            set_block(ctx, p, blocks::air());
            prime_by_explosion(ctx, p);
            continue;
        }
        if (ctx.bundle().rules->id == contracts::portal_rules && hive_block(s))
            hives::broken(ctx,p,s);
        // Stacks of none are not compared yet in explosions: they drop nothing.
        // Primed TNT is the explosion's entity: snow drops its snowballs (snow_explosion).
        DestructionDrops loss{.radius = decay ? power : 0.f, .keep_sealed = bomb};
        for (auto& stack : block_drops(ctx, p, s, {}, true, true, &loss)) {
            if (!loss.handled && loss.radius > 1.f && stack.count) {
                stack.count = ctx.random_draws([&](LevelRandom& random) {
                    std::uint8_t kept{};
                    for (unsigned i = 0; i < stack.count; ++i)
                        if (random.next_float() <= 1.f / power) ++kept;
                    return kept;
                });
            }
            if (stack.count > 0) add_drop(drops, std::move(stack), p);
        }
        set_block(ctx, p, blocks::air());
    }
    for (auto& d : drops) pop_resource(ctx, d.pos, std::move(d.stack));
    if (ignite_after) {
        for (const auto p : cells)
            if (!ctx.random_int(3)) ignite_blast_cell(ctx, p);
    }
}
} // namespace

void record_blast_source(RuleContext& ctx, const Entity& source, BlockPos at, contracts::PlayerKey owner,
                         EntityId initiator) {
    // Clients see the same damage from primed TNT as from a TNT cart: a plain
    // explosion that names the vanished body.
    if (source.kind == EntityKind::minecart || source.kind == EntityKind::primed_tnt) {
        if (owner == contracts::PlayerKey{})
            ctx.record(TraceKind::cart_blast_source, at, source.id.value, initiator.value);
        else ctx.record(TraceKind::player_cart_blast_source, at, source.id.value, owner.hi, owner.lo);
    } else if (source.kind == EntityKind::end_crystal)
        ctx.record(TraceKind::crystal_blast_source, at, source.id.value, owner.hi, owner.lo);
    else if (source.kind == EntityKind::fireball || source.kind == EntityKind::wither_skull)
        record_fireball_source(ctx, source, source.position, true);
    else if (source.kind == EntityKind::wither)
        ctx.record(TraceKind::wither_blast_source, at, source.id.value, 7, ctx.game_rule("mobGriefing") != 0);
    else record_creeper_source(ctx, source, at);
}

std::optional<bool> hit_decoration(RuleContext& ctx, EntityId target, contracts::PlayerKey owner) {
    const auto* gem = ctx.peek_entity(target);
    if (!gem || (!gem->hanging() && gem->kind != EntityKind::end_crystal)) return {};
    const auto* player = owner == contracts::PlayerKey{} ? nullptr : ctx.peek_player(owner);
    const bool creative = player && player->avatar && player->avatar->game_mode == 1;
    if (gem->hanging()) return walls::strike(ctx,target,creative);
    if (!creative && gem->crystal().invulnerable) return false;
    destroy_crystal(ctx, *gem, owner, creative);
    return true;
}

void destroy_crystal(RuleContext& ctx, const Entity& target, contracts::PlayerKey owner, bool creative) {
    if (target.kind != EntityKind::end_crystal || (target.crystal().invulnerable && !creative)) return;
    // The entity disappears before damage, including the blast packets.
    // Keep the original identity and exact feet throughout the operation.
    const auto source = target;
    const auto cell = contracts::block_of(source.position);
    ctx.record(TraceKind::crystal_detonation, cell, source.id.value, owner.hi, owner.lo);
    ctx.record(TraceKind::entity_removed, cell, source.id.value, static_cast<std::uint64_t>(RemovalReason::exploded));
    ctx.remove_entity(source.id);
    detonate(ctx, source.position, 6.f, false, false, &source, owner);
    arena::broken(ctx, source, owner);
}

void arena::rebuild_explosion(RuleContext& ctx, Vec3 center) {
    detonate(ctx, center, 5.f, false, false, nullptr, {}, true);
}

void arena::ritual_explosion(RuleContext& ctx, const Entity& gem) {
    const auto cell = contracts::block_of(gem.position);
    ctx.record(TraceKind::crystal_detonation, cell, gem.id.value);
    ctx.record(TraceKind::entity_removed, cell, gem.id.value, static_cast<std::uint64_t>(RemovalReason::exploded));
    ctx.remove_entity(gem.id);
    detonate(ctx, gem.position, 6.f, false, false, &gem, {}, false, true);
}

void enchanted_wind(RuleContext& ctx, contracts::PlayerKey owner, Vec3 center, float radius, float strength) {
    if (radius > 0 && radius <= 32 && strength > 0 && std::isfinite(strength))
        detonate(ctx, center, radius, false, false, nullptr, owner, false, true, {}, strength);
}

void wind_pressure(RuleContext& ctx, const Entity& source, Vec3 center) {
    const float power = source.kind == EntityKind::wind_charge ? 1.2f : 3.f;
    detonate(ctx, center, power, false, false, &source, {}, false, true);
}

void detonate_fireball(RuleContext& ctx, const Entity& source, contracts::PlayerKey owner) {
    const auto power = source.kind == EntityKind::wither_skull ? 1.f : static_cast<float>(source.fireball().power);
    detonate(ctx, source.position, power, false, false, &source, owner);
}

void cart::blast(RuleContext& ctx, const Entity& source, float power, contracts::PlayerKey owner, EntityId initiator) {
    detonate(ctx, source.position, power, false, false, &source, owner, false, false, initiator);
}

void detonate_wither(RuleContext& ctx, const Entity& source) {
    auto origin = source;
    origin.position.y += 3.5f * .85f;
    detonate(ctx, origin.position, 7.f, false, false, &origin);
    if (!source.mob().silent)
        ctx.record(TraceKind::wither_spawn, contracts::block_of(source.position), source.id.value);
}

void detonate_creeper(RuleContext& ctx, const Entity& source) {
    detonate(ctx, source.position, static_cast<float>(blast_power(source)), false, false, &source);
}

void explode(RuleContext& ctx, const Entity& bomb, float power) {
    // The rules before v15 have neither wounds nor players in its reach.
    const bool wounds = ctx.bundle().rules->id == contracts::portal_rules;
    // Whoever lit it answers for the wounds while the world still holds them.
    contracts::PlayerKey owner{};
    EntityId initiator{};
    if (const auto by = bomb.tnt().lit_by; wounds && by != entity::Uuid{}) {
        const contracts::PlayerKey player{by.high, by.low};
        if (ctx.presence_of(player)) owner = player;
        else if (const auto* mob = ctx.find_actor(by)) initiator = mob->id;
    }
    detonate(ctx, bomb.position, power, false, false, wounds ? &bomb : nullptr, owner, false, false, initiator);
}

void explode_respawn_block(RuleContext& ctx, BlockPos source, bool flooded) {
    detonate(ctx, {source.x + 0.5, source.y + 0.5, source.z + 0.5}, 5.f, true, flooded);
}

} // namespace circuit::gameplay::detail

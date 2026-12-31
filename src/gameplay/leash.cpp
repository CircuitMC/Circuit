// SPDX-License-Identifier: AGPL-3.0-only
#include "leash.hpp"
#include "entity_travel.hpp"
#include "internal.hpp"
#include "criteria.hpp"
#include "item_wear.hpp"
#include <circuit/gameplay/actor_action.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>
#include <limits>

namespace circuit::gameplay::detail::leads {
using namespace contracts;
namespace {
using Group = std::vector<EntityId>;

bool modern(RuleContext& ctx) { return ctx.bundle().protocol == 772; }

bool fence_state(BlockState block) {
    const auto state = physics::registry_state_of(block);
    if (!state) return false;
    const auto id = registry::block_of(*state);
    return id && registry::block(*id).name.ends_with("_fence");
}

// Which bodies a hand can tie, young ones and those of other owners alike
// (tests/fixtures/probes/creatures/leads-*.jsonl).
bool eligible(const Entity& e) {
    using enum EntityKind;
    switch (e.kind) {
    case boat: case allay: case camel: case happy_ghast: case hoglin: case iron_golem: case snow_golem: case strider: case zoglin:
    case armadillo: case axolotl: case bee: case cat: case dolphin: case fox: case frog: case glow_squid: case goat: case mooshroom:
    case ocelot: case parrot: case polar_bear: case rabbit: case sniffer: case squid:
        return true;
    case wolf: return !wildlife::as<wildlife::Wolf>(e.mob().equipped().profile).anger;
    default: return animal_species(e.kind) || equine(e.kind);
    }
}

bool alive(const Entity& e) {
    if (e.returns || !e.leash_body()) return false;
    if (animal_species(e.kind)) return !e.animal().injury.dead(e.kind);
    if (e.has_ground_body()) return e.hostile_mob().health > 0;
    if (e.undead_family()) return e.undead().health > 0;
    if (e.fish_family()) return e.fish().health > 0;
    return true;
}

entity::Uuid uuid(PlayerKey player) { return {player.hi, player.lo}; }
Vec3 anchor(BlockPos p) { return {p.x + .5, p.y + .375, p.z + .5}; }
Vec3 center(const physics::Aabb& b) {
    return {(b.min_x + b.max_x) * .5, (b.min_y + b.max_y) * .5, (b.min_z + b.max_z) * .5};
}
Vec3 subtract(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
double square(Vec3 d) { return d.x * d.x + d.y * d.y + d.z * d.z; }
double limit(EntityKind kind) { return kind == EntityKind::happy_ghast ? 16. : 12.; }

struct Holder {
    Vec3 feet, middle;
    const Entity* mob{};
};

Holder point(const Entity& body) { return {body.position, center(entity_box(body)), &body}; }
Holder point(BlockPos fence) {
    const auto p = anchor(fence);
    return {p, p};
}

std::optional<Holder> resolve(RuleContext& ctx, const Leash& link) {
    if (link.fence) return point(*link.fence);
    const PlayerKey key{link.holder.high, link.holder.low};
    if (const auto p = ctx.presence_of(key))
        return Holder{p->position, center(player::body(p->position, ctx.player_pose(key)))};
    if (const auto* body = ctx.find_leash_holder(link.holder)) return point(*body);
    return {};
}

// A player who visits another level keeps hold of what stays behind.
bool elsewhere(RuleContext& ctx, const Leash& link) {
    if (link.fence) return false;
    const PlayerKey key{link.holder.high, link.holder.low};
    const auto* player = ctx.peek_player(key);
    if (!player || !player->avatar || player->avatar->dimension == ctx.dimension()) return false;
    const CommandActorLevel other(ctx, player->avatar->dimension);
    return ctx.presence_of(key).has_value();
}

bool in_range(const Entity& e, const Holder& holder, bool current) {
    if (!current) return square(subtract(e.position, holder.feet)) <= 100.;
    const auto max = limit(e.kind);
    return square(subtract(point(e).middle, holder.middle)) <= max * max;
}

// Only a player action, tool use or explicit release needs the reverse
// links. Ordinary turns look up a single UUID and never scan nearby mobs.
Group attached(RuleContext& ctx, Vec3 feet, entity::Uuid holder, std::optional<BlockPos> fence = {}) {
    Group out;
    if (!fence && holder == entity::Uuid{}) return out;
    const double r = modern(ctx) ? 18. : 10.;
    const physics::Aabb area{feet.x - r, feet.y - r, feet.z - r, feet.x + r, feet.y + r, feet.z + r};
    for (auto id : entities_intersecting(ctx, area)) {
        const auto* other = ctx.peek_entity(id);
        if (!other || !other->leash() || other->returns) continue;
        const auto& link = *other->leash();
        if (link.holder == holder && link.fence == fence) out.push_back(id);
    }
    return out;
}

void sound(RuleContext& ctx, TraceKind kind, Vec3 pos, EntityId id = {}) {
    if (modern(ctx) || kind == TraceKind::knot_place || kind == TraceKind::knot_break)
        projectile_sound(ctx, kind, id, pos, 1.f);
}

void changed(RuleContext& ctx, const Entity& e) {
    ctx.record(TraceKind::lead_change, block_of(e.position), e.id.value);
}

void install(RuleContext& ctx, EntityId id, Leash link) {
    auto& body = *ctx.entity(id);
    if (!body.set_leash(link)) throw std::logic_error("invalid leash attachment");
    changed(ctx, body);
}

void drop_lead(RuleContext& ctx, Vec3 p) {
    const auto x = ctx.random_double() * .2 - .1;
    const auto z = ctx.random_double() * .2 - .1;
    spawn_dropped(ctx, block_of(p), p, {x, .2, z}, {items::lead, 1}, 10);
}

void detach(RuleContext& ctx, EntityId id, bool drop, bool removing = false) {
    auto* e = ctx.entity(id);
    if (!e || !e->leash()) return;
    const auto p = e->position;
    if (!e->set_leash({})) throw std::logic_error("invalid leash removal");
    if (e->kind == EntityKind::happy_ghast) {
        auto& h = std::get<HappyGhastData>(e->mob().edit_equipped().profile.data);
        h.radius = 0;
        h.home = {};
    }
    if (!removing) changed(ctx, *e);
    if (drop) drop_lead(ctx, p);
}

void cut(RuleContext& ctx, const Group& group, bool drop = true) {
    for (auto id : group) detach(ctx, id, drop);
}

void move_links(RuleContext& ctx, const Group& group, Leash link) {
    for (auto id : group) install(ctx, id, link);
}

bool drops_fit(RuleContext& ctx, std::size_t count) {
    return !count || (ctx.final_ids() && count <= std::numeric_limits<unsigned>::max() &&
                      ctx.can_spawn_linked(static_cast<unsigned>(count)));
}

void wear(RuleContext& ctx, PlayerKey who, std::uint8_t slot, bool creative) {
    if (creative) return;
    auto& inv = ctx.player(who);
    criteria::wear_slot(ctx, inv, slot);
}

Group snippable(RuleContext& ctx, const Entity& e) {
    auto group = attached(ctx, e.position, e.uuid);
    if (e.leash()) group.push_back(e.id);
    return group;
}

// A chain may end in an unloaded actor. Reject an actual cycle, including
// cycles that were already present in the loaded portion of a saved chain.
bool loops(RuleContext& ctx, const Entity& target, EntityId from) {
    std::vector<EntityId> seen;
    for (const Entity* e = &target; e; ) {
        if (e->id == from || std::ranges::find(seen, e->id) != seen.end()) return true;
        if (!e->leash() || e->leash()->fence) return false;
        seen.push_back(e->id);
        e = ctx.find_leash_holder(e->leash()->holder);
    }
    return false;
}

Plan reject() { return std::unexpected(ErrorCode::not_usable); }

std::optional<Plan> tie(RuleContext& ctx, BlockPos p, PlayerKey key, Vec3 feet, bool knot) {
    auto group = attached(ctx, feet, uuid(key));
    if (group.empty()) return {};
    const auto here = point(p);
    const bool now = modern(ctx);
    std::erase_if(group, [&](EntityId id) {
        const auto* e = ctx.peek_entity(id);
        return !e || (now && !in_range(*e, here, true)) ||
               (!now && square(subtract(e->position, here.feet)) > 49.);
    });
    if (group.empty()) return reject();
    const auto tied = attached(ctx, here.feet, {}, p);
    const auto age = tied.empty() ? std::uint8_t{} : ctx.peek_entity(tied.front())->leash()->fence_age;
    return Plan{[&ctx, group = std::move(group), p, now, place = !knot && tied.empty(), age] {
        move_links(ctx, group, Leash{.fence = p, .fence_age = age});
        if (now || place) sound(ctx, TraceKind::knot_place, anchor(p));
    }};
}
} // namespace

std::optional<Plan> use(RuleContext& ctx, const PlayerUseAnimal& c, const Entity& target,
                        std::uint8_t slot, const ItemStack& held, bool creative) {
    if (!alive(target) || c.hit_height || !c.inspect_hand ||
        ctx.bundle().rules->id != portal_rules) return {};
    if (!eligible(target)) {
        // On 1.21.8 both clicks count even though the lead stays in
        // the hand (progress/interaction_items). Neither takes a lead.
        if (modern(ctx) && !c.sneaking && !target.leash() && held.item == items::lead &&
            (target.kind == EntityKind::zombie || target.kind == EntityKind::creeper))
            return Plan{[] {}};
        return {};
    }
    const auto id = target.id;
    const auto pos = target.position;
    const auto holder = uuid(c.player);
    const bool now = modern(ctx);
    if (now && held.item == items::shears) {
        auto group = snippable(ctx, target);
        if (!group.empty()) {
            if (!drops_fit(ctx, group.size())) return reject();
            return Plan{[&ctx, group = std::move(group), c, slot, creative, pos] {
                cut(ctx, group);
                wear(ctx, c.player, slot, creative);
                const auto p = block_of(pos);
                sound(ctx, TraceKind::lead_cut, {p.x + .5, p.y + .5, p.z + .5}, c.target);
            }};
        }
    }
    if (now && c.sneaking && target.uuid != entity::Uuid{}) {
        const auto player = ctx.presence_of(c.player);
        if (!player) return reject();
        auto incoming = attached(ctx, player->position, holder);
        const auto to = point(target);
        std::erase_if(incoming, [&](EntityId from) {
            const auto* actor = ctx.peek_entity(from);
            return !actor || !in_range(*actor, to, true) || loops(ctx, target, from);
        });
        if (!incoming.empty()) {
            return Plan{[&ctx, incoming = std::move(incoming), to_id = target.uuid, id, pos] {
                move_links(ctx, incoming, Leash{.holder = to_id});
                sound(ctx, TraceKind::lead_tie, pos, id);
            }};
        }
    }
    const auto* link = target.leash();
    if (link && link->holder == holder) {
        if (!creative && !drops_fit(ctx, 1)) return reject();
        return Plan{[&ctx, id, pos, creative] {
            detach(ctx, id, !creative);
            sound(ctx, TraceKind::lead_untie, pos, id);
        }};
    }
    if (held.item != items::lead || held.empty()) return {};
    // Players and entities have separate identities, but the saved leash
    // names only a UUID. Check for a self link before dropping an old lead.
    if (target.uuid == holder || ctx.vehicle_of(id).value) return reject();
    if (link) {
        if (!now || (!link->fence && (ctx.presence_of({link->holder.high, link->holder.low}) ||
                                     !ctx.find_leash_holder(link->holder))) ||
            !drops_fit(ctx, 1)) return reject();
    }
    return Plan{[&ctx, id, pos, replace = bool(link), holder, slot, c, creative] {
        if (replace) detach(ctx, id, true);
        install(ctx, id, Leash{.holder = holder});
        if (!creative) {
            auto& inv = ctx.player(c.player);
            if (!--inv.slots[slot].count) inv.slots[slot] = {};
            record_slot(ctx, inv, slot);
        }
        sound(ctx, TraceKind::lead_tie, pos, id);
    }};
}

std::optional<Plan> fence(RuleContext& ctx, const PlayerUse& c, BlockState block) {
    if (!(c.reach & 1) || !fence_state(block)) return {};
    const auto* player = ctx.peek_player(c.player);
    const auto presence = ctx.presence_of(c.player);
    if (!player || !player->avatar || !presence || presence->spectator) return {};
    const auto& a = *player->avatar;
    if (a.living.dead || a.living.health <= 0 || a.sleeping_at || a.awaiting_credits ||
        a.dimension != ctx.dimension() || a.position != presence->position ||
        (c.slot != offhand_slot && c.slot != hotbar_first + a.held)) return {};
    return tie(ctx, c.pos, c.player, a.position, false);
}

Plan knot(RuleContext& ctx, const PlayerUseAnimal& c) {
    if (!c.knot || !c.inspect_hand || c.target.value || c.hand > 1 || c.hit_height ||
        ctx.bundle().rules->id != portal_rules || !within_border(*c.knot) ||
        !ctx.world().contains_position_y(c.knot->y) || ctx.block(*c.knot).is_unloaded()) return reject();
    const auto* inv = ctx.peek_player(c.player);
    const auto here = ctx.presence_of(c.player);
    if (!inv || !inv->avatar || !here || here->spectator) return reject();
    const auto& a = *inv->avatar;
    if (a.dimension != ctx.dimension() || a.position != here->position || a.held != here->held ||
        a.held > 8 || a.living.dead || a.living.health <= 0 || a.game_mode == 3 ||
        a.sleeping_at || a.awaiting_credits) return reject();
    const bool creative = a.game_mode == 1;
    const Vec3 eye{a.position.x, a.position.y + (ctx.player_pose(c.player) == 5 ? 1.27f : 1.62f), a.position.z};
    const auto p = anchor(*c.knot);
    const auto clamp = [](double d, double r) { return std::clamp(d, -r, r); };
    if (square(subtract(eye, {p.x + clamp(eye.x - p.x, .1875), p.y + clamp(eye.y - p.y, .25),
                              p.z + clamp(eye.z - p.z, .1875)})) >= (creative ? 64. : 36.)) return reject();
    if (c.click_fence) {
        if (c.punch_knot || !fence_state(ctx.block(*c.knot))) return reject();
        if (auto plan = tie(ctx, *c.knot, c.player, a.position, false)) return std::move(*plan);
        return reject();
    }
    auto group = attached(ctx, p, {}, *c.knot);
    if (group.empty()) return reject();
    const auto slot = c.hand ? offhand_slot : static_cast<std::uint8_t>(hotbar_first + a.held);
    const bool now = modern(ctx);
    const bool shear = now && !c.punch_knot && inv->slots[slot].item == items::shears;
    if (!c.punch_knot && !shear) {
        if (auto add = tie(ctx, *c.knot, c.player, a.position, true)) return std::move(*add);
        if (now) {
            if (c.sneaking) return reject();
            const Holder to{a.position, center(player::body(a.position, ctx.player_pose(c.player)))};
            std::erase_if(group, [&](EntityId id) {
                const auto* e = ctx.peek_entity(id);
                return !e || e->uuid == uuid(c.player) || !in_range(*e, to, true);
            });
            if (group.empty()) return reject();
            return [&ctx, group = std::move(group), p, key = c.player] {
                move_links(ctx, group, Leash{.holder = uuid(key)});
                sound(ctx, TraceKind::lead_tie, p);
            };
        }
    }
    const bool drop = c.punch_knot || !creative || shear;
    if (drop && !drops_fit(ctx, group.size())) return reject();
    return [&ctx, group = std::move(group), drop, c, p, shear, slot, creative] {
        cut(ctx, group, drop);
        if (shear) {
            wear(ctx, c.player, slot, creative);
            sound(ctx, TraceKind::lead_cut, {p.x, p.y + .125, p.z});
        } else if (c.punch_knot) sound(ctx, TraceKind::knot_break, p);
    };
}

bool dispense(RuleContext& ctx, BlockPos cell, EntityId id) {
    if (!modern(ctx)) return false;
    const auto* actor = ctx.peek_entity(id);
    if (!actor || !alive(*actor)) return false;
    const auto group = snippable(ctx, *actor);
    if (group.empty() || !drops_fit(ctx, group.size())) return false;
    cut(ctx, group);
    sound(ctx, TraceKind::lead_cut, {cell.x + .5, cell.y + .5, cell.z + .5}, id);
    return true;
}

Plan release_for_boost(RuleContext& ctx, PlayerKey key, Vec3 pos) {
    if (!modern(ctx)) return [] {};
    auto group = attached(ctx, pos, uuid(key));
    if (group.empty()) return [] {};
    // The rocket takes the first id before the leads drop.
    if (!drops_fit(ctx, group.size() + 1)) return reject();
    return [&ctx, group = std::move(group), pos] {
        cut(ctx, group);
        sound(ctx, TraceKind::lead_snap, pos);
    };
}

void lose(RuleContext& ctx, EntityId id, bool drop) {
    detach(ctx, id, drop, true);
}

void carry(const Entity& from, Entity& to) {
    if (from.leash() && !to.set_leash(*from.leash())) throw std::logic_error("invalid converted leash");
}

void duplicate(RuleContext& ctx, Vec3 at) { drop_lead(ctx, at); }

void let_go(RuleContext& ctx, const Entity& holder) {
    if (ctx.bundle().rules->id != portal_rules) return;
    const auto group = attached(ctx, holder.position, holder.uuid);
    if (group.empty()) return;
    const bool drop = ctx.game_rule("doEntityDrops") != 0;
    for (const auto held : group) {
        if (!drop) {
            detach(ctx, held, false);
            continue;
        }
        auto link = *ctx.peek_entity(held)->leash();
        link.missing = 100;
        if (!ctx.entity(held)->set_leash(link)) throw std::logic_error("invalid orphaned leash");
    }
}

void depart(RuleContext& ctx, EntityId id) {
    const auto* source = ctx.peek_entity(id);
    if (!source) return;
    // What it held lets go in its own next turn, unless it follows through
    // the same portal before that and finds the holder on the other side.
    // A passenger leaves together with its vehicle.
    auto group = attached(ctx, source->position, source->uuid);
    for (const auto rider : travel::riders(*source))
        if (const auto* body = ctx.peek_entity(rider))
            std::ranges::copy(attached(ctx, body->position, body->uuid), std::back_inserter(group));
    const bool drop = ctx.game_rule("doEntityDrops") != 0;
    for (const auto held : group) {
        if (!drop && !ctx.peek_entity(held)->gateway_cell) {
            detach(ctx, held, false);
            continue;
        }
        auto link = *ctx.peek_entity(held)->leash();
        link.missing = 100;
        if (!ctx.entity(held)->set_leash(link)) throw std::logic_error("invalid departing leash");
    }
    auto party = travel::riders(*ctx.peek_entity(id));
    party.push_back(id);
    for (const auto member : party) {
        const auto* body = ctx.peek_entity(member);
        if (!body || !body->leash()) continue;
        auto link = *body->leash();
        link.missing = 0;
        if (link.fence) {
            // The knot stays behind, and its height may not exist in the
            // other level. Any cell does for a lead that only has to drop.
            link.fence = BlockPos{};
            link.fence_age = 102;
        }
        if (!ctx.entity(member)->set_leash(link)) throw std::logic_error("invalid departing leash");
    }
}

namespace {
float heading(const Entity& e) {
    if (animal_species(e.kind)) return e.animal_traits().body_yaw(e.animal().activity.yaw);
    if (e.kind == EntityKind::boat) return e.boat().yaw;
    if (e.has_ground_body()) return e.hostile_mob().yaw;
    if (e.undead_family()) return e.undead().yaw;
    if (e.fish_family()) return e.fish().yaw;
    return 0;
}

void turn(Entity& e, float angle) {
    if (e.kind == EntityKind::boat) {
        e.boat().yaw = std::remainder(angle, 360.f);
        if (e.boat().yaw >= 180.f) e.boat().yaw -= 360.f;
    } else if (animal_species(e.kind)) {
        auto pose = e.animal_traits();
        pose.yaw = std::fmod(angle, 360.f);
        auto& a = e.animal();
        if (a.activity.walking()) {
            a.activity.yaw = pose.steering_yaw();
            if (!pose.mobile) pose.yaw = pose.pitch = 0;
        }
        if (a.timers.no_ai && a.fixed_profile())
            pose.held_motion = !a.no_gravity || e.velocity != Vec3{} || e.fall_distance != 0;
        if (e.valid_animal_traits(pose)) (void)e.set_animal_traits(pose);
    } else if (e.has_ground_body()) {
        auto& m = e.hostile_mob();
        m.yaw = m.head_yaw = std::remainder(angle, 360.f);
    }
}

void pull_legacy(Entity& e, const Holder& holder) {
    const auto delta = subtract(holder.feet, e.position);
    const float dist = static_cast<float>(std::sqrt(square(delta)));
    if (dist <= 6.f) return;
    const auto impulse = [&](double d) {
        const auto n = d / dist;
        return n * std::abs(n) * (e.kind == EntityKind::boat ? .2 : .4);
    };
    e.velocity.x += impulse(delta.x);
    e.velocity.y += impulse(delta.y);
    e.velocity.z += impulse(delta.z);
    e.fall_distance = 0;
    turn(e, heading(e));
}

Vec3 attachment(const Entity& e, double side, double front) {
    const auto box = entity_box(e);
    const auto radius = (box.max_x - box.min_x) * .5;
    const auto radians = heading(e) * (std::numbers::pi / 180.);
    const auto sin = std::sin(radians), cos = std::cos(radians);
    return {(side * cos - front * sin) * radius, 0, (front * cos + side * sin) * radius};
}

void pull(Entity& e, const Holder& holder) {
    const auto origin = center(entity_box(e));
    const auto slack = e.kind == EntityKind::happy_ghast ? 10. : 6.;
    const bool four = holder.mob && holder.mob->kind == EntityKind::happy_ghast && e.quad_leash_body();
    Vec3 tension{};
    double torque{};
    bool taut{};
    // A slack strand contributes zero to the four-strand average.
    const auto strand = [&](double side, double front) {
        const auto offset = attachment(e, side, front);
        const auto tip = four ? attachment(*holder.mob, side, front) : Vec3{};
        const auto d = subtract(subtract(holder.middle, origin), subtract(offset, tip));
        const auto length = std::sqrt(square(d));
        if (length <= slack) return;
        taut = true;
        const auto fraction = (length - slack) / length * (four ? .25 : 1.);
        tension.x += d.x * fraction;
        tension.y += d.y * fraction;
        tension.z += d.z * fraction;
        torque += (offset.x * d.z - offset.z * d.x) * fraction;
    };
    if (four) {
        for (const auto side : {-1., 1.})
            for (const auto front : {-1., 1.}) strand(side, front);
    } else strand(0., 1.);
    if (!taut) return;
    const auto damp = [&](double v) {
        return e.kind != EntityKind::boat && std::abs(v) < .003 ? 0. : v;
    };
    auto& v = e.velocity;
    v.x = damp(v.x * .89 + tension.x * .3f * .8);
    v.y = damp(v.y * .89 + tension.y * .3f * .2);
    v.z = damp(v.z * .89 + tension.z * .3f * .8);
    e.fall_distance = 0;
    turn(e, heading(e) + static_cast<float>(10. * torque));
}
} // namespace

void advance(RuleContext& ctx, EntityId id) {
    const auto* source = ctx.peek_entity(id);
    if (!source || !source->leash()) return;
    if (!alive(*source)) return detach(ctx, id, ctx.game_rule("doEntityDrops"));
    if (ctx.vehicle_of(id).value) return detach(ctx, id, true);
    auto link = *source->leash();
    const auto holder = resolve(ctx, link);
    if (!holder) {
        // One that has just arrived itself waits like for any other holder.
        if (!link.missing && !source->gateway_wait && elsewhere(ctx, link)) return;
        if (link.missing == 100) return detach(ctx, id, true);
        ++link.missing;
        if (!ctx.entity(id)->set_leash(link)) throw std::logic_error("invalid pending leash");
        return;
    }
    link.missing = 0;
    const bool now = modern(ctx);
    if (link.fence) {
        if (link.fence_age == 102) return detach(ctx, id, true);
        if (link.fence_age == 101) {
            const auto state = ctx.block(*link.fence);
            if (state.is_unloaded()) return;
            if (!fence_state(state)) {
                link.fence_age = 102;
                sound(ctx, TraceKind::knot_break, holder->feet);
            } else link.fence_age = 0;
        } else ++link.fence_age;
    }
    if (holder->mob && !alive(*holder->mob)) return detach(ctx, id, ctx.game_rule("doEntityDrops"));
    if (!in_range(*source, *holder, now)) {
        sound(ctx, TraceKind::lead_snap, holder->feet, id);
        return detach(ctx, id, true);
    }
    if (now && source->kind != EntityKind::boat)
        link.home = block_of(holder->feet);
    auto& e = *ctx.entity(id);
    if (!e.set_leash(link)) throw std::logic_error("invalid active leash");
    if (e.kind == EntityKind::happy_ghast) {
        auto& h = std::get<HappyGhastData>(e.mob().edit_equipped().profile.data);
        h.radius = 9;
        h.home = block_of(holder->feet);
    }
    if (now) pull(e, *holder);
    else pull_legacy(e, *holder);
}

} // namespace circuit::gameplay::detail::leads

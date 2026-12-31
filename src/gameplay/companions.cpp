// SPDX-License-Identifier: AGPL-3.0-only
#include "companions.hpp"
#include "cat.hpp"
#include <circuit/gameplay/player.hpp>
#include "focus.hpp"
#include "hostile.hpp"
#include "internal.hpp"
#include "marine.hpp"
#include "precipitation.hpp"
#include "team_rules.hpp"
#include <circuit/gameplay/entity_clock.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <cmath>

namespace circuit::gameplay::detail::pets {
using namespace contracts;
using namespace contracts::wildlife;
namespace {
double distance(Vec3 a, Vec3 b) {
    const auto x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x*x + y*y + z*z;
}

bool able(const Entity& body) {
    return body.kind == EntityKind::wolf && body.mob().health > 0 && !body.mob().no_ai &&
           !body.mob().equipped().profile.young();
}

bool defend(const Entity& other, PlayerKey owner) {
    using enum EntityKind;
    if (other.kind == creeper || other.kind == ghast || other.kind == armor_stand ||
        other.kind == parrot || other.kind == happy_ghast) return false;
    if (other.kind == wolf) return as<Wolf>(other.mob().equipped().profile).owner != owner;
    if (other.kind == cat) return !other.mob().cat().profile.owner;
    if (equipped_kind(other.kind))
        if (const auto* mount = std::get_if<MountData>(&other.mob().equipped().profile.data))
            return !mount->tame;
    return true;
}

void angry(Entity& body, PlayerKey id, bool human) {
    auto& m = body.mob();
    auto& dog = as<Wolf>(m.edit_equipped().profile);
    if (id == dog.owner || id == PlayerKey{} || entity::Uuid{id.hi, id.lo} == body.uuid) return;
    auto random = own_random(body);
    dog.anger = 400 + random.next_int(381);
    keep_random(body, random);
    dog.angry_at = id;
    m.activity.target = human ? id : PlayerKey{};
    m.victim = human ? entity::Uuid{} : entity::Uuid{id.hi,id.lo};
}

void shake(RuleContext& ctx, Entity& body, Wolf& dog) {
    const auto cell = block_of(body.position);
    if (water_at(ctx, entity_box(body)).inside || climate::rain_at(ctx, cell)) {
        if (dog.shake) ctx.record(TraceKind::wolf_stop_shaking, cell, body.id.value);
        dog.wet = true;
        dog.shake = 0;
    } else if (dog.shake) {
        if (!--dog.shake) dog.wet = false;
    } else if (dog.wet && body.on_ground && body.mob().victim == entity::Uuid{} &&
               body.mob().activity.target == PlayerKey{}) {
        dog.shake = 40;
        ctx.record(TraceKind::wolf_shake, cell, body.id.value);
    }
}

std::optional<Vec3> follow(RuleContext& ctx, Entity& body, PlayerKey owner, bool& following, bool combat) {
    if (owner == PlayerKey{}) return {};
    const auto p = ctx.presence_of(owner);
    if (!p || p->spectator || body.leash() || ctx.vehicle_of(body.id).value) {
        following = false;
        return {};
    }
    const double d = distance(p->position, body.position);
    const bool fly = body.kind == EntityKind::parrot;
    if (d >= (combat ? 256. : 144.) && (!following || body.tick_count % 10 == 0) &&
        relocate_companion(ctx, body, p->position)) {
        following = false;
        return body.position;
    }
    if (combat) return {};
    following = d >= (fly ? 1. : following ? 4. : 100.);
    if (!following) return {};
    return p->position;
}

std::optional<Vec3> stalk(RuleContext& ctx, const Entity& body) {
    if (as<Ocelot>(body.mob().equipped().profile).trusting) return {};
    double nearest = 100.;
    std::optional<Vec3> goal;
    for (const auto& p : ctx.presences()) {
        if (p.spectator) continue;
        const double d = distance(body.position, p.position);
        if (d >= nearest) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->held > 8) continue;
        const auto fish = [](const ItemStack& item) {
            return item.item == items::cod || item.item == items::salmon;
        };
        if (fish(inv->slots[hotbar_first + inv->avatar->held]) || fish(inv->slots[offhand_slot]))
            goal = d <= 6.25 ? body.position : p.position;
        else if (inv->avatar->game_mode != 1) {
            const auto x = body.position.x - p.position.x, z = body.position.z - p.position.z;
            const auto n = std::hypot(x,z);
            goal = Vec3{body.position.x + (n > .001 ? 10*x/n : 10.), body.position.y,
                        body.position.z + (n > .001 ? 10*z/n : 0.)};
        } else continue;
        nearest = d;
    }
    return goal;
}
} // namespace

bool perch(RuleContext& ctx, const Entity& bird) {
    if (!bird.mob().health || bird.mob().no_ai || bird.returns || bird.uuid == entity::Uuid{} ||
        bird.leash() || ctx.vehicle_of(bird.id).value || !ctx.final_ids() || !ctx.can_transfer(0)) return false;
    const auto& pet = as<Parrot>(bird.mob().equipped().profile);
    if (pet.sitting || pet.perch_delay || pet.owner == PlayerKey{}) return false;
    const auto user = ctx.presence_of(pet.owner);
    if (!user || user->spectator || !player::body(user->position, ctx.player_pose(pet.owner)).intersects(entity_box(bird)))
        return false;
    const auto* current = ctx.peek_player(pet.owner);
    if (!current || !current->avatar || current->shoulder_mask == 3 || current->profile.flying ||
        current->shoulder_release || current->avatar->living.dead || current->avatar->sleeping_at ||
        current->avatar->glide || current->avatar->vehicle.value || current->avatar->awaiting_credits ||
        current->avatar->dimension != ctx.dimension() || current->avatar->fall_distance > .5 ||
        water_at(ctx, player::body(user->position, ctx.player_pose(pet.owner))).inside) return false;
    auto& inv = ctx.player(pet.owner);
    auto copy = bird;
    const auto id = copy.id;
    const auto cell = block_of(copy.position);
    const auto side = (inv.shoulder_mask & 1) ? 2 : 1;
    copy.id = {inv.shoulders.size() + 1};
    auto& traits = as<Parrot>(copy.mob().edit_equipped().profile);
    traits.following = false;
    traits.flight = {};
    traits.perch_delay = 100;
    if (inv.shoulder_mask == 2) {
        inv.shoulders.front().id = {2};
        copy.id = {1};
        inv.shoulders.insert(inv.shoulders.begin(), std::move(copy));
    } else inv.shoulders.push_back(std::move(copy));
    inv.shoulder_mask |= side;
    inv.shoulder_delay = 20;
    ctx.park_entity(id);
    ctx.record(TraceKind::entity_removed, cell, id.value, static_cast<std::uint64_t>(RemovalReason::unloaded));
    return true;
}

void release(RuleContext& ctx, PlayerInventory& inv) {
    if (!inv.shoulder_mask || !inv.avatar) return;
    inv.shoulder_release = true;
    const auto& p = *inv.avatar;
    if (p.dimension != ctx.dimension() || !ctx.final_ids() || !ctx.can_transfer(inv.shoulders.size()) ||
        !ctx.chunk_generation(chunk_of(block_of(p.position)))) return;
    for (auto& bird : inv.shoulders) {
        bird.position = {p.position.x, p.position.y + .7, p.position.z};
        // The bird was away like an entity of an unloaded column.
        restart_entity_clock(bird, ctx.bundle());
        bird.last_tick = ctx.now();
        bird.on_ground = false;
        bird.fall_distance = 0;
        bird.mob().persistent = true;
        auto& pet = as<Parrot>(bird.mob().edit_equipped().profile);
        pet.owner = inv.player;
        pet.perch_delay = 100;
        pet.following = false;
        const auto id = ctx.resume_entity(bird);
        record_spawn(ctx, id, bird);
    }
    inv.shoulders.clear();
    inv.shoulder_delay = inv.shoulder_mask = 0;
    inv.shoulder_release = false;
}

void retaliate(Entity& body, entity::Uuid source) {
    if (able(body) && source != entity::Uuid{}) angry(body, {source.high,source.low}, false);
}

void warn(RuleContext& ctx, const Entity& hurt, PlayerKey player) {
    if (player == PlayerKey{} || !able(hurt) || !ctx.difficulty()) return;
    const auto owner = as<Wolf>(hurt.mob().equipped().profile).owner;
    if (player == owner) return;
    for (const auto id : entities_intersecting(ctx, entity_box(hurt).inflate(16., 10., 16.))) {
        const auto* member = ctx.peek_entity(id);
        if (!member || !able(*member) || team_rules::allied(ctx, member->uuid, player)) continue;
        const auto& w = as<Wolf>(member->mob().equipped().profile);
        if (w.owner == owner && !w.sitting && (id == hurt.id || !w.anger)) angry(*ctx.entity(id), player, true);
    }
}

void assist(RuleContext& ctx, const Entity& target, PlayerKey player) {
    if (target.uuid == entity::Uuid{} || !defend(target, player) ||
        team_rules::allied(ctx, player, target.uuid)) return;
    for (const auto id : entities_intersecting(ctx, entity_box(target).inflate(16., 10., 16.))) {
        const auto* member = ctx.peek_entity(id);
        if (!member || !able(*member) || id == target.id) continue;
        const auto& w = as<Wolf>(member->mob().equipped().profile);
        if (!w.sitting && w.owner == player) retaliate(*ctx.entity(id), target.uuid);
    }
}

std::optional<Vec3> goal(RuleContext& ctx, Entity& body) {
    if (body.kind != EntityKind::wolf && body.kind != EntityKind::ocelot && body.kind != EntityKind::parrot) return {};
    auto& m = body.mob();
    auto& p = m.edit_equipped().profile;
    if (body.kind == EntityKind::parrot) {
        auto& bird = as<Parrot>(p);
        if (bird.perch_delay) --bird.perch_delay;
        if (bird.sitting) {
            bird.following = false;
            return body.position;
        }
        return follow(ctx, body, bird.owner, bird.following, false);
    }
    if (m.activity.attack_delay) --m.activity.attack_delay;
    const auto stop = body.position;
    const bool canine = body.kind == EntityKind::wolf;
    auto* dog = canine ? &as<Wolf>(p) : nullptr;
    auto& player = m.activity.target;
    if (dog) {
        shake(ctx, body, *dog);
        if (!dog->anger) player = {};
        if (!p.young() && dog->owner != PlayerKey{} && !dog->sitting) {
            if (const auto* user = ctx.peek_player(dog->owner); user && user->avatar && !user->avatar->living.dead &&
                user->avatar->dimension == ctx.dimension()) {
                const auto& last = user->profile.contact;
                if (last.attacker != entity::Uuid{} && last.elapsed <= 1 && last.attacker != body.uuid) {
                    const PlayerKey id{last.attacker.high,last.attacker.low};
                    if (ctx.presence_of(id) && !team_rules::allied(ctx, dog->owner, id)) angry(body, id, true);
                    else if (const auto* enemy = ctx.find_leash_holder(last.attacker);
                             enemy && defend(*enemy, dog->owner) && !team_rules::allied(ctx, dog->owner, last.attacker))
                        angry(body, id, false);
                }
            }
        }
        if (dog->sitting) {
            dog->following = false;
            player = {};
            m.victim = {};
            return body.position;
        }
        if (dog->anger && dog->angry_at != PlayerKey{} && dog->angry_at != dog->owner &&
            player == PlayerKey{} && m.victim == entity::Uuid{}) {
            if (ctx.presence_of(dog->angry_at)) player = dog->angry_at;
            else m.victim = {dog->angry_at.hi,dog->angry_at.lo};
        }
        if (auto near = follow(ctx, body, dog->owner, dog->following, dog->anger || m.victim != entity::Uuid{}))
            return near;
    } else if (auto flee = stalk(ctx, body)) {
        m.victim = {};
        return flee;
    }
    if (p.young() || p.love) {
        m.victim = {};
        player = {};
        return {};
    }
    const bool enemy = player != PlayerKey{};
    const AimTarget previous{enemy ? player : PlayerKey{m.victim.high,m.victim.low}, enemy};
    const auto target = focus::select(ctx, body, previous, 16., (body.id.value + body.tick_count) % 10 == 0);
    if (!target) {
        m.victim = {};
        player = {};
        return {};
    }
    if (target->identity.player) {
        player = target->identity.identity;
        m.victim = {};
    } else {
        m.victim = target->identity.mob();
        player = {};
    }
    focus::look(body, *target, ground_body(body).eyes);
    if (target->square > 2.25) return target->feet;
    if (m.activity.attack_delay) return stop;
    m.activity.attack_delay = 20;
    const auto power = ground_body(body).attack;
    const Entity actor = body;
    if (target->identity.player) hostile_swing(ctx, actor, target->identity.identity, power);
    else if (const auto* victim = ctx.peek_entity(target->actor)) (void)marine::bite(ctx, actor, *victim, power);
    return stop;
}
} // namespace circuit::gameplay::detail::pets

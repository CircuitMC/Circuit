// SPDX-License-Identifier: AGPL-3.0-only
#include "goats.hpp"
#include "focus.hpp"
#include "entity_bearing.hpp"
#include "hostile.hpp"
#include "internal.hpp"
#include "marine.hpp"
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::gameplay::detail::goats {
using namespace contracts;
using wildlife::Goat;

namespace {
Goat& write(Entity& e) { return wildlife::as<Goat>(e.mob().edit_equipped().profile); }
const Goat& read(const Entity& e) { return wildlife::as<Goat>(e.mob().equipped().profile); }

Vec3 feet(BlockPos p) { return {p.x+.5,double(p.y),p.z+.5}; }

int sample(Entity& e, int low, int span) {
    auto random = own_random(e);
    const auto result = low + random.next_int(span);
    keep_random(e,random);
    return result;
}

void cue(RuleContext& ctx, const Entity& actor, TraceKind effect) {
    if (!actor.mob().silent) ctx.record(effect,block_of(actor.position),actor.id.value,read(actor).screaming);
}

void reset(Goat& g) {
    g.mode = Goat::idle;
    g.turns = 0;
    g.foe = {};
    g.start = g.target = {};
    g.human = false;
}

void finish(RuleContext& ctx, Entity& actor, bool impact) {
    auto& g = write(actor);
    if (g.mode == Goat::lowered || g.mode == Goat::charging)
        ctx.record(TraceKind::goat_lift,block_of(actor.position),actor.id.value);
    if (impact) cue(ctx,actor,TraceKind::goat_impact);
    const int low = g.screaming ? 100 : 600;
    g.retry = 20;
    g.ram = impact ? sample(actor, low, g.screaming ? 201 : 5401) : low;
    reset(g);
}

bool clear(RuleContext& ctx, BlockPos p) {
    if (!within_border(p) || !ctx.world().contains_y(p.y)) return false;
    const auto state = ctx.block(p);
    return !state.is_unloaded() && !holds_water_fluid(state) && !is_lava(state) && !has_collision(state);
}

bool footing(RuleContext& ctx, BlockPos p) {
    if (!clear(ctx,p) || !clear(ctx,p.relative(Direction::up)) || !ctx.world().contains_y(p.y-1)) return false;
    const auto support = ctx.block(p.relative(Direction::down));
    return !support.is_unloaded() && face_sturdy(ctx, support,Direction::up);
}

bool prepare(RuleContext& ctx, Entity& actor, const focus::Target& victim) {
    const auto target = block_of(victim.feet);
    if (!footing(ctx,target)) return false;
    BlockPos start{};
    double best = std::numeric_limits<double>::infinity();
    for (auto dir : {Direction::north,Direction::south,Direction::west,Direction::east}) {
        int length = 0;
        auto cell = target;
        for (; length < 7; ++length) {
            if (!footing(ctx,cell.relative(dir))) break;
            cell = cell.relative(dir);
        }
        if (length < 4) continue;
        const auto q = feet(cell);
        const auto d = std::hypot(actor.position.x-q.x,actor.position.z-q.z);
        if (d < best) {
            best = d;
            start = cell;
        }
    }
    if (!std::isfinite(best)) return false;
    auto& g = write(actor);
    g.mode = Goat::lining_up;
    g.start = start;
    g.target = target;
    g.foe = victim.identity.identity;
    g.human = victim.identity.player;
    g.turns = 0;
    return true;
}

// Test the same sequence of feet the motion loop will use, including
// the first displacement before gravity. Never load a destination chunk.
std::optional<Vec3> arc(RuleContext& ctx, const Entity& actor, BlockPos target) {
    const auto from = actor.position;
    const auto to = feet(target);
    const auto dx = to.x-from.x, dz = to.z-from.z;
    const double dy = to.y-from.y;
    const auto range = std::hypot(dx,dz);
    if (range < 1.5 || range > 7.5 || dy < -5. || dy > 5.) return {};
    for (const int turns : {28,24,20,16,12}) {
        const Vec3 v{dx/turns,dy/turns + .04 * (turns-1),dz/turns};
        if (v.y <= 0 || std::hypot(v.x,v.y,v.z) > 1.5) continue;
        bool free = true;
        for (int i = 1; i < turns && free; ++i) {
            const Vec3 at{from.x+v.x*i,from.y+v.y*i-.04*i*(i-1),from.z+v.z*i};
            const auto shape = ground_body(actor);
            const auto box = physics::box_at(at,shape.width,shape.height);
            const auto low = block_of(Vec3{box.min_x,box.min_y,box.min_z});
            const auto high = block_of(Vec3{box.max_x,box.max_y,box.max_z});
            for (int x = low.x; x <= high.x && free; ++x)
                for (int z = low.z; z <= high.z && free; ++z)
                    for (int y = low.y; y <= high.y; ++y)
                        if (!clear(ctx,{x,y,z})) { free = false; break; }
        }
        if (free) return v;
    }
    return {};
}

void seek_jump(RuleContext& ctx, Entity& actor) {
    auto& g = write(actor);
    const auto from = block_of(actor.position);
    auto rand = own_random(actor);
    std::optional<BlockPos> best;
    int weight = 0;
    for (unsigned n = 0; n < 24; ++n) {
        const int dx = rand.next_int(11)-5, dz = rand.next_int(11)-5;
        const int score = dx*dx + dz*dz;
        if (score <= std::max(3,weight)) continue;
        for (int dh = 5; dh >= -5; --dh) {
            const BlockPos cell{from.x+dx,from.y+dh,from.z+dz};
            if (!footing(ctx,cell)) continue;
            if (arc(ctx,actor,cell)) {
                weight = score;
                best = cell;
            }
            break;
        }
    }
    keep_random(actor,rand);
    if (!best) {
        g.jump = sample(actor,300,301);
        return;
    }
    g.mode = Goat::crouch;
    g.turns = 0;
    g.start = from;
    g.target = *best;
}

bool snap(RuleContext& ctx, BlockPos cell) {
    const auto* game = ctx.data();
    if (!game || !within_border(cell) || !ctx.world().contains_y(cell.y)) return false;
    const auto value = physics::registry_state_of(ctx.block(cell));
    if (!value) return false;
    const auto type = registry::block_of(*value);
    const auto tag = game->block_tags.find("minecraft:snaps_goat_horn");
    return type && tag != game->block_tags.end() && std::ranges::binary_search(tag->second,*type);
}

void detach(RuleContext& ctx, Entity& actor) {
    auto& g = write(actor);
    if (!g.left && !g.right) return;
    const auto& horns = ctx.data()->goat_horns[g.screaming];
    if (horns.empty() || !ctx.final_ids() || !ctx.can_spawn_linked(1)) return;
    const bool left = g.left && (!g.right || sample(actor,0,2));
    (left ? g.left : g.right) = false;
    const auto p = actor.position;
    // Both horns of the same goat select the same instrument.
    const auto id = actor.uuid;
    const auto seed = static_cast<std::int32_t>(id.high ^ (id.high>>32) ^ id.low ^ (id.low>>32));
    LevelRandom random(seed);
    ItemStack horn{items::goat_horn,1};
    horn.components = horns[random.next_int(static_cast<int>(horns.size()))];
    cue(ctx,actor,TraceKind::goat_horn);
    auto r = own_random(actor);
    const Vec3 motion{r.next_double()*.4-.2,.3+r.next_double()*.4,r.next_double()*.4-.2};
    keep_random(actor,r);
    spawn_dropped(ctx,block_of(p),p,motion,std::move(horn),10);
}
} // namespace

bool occupied(const Entity& actor) {
    return actor.kind == EntityKind::goat && read(actor).active();
}

bool launched(const Entity& actor) {
    return actor.kind == EntityKind::goat && read(actor).mode == Goat::airborne;
}

std::optional<Vec3> approach(const Entity& actor) {
    if (read(actor).mode == Goat::lining_up) return feet(read(actor).start);
    return {};
}

void advance(RuleContext& ctx, Entity& actor) {
    if (!actor.mob().health || actor.mob().no_ai) return;
    auto& g = write(actor);
    if (g.ram >= 0) --g.ram;
    if (g.jump >= 0) --g.jump;
    if (g.retry) --g.retry;
    if (g.mode == Goat::airborne) {
        if (actor.on_ground || ++g.turns >= 80 || water_at(ctx,entity_box(actor)).inside) {
            reset(g);
            g.jump = sample(actor,600,601);
        }
        return;
    }
    if (actor.leash() || ctx.vehicle_of(actor.id).value || actor.mob().equipped().profile.love ||
        water_at(ctx,entity_box(actor)).inside || in_lava(ctx,entity_box(actor))) {
        if (g.mode == Goat::crouch) reset(g);
        else if (g.active()) finish(ctx,actor,false);
        return;
    }
    if (!g.active() && actor.on_ground && !g.retry) {
        if (g.ram < 0) {
            const auto foe = focus::select(ctx,actor,{},16.,true);
            if (!foe || !prepare(ctx,actor,*foe)) g.ram = g.screaming ? 100 : 600;
        }
        if (!g.active() && g.jump < 0 && !actor.mob().no_gravity) seek_jump(ctx,actor);
    }
    if (!g.active()) return;
    if (g.mode == Goat::charging) {
        if (++g.turns >= 80) finish(ctx,actor,true);
        return;
    }
    if (g.mode == Goat::crouch) {
        if (block_of(actor.position) != g.start) {
            reset(g);
            g.jump = sample(actor,300,301);
        } else if (++g.turns >= 40) {
            const auto v = arc(ctx,actor,g.target);
            if (!v || !footing(ctx,g.target)) {
                reset(g);
                g.jump = sample(actor,300,301);
            } else {
                actor.velocity = *v;
                actor.on_ground = false;
                actor.mob().yaw = actor.mob().head_yaw = arrow_angle(v->x,v->z) - 90.f;
                g.mode = Goat::airborne;
                g.turns = 0;
                cue(ctx,actor,TraceKind::goat_jump);
            }
        }
        return;
    }
    const auto victim = focus::select(ctx,actor,{g.foe,g.human},24.,false);
    if (!victim || ++g.turns > 160) {
        finish(ctx,actor,false);
        return;
    }
    if (block_of(victim->feet) != g.target) {
        if (g.mode == Goat::lowered) {
            ctx.record(TraceKind::goat_lift,block_of(actor.position),actor.id.value);
            g.mode = Goat::lining_up;
        }
        if (!prepare(ctx,actor,*victim)) finish(ctx,actor,false);
        return;
    }
    focus::look(actor,*victim,ground_body(actor).eyes);
    if (g.mode == Goat::lining_up) {
        if (block_of(actor.position) != g.start) return;
        g.mode = Goat::lowered;
        g.turns = 0;
    }
    ctx.record(TraceKind::goat_lower,block_of(actor.position),actor.id.value);
    if (g.turns >= 20) {
        cue(ctx,actor,TraceKind::goat_prepare);
        g.mode = Goat::charging;
        g.turns = 0;
    }
}

void drive(Entity& actor, Vec3& v) {
    const auto& g = read(actor);
    if (g.mode == Goat::airborne) return;
    if (g.mode == Goat::charging) {
        const auto dx = g.target.x-g.start.x;
        const auto dz = g.target.z-g.start.z;
        v.x += (dx > 0 ? .35 : dx < 0 ? -.35 : 0.);
        v.z += (dz > 0 ? .35 : dz < 0 ? -.35 : 0.);
    } else {
        v.x = v.z = 0.;
    }
}

// Motion and combat can invalidate the tick's entity reference. Reacquire
// the goat after landing, and never hold a resident pointer across a drop.
void contact(RuleContext& ctx, EntityId id) {
    auto* actor = ctx.entity(id);
    if (!actor || actor->kind != EntityKind::goat || !actor->mob().health || actor->mob().no_ai) return;
    auto& g = write(*actor);
    if (g.mode != Goat::charging) return;
    const auto q = actor->position;
    const auto a = feet(g.target);
    const int dx = (g.target.x > g.start.x) - (g.target.x < g.start.x);
    const int dz = (g.target.z > g.start.z) - (g.target.z < g.start.z);
    const auto front = block_of(Vec3{q.x + dx*.55,q.y,q.z + dz*.55});
    if (snap(ctx,front) || snap(ctx,front.relative(Direction::up))) {
        finish(ctx,*actor,true);
        detach(ctx,*actor);
        return;
    }
    const auto victim = focus::select(ctx,*actor,{},1.5,true);
    if (victim && std::abs(victim->feet.y-q.y) < 1.3 &&
        (victim->feet.x-q.x)*dx + (victim->feet.z-q.z)*dz >= -.25) {
        const auto source = *actor;
        const bool young = source.mob().equipped().profile.young();
        const auto power = young ? 1.f : 2.f;
        finish(ctx,*actor,true);
        if (victim->identity.player) hostile_swing(ctx,source,victim->identity.identity,power);
        else if (const auto* other = ctx.peek_entity(victim->actor); other && marine::bite(ctx,source,*other,power)) {
            if (auto* hit = ctx.entity(victim->actor)) {
                const auto v = hit->velocity;
                const auto pushed = damage::knock({v.x,v.y,v.z},young ? .875 : 1.75,dx,dz,hit->on_ground);
                const Vec3 next{pushed.x,pushed.y,pushed.z};
                if (valid_velocity(next)) hit->velocity = next;
            }
        }
        return;
    }
    if ((q.x-a.x)*dx + (q.z-a.z)*dz >= .5) finish(ctx,*actor,true);
}
} // namespace circuit::gameplay::detail::goats

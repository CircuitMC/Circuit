// SPDX-License-Identifier: AGPL-3.0-only
#include "woodland.hpp"
#include "internal.hpp"
#include "block_ray.hpp"
#include "entity_bearing.hpp"
#include "focus.hpp"
#include "hostile.hpp"
#include "marine.hpp"
#include "team_rules.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/food.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::woodland {
using namespace contracts;
using namespace contracts::wildlife;
namespace {
template<class T> T& edit(Entity& actor) { return as<T>(actor.mob().edit_equipped().profile); }
template<class T> const T& view(const Entity& actor) { return as<T>(actor.mob().equipped().profile); }
int draw(Entity& e, int n) {
    auto random = own_random(e);
    const auto result = random.next_int(n);
    keep_random(e,random);
    return result;
}
void cue(RuleContext& ctx, const Entity& actor, TraceKind event) {
    if (!actor.mob().silent) ctx.record(event,block_of(actor.position),actor.id.value);
}
double range(Vec3 a, Vec3 b) { return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z); }
Vec3 feet(BlockPos p) { return {p.x+.5,double(p.y),p.z+.5}; }

bool bamboo(RuleContext& ctx, BlockPos origin) {
    for (int y = 0; y <= 2; ++y) for (int r = 0; r <= 8; ++r) {
        for (int z = -r; z <= r; ++z) for (int x = -r; x <= r; ++x) {
            if (std::max(std::abs(x),std::abs(z)) != r) continue;
            const BlockPos p{origin.x+x,origin.y+y,origin.z+z};
            if (!within_border(p) || !ctx.world().contains_y(p.y)) continue;
            const auto state = ctx.block(p);
            if (!state.is(BlockType::other)) continue;
            const auto id = registry::block_of(state.registry_state());
            if (id && registry::game_name(*id) == "bamboo") return true;
        }
    }
    return false;
}

bool meal(const ItemStack& hand) {
    return !hand.empty() && food::of(hand.item);
}
bool snack(const ItemStack& hand) { return hand.item == items::bamboo || hand.item == items::cake; }

void swallow(EquipmentProfile& profile) {
    auto& hand = profile.gear[0];
    if (hand.empty() || !--hand.count) {
        hand = {};
        profile.drop[0] = 0;
    }
}

void collect(RuleContext& ctx, Entity& animal, EntityId id) {
    const auto* item = ctx.peek_entity(id);
    const auto pos = block_of(item->position);
    const auto before = item->item().stack;
    auto& profile = animal.mob().edit_equipped().profile;
    const auto previous = profile.gear[0];
    if (!previous.empty() && (!ctx.final_ids() || !ctx.can_spawn_linked(1))) return;
    profile.gear[0] = before;
    profile.gear[0].count = 1;
    profile.drop[0] = 2.f;
    if (animal.kind == EntityKind::panda) {
        auto& panda = as<Panda>(profile);
        panda.sitting = true;
        panda.eating = 0;
    } else as<Fox>(profile).chewing = 0;
    const auto receiver = animal.id;
    const auto point = animal.position;
    ctx.record(TraceKind::mob_collect,pos,id.value,receiver.value,1);
    if (before.count == 1) {
        ctx.record(TraceKind::entity_removed,pos,id.value,std::to_underlying(RemovalReason::picked_up));
        ctx.remove_entity(id);
    } else {
        auto& rest = ctx.entity(id)->item().stack;
        --rest.count;
        ctx.record(TraceKind::entity_stack_changed,pos,id.value,pack_stack(before),pack_stack(rest));
    }
    if (!previous.empty()) {
        cue(ctx,*ctx.peek_entity(receiver),TraceKind::fox_spit);
        spawn_dropped(ctx,block_of(point),point,{0.,.2,0.},previous,40);
    }
}

std::optional<Vec3> scavenge(RuleContext& ctx, Entity& actor) {
    const auto& profile = actor.mob().equipped().profile;
    const auto& hand = profile.gear[0];
    const bool panda = actor.kind == EntityKind::panda;
    if (!profile.pickup || !ctx.game_rule("mobGriefing") || (panda && (!hand.empty() || profile.young())) ||
        (!panda && meal(hand))) return {};
    const auto box = entity_box(actor);
    auto eye = actor.position;
    eye.y += ground_body(actor).eyes;
    std::optional<Vec3> goal;
    double best = 8.;
    for (auto id : entities_intersecting(ctx,box.inflate(8.,3.,8.))) {
        const auto* e = ctx.peek_entity(id);
        if (!e || e->kind != EntityKind::item || e->item().pickup_delay) continue;
        const auto& stack = e->item().stack;
        if (panda ? !snack(stack) : !hand.empty() && !meal(stack)) continue;
        if (box.inflate(1.,0.,1.).intersects(entity_box(*e))) {
            const auto hold = actor.position;
            collect(ctx,actor,id);
            return hold;
        }
        const auto d = range(actor.position,e->position);
        if (d < best && !first_block(ctx,eye,e->position,RayPurpose::item)) {
            goal = e->position;
            best = d;
        }
    }
    return goal;
}

std::optional<BlockPos> crop(RuleContext& ctx, BlockPos origin, bool berry) {
    for (int r = 0; r <= 8; ++r) for (int dy : {0,-1,1}) {
        for (int x = -r; x <= r; ++x) for (int z = -r; z <= r; ++z) {
            if (std::max(std::abs(x),std::abs(z)) != r) continue;
            const BlockPos p{origin.x+x,origin.y+dy,origin.z+z};
            if (within_border(p) && ctx.world().contains_y(p.y) && ripe(ctx.block(p),berry)) return p;
        }
    }
    return {};
}

std::optional<Vec3> forage(RuleContext& ctx, Entity& actor) {
    const bool berry = actor.kind == EntityKind::fox;
    if (!ctx.game_rule("mobGriefing")) return {};
    if (berry) {
        auto& fox = edit<Fox>(actor);
        if (!fox.search && !fox.foraging) {
            fox.search = 40;
            if (const auto pos = crop(ctx,block_of(actor.position),true)) {
                fox.foraging = true;
                fox.bush = *pos;
            }
        }
        if (!fox.foraging) return {};
        const auto point = feet(fox.bush);
        const auto d = range(actor.position,point);
        if (d < 16. && ctx.world().contains_y(fox.bush.y) && ripe(ctx.block(fox.bush),true)) {
            if (d > 1.9) { fox.berries = 0; return point; }
            if (++fox.berries < 40) return actor.position;
            if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return {};
            const auto pos = fox.bush;
            fox.bush = {};
            fox.berries = 0;
            fox.foraging = false;
            int count = harvest(ctx,pos,true);
            if (count) {
                auto& p = actor.mob().edit_equipped().profile;
                if (p.gear[0].empty()) {
                    p.gear[0] = {items::sweet_berries,1};
                    p.drop[0] = 2.f;
                    --count;
                }
                cue(ctx,actor,TraceKind::fox_pick);
                if (count) pop_resource(ctx,pos,{items::sweet_berries,static_cast<std::uint8_t>(count)});
            }
            return point;
        }
        fox.foraging = false;
        fox.berries = 0;
        fox.bush = {};
    } else {
        auto& rabbit = edit<Rabbit>(actor);
        if (rabbit.carrot_ticks) return {};
        if (!rabbit.search && !rabbit.raiding) {
            rabbit.search = 40;
            if (const auto pos = crop(ctx,block_of(actor.position),false)) {
                rabbit.raiding = true;
                rabbit.plot = *pos;
            }
        }
        if (!rabbit.raiding) return {};
        const auto pos = rabbit.plot;
        const auto point = feet(pos);
        const auto d = range(actor.position,point);
        if (d < 16. && ctx.world().contains_y(pos.y) && ripe(ctx.block(pos),false)) {
            if (d > 1.) return point;
            if (harvest(ctx,pos,false)) {
                rabbit.carrot_ticks = 40;
                cue(ctx,actor,TraceKind::rabbit_nibble);
            }
        }
        rabbit.raiding = false;
        rabbit.plot = {};
    }
    return {};
}

void panda_turn(RuleContext& ctx, Entity& actor) {
    auto& m = actor.mob();
    auto& p = m.edit_equipped().profile;
    auto& b = as<Panda>(p);
    if (b.unhappy) --b.unhappy;
    if (b.court_delay) --b.court_delay;
    if (b.pause) --b.pause;
    if (b.temper) --b.temper;
    if (b.roll) {
        if (++b.roll > 32) b.roll = 0;
        else if ((b.roll % 8) == 1 && actor.on_ground) actor.velocity.y = .27;
    }
    if (b.sneeze) {
        if (++b.sneeze >= 20) {
            b.sneeze = 0;
            cue(ctx,actor,TraceKind::panda_sneeze);
            for (auto id : entities_intersecting(ctx,entity_box(actor).inflate(10.,4.,10.))) {
                auto* other = ctx.entity(id);
                if (!other || other->kind != EntityKind::panda || !other->on_ground || !other->mob().health ||
                    other->mob().equipped().profile.young() || still(*other)) continue;
                other->velocity.y = .42;
            }
            if (ctx.game_rule("doMobLoot") && !draw(actor,700) && ctx.final_ids() && ctx.can_spawn_linked(1))
                spawn_dropped(ctx,block_of(actor.position),actor.position,{0.,.2,0.},{items::slime_ball,1},10);
            return;
        }
        if (b.sneeze == 2) cue(ctx,actor,TraceKind::panda_prepare);
        return;
    }
    if (b.personality() == 2 && ctx.sky().thundering && ctx.dimension() == DimensionId::overworld &&
        !water_at(ctx,entity_box(actor)).inside) {
        b.sitting = true;
        b.roll = b.eating = 0;
        b.lazy = false;
        return;
    }
    if (b.temper || p.love || b.roll) {
        b.sitting = b.lazy = false;
        b.eating = 0;
        return;
    }
    if (snack(p.gear[0]) && !p.young()) {
        b.lazy = false;
        b.sitting = true;
        if (!b.eating) {
            if (!draw(actor,20)) b.eating = 1;
        } else {
            ++b.eating;
            if (!(b.eating % 5)) cue(ctx,actor,TraceKind::panda_chew);
            if (b.eating >= 100 && (!draw(actor,20) || b.eating >= 600)) {
                swallow(p);
                b.eating = 0;
                b.sitting = false;
                b.pause = 200;
            }
        }
        return;
    }
    b.sitting = false;
    b.eating = 0;
    if (b.lazy) {
        if (!draw(actor,100)) {
            b.lazy = false;
            b.pause = 200;
        }
        return;
    }
    if (!actor.on_ground || b.pause) return;
    const auto gene = b.personality();
    if (p.young() && !draw(actor,gene == 5 ? 500 : 6000)) b.sneeze = 1;
    else if (gene == 1 && !draw(actor,400)) b.lazy = true;
    else if ((gene == 3 || p.young()) && !draw(actor,gene == 3 ? 60 : 500)) {
        b.roll = 1;
        actor.velocity.y = .27;
        actor.velocity.x = draw(actor,2) ? .22 : -.22;
    }
}

void fox_turn(RuleContext& ctx, Entity& actor) {
    auto& p = actor.mob().edit_equipped().profile;
    auto& f = as<Fox>(p);
    if (f.search) --f.search;
    if (f.rest) --f.rest;
    if (f.defend && !--f.defend) {
        actor.mob().victim = {};
        actor.mob().activity.target = {};
    }
    if (f.digging) --f.digging;
    if (f.pounce && actor.on_ground && actor.velocity.y <= 0.) {
        const auto block = ctx.block(block_of(actor.position));
        if (block.is(BlockType::other)) {
            const auto id = registry::block_of(block.registry_state());
            if (id && registry::game_name(*id) == "snow") {
                f.digging = 40;
                f.crouching = f.interested = false;
            }
        }
    }
    if (f.pounce && (!--f.pounce || actor.on_ground)) {
        if (f.pounce && actor.velocity.y <= 0) f.pounce = 0;
        if (!f.pounce) f.crouch = 0;
    }
    if (p.love || f.defend || f.foraging || ctx.sky().darken >= 4 || ctx.sky().thundering ||
        water_at(ctx,entity_box(actor)).inside) f.sleeping = f.sitting = false;
    if (!meal(p.gear[0]) || f.sleeping || f.defend) {
        f.chewing = 0;
        return;
    }
    if (f.chewing < 600) ++f.chewing;
    if (f.chewing > 560 && !draw(actor,10)) cue(ctx,actor,TraceKind::fox_chew);
    if (f.chewing == 600 && actor.on_ground) {
        swallow(p);
        cue(ctx,actor,TraceKind::fox_chew);
        f.chewing = 0;
    }
}

void end_target(Entity& actor) {
    auto& m = actor.mob();
    m.victim = {};
    m.activity.target = {};
    m.activity.unseen = m.activity.waypoint = 0;
}

void target(Entity& actor, PlayerKey key, bool human) {
    end_target(actor);
    if (human) actor.mob().activity.target = key;
    else actor.mob().victim = {key.hi,key.lo};
}

bool cubs(RuleContext& ctx, const Entity& actor) {
    for (auto id : entities_intersecting(ctx,entity_box(actor).inflate(8.,4.,8.))) {
        const auto* child = ctx.peek_entity(id);
        if (child && child->kind == EntityKind::polar_bear && child->mob().health &&
            child->mob().equipped().profile.young()) return true;
    }
    return false;
}

bool trusted(const Fox& f, PlayerKey id) {
    return id != PlayerKey{} && (f.trusted == id || f.second == id);
}

void protect(RuleContext& ctx, Entity& actor) {
    auto& f = edit<Fox>(actor);
    for (const auto owner : {f.trusted,f.second}) {
        if (owner == PlayerKey{}) continue;
        const auto* player = ctx.peek_player(owner);
        if (!player || !player->avatar || player->avatar->dimension != ctx.dimension() ||
            player->avatar->living.dead) continue;
        const auto& last = player->profile.contact;
        if (last.elapsed > 1 || last.attacker == entity::Uuid{} || last.attacker == actor.uuid) continue;
        const PlayerKey key{last.attacker.high,last.attacker.low};
        if (trusted(f,key)) continue;
        const bool human = bool(ctx.presence_of(key));
        if (human) {
            if (!ctx.difficulty() || team_rules::allied(ctx,owner,key)) continue;
        } else if (!ctx.find_leash_holder(last.attacker) || team_rules::allied(ctx,owner,last.attacker)) continue;
        f.sleeping = f.sitting = f.crouching = f.interested = false;
        f.berries = f.digging = f.pounce = f.crouch = 0;
        f.defend = 100;
        target(actor,key,human);
        return;
    }
}

std::optional<Vec3> escape(RuleContext& ctx, Entity& actor) {
    const bool fox = actor.kind == EntityKind::fox;
    const bool panda = actor.kind == EntityKind::panda;
    const auto pos = actor.position;
    Vec3 away{};
    double best = 13.;
    const auto consider = [&](Vec3 p, double limit) {
        const auto dist = range(pos,p);
        if (dist > limit || dist >= best) return;
        const auto d = std::hypot(pos.x-p.x,pos.z-p.z);
        best = dist;
        away = d < .001 ? Vec3{pos.x+8.,pos.y,pos.z} :
            Vec3{pos.x + 8.*(pos.x-p.x)/d,pos.y,pos.z + 8.*(pos.z-p.z)/d};
    };
    for (const auto& user : ctx.presences()) {
        const auto* inv = ctx.peek_player(user.player);
        if (user.spectator || !inv || !inv->avatar || inv->avatar->living.dead ||
            !survival_like(inv->avatar->game_mode)) continue;
        if (fox && (trusted(view<Fox>(actor),user.player) || ctx.player_pose(user.player) == 5)) continue;
        const auto lure = inv->slots[hotbar_first + inv->avatar->held].item;
        if (!fox && (panda ? lure == items::bamboo : lure == items::carrot || lure == items::golden_carrot ||
            lure == items::dandelion)) continue;
        consider(user.position,fox ? 10. : 8.);
    }
    for (const auto id : entities_intersecting(ctx,entity_box(actor).inflate(12.,4.,12.))) {
        const auto* other = ctx.peek_entity(id);
        if (!other || other->id == actor.id || other->returns) continue;
        if (fox) {
            if (other->kind == EntityKind::wolf && view<Wolf>(*other).owner == PlayerKey{}) consider(other->position,8.);
            else if (other->kind == EntityKind::polar_bear) consider(other->position,8.);
        } else if (other->kind == EntityKind::wolf || other->kind == EntityKind::fox ||
                   (panda ? other->kind == EntityKind::zombie : focus::monster(*other))) consider(other->position,10.);
    }
    if (best < 13. && within_border(away)) return away;
    return {};
}
} // namespace

bool family(EntityKind kind) {
    return kind == EntityKind::panda || kind == EntityKind::fox || kind == EntityKind::rabbit ||
           kind == EntityKind::polar_bear;
}

bool still(const Entity& e) {
    if (e.kind == EntityKind::panda) {
        const auto& b = view<Panda>(e);
        return b.sitting || b.lazy || b.roll || b.sneeze || b.unhappy;
    }
    if (e.kind == EntityKind::fox) {
        const auto& f = view<Fox>(e);
        return f.sleeping || f.sitting || f.crouching || f.digging || f.berries;
    }
    return false;
}

void advance(RuleContext& ctx, EntityId id) {
    auto& actor = *ctx.entity(id);
    auto& m = actor.mob();
    if (!m.health || m.no_ai) return;
    if (m.activity.attack_delay) --m.activity.attack_delay;
    if (actor.kind == EntityKind::panda) panda_turn(ctx,actor);
    else if (actor.kind == EntityKind::fox) fox_turn(ctx,actor);
    else if (actor.kind == EntityKind::rabbit) {
        auto& r = edit<Rabbit>(actor);
        if (r.hop && actor.on_ground) --r.hop;
        if (r.search) --r.search;
    } else {
        auto& b = edit<PolarBear>(actor);
        if (b.warning) --b.warning;
        b.standing = false;
    }
}

bool nursery(RuleContext& ctx, Entity& e) {
    if (e.kind != EntityKind::panda) return true;
    auto& panda = edit<Panda>(e);
    if (panda.court_delay) return false;
    if (bamboo(ctx,block_of(e.position))) return true;
    panda.court_delay = 100;
    panda.unhappy = 31;
    cue(ctx,e,TraceKind::panda_unhappy);
    return false;
}

void upset(RuleContext& ctx, Entity& actor, PlayerKey key, bool human) {
    if (!actor.mob().health || actor.mob().no_ai || key == PlayerKey{} ||
        entity::Uuid{key.hi,key.lo} == actor.uuid) return;
    if (human) {
        const auto* inv = ctx.peek_player(key);
        if (!ctx.difficulty() || !inv || !inv->avatar || !survival_like(inv->avatar->game_mode)) return;
    }
    if (actor.kind == EntityKind::panda) {
        auto& b = edit<Panda>(actor);
        b.temper = 100;
        b.lazy = b.sitting = false;
        b.eating = b.unhappy = b.sneeze = b.roll = 0;
    } else if (actor.kind == EntityKind::polar_bear) {
        auto& b = edit<PolarBear>(actor);
        b.anger = 400 + draw(actor,381);
        b.angry_at = key;
    } else if (actor.kind == EntityKind::fox) {
        auto& f = edit<Fox>(actor);
        f.sleeping = f.sitting = f.crouching = false;
        f.rest = 200;
        f.digging = f.pounce = 0;
        return;
    } else return;
    const bool baby = actor.mob().equipped().profile.young();
    if (!baby) target(actor,key,human);
    for (const auto id : entities_intersecting(ctx,entity_box(actor).inflate(16.,8.,16.))) {
        const auto* other = ctx.peek_entity(id);
        if (!other || other->kind != actor.kind || id == actor.id || !other->mob().health || other->mob().no_ai ||
            other->mob().equipped().profile.young() || other->uuid == entity::Uuid{key.hi,key.lo}) continue;
        if (actor.kind == EntityKind::panda) {
            if (view<Panda>(*other).personality() != 6) continue;
            edit<Panda>(*ctx.entity(id)).temper = 100;
        } else {
            auto& friend_bear = edit<PolarBear>(*ctx.entity(id));
            friend_bear.anger = 400 + draw(*ctx.entity(id),381);
            friend_bear.angry_at = key;
        }
        target(*ctx.entity(id),key,human);
    }
}

std::optional<Vec3> goal(RuleContext& ctx, Entity& actor) {
    auto& m = actor.mob();
    const auto kind = actor.kind;
    const auto stop = actor.position;
    const auto& p = m.equipped().profile;
    const bool young = p.young();
    const bool panda = kind == EntityKind::panda;
    const bool fox = kind == EntityKind::fox;
    const bool rabbit = kind == EntityKind::rabbit;
    const bool bear = kind == EntityKind::polar_bear;
    const bool killer = rabbit && view<Rabbit>(actor).variant == 99;
    if (panda) {
        const auto& b = as<Panda>(p);
        if (still(actor)) return stop;
        if (!b.temper) end_target(actor);
        if (b.personality() == 2 && !b.temper) if (auto run = escape(ctx,actor)) return run;
    }
    if (rabbit && !killer) {
        if (auto run = escape(ctx,actor)) return run;
        if (p.love) return {};
        return forage(ctx,actor);
    }
    if (fox) protect(ctx,actor);
    if (fox && !view<Fox>(actor).defend) {
        if (auto run = escape(ctx,actor)) {
            auto& f = edit<Fox>(actor);
            f.sleeping = f.sitting = f.crouching = f.interested = false;
            f.berries = f.crouch = f.pounce = 0;
            f.rest = 200;
            end_target(actor);
            return run;
        }
        if (view<Fox>(actor).sleeping || view<Fox>(actor).digging) return stop;
        if (p.love) return {};
    }
    if (fox && !view<Fox>(actor).defend && view<Fox>(actor).sitting && !view<Fox>(actor).rest)
        edit<Fox>(actor).sitting = false;
    if (bear && young) {
        end_target(actor);
        return {};
    }
    if (bear) {
        auto& b = edit<PolarBear>(actor);
        if (b.anger && b.angry_at != PlayerKey{}) target(actor,b.angry_at,bool(ctx.presence_of(b.angry_at)));
        else end_target(actor);
        if (m.activity.target == PlayerKey{} && m.victim == entity::Uuid{} && cubs(ctx,actor)) {
            double d = 10.;
            for (const auto& user : ctx.presences()) {
                if (user.spectator || range(stop,user.position) >= d) continue;
                const auto* inv = ctx.peek_player(user.player);
                if (!inv || !inv->avatar || inv->avatar->living.dead || !survival_like(inv->avatar->game_mode)) continue;
                d = range(stop,user.position);
                m.activity.target = user.player;
            }
        }
    }
    const bool human = m.activity.target != PlayerKey{};
    const AimTarget previous{human ? m.activity.target : PlayerKey{m.victim.high,m.victim.low},human};
    const auto victim = focus::select(ctx,actor,previous,16.,!panda);
    if (!victim) {
        end_target(actor);
        if (bear) {
            auto& b = edit<PolarBear>(actor);
            // It remembers a player who died, unless the rule forgives them
            // (both official servers; see forgive).
            const auto* foe = ctx.peek_player(b.angry_at);
            const bool fallen = foe && foe->avatar && foe->avatar->living.dead;
            if (!b.anger || (!fallen && !ctx.presence_of(b.angry_at))) {
                b.angry_at = {};
                b.anger = 0;
            }
        }
        if (fox) {
            auto& f = edit<Fox>(actor);
            f.defend = f.crouch = 0;
            f.interested = f.crouching = false;
            if (auto pick = forage(ctx,actor)) return pick;
            if (!f.rest && actor.on_ground && ctx.sky().darken < 4 && !ctx.sky().thundering && !draw(actor,140)) {
                auto p = block_of(stop);
                for (int y = 0; y < 8 && ctx.world().contains_y(++p.y); ++y) {
                    const auto block = ctx.block(p);
                    if (!block.is_unloaded() && has_collision(block)) {
                        f.sleeping = true;
                        return stop;
                    }
                }
            }
        }
        if (fox || (panda && !p.love && !view<Panda>(actor).pause)) return scavenge(ctx,actor);
        return {};
    }
    const auto id = victim->identity;
    target(actor,id.identity,id.player);
    focus::look(actor,*victim,ground_body(actor).eyes);
    const auto to = victim->feet;
    const double reach = bear || panda ? 2. : 1.45;
    const auto dist = std::sqrt(victim->square);
    if (bear) {
        auto& b = edit<PolarBear>(actor);
        if (id.identity != b.angry_at) {
            b.anger = 400 + draw(actor,381);
            b.angry_at = id.identity;
        }
        if (dist > reach && dist < 4. && m.activity.attack_delay < 10) {
            b.standing = true;
            if (!b.warning) {
                b.warning = 40;
                cue(ctx,actor,TraceKind::bear_warn);
            }
        }
    }
    if (fox) {
        auto& f = edit<Fox>(actor);
        f.sitting = false;
        f.berries = 0;
        if (dist > 3. && dist <= 6. && actor.on_ground && !f.pounce) {
            f.interested = f.crouching = true;
            if (++f.crouch < 15) return stop;
            const auto length = std::max(.001,std::hypot(to.x-stop.x,to.z-stop.z));
            actor.velocity = {.8*(to.x-stop.x)/length,.9,.8*(to.z-stop.z)/length};
            f.pounce = 24;
            cue(ctx,actor,TraceKind::fox_dive);
        }
        f.crouching = f.interested = false;
        f.crouch = 0;
    }
    if (dist > reach) return to;
    if (m.activity.attack_delay) return stop;
    m.activity.attack_delay = 20;
    const float power = killer ? 8.f : fox ? 2.f : 6.f;
    if (panda && view<Panda>(actor).personality() != 6) {
        edit<Panda>(actor).temper = 0;
        end_target(actor);
    }
    const Entity attacker = actor;
    if (id.player) hostile_swing(ctx,attacker,id.identity,power);
    else if (const auto* other = ctx.peek_entity(victim->actor)) (void)marine::bite(ctx,attacker,*other,power);
    return stop;
}
} // namespace circuit::gameplay::detail::woodland

// SPDX-License-Identifier: AGPL-3.0-only
#include "hive.hpp"
#include "bees.hpp"
#include "creeper_hit.hpp"
#include "animal_environment.hpp"
#include "focus.hpp"
#include "hostile.hpp"
#include "internal.hpp"
#include "marine.hpp"
#include "team_rules.hpp"
#include "wild_care.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::bees {
using namespace contracts;
using namespace contracts::wildlife;
namespace {
bool attractive(RuleContext& ctx, BlockPos p) {
    if (!within_border(p) || !ctx.world().contains_y(p.y)) return false;
    const auto s = ctx.block(p);
    if (s.is_unloaded() || s.is_air() || holds_water_fluid(s)) return false;
    const auto state = physics::registry_state_of(s);
    if (!state) return false;
    const auto key = registry::block_of(*state);
    if (!key) return false;
    const auto name = registry::game_name(*key);
    if (name == "sunflower" || name == "lilac" || name == "peony" || name == "rose_bush" || name == "pitcher_plant") {
        for (const auto& [prop,value] : registry::properties(*state)) if (prop == "half") return value == "upper";
        return false;
    }
    constexpr std::string_view flowers[]{
        "dandelion", "open_eyeblossom", "poppy", "blue_orchid", "allium", "azure_bluet",
        "red_tulip", "orange_tulip", "white_tulip", "pink_tulip", "oxeye_daisy", "cornflower",
        "lily_of_the_valley", "wither_rose", "torchflower", "flowering_azalea_leaves", "flowering_azalea",
        "mangrove_propagule", "cherry_leaves", "pink_petals", "chorus_flower", "spore_blossom"
    };
    return std::ranges::find(flowers, name) != std::end(flowers) ||
        (ctx.bundle().protocol == 772 && (name == "wildflowers" || name == "cactus_flower"));
}

std::optional<BlockPos> flower(RuleContext& ctx, BlockPos at) {
    std::optional<BlockPos> best;
    int nearest = 26;
    for (int dy = -5; dy <= 5; ++dy) for (int dx = -5; dx <= 5; ++dx) {
        if (dx*dx + dy*dy >= nearest) continue;
        for (int dz = -5; dz <= 5; ++dz) {
            const int d = dx*dx + dy*dy + dz*dz;
            if (d >= nearest) continue;
            const BlockPos cell{at.x + dx, at.y + dy, at.z + dz};
            if (attractive(ctx,cell)) {
                best = cell;
                nearest = d;
            }
        }
    }
    return best;
}

void forget(Bee& b) {
    b.angry_at = {};
    b.anger = 0;
    b.rolling = false;
}

void fertilize(RuleContext& ctx, Entity& actor, Bee& b) {
    if (b.crops >= 10 || !ctx.game_rule("mobGriefing")) return;
    auto r = own_random(actor);
    const bool sprinkle = !r.next_int(30);
    keep_random(actor, r);
    if (!sprinkle) return;
    auto p = block_of(actor.position);
    for (int i = 0; i < 2 && b.crops < 10; ++i) {
        p = p.relative(Direction::down);
        if (!ctx.world().contains_y(p.y)) break;
        if (!grow(ctx, p)) continue;
        ++b.crops;
        ctx.record(TraceKind::bee_grow, p, actor.id.value);
    }
}

std::optional<Vec3> hunt(RuleContext& ctx, Entity& actor, Bee& bee) {
    auto& m = actor.mob();
    const auto id = actor.id;
    const auto pos = actor.position;
    if (m.activity.target == PlayerKey{} && m.victim == entity::Uuid{} && bee.angry_at != PlayerKey{}) {
        if (ctx.presence_of(bee.angry_at)) m.activity.target = bee.angry_at;
        else m.victim = {bee.angry_at.hi, bee.angry_at.lo};
    }
    const bool human = m.activity.target != PlayerKey{};
    const AimTarget prev{human ? m.activity.target : PlayerKey{m.victim.high,m.victim.low}, human};
    const auto t = focus::select(ctx, actor, prev, 24., false);
    bee.rolling = t && t->square < 4.;
    if (!t) {
        m.victim = {};
        m.activity.target = {};
        return {};
    }
    const auto attack = t->at(t->height * .55);
    focus::look(actor, *t, ground_body(actor).eyes);
    const auto d = std::hypot(pos.x-attack.x,pos.y+.3-attack.y,pos.z-attack.z);
    if (d > 1.3 || m.activity.attack_delay) return attack;
    m.activity.attack_delay = 20;
    const Entity attacker = actor;
    if (human) hostile_swing(ctx,attacker,t->identity.identity,2.f);
    else if (const auto* other = ctx.peek_entity(t->actor); other && marine::bite(ctx,attacker,*other,2.f)) {
        sting(ctx,id);
        auto* hit = ctx.entity(t->actor);
        if (hit && !hit->undead_effects() && !hit->spider_family() && ctx.difficulty() >= 2) {
            LivingState effects;
            effects.effects = hit->animal_effects();
            if (living::give(effects,18,{0,ctx.difficulty() == 3 ? 360 : 200}))
                (void)hit->set_splash_effects(std::move(effects.effects));
        }
    }
    return pos;
}
} // namespace

void alarm(RuleContext& ctx, Vec3 center, PlayerKey foe, bool human, bool disturbed_hive) {
    if (foe == PlayerKey{}) return;
    if (human) {
        const auto* player = ctx.peek_player(foe);
        if (!ctx.difficulty() || !player || !player->avatar || !survival_like(player->avatar->game_mode)) return;
    }
    const entity::Uuid enemy{foe.hi,foe.lo};
    const auto search = disturbed_hive ? physics::box_at(center, 1., 1.).inflate(8.,6.,8.)
                                       : physics::box_at(center, .7, .6).inflate(16.,10.,16.);
    for (auto id : entities_intersecting(ctx, search)) {
        const auto* a = ctx.peek_entity(id);
        if (!a || a->kind != EntityKind::bee || !a->mob().health || a->mob().no_ai ||
            as<Bee>(a->mob().equipped().profile).stung || a->uuid == enemy) continue;
        if (human ? team_rules::allied(ctx, a->uuid, foe) : team_rules::allied(ctx, a->uuid, enemy)) continue;
        auto& actor = *ctx.entity(id);
        auto& b = as<Bee>(actor.mob().edit_equipped().profile);
        if (disturbed_hive) {
            if (b.anger || actor.mob().activity.target != PlayerKey{} || actor.mob().victim != entity::Uuid{}) continue;
        } else {
            auto r = own_random(actor);
            b.anger = 400 + r.next_int(381);
            keep_random(actor,r);
        }
        b.angry_at = foe;
        b.gathering = 0;
        actor.mob().activity.target = human ? foe : PlayerKey{};
        actor.mob().victim = human ? entity::Uuid{} : enemy;
    }
}

void sting(RuleContext& ctx, EntityId id) {
    auto& actor = *ctx.entity(id);
    auto& m = actor.mob();
    auto& bee = as<Bee>(m.edit_equipped().profile);
    bee.stung = true;
    forget(bee);
    m.victim = {};
    m.activity.target = {};
    if (!m.silent) ctx.record(TraceKind::bee_sting, block_of(actor.position), id.value);
}

void advance(RuleContext& ctx, Entity& actor) {
    auto& m = actor.mob();
    if (!m.health || m.no_ai) return;
    auto& bee = as<Bee>(m.edit_equipped().profile);
    // A hive disturbance picks a target in the interaction turn.
    // Persistent anger starts on the bee's following living update.
    if (!bee.anger && !bee.stung && bee.angry_at != PlayerKey{} && bee.angry_at == m.activity.target) {
        auto r = own_random(actor);
        bee.anger = 400 + r.next_int(381);
        keep_random(actor,r);
    }
    if (bee.search) --bee.search;
    if (bee.stay_out) --bee.stay_out;
    if (m.activity.attack_delay) --m.activity.attack_delay;
    if (!bee.nectar && bee.pollination < INT32_MAX) ++bee.pollination;
    if (bee.stung) {
        if (bee.stung_for < 1200) ++bee.stung_for;
        if (bee.stung_for % 5 == 0) {
            auto r = own_random(actor);
            const bool terminal = r.next_int(std::max(1,1200 - bee.stung_for)) == 0;
            keep_random(actor,r);
            if (terminal) {
                expose_hostile_mob(ctx, actor.id, TraceKind::animal_magic_hurt, 1000.f);
                return;
            }
        }
    }
    if (!water_at(ctx, entity_box(actor)).inside) bee.submerged = 0;
    else if (bee.submerged < 20) ++bee.submerged;
    else {
        namespace cue = contracts::animal_arrow_event;
        expose_hostile_mob(ctx, actor.id, TraceKind::animal_environment_hurt, 1.f,
                           cue::environment_flags(cue::Environment::drown));
    }
}

std::optional<Vec3> goal(RuleContext& ctx, Entity& actor) {
    auto& m = actor.mob();
    auto& p = m.edit_equipped().profile;
    auto& b = as<Bee>(p);
    if (b.anger && !b.stung) return hunt(ctx,actor,b);
    m.activity.target = {};
    m.victim = {};
    b.rolling = false;
    if (b.stung || p.love) return {};
    if (b.nectar) fertilize(ctx,actor,b);
    if (const auto hive = hives::home(ctx,b)) {
        b.gathering = 0;
        return hive;
    }
    if (b.nectar) return {};
    if (ctx.dimension() == DimensionId::overworld && (ctx.sky().raining || ctx.sky().darken >= 4)) {
        b.gathering = 0;
        return {};
    }
    const auto pos = actor.position;
    if (b.has_flower && (!attractive(ctx,b.flower) ||
        std::hypot(pos.x-b.flower.x,pos.y-b.flower.y,pos.z-b.flower.z) > 32.)) {
        b.flower = {};
        b.has_flower = false;
        b.gathering = 0;
    }
    if (!b.has_flower && !b.search) {
        b.search = 40;
        if (const auto cell = flower(ctx,block_of(pos))) {
            b.flower = *cell;
            b.has_flower = true;
        }
    }
    if (!b.has_flower) return {};
    const Vec3 hover{b.flower.x + .5, b.flower.y + .65, b.flower.z + .5};
    if (std::hypot(pos.x-hover.x,pos.y-hover.y,pos.z-hover.z) < .75) {
        if (++b.gathering >= 400) {
            b.nectar = true;
            b.gathering = b.pollination = b.crops = 0;
            if (!m.silent) ctx.record(TraceKind::bee_pollinate, b.flower, actor.id.value);
        }
    }
    return hover;
}
} // namespace circuit::gameplay::detail::bees

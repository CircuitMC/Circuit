// SPDX-License-Identifier: AGPL-3.0-only
#include "spells.hpp"
#include "cow_breeding.hpp"
#include "internal.hpp"
#include "raiders.hpp"
#include "regional_difficulty.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <stdexcept>

namespace circuit::gameplay::detail::spells {
using namespace contracts;
namespace {
enum Spell : std::uint8_t { servants = 1, teeth, wool, mirror, blind };

bool caster(const Entity& actor) {
    return actor.kind == EntityKind::evoker || actor.kind == EntityKind::illusioner;
}

void begin(RuleContext& ctx, Entity& actor, Spell spell, int duration, int windup) {
    auto& state = actor.mob().edit_equipped();
    auto& role = std::get<RaiderData>(state.profile.data);
    role.spell = duration;
    state.casting = spell;
    state.warmup = static_cast<std::uint8_t>(windup - 1);
    state.charge = state.sight = 0;
    state.charging = false;
    actor.mob().activity.waypoint = 0;
    if (!actor.mob().silent)
        ctx.record(TraceKind::spell_start, block_of(actor.position), actor.id.value, spell);
}

struct Target {
    Vec3 feet{};
    EntityId id{};
    PlayerKey key{};
};

std::optional<Target> focus(RuleContext& ctx, const Entity& actor) {
    const auto& m = actor.mob();
    if (const auto key = m.activity.target; key != PlayerKey{}) {
        const auto* inv = ctx.peek_player(key);
        if (inv && inv->avatar && !inv->avatar->living.dead && inv->avatar->dimension == ctx.dimension() &&
            survival_like(inv->avatar->game_mode) && ctx.presence_of(key))
            return Target{inv->avatar->position, {}, key};
    } else if (m.victim != entity::Uuid{}) {
        const auto* body = ctx.find_leash_holder(m.victim);
        if (body && raiders::prey(actor, *body))
            return Target{body->position, body->id, {body->uuid.high, body->uuid.low}};
    }
    return {};
}

bool servants_available(RuleContext& ctx, Entity& actor) {
    int nearby{};
    const auto area = entity_box(actor).inflate(16., 16., 16.);
    for (const auto id : entities_intersecting(ctx, area)) {
        const auto* body = ctx.peek_entity(id);
        if (body && body->kind == EntityKind::vex && body->mob().health > 0.f) ++nearby;
    }
    auto random = own_random(actor);
    const bool available = random.next_int(8) >= nearby;
    keep_random(actor, random);
    return available;
}

void apply(RuleContext& ctx, Target target, bool hide) {
    const auto effect = effects::id(hide ? "invisibility" : "blindness").value();
    const auto give = [&](LivingState& state) -> std::optional<std::uint64_t> {
        const bool added = std::ranges::find(state.effects, effect, &effects::Effect::id) == state.effects.end();
        if (!living::give(state, effect, {0, hide ? 1200 : 400})) return {};
        const auto it = std::ranges::find(state.effects, effect, &effects::Effect::id);
        const auto& top = it->levels.front();
        return splash_effect::pack(effect, top.amplifier, top.duration, top.ambient, top.particles, top.icon, added);
    };
    const auto at = block_of(target.feet);
    if (!target.id.value) {
        if (auto bits = give(ctx.player(target.key).avatar->living))
            ctx.record(TraceKind::player_splash_effect, at, target.key.hi, target.key.lo, *bits);
        return;
    }
    auto& body = *ctx.entity(target.id);
    LivingState state;
    state.effects = body.animal_effects();
    if (auto bits = give(state)) {
        if (!body.set_splash_effects(std::move(state.effects))) throw std::logic_error("invalid spell effect");
        ctx.record(TraceKind::spell_effect, at, body.id.value, body.last_tick == ctx.now(), *bits);
    }
}

void release(RuleContext& ctx, Entity& actor, std::uint8_t spell, PlayerKey chosen) {
    const auto target = spell == wool ? std::optional<Target>{} : focus(ctx, actor);
    if (spell == wool) {
        const auto* sheep = ctx.find_leash_holder({chosen.hi, chosen.lo});
        if (!sheep || sheep->kind != EntityKind::sheep || sheep->animal().wool_color != 11 ||
            !animal::accepts_arrow(*sheep) || !ctx.game_rule("mobGriefing")) return;
        const auto id = sheep->id;
        const auto cell = block_of(sheep->position);
        ctx.entity(id)->animal().wool_color = 14;
        ctx.record(TraceKind::wololo, cell, id.value, 14, 11);
    } else if (!target) return;
    if (!actor.mob().silent)
        ctx.record(TraceKind::spell_cast, block_of(actor.position), actor.id.value, spell);
    switch (spell) {
    case servants: summon(ctx, actor); break;
    case teeth: attack(ctx, actor, target->feet); break;
    case wool: break;
    case mirror: apply(ctx, {actor.position, actor.id}, true); break;
    case blind: apply(ctx, *target, false); break;
    default: throw std::logic_error("invalid spell");
    }
}
} // namespace

bool combat(RuleContext& ctx, Entity& actor) {
    if (!caster(actor)) return false;
    if (raiders::occupied(actor)) return true;
    const auto target = focus(ctx, actor);
    if (!target) return false;
    auto& state = actor.mob().edit_equipped();
    if (actor.kind == EntityKind::evoker) {
        if (!state.conjure && servants_available(ctx, actor)) {
            state.conjure = 340;
            begin(ctx, actor, servants, 100, 20);
        } else if (!state.primary) {
            state.primary = 100;
            begin(ctx, actor, teeth, 40, 20);
        }
        return true;
    }
    const auto& active = actor.animal_effects();
    if (!state.primary &&
        std::ranges::find(active, effects::id("invisibility").value(), &effects::Effect::id) == active.end()) {
        state.primary = 340;
        begin(ctx, actor, mirror, 20, 20);
        return true;
    }
    if (!state.secondary && target->key != state.last_blind &&
        regional_difficulty(ctx.difficulty(), ctx.sky().day_time, ctx.inhabited_time(chunk_of(block_of(actor.position)))) > 2.f) {
        state.secondary = 180;
        state.last_blind = target->key;
        begin(ctx, actor, blind, 20, 20);
        return true;
    }
    return false;
}

void idle(RuleContext& ctx, Entity& actor) {
    if (actor.kind != EntityKind::evoker || actor.mob().no_ai || raiders::occupied(actor) ||
        actor.mob().equipped().secondary || !ctx.game_rule("mobGriefing")) return;
    std::vector<PlayerKey> sheep;
    for (auto id : entities_intersecting(ctx, entity_box(actor).inflate(16., 4., 16.))) {
        const auto* e = ctx.peek_entity(id);
        if (e && e->kind == EntityKind::sheep && e->uuid != entity::Uuid{} &&
            e->animal().wool_color == 11 && animal::accepts_arrow(*e))
            sheep.push_back({e->uuid.high, e->uuid.low});
    }
    if (sheep.empty()) return;
    auto random = own_random(actor);
    auto& state = actor.mob().edit_equipped();
    state.wool_target = sheep[random.next_int(static_cast<int>(sheep.size()))];
    keep_random(actor, random);
    state.secondary = 140;
    begin(ctx, actor, wool, 60, 40);
}

void tick(RuleContext& ctx, Entity& actor) {
    if (!caster(actor) || actor.mob().no_ai) return;
    auto& state = actor.mob().edit_equipped();
    auto& role = std::get<RaiderData>(state.profile.data);
    if (state.conjure) --state.conjure;
    if (state.secondary) --state.secondary;
    if (state.primary) --state.primary;
    if (!role.spell) return;
    const auto spell = state.casting;
    if (!--role.spell) state.casting = 0;
    if (!state.warmup || --state.warmup) return;
    const auto wool_target = std::exchange(state.wool_target, {});
    // A completed summon may move every actor, including the caster.
    release(ctx, actor, spell, wool_target);
}
} // namespace circuit::gameplay::detail::spells

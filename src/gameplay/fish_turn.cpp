// SPDX-License-Identifier: AGPL-3.0-only
#include "fish_turn.hpp"
#include "fish_swim.hpp"
#include "animal_attacker.hpp"
#include "animal_environment.hpp"
#include "entity_turn.hpp"
#include "fish_hit.hpp"
#include "cow_breeding.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/player.hpp>
#include "internal.hpp"
#include "plate_internal.hpp"
#include "precipitation.hpp"
#include <circuit/gameplay/fish.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;
using contracts::TraceKind;
using contracts::animal_arrow_event::Environment;
using contracts::animal_arrow_event::environment_flags;

void tick_effects(RuleContext& ctx, EntityId id) {
    auto list = ctx.peek_entity(id)->animal_effects();
    for (auto it = list.begin(); it != list.end();) {
        auto& e = *ctx.entity(id);
        const auto& top = it->levels.front();
        const auto time = top.duration == effects::infinite
            ? static_cast<std::int32_t>(e.tick_count % 0x7fffffff) : top.duration;
        auto& hp = e.fish().health;
        if (hp && effects::acts(it->id, time, top.amplifier)) {
            const auto scale = 1U << std::min(3, top.amplifier);
            if (it->id == 5 || it->id == 9) {
                hp = std::min(e.maximum_health(), hp + (it->id == 5 ? 4U * scale : 1U));
            } else if (it->id == 6 || it->id == 19 || (it->id == 18 && hp > 1.f)) {
                const auto source = it->id == 6 ? contracts::animal_arrow_event::instant_damage :
                                    it->id == 19 ? contracts::animal_arrow_event::wither : 0U;
                expose_fish(ctx, id, TraceKind::animal_magic_hurt, it->id == 6 ? 6.f * scale : 1.f, source);
            }
        }
        if (effects::tick(*it).ended) it = list.erase(it);
        else ++it;
    }
    if (!ctx.entity(id)->set_splash_effects(std::move(list))) throw std::logic_error("invalid fish effect tick");
}

void breathe(RuleContext& ctx, EntityId id, bool water) {
    auto& e = *ctx.entity(id);
    if (!e.fish().health) return;
    // Any part in water replenishes the entire supply. A loaded value
    // below the pulse threshold simply keeps decreasing on dry land.
    if (water) e.air = damage::max_air;
    else if (e.air != std::numeric_limits<std::int32_t>::min() && --e.air == -20) {
        e.air = 0;
        expose_fish(ctx, id, TraceKind::animal_environment_hurt, 2.f, environment_flags(Environment::drown));
    }
}

void burn(RuleContext& ctx, EntityId id, bool water) {
    auto& e = *ctx.entity(id);
    auto& f = e.fish();
    const bool old = ctx.bundle().protocol == 769;
    const auto before = f.fire;
    // Lava is looked for as the turn starts, after a pulse that is due.
    const bool lava = ctx.bundle().rules->lava == contracts::LavaContact::tick_start && e.tick_count > 1 && f.health && in_lava(ctx, entity_box(e));
    if (before <= 0) f.fire = old ? -1 : 0;
    else {
        const bool wet = water || climate::rain_at(ctx, contracts::block_of(e.position));
        f.fire = wet ? (old ? -1 : 0) : before - 1;
        if (before % 20 == 0 && !lava && (!old || !wet)) animal::burn_creature(ctx, id);
    }
    if (!lava) return;
    auto& fire = ctx.entity(id)->fish().fire;
    fire = std::max<std::int16_t>(fire, 300);
    animal::lava_hurt(ctx, id);
}

void puff(RuleContext& ctx, Entity& e, std::uint8_t stage) {
    auto& f = e.fish();
    const auto prior = f.puff;
    f.puff = stage;
    if (f.silent) return;
    auto random = own_random(e);
    const float first = random.next_float();
    const auto pitch = (first - random.next_float()) * .2f + 1.f;
    keep_random(e, random);
    ctx.record(TraceKind::pufferfish_puff, contracts::block_of(e.position), e.id.value, prior,
               contracts::pufferfish_sound::pack(stage, pitch));
}

bool nearby_threat(RuleContext& ctx, const Entity& e) {
    const auto area = entity_box(e).inflate(2., 2., 2.);
    for (const auto& p : ctx.presences()) {
        if (p.spectator || !player::body(p.position, ctx.player_pose(p.player)).intersects(area)) continue;
        const auto* entry = ctx.peek_player(p.player);
        if (entry && entry->avatar && survival_like(entry->avatar->game_mode) && !entry->avatar->living.dead)
            return true;
    }
    for (const auto id : entities_intersecting(ctx, area)) {
        const auto* other = ctx.peek_entity(id);
        if (other && !other->fish_family() && animal::accepts_arrow(*other)) return true;
    }
    return false;
}

void tick_pufferfish(RuleContext& ctx, Entity& e) {
    auto& f = e.fish();
    if (!f.health) return;
    if (!f.no_ai) {
        if (nearby_threat(ctx, e)) {
            // Alert starts the clock. Half and full inflation occur on
            // the second and forty-second consecutive threatening turns.
            f.deflate_ticks = 0;
            if (f.inflate_ticks && !f.puff) puff(ctx, e, 1);
            else if (f.inflate_ticks > 40 && f.puff == 1) puff(ctx, e, 2);
            if (f.inflate_ticks < 41) ++f.inflate_ticks;
        } else if (f.inflate_ticks) {
            f.inflate_ticks = 0;
        } else if (f.puff) {
            // The second reduction does not restart the first timer.
            if (f.puff == 1 && f.deflate_ticks > 100) {
                puff(ctx, e, 0);
                f.deflate_ticks = 0;
            } else {
                if (f.puff == 2 && f.deflate_ticks > 60) puff(ctx, e, 1);
                ++f.deflate_ticks;
            }
        }
    }
    // NoAI freezes the size but a pre-inflated fish can still sting.
    // Killing an earlier target can grow the entity table, so keep an
    // owned copy of the source for the whole list of contacts.
    if (!f.puff) return;
    const auto contacts = entities_intersecting(ctx, entity_box(e).inflate(.3, .3, .3));
    if (contacts.size() == 1 && contacts.front() == e.id) return;
    auto source = e;
    for (const auto id : contacts) {
        const auto* target = ctx.peek_entity(id);
        if (!target || target->fish_family() || !animal::accepts_arrow(*target)) continue;
        source.velocity = {target->position.x - source.position.x, 0., target->position.z - source.position.z};
        if (!animal::sting_creature(ctx, source, id)) continue;
        const auto* after = ctx.peek_entity(id);
        if (!after || after->undead_family() || !animal::accepts_arrow(*after)) continue;
        LivingState list;
        list.effects = after->animal_effects();
        const auto active = std::ranges::find(list.effects, 18, &effects::Effect::id);
        const auto added = active == list.effects.end();
        const auto prior = added ? effects::Level{} : active->levels.front();
        if (!living::give(list, 18, {0, 60 * source.fish().puff})) continue;
        const auto current = std::ranges::find(list.effects, 18, &effects::Effect::id)->levels.front();
        auto& body = *ctx.entity(id);
        if (!body.set_splash_effects(std::move(list.effects))) throw std::logic_error("invalid pufferfish toxin");
        if (added || prior != current) {
            const auto bits = contracts::splash_effect::pack(18, current.amplifier, current.duration,
                                                             current.ambient, current.particles, current.icon, added);
            ctx.record(TraceKind::animal_splash_effect, contracts::block_of(body.position),
                       id.value, body.last_tick == ctx.now(), bits);
        }
    }
}

bool keep_fish(RuleContext& ctx, Entity& e) {
    auto& f = e.fish();
    if (f.from_bucket || f.persistent) {
        f.idle_ticks = 0;
        return true;
    }
    const auto observer = ctx.nearest_player(e.position, std::numeric_limits<double>::infinity());
    double distance{};
    if (observer) {
        const auto dx = observer->position.x - e.position.x;
        const auto dy = observer->position.y - e.position.y;
        const auto dz = observer->position.z - e.position.z;
        distance = dx * dx + dy * dy + dz * dz;
        if (distance > 64. * 64.) return false;
        if (distance < 32. * 32.) {
            f.idle_ticks = 0;
            return true;
        }
    }
    // Disabled AI still observes the hard distance. In the contained
    // sample only active, non-persistent fish left after tick 600.
    if (f.no_ai) return true;
    if (f.idle_ticks < 601) ++f.idle_ticks;
    if (!observer || distance <= 32. * 32. || f.idle_ticks <= 600) return true;
    auto random = own_random(e);
    const bool keep = random.next_int(800) != 0;
    keep_random(e, random);
    return keep;
}

void move_fish(RuleContext& ctx, EntityId id, InWater water) {
    auto& e = *ctx.entity(id);
    auto& f = e.fish();
    auto v = e.velocity;
    if (f.no_ai) {
        if (ctx.bundle().protocol == 769) e.velocity = {v.x * .98, v.y * .98, v.z * .98};
        return;
    }
    auto p = e.position;
    if (std::abs(v.x) < .003) v.x = 0;
    if (std::abs(v.y) < .003) v.y = 0;
    if (std::abs(v.z) < .003) v.z = 0;
    if (!water.inside) f.activity = {};
    if (water.inside) {
        v.x += water.push.x;
        v.y += water.push.y;
        v.z += water.push.z;
        if (f.health) {
            v.y += .005;
            navigate_water(ctx, e, v);
        }
    } else if (f.health && e.on_ground) {
        // The impulse adds to the remaining vertical velocity of the
        // previous landing. It clears ground friction before movement.
        auto random = own_random(e);
        v.x += (random.next_float() * 2.f - 1.f) * .05f;
        v.z += (random.next_float() * 2.f - 1.f) * .05f;
        v.y += .4f;
        e.on_ground = false;
        if (!f.silent) {
            const float first = random.next_float();
            const auto pitch = (first - random.next_float()) * .2f + 1.f;
            projectile_sound(ctx, TraceKind::fish_flop, id, p, pitch);
        }
        keep_random(e, random);
    }
    const auto size = fish::dimensions(e.kind, f);
    Vec3 moved{};
    const double scale = creature_size(e);
    e.on_ground = move_entity(ctx, p, v, size.width * scale, size.height * scale, &e, &moved);
    if (e.on_ground || water.inside) e.fall_distance = 0;
    else if (moved.y < 0) e.fall_distance = longer_fall(e.fall_distance, static_cast<float>(-moved.y));
    if (water.inside) e.velocity = {v.x * .9, v.y * .9 - .005, v.z * .9};
    else e.velocity = {v.x * .91f, (v.y - (f.no_gravity ? 0. : e.attribute(contracts::AttributeKey::gravity, .08))) * .98f, v.z * .91f};
    if (p == e.position) return;
    const auto from = contracts::chunk_of(contracts::block_of(e.position));
    const auto to = contracts::chunk_of(contracts::block_of(p));
    if (from != to) {
        if (!contracts::within_border(p) || !ctx.chunk_generation(to)) {
            p.x = e.position.x;
            p.z = e.position.z;
            e.velocity.x = e.velocity.z = 0;
        } else {
            ctx.record(TraceKind::entity_changed_chunk, contracts::block_of(p), id.value,
                       contracts::pack_chunk(from), contracts::pack_chunk(to));
        }
    }
    ctx.relocate_entity(id, p);
}
} // namespace

void run_fish(RuleContext& ctx, EntityId id, Entity& e) {
    if (e.fish().health && !keep_fish(ctx, e)) {
        ctx.record(TraceKind::entity_removed, contracts::block_of(e.position), id.value,
                   static_cast<std::uint64_t>(RemovalReason::despawned), 0);
        ctx.remove_entity(id);
        return;
    }
    ++e.tick_count;
    auto& f = e.fish();
    // Both releases materialize the movement attribute on the first
    // actor turn, including a stationary fish with AI disabled.
    f.speed_attribute = true;
    if (f.restored_hurt) --f.restored_hurt;
    if (f.hurt_time && !--f.hurt_time) f.last_hit = 0;
    if (f.player_credit) --f.player_credit;
    if (e.animal_attacker().present()) assign_attacker(e, advance_attacker(e));
    if (!f.health && ++f.death_time == 20) {
        ctx.record(TraceKind::entity_removed, contracts::block_of(e.position), id.value,
                   static_cast<std::uint64_t>(RemovalReason::hurt), static_cast<std::uint64_t>(e.kind));
        ctx.remove_entity(id);
        return;
    }
    const auto opening = e.position;
    const auto water = water_at(ctx, entity_box(e));
    // Any lethal pulse can create drops and move the whole entity table.
    burn(ctx, id, water.inside);
    breathe(ctx, id, water.inside);
    const auto* body = ctx.peek_entity(id);
    if (body->fish().health && !body->animal_effects().empty()) tick_effects(ctx, id);
    move_fish(ctx, id, water);
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        animal::check_floor(ctx, *ctx.peek_entity(id), opening);
        animal::check_cauldron(ctx, id, opening);
    }
    if (ctx.peek_entity(id)->kind == EntityKind::pufferfish) tick_pufferfish(ctx, *ctx.entity(id));
    check_animal_plates(ctx, *ctx.peek_entity(id));
}
} // namespace circuit::gameplay::detail

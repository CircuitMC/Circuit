// SPDX-License-Identifier: AGPL-3.0-only
#include "creaking.hpp"
#include "woodland.hpp"
#include "bees.hpp"
#include "marine.hpp"
#include "companions.hpp"
#include "item_wear.hpp"
#include "shell.hpp"
#include "nether_mobs.hpp"
#include "stand.hpp"
#include "creature_targets.hpp"
#include "creeper_hit.hpp"
#include <circuit/gameplay/items.hpp>
#include "mount.hpp"
#include <circuit/gameplay/equipment.hpp>
#include "village_life.hpp"
#include "raid.hpp"
#include "animal_environment.hpp"
#include "warden_brain.hpp"
#include "internal.hpp"
#include "armadillo.hpp"
#include <circuit/contracts/game_mode.hpp>
#include "animal_attacker.hpp"
#include "animal_impact.hpp"
#include "arrow_target.hpp"
#include "enderman_attention.hpp"
#include "enderman.hpp"
#include "hostile.hpp"
#include "zombie_loot.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace circuit::gameplay::detail {
using contracts::TraceKind;

void ground_reaction(Entity& body, contracts::PlayerKey target, bool call) {
    auto& m = body.mob();
    if (body.kind == EntityKind::villager) {
        village::attacked(body, target);
        return;
    }
    if (equipped_kind(body.kind)) {
        auto& a = m.edit_equipped();
        a.courtship = 0;
        a.mate = {};
        a.profile.love = 0;
        a.profile.love_cause = {};
        if (auto* mount = std::get_if<contracts::MountData>(&a.profile.data)) {
            mount->eating = false;
            a.graze = 0;
            if (mount->last_pose < 0) mount->last_pose = 0;
        }
        if (llama_kind(body.kind) && target != contracts::PlayerKey{})
            mounts::retaliate(body, {target.hi, target.lo});
        if (peaceful_equipped(body.kind)) return;
        if (nether::pig(body.kind)) nether::anger(body, target);
        if (body.kind == EntityKind::piglin && call && m.health && !m.no_ai) {
            if (a.admire && a.profile.gear[1].item == items::gold_ingot && !a.profile.young())
                a.profile.gear[1] = {};
            a.admire = 0;
            a.refuse = 401;
        }
        if (body.kind == EntityKind::piglin && a.profile.young()) {
            a.flee = 100;
            return;
        }
    }
    if (!m.health || m.no_ai) return;
    if (body.kind == EntityKind::cat) {
        auto& cat = m.edit_cat();
        cat.profile.sitting = cat.sitting_pose = false;
        cat.profile.in_love = 0;
        cat.profile.love_cause = {};
        cat.courtship = 0;
        cat.mate = {};
        cat.flee_ticks = 100;
        return;
    }
    if (body.kind == EntityKind::warden) {
        if (target == contracts::PlayerKey{}) return;
        wardens::provoke(body, {target.hi, target.lo}, 100);
        auto& state = m.warden.edit();
        if (state.buried()) return;
        if (state.action == WardenAction::roar || state.action == WardenAction::sniff) {
            state.action = WardenAction::idle;
            state.action_ticks = 0;
        }
        if (m.activity.target == contracts::PlayerKey{}) state.sonic_cooldown = 200;
    }
    if (body.kind == EntityKind::silverfish) {
        // The goal runs every other turn. Repeated hits do not postpone
        // a pending call. The first opening turn after the hit counts.
        if (call && !m.wake_ticks)
            m.wake_ticks = static_cast<std::uint8_t>(20 - ((body.tick_count ^ body.id.value) & 1));
    } else if (body.kind == EntityKind::enderman && target != contracts::PlayerKey{}) {
        enderman::disengage(m);
        m.enderman.aggressive = true;
    } else if (body.kind == EntityKind::iron_golem) {
        if (m.player_created || target == contracts::PlayerKey{}) return;
        if (m.angry_at != target) {
            auto random = own_random(body);
            m.anger_time = static_cast<std::uint16_t>(400 + random.next_int(381));
            keep_random(body, random);
            m.angry_at = target;
        }
    }
    if (target == contracts::PlayerKey{}) return;
    m.victim = {};
    m.activity.target = target;
    m.activity.unseen = m.activity.search_delay = m.activity.waypoint = 0;
}

// The command has to decide before it announces a hit or credits its
// author. A curled armadillo can accept a fresh hit worth zero.
std::optional<float> hostile_impact(const Entity& body, float amount, bool bypass, bool kill) {
    const auto& c = body.hostile_mob();
    if (!c.health || (c.invulnerable && !bypass) || !std::isfinite(amount) || amount < 0) return {};
    if (!kill && (creaking::bound(body) || body.kind == EntityKind::armor_stand ||
                  (body.kind == EntityKind::warden && body.mob().warden.read().buried()))) return {};
    if (body.kind == EntityKind::wither && !kill &&
        std::get<contracts::WitherData>(body.mob().equipped().profile.data).invulnerable) return {};
    if (!kill && armadillos::curled(body)) amount = std::max(0.f, (amount - 1.f) * .5f);
    if (c.protected_hit() && amount <= c.activity.last_hit) return {};
    return amount;
}

bool wound_hostile_mob(Entity& body, float amount, bool credited, bool bypass, bool armored,
                       bool magical, bool kill, CreatureDefense defense) {
    if (defense.immune) return false;
    const auto impact = hostile_impact(body, amount, bypass, kill);
    if (!impact) return false;
    amount = *impact;
    armored = defense.armor.value_or(armored);
    auto& c = body.hostile_mob();
    if (body.kind == EntityKind::enderman) body.mob().enderman.restored_hurt = 0;
    if (body.fire_mob()) body.mob().edit_airborne().restored_hurt = 0;
    if (body.kind == EntityKind::witch) body.mob().edit_witch().restored_hurt = 0;
    if (body.kind == EntityKind::breeze) body.mob().edit_breeze().restored_hurt = 0;
    if (body.kind == EntityKind::villager) body.edit_resident().restored_hurt = 0;
    if (equipped_kind(body.kind)) body.mob().edit_equipped().restored_hurt = 0;
    if (body.kind == EntityKind::cat) body.mob().edit_cat().restored_hurt = 0;
    auto points = amount - c.activity.last_hit;
    if (!kill && body.kind == EntityKind::wolf) {
        auto& profile = body.mob().edit_equipped().profile;
        contracts::wildlife::as<contracts::wildlife::Wolf>(profile).sitting = false;
        auto& shell = profile.at(contracts::GearSlot::body);
        if (!defense.bypass_wolf && points > 0.f && shell.item == items::wolf_armor) {
            // Absorb the entire accepted difference, even on the hit that breaks the shell.
            // A protected second hit still compares against the raw amount.
            const auto wear = static_cast<int>(std::ceil(std::min<double>(points, INT32_MAX)));
            if (item_wear::apply(shell, wear) && shell.empty()) {
                profile.drop[6] = 0;
                contracts::wildlife::as<contracts::wildlife::Wolf>(profile).shell_broken = true;
            }
            points = 0.f;
        }
    } else if (!kill && body.kind == EntityKind::parrot) {
        contracts::wildlife::as<contracts::wildlife::Parrot>(body.mob().edit_equipped().profile).sitting = false;
    }
    // In both releases ten magic, indirect magic or sonic damage
    // takes 1.5 health. Wither and explosions keep the original dose.
    if (magical && body.kind == EntityKind::witch) points *= .15f;
    if (armored && points > 0.f && equipped_kind(body.kind)) {
        const auto& p = body.mob().equipped().profile;
        float armor = horse_armor(p.at(contracts::GearSlot::body).item);
        if (body.kind == EntityKind::wither) armor += 4.f;
        if (body.kind == EntityKind::shulker && std::get<contracts::ShulkerData>(p.data).covered) armor += 20.f;
        float toughness{};
        for (unsigned i = 2; i < 6; ++i) {
            const auto* piece = equipment::wearable(p.gear[i].item);
            if (piece && piece->wears && piece->slot == static_cast<equipment::Slot>(i)) {
                armor += piece->armor;
                toughness += piece->toughness;
            }
        }
        if (armor > 0.f) points = damage::after_armor(points, armor, toughness, defense.armor_adjustment);
    }
    if (armored && points > 0.f && body.kind == EntityKind::magma_cube)
        points = damage::after_armor(points, std::min(30.f, 3.f * body.mob().slime.size), 0.f, defense.armor_adjustment);
    const auto previous_health = c.health;
    c.health = kill ? 0.f : std::max(0.f, c.health - defense.reduce(body, points));
    if (credited && !kill && body.kind == EntityKind::armadillo) armadillos::startle(body);
    if (!kill && marine::swimmer(body.kind) && body.kind != EntityKind::axolotl)
        marine::attacked(body, previous_health - c.health);
    // A wound can precede the first living turn. Only an untouched
    // summon may still have more health than its rolled maximum.
    if (body.slime_family()) c.health = std::min(c.health, body.mob().slime.maximum());
    if (equine(body.kind)) c.health = std::min(c.health, body.mob().equipped().profile.maximum(ground_species(body.kind)));
    if (body.kind == EntityKind::wither && c.health) {
        auto& state = body.mob().edit_equipped().aim.edit();
        if (!state.break_delay) state.break_delay = 20;
        for (auto& idle : state.idle) idle = static_cast<std::uint8_t>(std::min(255, idle + 3));
    }
    if (!c.health) {
        c.activity = {.arrow_fire = c.activity.arrow_fire};
        c.player_credit = 0;
        if (body.uses_mob_payload()) {
            if (body.kind == EntityKind::enderman) enderman::disengage(body.mob());
            body.mob().victim = {};
            body.mob().wake_ticks = 0;
            if (equipped_kind(body.kind)) body.mob().edit_equipped().aim = {};
            if (body.kind == EntityKind::witch) {
                auto& w = body.mob().edit_witch();
                w.seen = w.remaining = w.next_throw = 0;
                w.drink = WitchDrink::none;
            }
            if (body.kind == EntityKind::cat) {
                auto& cat = body.mob().edit_cat();
                cat.courtship = 0;
                cat.mate = {};
            }
        }
    } else if (credited) c.player_credit = player_credit_ticks;
    if (c.spawn_guard && !c.health) {
        c.spawn_guard = 0;
        return true;
    }
    if (!c.protected_hit()) c.hurt_time = 10;
    note_hostile_hit(c.activity, amount);
    return true;
}

namespace {
bool apply(RuleContext& ctx, const Entity& target, float amount, TraceKind type, std::uint32_t source,
           const Entity* projectile = nullptr, contracts::PlayerKey owner = {}, contracts::Vec3 impact = {},
           BlastImpact blast = {}, const Entity* beam = nullptr) {
    // A refused contact is over: only an impact reports it to its source.
    if (creaking::bound(target))
        return !projectile || (amount > 0 && std::isfinite(amount) && creaking::recoil(ctx,target.id));
    auto body = target;
    const auto& initial = target.hostile_mob();
    const bool guarded = initial.protected_hit();
    const bool player = owner != contracts::PlayerKey{} && ctx.presence_of(owner);
    if (player && protected_helper(target, owner)) return false;
    const bool bypass = initial.invulnerable && creative_arrow(ctx, projectile, owner);
    using contracts::animal_arrow_event::Environment;
    const auto cause = contracts::animal_arrow_event::environment(source);
    const bool stray = projectile && stray_skull(ctx, *projectile, blast);
    const bool armored = projectile ? !magic_impact(*projectile) && !stray && !sonic_impact(*projectile) :
        type == TraceKind::animal_lava_hurt ||
        (type == TraceKind::animal_environment_hurt && cause != Environment::drown &&
         cause != Environment::in_wall && cause != Environment::freeze && cause != Environment::starve);
    if (projectile && target.kind == EntityKind::wither) {
        if (projectile->kind == EntityKind::wither || projectile->undead_effects()) return false;
        if (projectile->kind == EntityKind::wither_skull) {
            const auto* owner_body = ctx.find_fireball_shooter(projectile->fireball().owner);
            if (owner_body && owner_body->kind == EntityKind::wither) return false;
        }
        if (target.mob().health <= 150.f && (projectile->kind == EntityKind::arrow ||
            projectile->kind == EntityKind::trident || projectile->wind_charge())) return false;
        if (projectile->kind == EntityKind::arrow && projectile->arrow().shot && projectile->arrow().shot->mob) {
            const auto* archer = ctx.find_archer(projectile->arrow().shot->mob_owner());
            if (archer && archer->undead_effects()) return false;
        }
        if (projectile->kind == EntityKind::trident && projectile->trident().mob_owner != entity::Uuid{} &&
            ctx.find_drowned(projectile->trident().mob_owner)) return false;
    }
    if (projectile && projectile->kind == EntityKind::arrow && target.kind == EntityKind::shulker &&
        !std::get<contracts::ShulkerData>(target.mob().equipped().profile.data).peek) return false;
    if (projectile && projectile->kind == EntityKind::splash && target.kind == EntityKind::witch &&
        target.uuid != entity::Uuid{} && projectile->splash().mob_owner() == target.uuid) return false;
    const bool magical = projectile ? magic_impact(*projectile) || stray || sonic_impact(*projectile) :
        type == TraceKind::animal_magic_hurt && !(source & contracts::animal_arrow_event::wither);
    const auto defense = projectile ? impact_defense(ctx, target, *projectile, owner, blast) :
                                      contact_defense(ctx.data(), target, type, source);
    // An immune environment contact needs no mutation or drop reservation.
    if (defense.immune) return !projectile;
    if (!wound_hostile_mob(body, amount, player, bypass, armored, magical, false, defense)) return !projectile;
    if (body.kind == EntityKind::armadillo) {
        if (type == TraceKind::animal_lava_hurt || (type == TraceKind::animal_environment_hurt &&
            (cause == Environment::in_fire || cause == Environment::campfire || cause == Environment::hot_floor ||
             cause == Environment::cactus)))
            armadillos::extinguish_alarm(body);
        else if (projectile) armadillos::startle(body);
    }
    auto& c = body.hostile_mob();
    if (player) {
        remember_attacker(body, owner, ctx.bundle());
        if (body.spider_family() && c.health && !c.no_ai) {
            c.activity.target = owner;
            c.activity.victim = {};
            c.activity.unseen = c.activity.search_delay = c.activity.waypoint = 0;
        }
    }
    if (body.kind == EntityKind::axolotl && (player || projectile || type == TraceKind::animal_magic_hurt) &&
        water_at(ctx, entity_box(body)).inside) marine::attacked(body, initial.health - c.health);
    if (body.kind == EntityKind::villager) {
        const auto attacker = projectile && (projectile->uses_mob_payload() || projectile->undead_family()) ?
            contracts::PlayerKey{projectile->uuid.high, projectile->uuid.low} : owner;
        village::attacked(body, attacker);
    } else if (body.uses_mob_payload() && c.health && !c.no_ai) {
        const auto* inv = player ? ctx.peek_player(owner) : nullptr;
        const bool provoked = inv && inv->avatar && ctx.difficulty() && survival_like(inv->avatar->game_mode) &&
                              inv->avatar->dimension == ctx.dimension() && !inv->avatar->living.dead;
        const bool actor = projectile && (projectile->uses_mob_payload() || projectile->kind == EntityKind::creeper ||
            projectile->kind == EntityKind::pufferfish || (projectile->kind == EntityKind::arrow &&
            projectile->arrow().shot && projectile->arrow().shot->mob) ||
            (projectile->kind == EntityKind::trident && projectile->trident().mob_owner != entity::Uuid{}));
        const bool magic = type == TraceKind::animal_magic_hurt && !(source & contracts::animal_arrow_event::wither);
        ground_reaction(body, provoked ? owner : contracts::PlayerKey{}, player || actor || magic);
        if (body.kind == EntityKind::wolf && !player && projectile) {
            const auto from = projectile->kind == EntityKind::arrow && projectile->arrow().shot ?
                projectile->arrow().shot->mob_owner() :
                projectile->kind == EntityKind::trident ? projectile->trident().mob_owner :
                projectile->has_ground_body() || projectile->undead_family() ? projectile->uuid : entity::Uuid{};
            pets::retaliate(body, from);
        }
        if (llama_kind(body.kind) && !player && projectile) {
            const auto cause = projectile->kind == EntityKind::arrow && projectile->arrow().shot ?
                projectile->arrow().shot->mob_owner() :
                projectile->kind == EntityKind::trident ? projectile->trident().mob_owner :
                projectile->directional_projectile() ? projectile->fireball().owner :
                projectile->uses_mob_payload() || projectile->undead_family() ? projectile->uuid : entity::Uuid{};
            mounts::retaliate(body, cause);
        }
        if (body.kind == EntityKind::warden && projectile) {
            const auto attacker = projectile->kind == EntityKind::arrow && projectile->arrow().shot ?
                projectile->arrow().shot->mob_owner() :
                projectile->kind == EntityKind::trident ? projectile->trident().mob_owner :
                projectile->uses_mob_payload() ? projectile->uuid : entity::Uuid{};
            if (attacker != entity::Uuid{}) {
                wardens::provoke(body, attacker, 100);
                if (c.activity.target == contracts::PlayerKey{} && body.mob().victim == entity::Uuid{}) {
                    body.mob().victim = attacker;
                    body.mob().warden.edit().sonic_cooldown = 200;
                }
            }
        } else if (projectile && !player && (!blast.radial || projectile->uses_mob_payload())) {
            targets::provoke(ctx, body, *projectile);
        }
    } else if (projectile && !player && !blast.radial) {
        targets::provoke(ctx, body, *projectile);
    }
    bool archer{}, pierced{};
    if (projectile && !blast.radial && projectile->kind != EntityKind::creeper) {
        const auto v = impact_direction(*projectile, body, !guarded);
        auto& speed = body.velocity;
        const auto scale = 1. - ground_mob_profile(body.kind)->knockback_resistance;
        if (!guarded && scale > 0. && !stray) {
            const auto force = damage::knock({speed.x, speed.y, speed.z}, .4f * scale, v.x, v.z, body.on_ground);
            speed = {force.x, force.y, force.z};
            if (projectile->kind == EntityKind::iron_golem) speed.y += .4 * scale;
        }
        if (projectile->kind == EntityKind::small_fireball && c.activity.arrow_fire < 100) c.activity.arrow_fire = 100;
        if (projectile->kind == EntityKind::arrow) {
            const auto& arrow = projectile->arrow();
            if (!arrow.shot) return false;
            pierced = arrow.shot->piercing();
            archer = arrow.shot->mob && ctx.find_skeleton(arrow.shot->mob_owner());
            if (arrow.fire && !animal::immune_to_fire(body.kind) && c.activity.arrow_fire < 100) c.activity.arrow_fire = 100;
            if (c.health && !arrow.shot->projectile.empty()) {
                LivingState list;
                list.effects = body.animal_effects();
                if (apply_arrow_effects(ctx, list, *projectile)) {
                    if (body.spider_family())
                        std::erase_if(list.effects, [](const auto& effect) { return effect.id == 18; });
                    if (!body.set_splash_effects(std::move(list.effects)))
                        throw std::logic_error("invalid hostile ammunition effects");
                }
            }
            const auto horizontal = std::hypot(v.x, v.z);
            if (arrow.shot->punch && horizontal >= 1e-4 && scale > 0.) {
                const auto boost = .6 * arrow.shot->punch * scale / horizontal;
                speed.x += v.x * boost;
                speed.z += v.z * boost;
                speed.y += .1;
            }
        }
    }
    if (c.activity.arrow_fire) animal::note_ignition(body);
    if (!valid_velocity(body.velocity) || entity_payload_fault(body)) return false;
    std::optional<CreatureDrops> drops;
    if (!c.health && ctx.game_rule("doMobLoot")) {
        const auto* user = player ? ctx.peek_player(owner) : nullptr;
        const auto* held = user && user->avatar && user->avatar->held <= 8 ?
            &user->slots[contracts::hotbar_first + user->avatar->held] : nullptr;
        drops = preview_weapon_drops(ctx, body, player || initial.player_credit, nullptr, archer, held, false);
        if (!drops) return false;
        // A direct return qualifies in 772. The following explosion
        // cannot add another record or qualify by radial damage alone.
        if (ctx.bundle().protocol >= 772 && player && body.kind == EntityKind::ghast &&
            !blast.radial && projectile && projectile->kind == EntityKind::fireball)
            if (!drops->replacement) drops->stacks.at(drops->count++) = {items::music_disc_tears, 1};
        if (!drops->can_emit(ctx)) return false;
    } else if (!c.health && equipped_kind(body.kind)) {
        drops = equipment_drops(body, {}, false, false, ctx.bundle().protocol == 769);
        if (!drops->can_emit(ctx)) return false;
    }
    const auto species = ground_species(body.kind);
    const auto encode = [&](float hp) {
        return body.uses_mob_payload() ? contracts::encode_ground_health(species, hp) : contracts::encode_hostile_health(hp);
    };
    // The target can be the live body that is replaced below.
    const Outcome outcome{amount, initial.health, c.health, guarded};
    const auto before = encode(initial.health);
    const bool fall = type == TraceKind::animal_fall_hurt;
    const auto level = resisted(body, outcome.before, outcome.after) ? resistance_level(body) : 0;
    const auto after = !fall ? encode(c.health) :
        body.uses_mob_payload() ? contracts::encode_ground_fall(species, c.health, c.silent, level,
            body.slime_family() && body.mob().slime.size == 1) :
        body.spider_family() ? contracts::encode_spider_fall(c.health, body.kind == EntityKind::cave_spider,
                                                              c.silent, level) :
                               contracts::encode_creeper_fall(c.health, c.silent, level);
    *ctx.entity(body.id) = body;
    if (!fall) {
        arrow_sound_origin(ctx, body, body.position, outcome, source, projectile);
        if (projectile) record_mob_or_projectile(ctx, body, *projectile, impact, owner, pierced, blast);
        if (beam) ctx.record(TraceKind::mob_melee_source, contracts::block_of(body.position), beam->id.value,
                             body.id.value, contracts::mob_contact::beam);
    }
    ctx.record(type, contracts::block_of(body.position), body.id.value, after, before);
    if ((body.kind == EntityKind::bee || woodland::family(body.kind)) && c.health) {
        const auto from = !projectile ? entity::Uuid{} :
            projectile->kind == EntityKind::arrow && projectile->arrow().shot ? projectile->arrow().shot->mob_owner() :
            projectile->kind == EntityKind::trident ? projectile->trident().mob_owner :
            projectile->has_ground_body() || projectile->undead_family() ? projectile->uuid : entity::Uuid{};
        if (body.kind != EntityKind::bee) {
            if (player) woodland::upset(ctx,*ctx.entity(body.id),owner,true);
            else if (from != entity::Uuid{}) woodland::upset(ctx,*ctx.entity(body.id),{from.high,from.low},false);
        } else if (player) bees::alarm(ctx, body.position, owner, true);
        else if (from != entity::Uuid{}) bees::alarm(ctx, body.position, {from.high,from.low}, false);
    }
    if (player && c.health) {
        if (body.kind == EntityKind::wolf) pets::warn(ctx, body, owner);
        pets::assist(ctx, body, owner);
    }
    if (mounts::rideable(body.kind)) mounts::sync(ctx, *ctx.entity(body.id));
    if (!c.health && player) village::witnesses(ctx, body, owner);
    if (!c.health && player) raids::credit(ctx, body, owner);
    if (c.health && body.kind == EntityKind::shulker)
        shell::hurt(ctx, body.id, projectile && projectile->kind == EntityKind::shulker_bullet);
    if (!c.health) finish_creature_death(ctx, body, body.position, drops ? &*drops : nullptr);
    return true;
}
} // namespace

// An enderman hurt by nobody in particular tries to leave, even while
// protected from the wound itself. Resolve by id because applying the
// hit may have appended the victim's drops.
static void step_aside(RuleContext& ctx, EntityId id) {
    auto* live = ctx.entity(id);
    if (!live || !live->mob().health) return;
    auto random = own_random(*live);
    const bool escape = random.next_int(10) != 0;
    keep_random(*live, random);
    if (escape) (void)enderman::teleport(ctx, id);
}

bool hit_hostile_mob(RuleContext& ctx, const Entity& target, const Entity& projectile,
                 contracts::PlayerKey owner, contracts::Vec3 impact, float amount, BlastImpact blast) {
    if (target.kind == EntityKind::armor_stand)
        return stand::impact(ctx, target, projectile, blast.radial, creative_arrow(ctx, &projectile, owner));
    const auto kind = magic_impact(projectile) ? TraceKind::animal_splash_hurt :
                      target.slime_family() ? TraceKind::slime_projectile_hurt :
                      target.kind == EntityKind::blaze ? TraceKind::blaze_hurt :
                      target.kind == EntityKind::ghast ? TraceKind::ghast_hurt :
                      target.kind == EntityKind::witch ? TraceKind::witch_hurt :
                      equipped_kind(target.kind) ? contracts::strike::equipment_hit(ground_species(target.kind)) :
                      target.kind == EntityKind::villager ? TraceKind::villager_hurt :
                      target.kind == EntityKind::breeze ? TraceKind::breeze_hurt :
                      target.kind == EntityKind::cat ? TraceKind::cat_hurt :
                      target.kind == EntityKind::warden ? TraceKind::warden_projectile_hurt :
                      target.kind == EntityKind::enderman ? TraceKind::enderman_projectile_hurt :
                      target.kind == EntityKind::silverfish ? TraceKind::silverfish_projectile_hurt :
                      target.kind == EntityKind::iron_golem ? TraceKind::iron_golem_projectile_hurt :
                      target.spider_family() ? TraceKind::spider_projectile_hurt : TraceKind::hostile_projectile_hurt;
    const auto id = target.id;
    const bool dodges = target.kind == EntityKind::enderman && target.mob().health && !target.mob().invulnerable &&
        owner == contracts::PlayerKey{} && !blast.initiator.value &&
        (projectile.kind == EntityKind::end_crystal || (blast.radial && projectile.kind != EntityKind::wither &&
         (!projectile.directional_projectile() || !fireball_actor(ctx, projectile.fireball().owner, projectile.position).living())));
    const bool hurt = apply(ctx, target, amount, kind, 0, &projectile, owner, impact, blast);
    if (dodges) step_aside(ctx, id);
    return hurt;
}

void expose_hostile_mob(RuleContext& ctx, EntityId id, TraceKind kind, float amount, std::uint32_t source,
                        const Entity* beam) {
    const auto& actor = *ctx.peek_entity(id);
    const auto& c = actor.hostile_mob();
    if (!c.health || c.invulnerable ||
        (actor.kind == EntityKind::warden && actor.mob().warden.read().buried())) return;
    if (actor.kind == EntityKind::armor_stand) {
        stand::burn(ctx, id, kind, source);
        return;
    }
    const bool tall = actor.kind == EntityKind::enderman;
    if (!(c.protected_hit() && amount <= c.activity.last_hit) && !apply(ctx, actor, amount, kind, source, nullptr, {}, {}, {}, beam))
        throw std::overflow_error("cannot prepare a hostile mob wound");
    // A wet one keeps trying to leave the water, a NoAI mob included.
    if (tall) step_aside(ctx, id);
}
} // namespace circuit::gameplay::detail

// SPDX-License-Identifier: AGPL-3.0-only
#include "effect_commands.hpp"
#include "bees.hpp"
#include "guardians.hpp"
#include "armor_reply.hpp"
#include "animal_melee.hpp"
#include "nether_mobs.hpp"
#include "raiders.hpp"
#include "team_rules.hpp"
#include "regional_difficulty.hpp"
#include "arrow_target.hpp"
#include "splash.hpp"
#include "animal_impact.hpp"
#include "cow_breeding.hpp"
#include "trident_damage.hpp"
#include "firework.hpp"
#include "fireball_actor.hpp"
#include "guided.hpp"
#include "creeper_hit.hpp"
#include "hostile.hpp"
#include "warden_brain.hpp"
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "fish_touch.hpp"
#include "block_ray.hpp"
#include "slime.hpp"
#include "player_internal.hpp"
#include <circuit/gameplay/shifted_shapes.hpp>
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/attributes.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/creature_attributes.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace circuit::gameplay::player {
using contracts::Vec3;
// Shield activation is input for this tick. A change to the hand, the
// selected slot or the body can make an earlier report stale.
std::optional<std::uint8_t> guard_against(RuleContext& ctx, const PlayerInventory& inventory, Vec3 from) {
    const auto slot = ctx.raised_shield(inventory.player);
    const auto& a = *inventory.avatar;
    if (!slot || a.sleeping_at || (*slot != contracts::offhand_slot && *slot != contracts::hotbar_first + a.held))
        return {};
    if (*slot >= inventory.slots.size()) return {};
    const auto& shield = inventory.slots[*slot];
    if (shield.empty() || shield.item != items::shield) return {};
    // A point in the player's own column has no side. 1.21.8 stops what
    // comes from there, 1.21.4 does not.
    if (from.x == a.position.x && from.z == a.position.z)
        return ctx.bundle().rules->id == contracts::portal_rules && ctx.bundle().protocol >= 772 ? slot : std::nullopt;
    const auto yaw = a.yaw * std::numbers::pi / 180;
    const double forward = (from.z - a.position.z) * std::cos(yaw) - (from.x - a.position.x) * std::sin(yaw);
    return forward > 0 ? slot : std::nullopt;
}

void wear_guard(RuleContext& ctx, PlayerInventory& inventory, std::uint8_t slot, float amount) {
    const auto& components = inventory.slots[slot].components;
    if (amount >= 3 && !std::ranges::any_of(components.added(), [](const auto& c) { return c.type == 4; }))
        damage_slot(ctx, inventory, slot, static_cast<int>(std::min(1 + amount, static_cast<float>(contracts::max_held_wear))));
}
} // namespace circuit::gameplay::player

namespace circuit::gameplay::detail {
namespace {
using contracts::PlayerKey;
using contracts::Vec3;
using attributes::Attribute;

bool targetable(const RuleContext& ctx, const PlayerAvatar& a, const Presence& player) {
    return !player.spectator && a.game_mode != 3 && a.dimension == ctx.dimension() &&
           !a.living.dead && a.living.health > 0 && !a.awaiting_credits && a.position == player.position;
}

// The first velocity sent for a stationary target includes one movement
// step. The push from Punch adds to the ordinary hit before that step.
std::optional<Vec3> impact_velocity(const PlayerAvatar& a, Vec3 incident, bool fresh, std::uint8_t punch, double resistance) {
    const double horizontal = std::hypot(incident.x, incident.z);
    const double scale = std::max(0.0, 1.0 - resistance);
    if ((!fresh && !punch) || scale == 0.0 || horizontal < 1e-4) return {};
    damage::Velocity v{0, -0.0784, 0};
    if (fresh) v = damage::knock(v, 0.4f * scale, incident.x, incident.z, a.on_ground);
    if (punch) {
        const auto push = 0.6 * punch * scale / horizontal;
        v.x += incident.x * push;
        v.z += incident.z * push;
        v.y += 0.1;
    }
    const double drag = a.on_ground ? 0.6f * 0.91f : 0.91f;
    return Vec3{v.x * drag, (v.y - 0.08) * 0.98f, v.z * drag};
}

void report(RuleContext& ctx, const Entity& arrow, const PlayerInventory& victim, Vec3 at,
            std::uint64_t flags, std::optional<Vec3> push) {
    const auto& a = *victim.avatar;
    const auto cell = contracts::block_of(a.position);
    const auto angle = arrow_angle(-arrow.velocity.x, -arrow.velocity.z) - a.yaw;
    flags |= static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(angle)) << 32;
    if (push) flags |= contracts::hurt_event::impulse;
    const bool spear = arrow.kind == EntityKind::trident;
    const auto owner = spear ? arrow.trident().owner : arrow.arrow().shot->player_owner();
    record_indirect_source(ctx, arrow, at, owner, !spear && arrow.arrow().shot->piercing());
    const auto harm = spear ? Harm::trident : Harm::arrow;
    ctx.record(TraceKind::player_hurt, cell, victim.player.hi, victim.player.lo, flags | static_cast<std::uint64_t>(harm));
    if (push) ctx.record(TraceKind::player_impulse, cell, contracts::double_bits(push->x),
                         contracts::double_bits(push->y), contracts::double_bits(push->z));
}

void block_projectile(RuleContext& ctx, const Entity& projectile, PlayerInventory& inv,
                      Vec3 impact, std::uint8_t slot, int damage) {
    auto& a = *inv.avatar;
    const auto& components = inv.slots[slot].components;
    if (damage >= 3 && !std::ranges::any_of(components.added(), [](const auto& c) { return c.type == 4; }))
        player::damage_slot(ctx, inv, slot, std::min(damage, contracts::max_held_wear - 1) + 1);
    const bool noticed = living::block(a.living) || ctx.bundle().rules->id != contracts::portal_rules;
    ctx.credit(inv.player, {.trigger = "minecraft:entity_hurt_player", .direct = entity_kind_name(projectile.kind),
                            .damage = projectile.kind == EntityKind::trident ? "minecraft:trident" : "minecraft:arrow",
                            .dealt = static_cast<float>(damage), .taken = 0.f, .blocked = true});
    report(ctx, projectile, inv, impact,
           contracts::hurt_event::blocked | (noticed ? 0 : contracts::hurt_event::unnoticed), {});
}
} // namespace

std::optional<ArrowPlayerHit> first_arrow_player(RuleContext& ctx, const Entity& arrow, double limit) {
    if (ctx.bundle().rules->id != contracts::portal_rules) return {};
    std::optional<PlayerKey> excluded;
    const auto owner = [&](const auto& shot) {
        if (!shot) return false;
        if (!shot->left_owner) excluded = shot->owner;
        return true;
    };
    if (arrow.kind == EntityKind::fishing_bobber) {
        excluded = arrow.fishing().owner;
    } else if (arrow.kind == EntityKind::snowball) {
        if (!owner(arrow.snowball().thrown)) return {};
    } else if (arrow.kind == EntityKind::egg) {
        if (!owner(arrow.egg().thrown)) return {};
    } else if (arrow.kind == EntityKind::splash) {
        if (!owner(arrow.splash().thrown)) return {};
    } else if (arrow.kind == EntityKind::experience_bottle) {
        if (!owner(arrow.experience_bottle().thrown)) return {};
    } else if (arrow.kind == EntityKind::ender_pearl) {
        if (!owner(arrow.ender_pearl().thrown)) return {};
    } else if (arrow.kind == EntityKind::trident) {
        const auto& t = arrow.trident();
        if (!t.left_owner && t.owner != PlayerKey{}) excluded = t.owner;
    } else if (arrow.directional_projectile()) {
        const auto& shot = arrow.fireball();
        if (!shot.left_owner && shot.owner != entity::Uuid{})
            excluded = PlayerKey{shot.owner.high, shot.owner.low};
    } else if (arrow.kind == EntityKind::firework_rocket) {
        if (!arrow.rocket().left_owner) excluded = arrow.rocket().owner;
    } else {
        if (arrow.kind != EntityKind::arrow || !arrow.arrow().shot) return {};
        const auto& shot = *arrow.arrow().shot;
        if (!shot.left_owner && shot.player_owner() != PlayerKey{}) excluded = shot.player_owner();
    }
    std::optional<ArrowPlayerHit> closest;
    const auto margin = arrow_margin(ctx, arrow);
    const auto shooter = arrow.kind == EntityKind::arrow ? arrow.arrow().shot->player_owner() :
                         arrow.kind == EntityKind::trident ? arrow.trident().owner : PlayerKey{};
    for (const auto& p : ctx.presences()) {
        if (p.spectator || excluded == p.player) continue;
        if (shooter != PlayerKey{} && team_rules::protected_player(ctx, shooter, p.player)) continue;
        if (arrow.kind == EntityKind::arrow) {
            const auto& seen = arrow.arrow().shot->pierced_players;
            if (std::ranges::find(seen, p.player) != seen.end()) continue;
        }
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar || !targetable(ctx, *inv->avatar, p)) continue;
        const auto pose = ctx.player_pose(p.player);
        const auto width = inv->avatar->sleeping_at ? 0.2f : 0.6f;
        const auto height = inv->avatar->sleeping_at ? 0.2f : static_cast<float>(player::body({}, pose).max_y);
        const auto fraction = arrow_intersection(arrow, physics::box_at(p.position, width, height), margin);
        if (fraction && *fraction < limit) {
            limit = *fraction;
            closest = ArrowPlayerHit{p.player, limit};
        }
    }
    return closest;
}

static bool apply_arrow_effects(RuleContext& ctx, LivingState& target, const Entity& arrow, const Entity* victim = nullptr) {
    const auto& payload = arrow.arrow();
    const auto stack = payload.shot->effect_item();
    if (stack.empty()) return false;
    if (stack.item == items::spectral_arrow) {
        static const auto glow = effects::id("glowing").value();
        return living::give(target, glow, {0, payload.spectral_duration});
    }
    const auto* data = ctx.data();
    if (!data || !data->arrow_effects_of) return false;
    const auto result = data->arrow_effects_of(stack);
    if (!result || result->effects.empty()) return false;
    for (const auto& [id, level] : result->effects)
        if (!victim || accepts_potion_effect(*victim, id)) living::give(target, id, level);
    return true;
}

void apply_arrow_effects(RuleContext& ctx, Entity& victim, const Entity& arrow) {
    if (arrow.arrow().shot->projectile.empty()) return;
    LivingState list;
    list.effects = victim.animal_effects();
    if (apply_arrow_effects(ctx, list, arrow, &victim) && !victim.set_splash_effects(std::move(list.effects)))
        throw std::logic_error("invalid arrow effects");
}

bool hit_arrow_player(RuleContext& ctx, const Entity& arrow, PlayerKey victim, Vec3 impact, int damage) {
    const auto& shot = arrow.arrow().shot;
    if (!shot || damage <= 0 || ctx.bundle().rules->id != contracts::portal_rules ||
        (!shot->left_owner && shot->player_owner() == victim)) return false;
    const auto presence = ctx.presence_of(victim);
    const auto* current = ctx.peek_player(victim);
    if (!presence || !current || !current->avatar || !targetable(ctx, *current->avatar, *presence) ||
        !survival_like(current->avatar->game_mode)) return false;

    float amount = static_cast<float>(damage);
    std::string_view attacker = shot->player_owner() == PlayerKey{} ? "" : "minecraft:player";
    // A stored UUID can outlive the mob. Only a resident shooter
    // grants the difficulty modifier and a species to enchantments.
    if (shot->mob) {
        if (const auto* actor = ctx.find_archer(shot->mob_owner())) {
            if (!ctx.difficulty()) return false;
            if (ctx.difficulty() == 1) amount = std::min(amount, 1.f + amount * .5f);
            if (ctx.difficulty() == 3) amount *= 1.5f;
            attacker = entity_kind_name(actor->kind);
        }
    }
    auto& inv = ctx.player(victim);
    auto& a = *inv.avatar;
    if (const auto slot = shot->piercing() ? std::nullopt : player::guard_against(ctx, inv, arrow.position)) {
        block_projectile(ctx, arrow, inv, impact, *slot, static_cast<int>(amount));
        return false;
    }
    const auto attributes = player::attributes(inv, ctx.data());
    const auto value = [&](Attribute key) { return attributes::value(attributes[static_cast<unsigned>(key)]); };
    const auto origin = shot->mob && !attacker.empty() ? player::LivingSource::mob(shot->mob_owner()) :
                                                        player::LivingSource::shooter(ctx, shot->player_owner());
    const auto hit = player::hit(ctx, inv, a, Harm::arrow, amount, true, 0., {}, attacker, origin);
    if (!hit.applied) return false;
    // Deflection and immunity return above. Do not grant a potion to
    // the shooter, a dead victim, or another player in the same cell.
    if (!hit.lethal && apply_arrow_effects(ctx, a.living, arrow)) living::finish_tick(a.living);
    if (arrow.arrow().fire > 0 && !hit.lethal) {
        const auto fire = static_cast<std::int32_t>(std::clamp(100 * value(Attribute::burning_time), 0.0, 32767.0));
        a.living.fire_ticks = std::max(a.living.fire_ticks, fire);
    }
    const auto push = impact_velocity(a, arrow.velocity, hit.fresh, shot->punch, value(Attribute::knockback_resistance));
    const auto flags = (hit.fresh ? contracts::hurt_event::fresh : 0) | (hit.lethal ? contracts::hurt_event::killed : 0);
    report(ctx, arrow, inv, impact, flags, push);
    if (hit.lethal) {
        player_death(ctx, victim, a);
        ctx.remove_dead_player(victim);
    }
    return true;
}

bool hit_trident_player(RuleContext& ctx, PlayerKey victim, const Entity& spear, Vec3 impact) {
    if (spear.kind != EntityKind::trident || !spear.matches_kind() || !spear.id.value ||
        !contracts::within_border(impact) || ctx.bundle().rules->id != contracts::portal_rules) return false;
    const auto& shot = spear.trident();
    if (!shot.left_owner && shot.owner == victim) return false;
    const auto presence = ctx.presence_of(victim);
    const auto* current = ctx.peek_player(victim);
    if (!presence || !current || !current->avatar || !targetable(ctx, *current->avatar, *presence) ||
        !survival_like(current->avatar->game_mode)) return false;

    // Unresolved throwers do not scale damage with world difficulty.
    const bool drowned = ctx.find_drowned(shot.mob_owner) != nullptr;
    if (drowned && !ctx.difficulty()) return false;
    const auto amount = !drowned ? 8 : ctx.difficulty() == 1 ? 5 : ctx.difficulty() == 3 ? 12 : 8;
    auto& inv = ctx.player(victim);
    auto& a = *inv.avatar;
    if (const auto slot = player::guard_against(ctx, inv, spear.position)) {
        block_projectile(ctx, spear, inv, impact, *slot, amount);
        return false;
    }
    const auto attributes = player::attributes(inv, ctx.data());
    const auto resistance = attributes::value(attributes[static_cast<unsigned>(Attribute::knockback_resistance)]);
    const auto shooter = drowned ? "minecraft:drowned" :
                         (shot.owner != PlayerKey{} && ctx.presence_of(shot.owner)) ? "minecraft:player" : "";
    const auto origin = drowned ? player::LivingSource::mob(shot.mob_owner) :
                        shot.owner != PlayerKey{} && *shooter ? player::LivingSource::player(shot.owner) : player::LivingSource{};
    const auto hit = player::hit(ctx, inv, a, Harm::trident, static_cast<float>(amount), true, 0., {}, shooter, origin);
    if (!hit.applied) return false;
    const auto push = impact_velocity(a, spear.velocity, hit.fresh, 0, resistance);
    const auto flags = (hit.fresh ? contracts::hurt_event::fresh : 0) | (hit.lethal ? contracts::hurt_event::killed : 0);
    report(ctx, spear, inv, impact, flags, push);
    if (hit.lethal) {
        player_death(ctx, victim, a);
        ctx.remove_dead_player(victim);
    }
    return true;
}

static player::LivingSource caster(RuleContext& ctx, FireballActor owner) {
    if (owner.mob.value) {
        if (const auto* actor = ctx.peek_entity(owner.mob))
            return player::LivingSource::mob(actor->uuid, entity_kind_name(actor->kind));
        return {};
    }
    return player::LivingSource::shooter(ctx, owner.player);
}

void hit_player_blast(RuleContext& ctx, PlayerInventory& inv, const Entity& source, float amount, Vec3 push,
                      contracts::PlayerKey owner, EntityId initiator) {
    auto& a = *inv.avatar;
    if (!survival_like(a.game_mode) || a.living.dead || a.awaiting_credits || a.dimension != ctx.dimension()) return;
    const auto cell = contracts::block_of(a.position);
    const bool crystal = source.kind == EntityKind::end_crystal;
    const bool ball = source.kind == EntityKind::fireball || source.kind == EntityKind::wither_skull;
    const auto actor_id = ball ? fireball_actor(ctx, source.fireball().owner, source.position) : FireballActor{};
    const bool tnt = source.kind == EntityKind::primed_tnt, cart = tnt || source.kind == EntityKind::minecart;
    const auto harm = ((crystal || (cart && !initiator.value)) && owner == contracts::PlayerKey{}) ||
                      (ball && !actor_id.living()) ?
                       Harm::explosion : Harm::player_explosion;
    std::uint64_t flags = static_cast<unsigned>(harm);
    const auto ground = a.on_ground;
    const auto box = player::body(a.position, ctx.player_pose(inv.player));
    const auto sink = a.vertical_motion != 0 ? a.vertical_motion : -.08 * .98f;
    damage::Velocity motion{0., sink, 0.};
    if (const auto slot = player::guard_against(ctx, inv, source.position)) {
        const auto attrs = player::attributes(inv, ctx.data());
        const auto resistance = attributes::value(attrs[static_cast<unsigned>(Attribute::knockback_resistance)]);
        motion = damage::knock(motion, .5 * std::max(0., 1. - resistance),
                               source.position.x - a.position.x, source.position.z - a.position.z, ground);
        const auto& parts = inv.slots[*slot].components;
        if (amount >= 3 && !std::ranges::any_of(parts.added(), [](const auto& c) { return c.type == 4; }))
            player::damage_slot(ctx, inv, *slot, static_cast<int>(amount) + 1);
        if (!living::block(a.living) && ctx.bundle().rules->id == contracts::portal_rules) flags |= contracts::hurt_event::unnoticed;
        flags |= contracts::hurt_event::blocked;
    } else {
        auto actor = ball ? caster(ctx, actor_id) : (crystal || cart) ? player::LivingSource::shooter(ctx, owner) :
                                     player::LivingSource::mob(source.uuid, entity_kind_name(source.kind));
        if (cart && initiator.value) {
            if (const auto* entity = ctx.peek_entity(initiator)) {
                actor.kind = entity_kind_name(entity->kind);
                if (animal::accepts_arrow(*entity)) actor.id = entity->uuid;
            }
        }
        const auto hit = player::hit(ctx, inv, a, harm, amount, true, 0., {},
                                     ball ? entity_kind_name(source.kind) : crystal ? "minecraft:end_crystal" :
                                     tnt ? "minecraft:tnt" : cart ? "minecraft:tnt_minecart" : "", actor);
        if (!hit.applied || (!hit.fresh && !hit.lethal)) return;
        if (hit.fresh) flags |= contracts::hurt_event::fresh;
        if (hit.lethal) flags |= contracts::hurt_event::killed;
    }
    // The blast packet carries the original radial impulse. Trackers
    // additionally see the first movement step after a hit or block.
    if (flags & (contracts::hurt_event::blocked | contracts::hurt_event::fresh))
        flags |= contracts::hurt_event::impulse;
    record_blast_source(ctx, source, contracts::block_of(source.position), owner, initiator);
    ctx.record(TraceKind::player_hurt, cell, inv.player.hi, inv.player.lo, flags);
    if (flags & contracts::hurt_event::impulse) {
        const double drag = ground ? .6f * .91f : .91f;
        auto y = motion.y + push.y;
        if (y < 0.) {
            const physics::ShapeAt shapes = [&](BlockPos block) {
                if (!ctx.world().contains_y(block.y) || !contracts::within_border(block)) return std::span<const registry::Box>{};
                return physics::collision_boxes(ctx.block(block), block, ctx.bundle());
            };
            if (ground || physics::collide(box, {0., y, 0.}, shapes).y != y) y = 0.;
        }
        const auto vertical = (y - .08) * .98f;
        ctx.record(TraceKind::player_impulse, cell, contracts::double_bits((motion.x + push.x) * drag),
                   contracts::double_bits(vertical), contracts::double_bits((motion.z + push.z) * drag));
    }
    if (a.living.dead) {
        const auto key = inv.player;
        player_death(ctx, key, a);
        ctx.remove_dead_player(key);
    }
}

static void incendiary_hit(RuleContext& ctx, PlayerKey victim, const Entity& source, float amount, Vec3 at,
                            FireballActor owner, Harm harm) {
    const auto presence = ctx.presence_of(victim);
    const auto* current = ctx.peek_player(victim);
    if (!presence || !current || !current->avatar || !targetable(ctx, *current->avatar, *presence) ||
        !survival_like(current->avatar->game_mode)) return;
    auto& inv = ctx.player(victim);
    auto& a = *inv.avatar;
    const bool rocket = harm == Harm::fireworks;
    const auto cell = contracts::block_of(a.position);
    const auto incident = rocket ? Vec3{a.position.x - at.x, 0, a.position.z - at.z} : source.velocity;
    const auto angle = arrow_angle(-incident.x, -incident.z) - a.yaw;
    std::uint64_t flags = static_cast<unsigned>(harm);
    std::optional<Vec3> push;
    if (const auto slot = player::guard_against(ctx, inv, at)) {
        const auto& parts = inv.slots[*slot].components;
        if (amount >= 3 && !std::ranges::any_of(parts.added(), [](const auto& c) { return c.type == 4; }))
            player::damage_slot(ctx, inv, *slot, std::min(static_cast<int>(amount) + 1, static_cast<int>(contracts::max_held_wear)));
        if (!living::block(a.living) && ctx.bundle().rules->id == contracts::portal_rules) flags |= contracts::hurt_event::unnoticed;
        flags |= contracts::hurt_event::blocked;
    } else {
        const auto attrs = player::attributes(inv, ctx.data());
        const auto resistance = attributes::value(attrs[static_cast<unsigned>(Attribute::knockback_resistance)]);
        if (amount == 0) {
            // Exactly five blocks away the explosion still registers contact.
            if (a.living.hurt_cooldown > 10) return;
            a.living.hurt_cooldown = 20;
            a.living.last_hurt = 0;
            flags |= contracts::hurt_event::fresh;
        } else {
            const auto type = rocket ? std::string_view{} : entity_kind_name(source.kind);
            const auto hit = player::hit(ctx, inv, a, harm, amount, true, 0., {}, type, caster(ctx, owner));
            if (!hit.applied) return;
            if (source.kind == EntityKind::wither_skull || source.kind == EntityKind::shulker_bullet) {
                const bool skull = source.kind == EntityKind::wither_skull;
                if (!hit.lethal) guided::affect(a.living, skull, ctx.difficulty());
                else if (skull) guided::reward(ctx, owner.mob);
            }
            if (source.kind == EntityKind::small_fireball && !hit.lethal) {
                const auto duration = attributes::value(attrs[static_cast<unsigned>(Attribute::burning_time)]);
                const auto fire = static_cast<std::int32_t>(std::clamp(100 * duration, 0., 32767.));
                a.living.fire_ticks = std::max(a.living.fire_ticks, fire);
            }
            if (hit.fresh) flags |= contracts::hurt_event::fresh;
            if (hit.lethal) flags |= contracts::hurt_event::killed;
        }
        // A skull without a living shooter deals pure magic on contact.
        // Only the explosion that follows can push the target.
        if (harm != Harm::magic)
            push = impact_velocity(a, incident, flags & contracts::hurt_event::fresh, 0, resistance);
        if (push) flags |= contracts::hurt_event::impulse;
    }
    flags |= static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(angle)) << 32;
    if (rocket)
        ctx.record(TraceKind::firework_damage_source, contracts::block_of(at), owner.player.hi, owner.player.lo, source.id.value);
    else record_fireball_source(ctx, source, at);
    ctx.record(TraceKind::player_hurt, cell, victim.hi, victim.lo, flags);
    if (push) ctx.record(TraceKind::player_impulse, cell, contracts::double_bits(push->x),
                         contracts::double_bits(push->y), contracts::double_bits(push->z));
    if (a.living.dead) {
        player_death(ctx, victim, a);
        ctx.remove_dead_player(victim);
    }
}

void hit_player_firework(RuleContext& ctx, PlayerKey victim, const Entity& rocket, float amount) {
    incendiary_hit(ctx, victim, rocket, amount, rocket.position, {rocket.rocket().owner, {}}, Harm::fireworks);
}

void direct_fireball_hit(RuleContext& ctx, const Entity& source, PlayerKey target, Vec3 at, FireballActor owner) {
    if (source.kind == EntityKind::wither_skull || source.kind == EntityKind::shulker_bullet) {
        const bool skull = source.kind == EntityKind::wither_skull;
        float damage = skull ? (owner.living() ? 8.f : 5.f) : 4.f;
        if (owner.mob.value) {
            if (!ctx.difficulty()) return;
            if (ctx.difficulty() == 1) damage = std::min(damage, 1.f + damage * .5f);
            if (ctx.difficulty() == 3) damage *= 1.5f;
        }
        incendiary_hit(ctx, target, source, damage, at, owner,
            skull ? (owner.living() ? Harm::wither_skull : Harm::magic) : Harm::mob_projectile);
        return;
    }
    if (source.kind == EntityKind::llama_spit) {
        if (!owner.living() || (owner.mob.value && !ctx.difficulty())) return;
        const float damage = owner.mob.value && ctx.difficulty() == 3 ? 1.5f : 1.f;
        incendiary_hit(ctx, target, source, damage, at, owner, Harm::spit);
        return;
    }
    if (source.wind_charge()) {
        incendiary_hit(ctx, target, source, 1.f, at, owner, Harm::wind_charge);
        return;
    }
    float amount = source.kind == EntityKind::small_fireball ? 5.f : 6.f;
    if (owner.mob.value) {
        if (!ctx.difficulty()) return;
        if (ctx.difficulty() == 1) amount = std::min(amount, 1.f + amount * .5f);
        if (ctx.difficulty() == 3) amount *= 1.5f;
    }
    const auto harm = owner.living() ? Harm::fireball : Harm::unattributed_fireball;
    incendiary_hit(ctx, target, source, amount, at, owner, harm);
}

void touch_pufferfish(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& a, player::Stance pose) {
    if (!ctx.difficulty() || a.living.dead || !survival_like(a.game_mode) || a.awaiting_credits ||
        ctx.bundle().rules->id != contracts::portal_rules) return;
    // Widen the original float dimensions only after choosing the pose.
    // This matters at 1.545 blocks for a half-inflated fish.
    const auto height = static_cast<float>(player::body({}, pose).max_y);
    const auto body = physics::box_at(a.position, .6f, height);
    const auto area = body.inflate(1., .5, 1.);
    for (auto id : entities_intersecting(ctx, area)) {
        const auto* actor = ctx.peek_entity(id);
        if (!actor) continue;
        const bool slime = actor->slime_family();
        const auto origin = actor->position;
        if (slime) {
            if (!actor->mob().health || actor->mob().no_ai || !slime_damage(*actor) ||
                !entity_box(*actor).inflate(melee_reach_padding, 0., melee_reach_padding).intersects(body)) continue;
            const Vec3 eyes{origin.x, origin.y + ground_body(*actor).eyes, origin.z};
            const Vec3 player_eyes{a.position.x, a.position.y + player::tall(pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f, pose),
                                   a.position.z};
            if (first_block(ctx, eyes, player_eyes, RayPurpose::item)) continue;
        } else if (actor->kind != EntityKind::pufferfish || !actor->fish().health || !actor->fish().puff) continue;
        const auto puff = slime ? 0 : actor->fish().puff;
        const bool silent = slime ? actor->mob().silent : actor->fish().silent;
        const bool magma = actor->kind == EntityKind::magma_cube;
        float amount = slime ? melee_strength(ctx, *actor, static_cast<float>(slime_damage(*actor))) : 1.f + puff;
        if (!(amount > 0.f)) continue;
        if (ctx.difficulty() == 1) amount = std::min(amount, 1.f + amount * .5f);
        if (ctx.difficulty() == 3) amount *= 1.5f;
        const auto shield = player::guard_against(ctx, inv, origin);
        std::uint64_t flags = static_cast<unsigned>(Harm::mob_attack);
        if (shield) {
            const auto& components = inv.slots[*shield].components;
            if (amount >= 3 && !std::ranges::any_of(components.added(), [](const auto& c) { return c.type == 4; }))
                player::damage_slot(ctx, inv, *shield, static_cast<int>(amount) + 1);
            if (!living::block(a.living) && ctx.bundle().rules->id == contracts::portal_rules) flags |= contracts::hurt_event::unnoticed;
            flags |= contracts::hurt_event::blocked;
        } else {
            const auto type = slime ? entity_kind_name(actor->kind) : "minecraft:pufferfish";
            const auto hit = player::hit(ctx, inv, a, Harm::mob_attack, amount, true, 0., {}, type,
                                         player::LivingSource::mob(actor->uuid, type));
            if (!hit.applied) continue;
            if (hit.fresh) flags |= contracts::hurt_event::fresh;
            if (hit.lethal) flags |= contracts::hurt_event::killed;
        }
        const double dx = a.position.x - origin.x, dz = a.position.z - origin.z;
        const auto angle = arrow_angle(-dx, -dz) - a.yaw;
        flags |= static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(angle)) << 32;
        const auto cell = contracts::block_of(a.position);
        std::optional<damage::Velocity> push;
        if ((flags & contracts::hurt_event::fresh) && std::hypot(dx, dz) >= 1.e-4) {
            const auto attrs = player::attributes(inv, ctx.data());
            const auto resistance = attributes::value(attrs[static_cast<unsigned>(Attribute::knockback_resistance)]);
            if (resistance < 1.) {
                // Contact follows player travel. The impulse therefore
                // reaches the observer before another step of friction.
                const double sink = a.vertical_motion != 0 ? a.vertical_motion :
                                    water_at(ctx, body).inside ? -.005 : -.08 * .98f;
                push = damage::knock({0., sink, 0.}, .4f * (1. - resistance), dx, dz, a.on_ground);
                flags |= contracts::hurt_event::impulse;
            }
        }
        if (slime) ctx.record(TraceKind::slime_attack, contracts::block_of(origin), id.value, magma, 0);
        else ctx.record(TraceKind::pufferfish_sting, contracts::block_of(origin), id.value, inv.player.hi, inv.player.lo);
        ctx.record(TraceKind::player_hurt, cell, inv.player.hi, inv.player.lo, flags);
        if (push) ctx.record(TraceKind::player_impulse, cell, contracts::double_bits(push->x),
                             contracts::double_bits(push->y), contracts::double_bits(push->z));
        if (slime) {
            if (!silent && !shield) slime_sound(ctx, *ctx.entity(id), contracts::slime_sound::Action::attack, origin);
            if (a.living.dead) return;
            continue;
        }
        if (a.living.dead) return;
        if (shield) continue;
        const auto added = !living::amplifier(a.living, 18);
        const bool updated = living::give(a.living, 18, {0, 60 * puff});
        const auto effect = std::ranges::find(a.living.effects, 18, &effects::Effect::id);
        if (effect == a.living.effects.end()) continue;
        // A longer or stronger existing poison can remain on top.
        const auto& top = effect->levels.front();
        const auto bits = contracts::splash_effect::pack(18, top.amplifier, top.duration,
                                                         top.ambient, top.particles, top.icon, added);
        ctx.record(TraceKind::pufferfish_poison, cell, inv.player.hi, inv.player.lo,
                   bits | (silent ? contracts::pufferfish_poison::silent : 0) |
                   (updated ? 0 : contracts::pufferfish_poison::unchanged));
    }
}

float melee_strength(RuleContext& ctx, const Entity& attacker, float amount) {
    // Apply active modifiers before difficulty and respect the zero floor.
    if (!attacker.animal_effects().empty()) {
        constexpr auto attack = Attribute::attack_damage;
        attributes::Instance strike{attack, {{"base_attack_damage", amount - attributes::base(attack),
                                             attributes::Operation::add_value}}, {}};
        for (const auto& effect : attacker.animal_effects()) {
            const auto entry = attributes::effect_modifier(effect.id, effect.levels.front().amplifier);
            if (entry && entry->attribute == attack) strike.modifiers.push_back(entry->modifier);
        }
        amount = static_cast<float>(attributes::value(strike));
    }
    if ((attacker.kind != EntityKind::iron_golem && !nether::boar(attacker.kind)) || amount < 1.f) return amount;
    // Roll before scaling the hit for the player's difficulty. A guard
    // starts at 15, giving the observed 7.5, 8.5, ... 21.5 on Normal.
    auto random = own_random(attacker);
    amount = .5f * amount + random.next_int(static_cast<int>(amount));
    keep_random(*ctx.entity(attacker.id), random);
    return amount;
}

static void strike_player(RuleContext& ctx, const Entity& attacker, PlayerKey victim, float amount,
                          std::optional<Vec3> beam, bool roar = false, Harm damage_kind = Harm::mob_attack, bool armor = false) {
    const auto presence = ctx.presence_of(victim);
    const auto* current = ctx.peek_player(victim);
    if (!presence || !current || !current->avatar || !targetable(ctx, *current->avatar, *presence) ||
        !survival_like(current->avatar->game_mode) || !ctx.difficulty()) return;
    const bool warden = !armor && attacker.kind == EntityKind::warden;
    const auto harm = beam ? Harm::sonic_boom : damage_kind;
    const auto event = armor ? TraceKind::armor_thorns :
                       harm == Harm::thorns ? TraceKind::guardian_thorns :
                       harm == Harm::guardian_ray ? TraceKind::guardian_ray :
                       guardians::aquatic(attacker.kind) ? TraceKind::guardian_attack :
                       attacker.kind == EntityKind::goat ? TraceKind::goat_attack :
                       attacker.kind == EntityKind::fox ? TraceKind::fox_attack :
                       attacker.kind == EntityKind::rabbit ? TraceKind::rabbit_attack :
                       attacker.kind == EntityKind::panda ? TraceKind::panda_attack :
                       attacker.kind == EntityKind::polar_bear ? TraceKind::bear_attack :
                       attacker.kind == EntityKind::bee ? TraceKind::bee_attack :
                       attacker.kind == EntityKind::wolf ? TraceKind::wolf_attack :
                       attacker.kind == EntityKind::phantom ? TraceKind::phantom_attack :
                       attacker.kind == EntityKind::creaking ? TraceKind::creaking_swing :
                       beam ? TraceKind::warden_sonic :
                       roar ? TraceKind::ravager_wave :
                       warden ? TraceKind::warden_attack :
                       attacker.kind == EntityKind::ender_dragon ? TraceKind::dragon_attack :
                       attacker.kind == EntityKind::iron_golem ? TraceKind::iron_golem_attack :
                       attacker.kind == EntityKind::blaze ? TraceKind::blaze_attack :
                       attacker.kind == EntityKind::enderman ? TraceKind::enderman_attack :
                       nether::fighter(attacker.kind) ? nether::attack(attacker.kind) :
                       raid_actor(attacker.kind) ? raiders::swing(*ctx.entity(attacker.id)) :
                       attacker.kind == EntityKind::silverfish ? TraceKind::silverfish_attack :
                       attacker.spider_family() ? TraceKind::spider_attack :
                       attacker.undead_family() ? TraceKind::hostile_attack : TraceKind::endermite_attack;
    const bool sting = !armor && attacker.kind == EntityKind::bee;
    const bool venomous = sting || (!armor && attacker.kind == EntityKind::cave_spider);
    const bool hungry = !armor && attacker.kind == EntityKind::husk && !attacker.undead().loadout.get().equipment[0].count;
    const bool withering = !armor && attacker.kind == EntityKind::wither_skeleton;
    const auto attacker_id = attacker.id;
    const auto origin = contracts::block_of(attacker.position);
    const bool lift = !armor && attacker.kind == EntityKind::iron_golem;
    const bool armed = !beam && !roar && harm == Harm::mob_attack;
    auto weapon = armed ? animal::mob_bonus(ctx.data(), attacker, "minecraft:player") : animal::WeaponBonus{};
    // Kinds that always push harder have their own rules below.
    constexpr auto force = contracts::AttributeKey::attack_knockback;
    if (armed && attacker.saved_attributes().find(force) && own_attribute(attacker, force, ctx.bundle().protocol).value_or(0.) == 0.)
        weapon.knockback += static_cast<float>(attacker.attribute(force, 0.));
    const auto bearing = weapon.knockback > 0 ? (attacker.undead_family() ? attacker.undead().yaw :
                                                 attacker.hostile_mob().yaw) * std::numbers::pi / 180. : 0.;
    if (armed) amount = weapon.extra(melee_strength(ctx, attacker, amount));
    if (!amount) {
        ctx.record(event, contracts::block_of(attacker.position), attacker.id.value, 0, 0);
        return;
    }
    if (ctx.difficulty() == 1) amount = std::min(amount, 1.f + amount * .5f);
    if (ctx.difficulty() == 3) amount *= 1.5f;
    auto& inv = ctx.player(victim);
    auto& a = *inv.avatar;
    const auto attrs = player::attributes(inv, ctx.data());
    const double scale = std::max(0., 1. - attributes::value(attrs[static_cast<unsigned>(Attribute::knockback_resistance)]));
    const double dx = a.position.x - attacker.position.x;
    const double dz = a.position.z - attacker.position.z;
    std::uint64_t flags = static_cast<unsigned>(harm);
    damage::Velocity motion{0, -.08 * .98f, 0};
    bool push{};
    if (const auto slot = beam ? std::nullopt : player::guard_against(ctx, inv, attacker.position)) {
        const auto& components = inv.slots[*slot].components;
        if (amount >= 3 && !std::ranges::any_of(components.added(), [](const auto& c) { return c.type == 4; }))
            player::damage_slot(ctx, inv, *slot, static_cast<int>(amount) + 1);
        if (!living::block(a.living) && ctx.bundle().rules->id == contracts::portal_rules) flags |= contracts::hurt_event::unnoticed;
        flags |= contracts::hurt_event::blocked;
        const auto* weapon = attacker.kind == EntityKind::vindicator ?
            items::info(attacker.mob().equipped().profile.gear[0].item) : nullptr;
        if (warden || (!armor && weapon && weapon->name.ends_with("_axe"))) ctx.disable_guard(victim);
        // Both observers measured the two opposing knocks in the guard's
        // movement. The attacking endermite received no counter-impulse.
        motion = damage::knock(motion, .5 * scale, -dx, -dz, a.on_ground);
        push = !warden;
        if (!armor && attacker.kind == EntityKind::ravager && !roar && raiders::block(ctx, *ctx.entity(attacker_id)))
            push = false;
    } else {
        auto cause = player::LivingSource::mob(attacker.uuid, entity_kind_name(attacker.kind));
        cause.armor_adjustment = weapon.armor_adjustment;
        const auto hit = player::hit(ctx, inv, a, harm, amount, true, 0., {}, {}, cause);
        if (!hit.applied) return;
        if (hit.fresh) flags |= contracts::hurt_event::fresh;
        if (hit.lethal) flags |= contracts::hurt_event::killed;
        push = hit.fresh || weapon.knockback > 0.f;
        if (weapon.ignite > 0.f && !hit.lethal) {
            const auto burning = attributes::value(attrs[static_cast<unsigned>(Attribute::burning_time)]);
            a.living.fire_ticks = std::min(32767, damage::ignite(a.living.fire_ticks, weapon.ignite, burning));
        }
    }
    push = push && scale > 0 && (beam || std::hypot(dx, dz) >= 1e-4);
    if (push) flags |= contracts::hurt_event::impulse;
    const auto angle = arrow_angle(-dx, -dz) - a.yaw;
    flags |= static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(angle)) << 32;
    const auto cell = contracts::block_of(a.position);
    ctx.record(event, origin, attacker_id.value, victim.hi, victim.lo);
    ctx.record(TraceKind::player_hurt, cell, victim.hi, victim.lo, flags);
    if (push) {
        if (flags & (contracts::hurt_event::fresh | contracts::hurt_event::blocked))
            motion = damage::knock(motion, .4f * scale, dx, dz, a.on_ground);
        if (weapon.knockback > 0 && !(flags & contracts::hurt_event::blocked))
            motion = damage::knock(motion, .5 * weapon.knockback * scale, -std::sin(bearing), std::cos(bearing), a.on_ground);
        if (beam) {
            // The pressure wave is added to the normal hurt motion. In
            // particular it does not halve the earlier velocity again.
            motion.x += 2.5 * scale * beam->x;
            motion.y += .5 * scale * beam->y;
            motion.z += 2.5 * scale * beam->z;
        } else if (warden) {
            motion = damage::knock(motion, .75 * scale, dx, dz, a.on_ground);
        } else if (attacker.kind == EntityKind::ender_dragon && amount <=
                   (ctx.difficulty() == 3 ? 7.5f : ctx.difficulty() == 1 ? 3.5f : 5.f)) {
            const double force = 4. * scale / std::max(.1, dx*dx + dz*dz);
            motion.x += dx * force;
            motion.z += dz * force;
            motion.y += .2 * scale;
        }
        if (roar || (!armor && attacker.kind == EntityKind::ravager && (flags & contracts::hurt_event::blocked))) {
            const auto extra = raiders::toss(attacker.position, a.position);
            motion.x += extra.x;
            motion.y += extra.y;
            motion.z += extra.z;
        }
        if (event == TraceKind::goat_attack) {
            const auto force = attacker.mob().equipped().profile.young() ? .875 : 1.75;
            const auto block = flags & contracts::hurt_event::blocked ? .5 : 1.;
            motion = damage::knock(motion,force * scale * block,dx,dz,a.on_ground);
        }
        if (event == TraceKind::hoglin_attack || event == TraceKind::zoglin_attack) {
            const auto impulse = nether::toss(ctx, attacker_id, dx, dz, 1. - scale);
            motion.x += impulse.x;
            motion.y += impulse.y;
            motion.z += impulse.z;
        }
        if (lift && !(flags & contracts::hurt_event::blocked)) motion.y += .4 * scale;
        const double drag = a.on_ground ? .6f * .91f : .91f;
        ctx.record(TraceKind::player_impulse, cell, contracts::double_bits(motion.x * drag),
                   contracts::double_bits((motion.y - .08) * .98f), contracts::double_bits(motion.z * drag));
    }
    if (sting && !(flags & contracts::hurt_event::blocked)) bees::sting(ctx, attacker_id);
    if (armed && !(flags & contracts::hurt_event::blocked)) {
        armor_reply::on_player(ctx, inv, attacker_id);
        if (const auto* body = ctx.peek_entity(attacker_id))
            effect_commands::after_attack(ctx, effect_commands::Actor{*body}, effect_commands::Actor{inv}, "minecraft:mob_attack");
    }
    if (a.living.dead) {
        player_death(ctx, victim, a);
        ctx.remove_dead_player(victim);
    } else if ((hungry || withering || (venomous && ctx.difficulty() >= 2)) &&
               !(flags & contracts::hurt_event::blocked)) {
        const std::uint8_t id = hungry ? 16 : withering ? 19 : 18;
        const int duration = hungry ? 140 * static_cast<int>(regional_difficulty(
            ctx.difficulty(), ctx.sky().day_time, ctx.inhabited_time(contracts::chunk_of(origin)))) :
            withering ? 200 : sting ? (ctx.difficulty() == 3 ? 360 : 200) : ctx.difficulty() == 3 ? 300 : 140;
        const auto kind = sting ? TraceKind::player_splash_effect :
                          venomous ? TraceKind::spider_poison : TraceKind::undead_affliction;
        const auto added = !living::amplifier(a.living, id);
        if (duration == 0) {
            // On a fresh easy world the owner sees both addition and removal
            // in this turn. Do not replace a longer existing effect.
            if (added) ctx.record(kind, cell, victim.hi, victim.lo,
                                  contracts::splash_effect::pack(id, 0, 0, false, true, true, true));
            return;
        }
        if (!living::give(a.living, id, {0, duration})) return;
        const auto effect = std::ranges::find(a.living.effects, id, &effects::Effect::id);
        if (effect == a.living.effects.end()) return;
        const auto& top = effect->levels.front();
        // give() reports visible changes, including a refresh of the
        // previous top level's display flags. Preserve that exact level.
        ctx.record(kind, cell, victim.hi, victim.lo,
                   contracts::splash_effect::pack(id, top.amplifier, top.duration,
                                                  top.ambient, top.particles, top.icon, added));
    }
}

void armor_reply::damage(RuleContext& ctx, const Entity& actor, PlayerKey victim, float amount) {
    strike_player(ctx, actor, victim, amount, {}, false, Harm::thorns, true);
}

void guardians::fire(RuleContext& ctx, const Entity& actor, PlayerKey victim, float damage, Harm kind) {
    strike_player(ctx, actor, victim, damage, {}, false, kind);
}

void raiders::wave(RuleContext& ctx, const Entity& actor, PlayerKey victim) {
    strike_player(ctx, actor, victim, 6.f, {}, true);
}

void hostile_swing(RuleContext& ctx, const Entity& attacker, PlayerKey victim, float amount) {
    strike_player(ctx, attacker, victim, amount, {});
}

void wardens::blast_player(RuleContext& ctx, const Entity& actor, PlayerKey victim, Vec3 unit) {
    strike_player(ctx, actor, victim, 10.f, unit);
}
} // namespace circuit::gameplay::detail

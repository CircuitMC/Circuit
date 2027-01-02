// SPDX-License-Identifier: AGPL-3.0-only
#include "effect_commands.hpp"
#include "creaking.hpp"
#include "guided.hpp"
#include "stand.hpp"
#include "team_rules.hpp"
#include <circuit/contracts/game_mode.hpp>
#include "internal.hpp"
#include "wall_mount.hpp"
#include "statistics.hpp"
#include "animal_melee.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include "mace.hpp"
#include "trident_use.hpp"
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/fireball_direction.hpp>
#include "player_internal.hpp"
#include "sensor.hpp"
#include "creeper_hit.hpp"
#include "cart.hpp"
#include "dragon_parts.hpp"
#include "dragon_hit.hpp"
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay {
namespace {
using namespace contracts;
using attributes::Attribute;
using enchantments::Effects;
using enchantments::Party;

double value(const player::Attributes& attrs, Attribute a) {
    return attributes::value(attrs[static_cast<unsigned>(a)]);
}

bool in_reach(const PlayerAvatar& actor, const PlayerAvatar& victim, double range) {
    const auto box = player::body(victim.position, player::stance(victim));
    auto eye = actor.position;
    eye.y += player::tall(1.62, player::stance(actor));
    const auto dx = eye.x - std::clamp(eye.x, box.min_x, box.max_x);
    const auto dy = eye.y - std::clamp(eye.y, box.min_y, box.max_y);
    const auto dz = eye.z - std::clamp(eye.z, box.min_z, box.max_z);
    return dx * dx + dy * dy + dz * dz < range * range;
}

bool facing(const PlayerAvatar& victim, Vec3 origin, bool modern) {
    if (origin.x == victim.position.x && origin.z == victim.position.z) return modern;
    const double yaw = victim.yaw * std::numbers::pi / 180.0;
    return (origin.z - victim.position.z) * std::cos(yaw) > (origin.x - victim.position.x) * std::sin(yaw);
}

constexpr enchantments::DamageContext melee{"minecraft:player_attack", true, "minecraft:player",
                                             "minecraft:player", "minecraft:player"};

} // namespace

static void accumulate_weapon(animal::WeaponBonus& out, const PlayerInventory* inv,
                              const Effects& effects, int level, bool bane, enchantments::DamageContext test) {
    if (level <= 0 || level > 255) return;
    test.level = level;
    const auto apply = [&](const auto& values, auto& amount) {
        for (const auto& effect : values) {
            if (effect.requirement && !effect.requirement->matches(test)) continue;
            if constexpr (std::same_as<std::remove_cvref_t<decltype(amount)>, float>) amount = effect.operation.apply(amount, level, {});
            else effect.operation.apply(amount, level);
        }
    };
    const float before = out.extra(1);
    apply(effects.damage, out.extra);
    if (before < out.extra(1) && bane)
        out.bane = static_cast<std::uint8_t>(level);
    apply(effects.knockback, out.knockback);
    apply(effects.smash_per_block, out.density);
    apply(effects.armor_effectiveness, out.armor_adjustment);
    if (const auto& wind = effects.burst; wind && inv && !inv->avatar->glide && !inv->profile.flying &&
        inv->avatar->fall_distance >= wind->minimum_fall) {
        out.wind_radius = wind->radius;
        out.wind_strength = wind->knockback.at(level);
    }
    for (const auto& event : effects.post_attack) {
        if (event.enchanted != Party::attacker || event.affected != Party::victim ||
            (event.requirement && !event.requirement->matches(test))) continue;
        for (const auto& step : event.effects)
            if (step.kind == enchantments::EntityEffect::Kind::ignite)
                out.ignite = std::max(out.ignite, step.a.at(level));
    }
}

animal::WeaponBonus animal::mob_bonus(const GameData* data, const Entity& attacker, std::string_view victim) {
    WeaponBonus out;
    if (!data || !data->enchantments_of || (!attacker.undead_family() && !equipped_kind(attacker.kind))) return out;
    const auto& hand = attacker.undead_family() ? attacker.undead().loadout.get().equipment[0] :
                                               attacker.mob().equipped().profile.gear[0];
    if (hand.empty() || hand.components.empty()) return out;
    const auto source = entity_kind_name(attacker.kind);
    const enchantments::DamageContext test{"minecraft:mob_attack", true, victim, source, source};
    for (const auto& [id, level] : data->enchantments_of(hand.components, false)) {
        const auto it = data->enchantment_effects.find(id);
        if (it != data->enchantment_effects.end() &&
            (it->second.slots & enchantments::slot_bit(equipment::Slot::mainhand)))
            accumulate_weapon(out, nullptr, it->second, level, data->bane_of_arthropods == id, test);
    }
    return out;
}

animal::WeaponBonus animal::melee_bonus(const GameData* data, const PlayerInventory& inv,
                                         std::string_view victim, std::string_view damage_type) {
    WeaponBonus out;
    if (!data) return out;
    const auto bane = data->bane_of_arthropods ? data->enchantment_effects.find(*data->bane_of_arthropods) :
                                                data->enchantment_effects.end();
    auto test = melee;
    test.entity = victim;
    test.type = damage_type;
    player::enchanted(data, inv, *inv.avatar, [&](std::size_t, const Effects& effects, int level) {
        accumulate_weapon(out, &inv, effects, level,
                          bane != data->enchantment_effects.end() && &bane->second == &effects, test);
    });
    return out;
}

namespace {
struct WeaponStrike {
    animal::WeaponBonus bonus;
    float fall{};
    float gain{}; // what enchantments add to the attack damage before it is charged
    [[nodiscard]] float damage(float base, float charge, bool critical) const {
        const auto points = base + damage::smash_bonus(fall, bonus.density);
        return damage::melee_damage(points, gain, charge, critical);
    }
};

WeaponStrike weapon_strike(RuleContext& ctx, const PlayerInventory& from, std::string_view target, double attack) {
    const auto& actor = *from.avatar;
    const auto& held = from.slots[hotbar_first + actor.held];
    const auto fall = static_cast<float>(actor.fall_distance);
    const bool smash = !held.empty() && held.item == items::mace && !actor.glide && !from.profile.flying && fall > 1.5f;
    auto bonus = animal::melee_bonus(ctx.data(), from, target, smash ? "minecraft:mace_smash" : "minecraft:player_attack");
    const auto gain = bonus.extra.gain(static_cast<float>(attack));
    return {std::move(bonus), smash ? fall : 0.f, gain};
}

// client/combat, shield and ench_combat. Preserve the version-specific
// order of knocks even when several are part of the same hit.
struct Motion {
    damage::Velocity velocity{0, -0.0784, 0};
    bool changed{};
    void knock(const PlayerAvatar& p, double amount, double x, double z) {
        if (amount <= 0) return;
        velocity = damage::knock(velocity, amount, x, z, p.on_ground);
        changed = true;
    }
};

struct Attack {
    RuleContext& ctx;
    std::uint64_t admission;
    Ignitions& ignitions;
    std::vector<PlayerKey> dead{};

    void report(const PlayerInventory& from, PlayerInventory& to, std::uint64_t flags,
                const living::Hit& result, const Motion& motion) {
        if (result.applied) flags |= strike::hit;
        if (result.fresh) flags |= strike::fresh;
        if (result.lethal) flags |= strike::killed;
        if (motion.changed) flags |= strike::impulse;
        flags |= static_cast<std::uint64_t>(damage::damage_indicators(result.health_lost)) << 32;
        const auto cell = block_of(to.avatar->position);
        ctx.record(TraceKind::player_attack, block_of(from.avatar->position), from.player.hi, from.player.lo, admission);
        ctx.record(TraceKind::player_strike, cell, to.player.hi, to.player.lo, flags);
        if (motion.changed) {
            const auto v = motion.velocity;
            ctx.record(TraceKind::player_impulse, cell, double_bits(v.x), double_bits(v.y), double_bits(v.z));
        }
        if (result.lethal) {
            dead.push_back(to.player);
            player_death(ctx, to.player, *to.avatar);
        }
    }

    // Damage from the victim's enchantments does not recursively run
    // post-attack effects. Collect eligible effects before applying wear.
    void post_attack(PlayerInventory& from, PlayerInventory& to) {
        struct Due {
            const enchantments::PostAttackEffect* effect;
            std::uint8_t slot;
            std::int32_t level;
        };
        if (!ctx.data()) return;
        const auto side = [&](Party p) -> PlayerInventory& { return p == Party::attacker ? from : to; };
        detail::effect_commands::after_attack(ctx, detail::effect_commands::Actor{from}, detail::effect_commands::Actor{to}, "minecraft:player_attack");
        const std::function<float()> draw = [&] { return ctx.random_float(); };
        for (const auto owner : {Party::victim, Party::attacker}) {
            auto& inv = side(owner);
            const auto& p = *inv.avatar;
            std::vector<Due> due;
            player::enchanted(ctx.data(), inv, p, [&](std::size_t i, const Effects& effects, int level) {
                for (const auto& event : effects.post_attack)
                    if (event.enchanted == owner)
                        due.push_back({&event, equipment::inventory_slot(static_cast<equipment::Slot>(i), p.held), level});
            });
            for (const auto& d : due) {
                auto context = melee;
                context.level = d.level;
                context.draw = &draw;
                if (d.effect->requirement && !d.effect->requirement->matches(context)) continue;
                auto& target = side(d.effect->affected);
                auto& other = *target.avatar;
                for (const auto& step : d.effect->effects) {
                    using enum enchantments::EntityEffect::Kind;
                    const auto amount = step.a.at(d.level);
                    if (step.kind == wear) {
                        if (amount >= 1) player::damage_slot(ctx, inv, d.slot,
                            static_cast<std::int32_t>(std::min(amount, static_cast<float>(max_held_wear))));
                    } else if (step.kind == ignite && !other.living.dead) {
                        const auto time = value(player::attributes(target, ctx.data()), Attribute::burning_time);
                        auto& fire = ignitions[target.player];
                        fire = std::min(32767, damage::ignite(fire, amount, time));
                    } else if (step.kind == damage && !other.living.dead && step.damage_type == "minecraft:thorns") {
                        const auto cost = amount + ctx.random_float() * (step.b.at(d.level) - amount);
                        const auto scale = 1 - value(player::attributes(target, ctx.data()), Attribute::knockback_resistance);
                        const auto reflected = player::hit(ctx, target, other, Harm::thorns, cost, true, 0., {}, {},
                                                           player::LivingSource::player(inv.player));
                        Motion motion;
                        if (reflected.fresh)
                            motion.knock(other, 0.4 * scale, other.position.x - p.position.x, other.position.z - p.position.z);
                        report(inv, target, strike::thorns, reflected, motion);
                    }
                }
            }
        }
    }

    bool impact(PlayerInventory& from, PlayerInventory& to, float amount, float knockback,
                std::uint64_t flags, std::uint8_t shield = 255, std::optional<Vec3> origin = {},
                damage::Change armor_adjustment = {}) {
        auto& actor = *from.avatar;
        auto& victim = *to.avatar;
        const bool modern = ctx.bundle().protocol >= 772;
        const double scale = 1 - value(player::attributes(to, ctx.data()), Attribute::knockback_resistance);
        const auto source = origin.value_or(actor.position);
        const auto dx = victim.position.x - source.x, dz = victim.position.z - source.z;
        Motion motion;
        if (shield != 255 && survival_like(victim.game_mode) && amount > 0) {
            const auto& stack = to.slots[shield];
            static const auto id = items::by_name("minecraft:shield").value();
            if (!stack.empty() && stack.item == id && (shield == offhand_slot || shield == hotbar_first + victim.held)) {
                const bool blocked = facing(victim, source, modern && ctx.bundle().rules->id == contracts::portal_rules);
                if (blocked || modern) motion.knock(victim, 0.5 * scale, -dx, -dz);
                if (blocked) {
                    const auto& held = from.slots[hotbar_first + actor.held];
                    const auto* info = held.empty() ? nullptr : items::info(held.item);
                    if (info && std::string_view(info->name).ends_with("_axe")) flags |= strike::disabled;
                    if (amount >= 3) player::damage_slot(ctx, to, shield,
                        static_cast<int>(std::min(1.0f + amount, static_cast<float>(max_held_wear))));
                    if (!living::block(victim.living) && ctx.bundle().rules->id == contracts::portal_rules) flags |= strike::unnoticed;
                    motion.knock(victim, 0.4 * scale, dx, dz);
                    statistics::award(ctx, to, "minecraft:damage_blocked_by_shield", living::damage_units(amount));
                    report(from, to, flags | strike::blocked, {}, motion);
                    return false;
                }
            }
        }
        const auto yaw = actor.yaw * std::numbers::pi / 180;
        const auto push = [&](double force) { motion.knock(victim, force * scale, -std::sin(yaw), std::cos(yaw)); };
        if ((flags & strike::secondary) && !modern) push(0.4);
        auto attacker = player::LivingSource::player(from.player);
        attacker.armor_adjustment = armor_adjustment;
        attacker.smash = flags & strike::player_smash;
        const auto result = player::hit(ctx, to, victim, Harm::player_attack, amount, true, 0., {}, {}, attacker);
        if (result.applied && !(flags & strike::secondary)) {
            statistics::award(ctx, from, "minecraft:damage_dealt", living::damage_units(result.health_lost));
            if (result.statistics.absorbed)
                statistics::award(ctx, from, "minecraft:damage_dealt_absorbed", result.statistics.absorbed);
            if (result.statistics.resisted)
                statistics::award(ctx, from, "minecraft:damage_dealt_resisted", result.statistics.resisted);
        }
        if (result.fresh) motion.knock(victim, 0.4 * scale, dx, dz);
        if (result.applied) {
            if (flags & strike::secondary) {
                if (modern) push(0.4);
            } else if (knockback > 0) {
                push(0.5 * knockback);
                flags |= strike::knockback;
                actor.sprinting = false;
            }
        }
        report(from, to, flags, result, motion);
        return result.applied;
    }

    void sweep_players(PlayerInventory& from, PlayerKey primary, const physics::Aabb& around,
                       float base, double ratio, float charge) {
        const auto& p = *from.avatar;
        const auto bonus = animal::melee_bonus(ctx.data(), from, "minecraft:player");
        const auto extra = damage::sweep_damage(base, ratio, bonus.extra, charge);
        for (const auto& other : ctx.presences()) {
            if (other.player == from.player || other.player == primary || other.spectator ||
                !around.intersects(player::body(other.position, ctx.player_pose(other.player)))) continue;
            const auto dx = other.position.x - p.position.x, dy = other.position.y - p.position.y;
            const auto dz = other.position.z - p.position.z;
            if (dx * dx + dy * dy + dz * dz >= 9.0 || team_rules::allied(ctx, from.player, other.player)) continue;
            auto& nearby = ctx.player(other.player);
            if (nearby.avatar && !nearby.avatar->living.dead && survival_like(nearby.avatar->game_mode) &&
                impact(from, nearby, extra, 0, strike::secondary, 255, {}, bonus.armor_adjustment))
                post_attack(from, nearby);
        }
    }
};
} // namespace

void apply_ignitions(RuleContext& ctx, const Ignitions& ignitions) {
    for (const auto& [key, time] : ignitions) {
        auto& p = *ctx.player(key).avatar;
        if (time > 0 && !p.living.dead && survival_like(p.game_mode))
            p.living.fire_ticks = std::max(p.living.fire_ticks, time);
    }
}

Result<std::vector<PlayerKey>> apply_attack(RuleContext& ctx, const PlayerAttack& attack,
                                            std::uint64_t admission, Ignitions& ignitions, const AttackHands& hands) {
    if (!has_player_rules(ctx.bundle().rules->id)) return std::unexpected(ErrorCode::unknown_command);
    if (attack.charge_ticks < 0 || attack.player == attack.target ||
        (attack.shield_slot != 255 && (attack.shield_slot < hotbar_first || attack.shield_slot > offhand_slot)))
        return std::unexpected(ErrorCode::invalid_argument);
    const auto actor = ctx.presence_of(attack.player), target = ctx.presence_of(attack.target);
    if (!actor || !target || actor->spectator || target->spectator) return std::unexpected(ErrorCode::not_usable);
    auto& from = ctx.player(attack.player);
    auto& to = ctx.player(attack.target);
    if (team_rules::protected_player(ctx, attack.player, attack.target)) return std::vector<PlayerKey>{};
    auto& p = *from.avatar;
    const auto old = hands.find(attack.player);
    const auto attrs = player::attributes(from, ctx.data(), old == hands.end() ? nullptr : &old->second);
    if (!in_reach(p, *to.avatar, value(attrs, Attribute::entity_interaction_range) + 3))
        return std::unexpected(ErrorCode::out_of_reach);

    const auto charge = damage::attack_charge(attack.charge_ticks, value(attrs, Attribute::attack_speed));
    const auto base = damage::charged_damage(static_cast<float>(value(attrs, Attribute::attack_damage)), charge);
    auto weapon = weapon_strike(ctx, from, "minecraft:player", value(attrs, Attribute::attack_damage));
    if (ctx.bundle().rules->id == contracts::portal_rules)
        weapon.bonus.knockback += static_cast<float>(value(attrs, Attribute::attack_knockback));
    const auto& bonus = weapon.bonus;
    if (!(base > 0 || weapon.gain * charge > 0)) return std::vector<PlayerKey>{};
    const auto hand = static_cast<std::uint8_t>(hotbar_first + p.held);
    const auto& held = from.slots[hand];
    const bool strong = charge > damage::strong_charge;
    const bool sprint = strong && attack.sprinting;
    const bool critical = strong && !sprint && player::can_crit(ctx, p);
    const bool sweep = strong && !sprint && p.on_ground && !held.empty() && equipment::sweeps(held.item);
    std::uint64_t flags = strong ? strike::strong : 0;
    if (sprint) flags |= strike::sprint;
    if (critical) flags |= strike::critical;
    if (sweep) flags |= strike::sweep;
    if (weapon.gain * charge > 0) flags |= strike::enchanted;
    if (weapon.fall) flags |= strike::player_smash;

    Attack action{ctx, admission, ignitions};
    const auto ratio = value(attrs, Attribute::sweeping_damage_ratio);
    const auto around = player::body(target->position, ctx.bundle().rules->id == portal_rules ? ctx.player_pose(target->player) : player::Stance{})
                            .inflate(1, 0.25, 1);
    animal::SweepCommit mobs;
    if (sweep && ctx.bundle().rules->id == portal_rules) {
        auto pending = animal::sweep_mobs(ctx, from, around, admission, {0, base, flags, {}, bonus, ratio, charge});
        if (!pending) return std::unexpected(pending.error());
        mobs = std::move(*pending);
    }
    const detail::mace::Target impact{to.avatar->position, to.avatar->on_ground, {}, attack.target};
    if (action.impact(from, to, weapon.damage(base, charge, critical),
                      bonus.knockback + (sprint ? 1.0f : 0.0f), flags, attack.shield_slot, {}, bonus.armor_adjustment)) {
        if (sweep) action.sweep_players(from, attack.target, around, base, ratio, charge);
        action.post_attack(from, to);
        if (mobs) mobs();
        if (p.living.dead) {
            if (!std::ranges::contains(action.dead, attack.player)) action.dead.push_back(attack.player);
            return std::move(action.dead);
        }
        if (weapon.fall || bonus.wind_strength)
            detail::mace::land(ctx, from, impact, weapon.fall, bonus.wind_radius, bonus.wind_strength);
        if (!held.empty()) {
            const auto wear = equipment::attack_wear(held.item);
            if (wear) statistics::item(ctx, from, statistics::used, held.item);
            player::damage_slot(ctx, from, hand, wear);
        }
        if (survival_like(p.game_mode)) p.exhaustion = std::min(p.exhaustion + 0.1f, 40.0f);
    }
    return std::move(action.dead);
}

bool detail::spin_attack(RuleContext& ctx, PlayerInventory& from, const physics::Aabb& area,
                         Vec3 origin, bool landed, std::uint64_t admission) {
    auto& p = *from.avatar;
    const auto hand = p.spin_slot;
    const bool critical = !landed && !p.sprinting && player::can_crit(ctx, p);
    const float amount = critical ? 12.f : 8.f;
    const auto flags = strike::strong | (critical ? strike::critical : 0);
    const auto wear = [&] {
        // A switch or a transfer must never damage an unrelated tool.
        if (p.spin_ticks && from.slots[hand] == p.spin_weapon) player::damage_slot(ctx, from, hand, 1);
        if (survival_like(p.game_mode)) p.exhaustion = std::min(p.exhaustion + .1f, 40.f);
    };
    for (const auto id : entities_intersecting(ctx, area)) {
        const auto* victim = ctx.peek_entity(id);
        if (!victim || !animal::melee_candidate(*victim, ctx.bundle(), ctx.dimension())) continue;
        const auto hit = animal::strike_animals(ctx, from, *victim, admission, {amount, 0, flags, origin});
        if (hit && *hit) wear();
        return true;
    }
    for (const auto& other : ctx.presences()) {
        if (other.player == from.player || other.spectator ||
            !player::body(other.position, ctx.player_pose(other.player)).intersects(area)) continue;
        const auto* entry = ctx.peek_player(other.player);
        if (!entry || !entry->avatar || !survival_like(entry->avatar->game_mode) || entry->avatar->living.dead) continue;
        auto& to = ctx.player(other.player);
        Ignitions ignitions;
        Attack action{ctx, admission, ignitions};
        const auto guard = ctx.raised_shield(other.player).value_or(255);
        if (action.impact(from, to, amount, 0, flags, guard, origin)) {
            action.post_attack(from, to);
            wear();
        }
        apply_ignitions(ctx, ignitions);
        for (const auto key : action.dead)
            if (key != from.player) ctx.remove_dead_player(key);
        return true;
    }
    return false;
}

static Result<void> attack_target(RuleContext& ctx, const PlayerAttackAnimal& attack,
                                  std::uint64_t admission, const AttackHands& hands, const AvatarPoses& poses,
                                  bool minecart, bool boat = false, Attack* action = nullptr) {
    if (ctx.bundle().rules->id != portal_rules) return std::unexpected(ErrorCode::unknown_command);
    if (!attack.target.value || attack.target.value == UINT64_MAX || attack.player == PlayerKey{} || attack.charge_ticks < 0)
        return std::unexpected(ErrorCode::invalid_argument);
    const auto actor = ctx.presence_of(attack.player);
    const auto* inventory = ctx.peek_player(attack.player);
    const auto* target = ctx.peek_entity(attack.target);
    if (attack.dragon_part > 8) return std::unexpected(ErrorCode::invalid_argument);
    if (!actor || actor->spectator || !inventory || !inventory->avatar || !target ||
        (minecart ? target->kind != EntityKind::minecart : boat ? target->kind != EntityKind::boat :
                    attack.dragon_part ? target->kind != EntityKind::ender_dragon || target->dragon().no_ai ||
                                         target->dragon().health <= 0 :
                    target->kind != EntityKind::fireball && target->kind != EntityKind::shulker_bullet && !target->wind_charge() &&
                    target->kind != EntityKind::end_crystal && target->kind != EntityKind::interaction && !target->hanging() &&
                    !animal::melee_candidate(*target, ctx.bundle(), ctx.dimension())))
        return std::unexpected(ErrorCode::not_usable);
    const auto& p = *inventory->avatar;
    if (p.living.dead || !(p.living.health > 0) || p.dimension != ctx.dimension() ||
        !valid_player_mode(p.game_mode, true) || p.game_mode == 3 || p.position != actor->position ||
        p.held != actor->held || p.held > 8) return std::unexpected(ErrorCode::not_usable);
    if (!ctx.chunk_generation(chunk_of(block_of(target->position)))) return std::unexpected(ErrorCode::unloaded_chunk);
    const auto pose = poses.get(attack.player).pose.id();
    if (pose != 0 && pose != 5) return std::unexpected(ErrorCode::unsupported);

    const auto old = hands.find(attack.player);
    const auto attrs = player::attributes(*inventory, ctx.data(), old == hands.end() ? nullptr : &old->second);
    const auto range = value(attrs, Attribute::entity_interaction_range) + 3;
    const auto box = attack.dragon_part ? detail::dragon_parts(*target)[attack.dragon_part-1].box() :
                                         detail::entity_box(*target);
    const Vec3 eye{p.position.x, p.position.y + player::tall(pose == 5 ? 1.27f : 1.62f, pose), p.position.z};
    const auto dx = eye.x - std::clamp(eye.x, box.min_x, box.max_x);
    const auto dy = eye.y - std::clamp(eye.y, box.min_y, box.max_y);
    const auto dz = eye.z - std::clamp(eye.z, box.min_z, box.max_z);
    if (!(dx * dx + dy * dy + dz * dz < range * range)) return std::unexpected(ErrorCode::out_of_reach);

    const auto hand = static_cast<std::uint8_t>(hotbar_first + p.held);
    const auto& held = inventory->slots[hand];
    if (old != hands.end() && !old->second.components.empty() && old->second.components != held.components)
        return std::unexpected(ErrorCode::unsupported);
    if (target->kind == EntityKind::interaction) {
        auto* actor_body = ctx.entity(attack.target);
        auto& d = actor_body->exhibit().object;
        d.attack = {attack.player,static_cast<std::int64_t>(ctx.now())};
        if (d.flags & contracts::Exhibit::response)
            ctx.record(TraceKind::interact_hit,block_of(p.position),attack.target.value,attack.player.hi,attack.player.lo);
        return {};
    }
    const bool puppet = detail::creaking::bound(*target);
    if (puppet && !target->mob().health) return {};
    if (target->hanging()) {
        if (!detail::walls::strike(ctx,attack.target,p.game_mode == 1)) return std::unexpected(ErrorCode::not_usable);
        return {};
    }
    if (minecart || boat) {
        if (p.vehicle == attack.target || (boat && target->boat().fittings.invulnerable && p.game_mode != 1))
            return std::unexpected(ErrorCode::not_usable);
        const auto charge = damage::attack_charge(attack.charge_ticks, value(attrs, Attribute::attack_speed));
        const auto amount = damage::charged_damage(static_cast<float>(value(attrs, Attribute::attack_damage)), charge);
        if (!(amount > 0) || !std::isfinite(amount)) return std::unexpected(ErrorCode::not_usable);
        const auto& load = target->vehicle_load();
        auto state = load ? *load : CartData{};
        state.damage += 10.f * amount;
        state.hurt = 10;
        state.reversed = !state.reversed;
        const auto hull = target->position;
        const bool creative = p.game_mode == 1;
        const bool prime = minecart && !creative && state.damage > 40.f && detail::cart::fast_explosive(*target);
        const bool breaks = creative || (state.damage > 40.f && !prime);
        if (breaks && !detail::cart::can_break(ctx, *target, !creative)) return std::unexpected(ErrorCode::not_usable);
        const bool strong = charge > damage::strong_charge;
        const bool sweep = strong && p.on_ground && !held.empty() && equipment::sweeps(held.item);
        ctx.record(TraceKind::player_attack, block_of(p.position), attack.player.hi, attack.player.lo, admission);
        ctx.record(boat ? TraceKind::boat_struck : TraceKind::cart_struck, block_of(target->position), attack.target.value,
                   breaks ? 0 : std::bit_cast<std::uint32_t>(state.damage), sweep ? 2 : strong ? 1 : 0);
        if (breaks) detail::cart::destroy(ctx, *target, !creative, RemovalReason::hurt);
        else if (prime) detail::cart::prime_after_hit(ctx, *ctx.entity(attack.target), std::move(state));
        else ctx.entity(attack.target)->vehicle_load() = CartRecord(std::move(state));
        vibration::player_event(ctx, vibration::Event::entity_damage, hull, attack.player);
        return {};
    }
    if (target->kind == EntityKind::shulker_bullet) {
        const auto strong = damage::attack_charge(attack.charge_ticks, value(attrs, Attribute::attack_speed)) > .9f;
        ctx.record(TraceKind::player_attack, block_of(p.position), attack.player.hi, attack.player.lo, admission);
        detail::guided::intercept(ctx, target->id, true, strong);
        return {};
    }
    if (target->kind == EntityKind::fireball || target->wind_charge()) {
        // The launch grace period belongs only to player-type charges.
        // A swing on a breeze projectile works even before its first turn.
        if (target->kind == EntityKind::wind_charge && target->tick_count < 5)
            return std::unexpected(ErrorCode::not_usable);
        // A direct swing redirects even an invulnerable large fireball.
        // Keep the original launch and separation history.
        if (!std::isfinite(p.yaw) || !(std::abs(p.pitch) <= 90.f) ||
            target->uuid == entity::Uuid{attack.player.hi, attack.player.lo})
            return std::unexpected(ErrorCode::invalid_argument);
        const auto strong = damage::attack_charge(attack.charge_ticks, value(attrs, Attribute::attack_speed)) > .9f;
        const auto angles = (std::uint64_t{std::bit_cast<std::uint32_t>(p.yaw)} << 32) |
                            std::bit_cast<std::uint32_t>(p.pitch);
        auto* shot = ctx.entity(attack.target);
        shot->fireball().owner = {attack.player.hi, attack.player.lo};
        shot->fireball().acceleration = .1;
        shot->velocity = fireball_direction(p.yaw, p.pitch);
        ctx.record(TraceKind::player_attack, block_of(p.position), attack.player.hi, attack.player.lo, admission);
        ctx.record(shot->wind_charge() ? TraceKind::wind_deflected : TraceKind::fireball_deflected,
                   block_of(shot->position), attack.target.value, angles, strong);
        return {};
    }
    if (target->kind == EntityKind::armor_stand) {
        const auto feet = target->position;
        auto struck = detail::stand::attack(ctx, *target, *inventory, admission);
        if (struck) vibration::player_event(ctx, vibration::Event::entity_damage, feet, attack.player);
        return struck;
    }
    if (target->kind == EntityKind::end_crystal) {
        const bool creative = p.game_mode == 1;
        const bool breaks = creative || !target->crystal().invulnerable;
        const bool strong = damage::attack_charge(attack.charge_ticks, value(attrs, Attribute::attack_speed)) > .9f;
        ctx.record(TraceKind::player_attack, contracts::block_of(p.position), attack.player.hi, attack.player.lo, admission);
        ctx.record(TraceKind::crystal_struck, contracts::block_of(target->position), attack.target.value, breaks, strong);
        if (breaks) detail::destroy_crystal(ctx, *target, attack.player, creative);
        return {};
    }
    const detail::mace::Target impact{target->position, target->on_ground, target->id};
    auto weapon = weapon_strike(ctx, *inventory, entity_kind_name(target->kind), value(attrs, Attribute::attack_damage));
    if (ctx.bundle().rules->id == contracts::portal_rules)
        weapon.bonus.knockback += static_cast<float>(value(attrs, Attribute::attack_knockback));
    const auto& bonus = weapon.bonus;
    const auto charge = damage::attack_charge(attack.charge_ticks, value(attrs, Attribute::attack_speed));
    const auto base = damage::charged_damage(static_cast<float>(value(attrs, Attribute::attack_damage)), charge);
    const bool strong = charge > damage::strong_charge;
    const bool sprint = strong && attack.sprinting;
    const bool critical = strong && !sprint && player::can_crit(ctx, p);
    const bool sweep = strong && !sprint && p.on_ground && !held.empty() && equipment::sweeps(held.item);
    std::uint64_t flags = strong ? strike::strong : 0;
    if (sprint) flags |= strike::sprint;
    if (critical) flags |= strike::critical;
    if (sweep) flags |= strike::sweep;
    // The enchanted hit animation belongs to the primary target alone.
    if (weapon.gain * charge > 0.f) flags |= strike::enchanted;
    if (weapon.fall) flags |= strike::mob_smash;
    const auto ratio = value(attrs, Attribute::sweeping_damage_ratio);
    const animal::Melee blow{weapon.damage(base, charge, critical),
                             base, flags, {}, bonus, ratio, charge};
    const auto result = [&]() -> Result<bool> {
        if (puppet) {
            // The heart takes the damage of this body.
            ctx.record(TraceKind::player_attack, block_of(p.position), attack.player.hi, attack.player.lo, admission);
            if (detail::creaking::recoil(ctx, attack.target, sprint ? 6 : critical ? 5 : sweep ? 4 : strong ? 3 : 2)) return true;
            ctx.record(TraceKind::creaking_recoil, block_of(target->position), attack.target.value, 0, 1);
            return false;
        }
        if (!attack.dragon_part) return animal::strike_animals(ctx, *inventory, *target, admission, blow);
        const auto before = target->dragon().health;
        ctx.record(TraceKind::player_attack, block_of(p.position), attack.player.hi, attack.player.lo, admission);
        ctx.record(TraceKind::dragon_struck, block_of(target->position), attack.target.value, attack.dragon_part,
                   critical ? 3 : sweep ? 2 : strong ? 1 : 0);
        const bool applied = detail::damage_dragon(ctx, attack.target,
            blow.amount, attack.dragon_part == 1,
            detail::DragonImpact::melee, attack.player);
        if (applied) {
            const auto lost = before - ctx.peek_entity(attack.target)->dragon().health;
            if (lost > 0) statistics::award(ctx, ctx.player(attack.player), "minecraft:damage_dealt",
                                             living::damage_units(lost));
        }
        return applied;
    }();
    if (!result) return std::unexpected(result.error());
    if (*result) {
        vibration::harmed(ctx, attack.target, impact.position, attack.player);
        auto& from = ctx.player(attack.player);
        if (sweep && !attack.dragon_part && !puppet && action)
            action->sweep_players(from, {}, box.inflate(1, .25, 1), base, ratio, charge);
        if (from.avatar->living.dead) return {};
        if (weapon.fall || bonus.wind_strength)
            detail::mace::land(ctx, from, impact, weapon.fall, bonus.wind_radius, bonus.wind_strength);
        if (!held.empty()) {
            const auto wear = equipment::attack_wear(held.item);
            if (wear) statistics::item(ctx, from, statistics::used, held.item);
            player::damage_slot(ctx, from, hand, wear);
        }
        if (sprint) from.avatar->sprinting = false;
        if (survival_like(from.avatar->game_mode))
            from.avatar->exhaustion = std::min(from.avatar->exhaustion + 0.1f, 40.0f);
    }
    return {};
}

Result<std::vector<PlayerKey>> apply_attack_animal(RuleContext& ctx, const PlayerAttackAnimal& attack,
                                                   std::uint64_t admission, Ignitions& ignitions,
                                                   const AttackHands& hands, const AvatarPoses& poses) {
    Attack action{ctx, admission, ignitions};
    const auto applied = attack_target(ctx, attack, admission, hands, poses, false, false, &action);
    if (!applied) return std::unexpected(applied.error());
    const auto* from = ctx.peek_player(attack.player);
    if (from && from->avatar && from->avatar->living.dead && !std::ranges::contains(action.dead, attack.player))
        action.dead.push_back(attack.player);
    return std::move(action.dead);
}
Result<void> apply_boat_attack(RuleContext& ctx, const PlayerBoat& attack,
                               std::uint64_t admission, const AttackHands& hands, const AvatarPoses& poses) {
    if (attack.action != PlayerBoat::Action::strike || !attack.valid())
        return std::unexpected(ErrorCode::invalid_argument);
    return attack_target(ctx, {attack.player, attack.target, attack.charge_ticks, false}, admission, hands, poses, false, true);
}

Result<void> apply_cart_attack(RuleContext& ctx, const PlayerCart& attack,
                               std::uint64_t admission, const AttackHands& hands, const AvatarPoses& poses) {
    if (!attack.attack || attack.hand) return std::unexpected(ErrorCode::invalid_argument);
    return attack_target(ctx, {attack.player, attack.target, attack.charge_ticks, false}, admission, hands, poses, true);
}
} // namespace circuit::gameplay

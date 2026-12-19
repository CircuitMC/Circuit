// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/game_mode.hpp>
#include "internal.hpp"
#include "animal_melee.hpp"
#include <circuit/gameplay/animal_contact.hpp>
#include "player_internal.hpp"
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
    const auto box = physics::box_at(victim.position, 0.6, 1.8);
    const auto eye = actor.position;
    const auto dx = eye.x - std::clamp(eye.x, box.min_x, box.max_x);
    const auto dy = eye.y + 1.62 - std::clamp(eye.y + 1.62, box.min_y, box.max_y);
    const auto dz = eye.z - std::clamp(eye.z, box.min_z, box.max_z);
    return dx * dx + dy * dy + dz * dz < range * range;
}

bool facing(const PlayerAvatar& victim, const PlayerAvatar& actor) {
    const double yaw = victim.yaw * std::numbers::pi / 180.0;
    return (actor.position.z - victim.position.z) * std::cos(yaw) >
           (actor.position.x - victim.position.x) * std::sin(yaw);
}

constexpr enchantments::DamageContext melee{"minecraft:player_attack", true, "minecraft:player",
                                             "minecraft:player", "minecraft:player"};

struct Bonuses {
    float extra{}, knockback{};
};

Bonuses bonuses(RuleContext& ctx, const PlayerInventory& inv) {
    Bonuses out;
    player::enchanted(ctx.data(), inv, *inv.avatar, [&](std::size_t, const Effects& effects, int level) {
        const auto apply = [&](const auto& values, float& amount) {
            for (const auto& effect : values)
                if (!effect.requirement || effect.requirement->matches(melee)) amount += effect.value.at(level);
        };
        apply(effects.damage, out.extra);
        apply(effects.knockback, out.knockback);
    });
    return out;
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
                        const auto reflected = player::hit(ctx, target, other, Harm::thorns, cost, true);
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
                std::uint64_t flags, std::uint8_t shield = 255) {
        auto& actor = *from.avatar;
        auto& victim = *to.avatar;
        const bool modern = ctx.bundle().protocol >= 772;
        const double scale = 1 - value(player::attributes(to, ctx.data()), Attribute::knockback_resistance);
        const auto dx = victim.position.x - actor.position.x, dz = victim.position.z - actor.position.z;
        Motion motion;
        if (shield != 255 && survival_like(victim.game_mode) && amount > 0) {
            const auto& stack = to.slots[shield];
            static const auto id = items::by_name("minecraft:shield").value();
            if (!stack.empty() && stack.item == id && (shield == offhand_slot || shield == hotbar_first + victim.held)) {
                const bool blocked = facing(victim, actor);
                if (blocked || modern) motion.knock(victim, 0.5 * scale, -dx, -dz);
                if (blocked) {
                    const auto& held = from.slots[hotbar_first + actor.held];
                    const auto* info = held.empty() ? nullptr : items::info(held.item);
                    if (info && std::string_view(info->name).ends_with("_axe")) flags |= strike::disabled;
                    if (amount >= 3) player::damage_slot(ctx, to, shield,
                        static_cast<int>(std::min(1.0f + amount, static_cast<float>(max_held_wear))));
                    if (victim.living.hurt_cooldown <= 10) {
                        victim.living.hurt_cooldown = 20;
                        victim.living.last_hurt = 0;
                    }
                    motion.knock(victim, 0.4 * scale, dx, dz);
                    report(from, to, flags | strike::blocked, {}, motion);
                    return false;
                }
            }
        }
        const auto yaw = actor.yaw * std::numbers::pi / 180;
        const auto push = [&](double force) { motion.knock(victim, force * scale, -std::sin(yaw), std::cos(yaw)); };
        if ((flags & strike::secondary) && !modern) push(0.4);
        const auto result = player::hit(ctx, to, victim, Harm::player_attack, amount, true);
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
    auto& p = *from.avatar;
    const auto old = hands.find(attack.player);
    const auto attrs = player::attributes(from, ctx.data(), old == hands.end() ? nullptr : &old->second);
    if (!in_reach(p, *to.avatar, value(attrs, Attribute::entity_interaction_range) + 3))
        return std::unexpected(ErrorCode::out_of_reach);

    const auto charge = damage::attack_charge(attack.charge_ticks, value(attrs, Attribute::attack_speed));
    const auto base = damage::charged_damage(static_cast<float>(value(attrs, Attribute::attack_damage)), charge);
    const auto bonus = bonuses(ctx, from);
    if (!(base > 0 || bonus.extra * charge > 0)) return std::vector<PlayerKey>{};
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
    if (bonus.extra * charge > 0) flags |= strike::enchanted;

    Attack action{ctx, admission, ignitions};
    if (action.impact(from, to, damage::melee_damage(base, bonus.extra, charge, critical),
                      bonus.knockback + (sprint ? 1.0f : 0.0f), flags, attack.shield_slot)) {
        if (sweep) {
            const auto around = physics::box_at(target->position, 0.6, 1.8).inflate(1, 0.25, 1);
            const auto extra = damage::sweep_damage(base, value(attrs, Attribute::sweeping_damage_ratio), bonus.extra, charge);
            for (const auto& other : ctx.presences()) {
                if (other.player == attack.player || other.player == attack.target || other.spectator ||
                    !around.intersects(physics::box_at(other.position, 0.6, 1.8))) continue;
                const auto dx = other.position.x - p.position.x, dy = other.position.y - p.position.y, dz = other.position.z - p.position.z;
                if (dx * dx + dy * dy + dz * dz >= 9.0) continue;
                auto& nearby = ctx.player(other.player);
                if (survival_like(nearby.avatar->game_mode) && action.impact(from, nearby, extra, 0, strike::secondary))
                    action.post_attack(from, nearby);
            }
        }
        action.post_attack(from, to);
        if (p.living.dead) return std::move(action.dead);
        if (!held.empty()) player::damage_slot(ctx, from, hand, equipment::attack_wear(held.item));
        if (survival_like(p.game_mode)) p.exhaustion = std::min(p.exhaustion + 0.1f, 40.0f);
    }
    return std::move(action.dead);
}

Result<void> apply_attack_animal(RuleContext& ctx, const PlayerAttackAnimal& attack,
                                 std::uint64_t admission, const AttackHands& hands, const AvatarPoses& poses) {
    if (ctx.bundle().rules->id != portal_rules) return std::unexpected(ErrorCode::unknown_command);
    if (!attack.target.value || attack.target.value == UINT64_MAX || attack.player == PlayerKey{} || attack.charge_ticks < 0)
        return std::unexpected(ErrorCode::invalid_argument);
    const auto actor = ctx.presence_of(attack.player);
    const auto* inventory = ctx.peek_player(attack.player);
    const auto* target = ctx.peek_entity(attack.target);
    if (!actor || actor->spectator || !inventory || !inventory->avatar || !target ||
        !animal::melee_candidate(*target, ctx.bundle(), ctx.dimension()))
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
    const auto box = detail::entity_box(*target);
    const Vec3 eye{p.position.x, p.position.y + (pose == 5 ? 1.27f : 1.62f), p.position.z};
    const auto dx = eye.x - std::clamp(eye.x, box.min_x, box.max_x);
    const auto dy = eye.y - std::clamp(eye.y, box.min_y, box.max_y);
    const auto dz = eye.z - std::clamp(eye.z, box.min_z, box.max_z);
    if (!(dx * dx + dy * dy + dz * dz < range * range)) return std::unexpected(ErrorCode::out_of_reach);

    const auto hand = static_cast<std::uint8_t>(hotbar_first + p.held);
    const auto& held = inventory->slots[hand];
    if (!held.components.empty() || (old != hands.end() && !old->second.components.empty()))
        return std::unexpected(ErrorCode::unsupported);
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
    const animal::Melee blow{damage::melee_damage(base, 0, charge, critical),
                             damage::sweep_damage(base, value(attrs, Attribute::sweeping_damage_ratio), 0, charge), flags};
    const auto result = animal::strike_animals(ctx, *inventory, *target, admission, blow);
    if (!result) return std::unexpected(result.error());
    if (*result) {
        auto& from = ctx.player(attack.player);
        if (!held.empty()) player::damage_slot(ctx, from, hand, equipment::attack_wear(held.item));
        if (sprint) from.avatar->sprinting = false;
        if (survival_like(from.avatar->game_mode))
            from.avatar->exhaustion = std::min(from.avatar->exhaustion + 0.1f, 40.0f);
    }
    return {};
}
} // namespace circuit::gameplay

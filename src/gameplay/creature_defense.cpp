// SPDX-License-Identifier: AGPL-3.0-only
#include "creature_defense.hpp"
#include "animal_impact.hpp"
#include "animal_resistance.hpp"
#include "fireball_actor.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>

namespace circuit::gameplay::detail {
namespace {
using enchantments::DamageContext;
using contracts::TraceKind;
using contracts::PlayerKey;

CreatureDefense defense(const GameData* data, const Entity& target, DamageContext hit) {
    CreatureDefense result;
    if (hit.type.empty()) return result;
    if (target.kind == EntityKind::wolf) {
        if (data && data->damage_bypassing_wolf_armor) {
            result.bypass_wolf = std::ranges::binary_search(*data->damage_bypassing_wolf_armor, hit.type);
        } else {
            // Command fixtures without a registry use the shared vanilla tag, including invulnerability bypasses.
            constexpr std::string_view bypass[] = {
                "minecraft:cramming", "minecraft:drown", "minecraft:dry_out", "minecraft:freeze",
                "minecraft:generic_kill", "minecraft:in_wall", "minecraft:indirect_magic", "minecraft:magic",
                "minecraft:out_of_world", "minecraft:outside_border", "minecraft:starve", "minecraft:thorns",
                "minecraft:wither"
            };
            result.bypass_wolf = std::ranges::find(bypass, hit.type) != std::end(bypass);
        }
    }
    if (!data) return result;
    if (data->damage_bypassing_armor)
        result.armor = !std::ranges::binary_search(*data->damage_bypassing_armor, hit.type);
    result.ignore_resistance = std::ranges::binary_search(data->damage_bypassing_resistance, hit.type);
    if (!data->enchantments_of || (!target.undead_family() && !equipped_kind(target.kind))) return result;
    hit.entity = entity_kind_name(target.kind);
    const bool bypass = std::ranges::binary_search(data->damage_bypassing_enchantments, hit.type);
    for (std::size_t i = 0; i < equipment::slot_count; ++i) {
        const auto& stack = target.undead_family() ? target.undead().loadout.get().equipment[i] :
                                                    target.mob().equipped().profile.gear[i];
        if (stack.empty() || stack.components.empty()) continue;
        for (const auto& [id, level] : data->enchantments_of(stack.components, false)) {
            const auto it = data->enchantment_effects.find(id);
            if (it == data->enchantment_effects.end() ||
                !(it->second.slots & enchantments::slot_bit(static_cast<equipment::Slot>(i)))) continue;
            hit.level = level;
            for (const auto& requirement : it->second.immunity)
                if (!requirement || requirement->matches(hit)) result.immune = true;
            if (bypass) continue;
            for (const auto& effect : it->second.protection)
                if (!effect.requirement || effect.requirement->matches(hit)) result.protection = effect.operation.apply(result.protection, level, {});
        }
    }
    return result;
}

std::string_view environment(TraceKind kind, std::uint32_t source) {
    namespace cue = contracts::animal_arrow_event;
    using enum cue::Environment;
    if (kind == TraceKind::animal_arrow_burn) return "minecraft:on_fire";
    if (kind == TraceKind::animal_lava_hurt) return "minecraft:lava";
    if (kind == TraceKind::animal_fall_hurt) return "minecraft:fall";
    if (kind == TraceKind::animal_void_hurt) return "minecraft:out_of_world";
    if (kind == TraceKind::animal_magic_hurt) return source & cue::wither ? "minecraft:wither" : "minecraft:magic";
    if (kind != TraceKind::animal_environment_hurt) return {};
    switch (cue::environment(source)) {
    case drown: return "minecraft:drown";
    case in_wall: return "minecraft:in_wall";
    case cactus: return "minecraft:cactus";
    case hot_floor: return "minecraft:hot_floor";
    case in_fire: return "minecraft:in_fire";
    case campfire: return "minecraft:campfire";
    case freeze: return "minecraft:freeze";
    case sweet_berry_bush: return "minecraft:sweet_berry_bush";
    case lightning_bolt: return "minecraft:lightning_bolt";
    case starve: return "minecraft:starve";
    case dry_out: return "minecraft:dry_out";
    case generic: return "minecraft:generic";
    case named: return player::damage_type(static_cast<Harm>(source >> 24));
    }
    return {};
}

DamageContext impact(RuleContext& ctx, const Entity& p, PlayerKey owner, BlastImpact blast) {
    using enum EntityKind;
    const auto direct = entity_kind_name(p.kind);
    const auto type = [](const Entity* actor) {
        return actor ? entity_kind_name(actor->kind) : std::string_view{};
    };
    std::string_view attacker = owner == PlayerKey{} ? "" : "minecraft:player";
    if (blast.initiator.value) attacker = type(ctx.peek_entity(blast.initiator));
    if (p.kind == arrow && p.arrow().shot && p.arrow().shot->mob)
        attacker = type(ctx.find_archer(p.arrow().shot->mob_owner()));
    if (p.kind == trident && p.trident().mob_owner != entity::Uuid{})
        attacker = type(ctx.find_drowned(p.trident().mob_owner));
    if (p.kind == splash && p.splash().mob_owner() != entity::Uuid{})
        attacker = type(ctx.find_witch(p.splash().mob_owner()));
    if (p.directional_projectile() && p.fireball().owner != entity::Uuid{} && attacker.empty()) {
        const auto shooter = fireball_actor(ctx, p.fireball().owner, p.position);
        if (shooter.player != PlayerKey{}) attacker = "minecraft:player";
        else if (shooter.mob.value) attacker = type(ctx.peek_entity(shooter.mob));
    }
    if (p.kind == creeper || p.kind == wither) return {"minecraft:player_explosion", true, {}, direct, direct};
    if (p.kind == firework_rocket) return {"minecraft:fireworks", false, {}, attacker, direct};
    if (blast.radial || p.kind == end_crystal || p.kind == primed_tnt || p.kind == minecart)
        return {attacker.empty() ? "minecraft:explosion" : "minecraft:player_explosion", false, {}, attacker, direct};
    if (sonic_impact(p)) return {"minecraft:sonic_boom", true, {}, direct, direct};
    if (p.kind == area_effect_cloud && p.area_cloud().dragon_breath())
        return {"minecraft:dragon_breath", false, {}, "minecraft:ender_dragon", direct};
    if (p.kind == evoker_fangs) {
        if (p.fangs().owner == entity::Uuid{}) return {"minecraft:magic", false, {}, {}, {}};
        if (owner == PlayerKey{}) attacker = type(ctx.find_leash_holder(p.fangs().owner));
    }
    if (magic_impact(p)) return {"minecraft:indirect_magic", false, {}, attacker, direct};
    if (p.kind == arrow) return {"minecraft:arrow", false, {}, attacker, direct};
    if (p.kind == trident) return {"minecraft:trident", false, {}, attacker, direct};
    if (p.kind == small_fireball || p.kind == fireball)
        return {attacker.empty() ? "minecraft:unattributed_fireball" : "minecraft:fireball", false, {}, attacker, direct};
    if (p.kind == wind_charge || p.kind == breeze_wind_charge)
        return {"minecraft:wind_charge", false, {}, attacker, direct};
    if (p.kind == wither_skull)
        return {attacker.empty() ? "minecraft:magic" : "minecraft:wither_skull", false, {}, attacker, direct};
    if (p.kind == shulker_bullet) return {"minecraft:mob_projectile", false, {}, attacker, direct};
    if (p.kind == llama_spit) return {"minecraft:spit", false, {}, attacker, direct};
    if (p.kind == snowball || p.kind == egg) return {"minecraft:thrown", false, {}, attacker, direct};
    return {"minecraft:mob_attack", true, {}, direct, direct};
}
} // namespace

float CreatureDefense::reduce(const Entity& target, float amount) const noexcept {
    if (!ignore_resistance) amount = animal_damage(target, amount);
    return protection > 0.f ? damage::after_enchantments(amount, protection) : amount;
}

CreatureDefense melee_defense(const GameData* data, const Entity& e, damage::Change adjustment, bool smash, bool reflected) {
    auto result = defense(data, e, {reflected ? "minecraft:thorns" : smash ? "minecraft:mace_smash" : "minecraft:player_attack",
                                    true, {}, "minecraft:player", "minecraft:player"});
    result.armor_adjustment = adjustment;
    return result;
}

CreatureDefense contact_defense(const GameData* data, const Entity& e, TraceKind kind, std::uint32_t source) {
    return defense(data, e, {environment(kind, source), true});
}

double blast_footing(const GameData* data, const Entity& e) {
    if (!data || !data->enchantments_of || (!e.undead_family() && !equipped_kind(e.kind))) return 0.;
    using attributes::Attribute;
    attributes::Instance footing{Attribute::explosion_knockback_resistance, {}};
    for (std::size_t i = 0; i < equipment::slot_count; ++i) {
        const auto& stack = e.undead_family() ? e.undead().loadout.get().equipment[i] : e.mob().equipped().profile.gear[i];
        if (stack.empty() || stack.components.empty()) continue;
        for (const auto& [id, level] : data->enchantments_of(stack.components, false)) {
            const auto it = data->enchantment_effects.find(id);
            if (it == data->enchantment_effects.end() ||
                !(it->second.slots & enchantments::slot_bit(static_cast<equipment::Slot>(i)))) continue;
            for (const auto& effect : it->second.attributes)
                if (effect.attribute == footing.attribute)
                    footing.modifiers.push_back({effect.ids[i], effect.amount.at(level), effect.operation});
        }
    }
    return attributes::value(footing);
}

CreatureDefense impact_defense(RuleContext& ctx, const Entity& e, const Entity& source,
                                PlayerKey owner, BlastImpact blast) {
    if (!ctx.data() && e.kind != EntityKind::wolf) return {};
    return defense(ctx.data(), e, impact(ctx, source, owner, blast));
}

} // namespace circuit::gameplay::detail

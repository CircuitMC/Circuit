// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/player.hpp>
#include "player_internal.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace circuit::gameplay::living {
namespace {
using attributes::Attribute;
using attributes::Operation;
using equipment::Slot;
using effects::Effect;

// Damage type tags in both versions (client/fire, drown, combat and
// ench_protect). Damage that bypasses resistance also bypasses protection.
struct DamageType {
    std::string_view game_rule;
    bool armor, resistance, fire;
};
constexpr DamageType types[] = {
    {"fallDamage", false, true, false},   // fall
    {{}, false, false, false},           // out of world
    {{}, false, false, false},           // starvation
    {{}, false, false, false},           // generic kill
    {{}, false, true, false},            // magic
    {{}, false, true, false},            // wither
    {"fireDamage", true, true, true},    // fire
    {"fireDamage", true, true, true},    // soul fire
    {"fireDamage", false, true, true},   // burning
    {"fireDamage", true, true, true},    // lava
    {"fireDamage", true, true, true},    // hot floor
    {"drowningDamage", false, true, false},
    {{}, false, true, false},            // in wall
    {{}, true, true, false},             // cactus
    {"freezeDamage", false, true, false},
    {{}, true, true, false},             // berry bush
    {{}, true, true, false},             // player attack
    {{}, true, true, false},             // thorns
    {{}, true, true, false},             // bad respawn point
    {{}, true, true, false},             // arrow
    {"fallDamage", false, true, false},   // ender pearl
    {{}, true, true, false},             // mob attack
};
static_assert(std::size(types) == harm_count);

bool mode(std::uint8_t value) { return valid_player_mode(value, true); }

void started(LivingState& s, const Effect& effect) {
    static const auto absorption = effects::id("absorption").value();
    if (effect.id == absorption)
        s.absorption = std::max(s.absorption, 4.0f * static_cast<float>(effect.levels.front().amplifier + 1));
}

bool level_valid(const effects::Level& l) {
    return l.amplifier >= 0 && l.amplifier <= 255 && l.duration >= effects::infinite;
}

float maximum(const LivingState& s, Attribute a) {
    return static_cast<float>(attribute(s, a));
}
} // namespace

Equipment equipped(std::span<const contracts::ItemStack> inventory, std::uint8_t held) {
    if (held > 8) throw std::invalid_argument("hotbar slot");
    Equipment result;
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto slot = equipment::inventory_slot(static_cast<Slot>(i), held);
        if (slot >= inventory.size()) throw std::invalid_argument("player inventory size");
        result[i] = inventory[slot];
    }
    return result;
}

static attributes::Instance instance_of(const LivingState& s, Attribute a, const Equipment& items, bool creative, bool sprinting) {
    attributes::Instance instance{a, {}};
    auto& mods = instance.modifiers;
    if (creative && a == Attribute::block_interaction_range) mods.push_back(attributes::creative_block_range);
    if (creative && a == Attribute::entity_interaction_range) mods.push_back(attributes::creative_entity_range);
    if (sprinting && a == Attribute::movement_speed) mods.push_back(attributes::sprinting);
    if (s.frozen_ticks > 0 && a == Attribute::movement_speed)
        mods.push_back({"powder_snow", damage::frost_slowness(s.frozen_ticks), Operation::add_value});
    if (a == Attribute::attack_damage || a == Attribute::attack_speed) {
        const auto& hand = items[static_cast<std::size_t>(Slot::mainhand)];
        if (const auto w = hand.empty() ? std::nullopt : equipment::weapon(hand.item)) {
            if (a == Attribute::attack_damage) mods.push_back({"base_attack_damage", w->damage, Operation::add_value});
            else mods.push_back({"base_attack_speed", w->speed, Operation::add_value});
        }
    }
    if (a == Attribute::armor || a == Attribute::armor_toughness || a == Attribute::knockback_resistance) {
        for (const auto slot : {Slot::feet, Slot::legs, Slot::chest, Slot::head}) {
            const auto& stack = items[static_cast<std::size_t>(slot)];
            const auto* piece = stack.empty() ? nullptr : equipment::wearable(stack.item);
            if (!piece || piece->slot != slot) continue;
            const double value = a == Attribute::armor ? piece->armor : a == Attribute::armor_toughness
                ? piece->toughness : piece->knockback_resistance;
            // Worn armor contributes even an explicit zero toughness modifier.
            if (value || (a != Attribute::knockback_resistance && (piece->armor > 0 || piece->toughness > 0)))
                mods.push_back({equipment::armor_modifier(slot), value, Operation::add_value});
        }
    }
    for (const auto& effect : s.effects) {
        const auto mod = attributes::effect_modifier(effect.id, effect.levels.front().amplifier);
        if (mod && mod->attribute == a) mods.push_back(mod->modifier);
    }
    return instance;
}

double attribute(const LivingState& s, Attribute a, const Equipment& items, bool creative, bool sprinting) {
    const auto instance = instance_of(s, a, items, creative, sprinting);
    return instance.modifiers.empty() ? attributes::base(a) : attributes::value(instance);
}

std::optional<std::int32_t> amplifier(const LivingState& s, std::uint8_t id) {
    const auto it = std::ranges::lower_bound(s.effects, id, {}, &Effect::id);
    if (it == s.effects.end() || it->id != id) return std::nullopt;
    return it->levels.front().amplifier;
}

bool valid_effects(const std::vector<effects::Effect>& list) {
    if (list.size() > effects::count) return false;
    int previous = -1;
    for (const auto& effect : list) {
        if (effect.id >= effects::count || effect.id <= previous || effect.levels.empty() ||
            effect.levels.size() > 256 || effect.levels.front().duration == 0) return false;
        previous = effect.id;
        int higher = 256;
        for (const auto& level : effect.levels) {
            // An expired hidden level stays until it would be shown.
            if (!level_valid(level) || level.amplifier >= higher) return false;
            higher = level.amplifier;
        }
    }
    return true;
}

bool valid(const LivingState& s) {
    if (s.fire_ticks < damage::not_burning || s.fire_ticks > 32767 ||
        s.air < -19 || s.air > damage::max_air || s.frozen_ticks < 0 || s.frozen_ticks > damage::frozen_max ||
        s.hurt_cooldown < 0 || s.hurt_cooldown > 20 || !std::isfinite(s.last_hurt) || s.last_hurt < 0) return false;
    if (!valid_effects(s.effects)) return false;
    return s.health >= 0 && s.health <= maximum(s, Attribute::max_health) && s.dead == (s.health == 0) &&
           s.absorption >= 0 && s.absorption <= maximum(s, Attribute::max_absorption);
}

bool valid(const PlayerAvatar& p) {
    if (!p.portal.valid(p.dimension)) return false;
    if (p.awaiting_credits && (p.dimension != contracts::DimensionId::the_end || p.living.dead || p.portal.active() || p.seen_credits))
        return false;
    if (p.sleeping_at) {
        const auto bed = *p.sleeping_at;
        if (p.dimension != contracts::DimensionId::overworld || p.game_mode == 3 || p.living.dead ||
            p.portal.end_entry || p.portal.nether_entry || p.sleep_timer > 100 ||
            !contracts::within_border(bed) || bed.y < -64 || bed.y >= 320 ||
            p.position != contracts::Vec3{bed.x + .5, bed.y + .6875, bed.z + .5}) return false;
    } else if (p.sleep_timer && (p.sleep_timer < 100 || p.sleep_timer >= 110)) {
        return false;
    }
    if (p.respawn) {
        const auto& point = *p.respawn;
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(point.dimension)) ||
            !contracts::valid_spawn_point(point.position, point.angle)) return false;
        if (!point.forced) {
            if (point.dimension == contracts::DimensionId::overworld) {
                if (point.position.y < -64 || point.position.y >= 320) return false;
            } else if (point.dimension != contracts::DimensionId::the_nether ||
                       point.position.y < 0 || point.position.y >= 256) return false;
        }
    }
    if (p.last_death) {
        const auto& d = *p.last_death;
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(d.dimension)) ||
            !contracts::within_border(d.position) || d.position.y < -4096 || d.position.y > 4096) return false;
    }
    return valid(p.living) && static_cast<unsigned>(p.dimension) < contracts::dimension_count && contracts::within_border(p.position) &&
           std::abs(p.position.y) <= 4096 && std::isfinite(p.yaw) && p.pitch >= -90 && p.pitch <= 90 && mode(p.game_mode) && p.held < 9 &&
           std::isfinite(p.fall_distance) && p.fall_distance >= 0 && p.food >= 0 && p.food <= 20 &&
           p.saturation >= 0 && p.saturation <= static_cast<float>(p.food) && p.exhaustion >= 0 && p.exhaustion <= 40 &&
           p.food_timer >= 0 && p.food_timer < 80;
}

bool give(LivingState& s, std::uint8_t id, effects::Level level) {
    if (s.dead || id >= effects::count || !level_valid(level) || !level.duration) return false;
    auto it = std::ranges::lower_bound(s.effects, id, {}, &Effect::id);
    if (it == s.effects.end() || it->id != id) it = s.effects.insert(it, Effect{id, {level}});
    else if (!effects::give(*it, level)) return false;
    started(s, *it);
    return true;
}

bool clear(LivingState& s, std::optional<std::uint8_t> id) {
    return std::erase_if(s.effects, [&](const Effect& e) { return !id || *id == e.id; }) > 0;
}

void heal(LivingState& s, float amount) {
    if (!s.dead && amount > 0) s.health = std::min(maximum(s, Attribute::max_health), s.health + amount);
}

std::string_view damage_rule(Harm harm) noexcept {
    const auto index = static_cast<unsigned>(harm);
    return index < harm_count ? types[index].game_rule : std::string_view{};
}

Hit hurt(LivingState& s, Harm harm, float amount, const Equipment& items, Defense defense) {
    const auto index = static_cast<unsigned>(harm);
    if (s.dead || index >= harm_count || !std::isfinite(amount) || amount <= 0 || !mode(defense.game_mode) ||
        !defense.enabled || defense.immune) return {};
    if (!survival_like(defense.game_mode) && harm != Harm::kill && !(harm == Harm::void_ && defense.game_mode == 1)) return {};
    const auto& type = types[index];
    static const auto fire_resistance = effects::id("fire_resistance").value();
    static const auto resistance = effects::id("resistance").value();
    if (type.fire && amplifier(s, fire_resistance)) return {};

    // Compare raw amounts. A stronger hit in the first half of the cooldown
    // applies only the difference and does not restart the timer.
    const bool fresh = s.hurt_cooldown <= 10;
    float applied = fresh ? amount : amount - s.last_hurt;
    if (applied <= 0) return {};
    if (fresh) s.hurt_cooldown = 20;
    s.last_hurt = amount;
    const auto wear = type.armor ? damage::armor_wear(applied) : 0;
    if (type.armor) {
        const auto armor = static_cast<float>(std::floor(attribute(s, Attribute::armor, items)));
        const auto toughness = static_cast<float>(attribute(s, Attribute::armor_toughness, items));
        applied = damage::after_armor(applied, armor, toughness);
    }
    if (type.resistance) {
        if (const auto level = amplifier(s, resistance)) applied = damage::after_resistance(applied, *level);
        applied = damage::after_enchantments(applied, defense.protection);
    }
    const float absorbed = std::min(s.absorption, applied);
    s.absorption -= absorbed;
    applied -= absorbed;
    const float before = s.health;
    s.health = std::max(0.0f, before - applied);
    s.dead = s.health == 0;
    return {true, fresh, s.dead, before - s.health, absorbed, applied > 0 && type.armor ? 0.1f : 0.0f, wear, type.fire};
}

void begin_tick(LivingState& s) {
    if (s.dead) return;
    ++s.ticks_alive;
    if (s.hurt_cooldown > 0) --s.hurt_cooldown;
}

EffectTick tick_effects(LivingState& s, Defense defense) {
    return tick_effects(s, defense, defense);
}

EffectTick tick_effects(LivingState& s, Defense magic, Defense wither) {
    EffectTick out;
    static const auto absorption = effects::id("absorption").value();
    for (auto it = s.effects.begin(); it != s.effects.end();) {
        if (it->id == absorption && s.absorption <= 0) {
            it = s.effects.erase(it);
            continue;
        }
        const auto& shown = it->levels.front();
        const auto time = shown.duration == effects::infinite ? static_cast<std::int32_t>(s.ticks_alive % 0x7fffffff) : shown.duration;
        const auto level = shown.amplifier;
        if (!s.dead && effects::acts(it->id, time, level)) {
            const auto doubled = [level](float value) {
                return std::min(std::numeric_limits<float>::max(), std::ldexp(value, level));
            };
            const auto harm = [&](Harm cause, float amount) {
                const auto result = hurt(s, cause, amount, {}, cause == Harm::wither ? wither : magic);
                if (result.fresh) out.fresh = cause;
                if (result.lethal) out.death = cause;
            };
            // Stable effect ids across both versions (effects::names).
            switch (it->id) {
            case 5: heal(s, doubled(4)); break;
            case 6: harm(Harm::magic, doubled(6)); break;
            case 9: heal(s, 1); break;
            case 16: out.exhaustion = 0.005f * static_cast<float>(level + 1); break;
            case 18: if (s.health > 1) harm(Harm::magic, 1); break;
            case 19: harm(Harm::wither, 1); break;
            case 22: out.nutrition = std::min(level + 1, 20); break;
            default: break;
            }
        }
        const auto change = effects::tick(*it);
        if (change.ended) it = s.effects.erase(it);
        else {
            if (change.next) started(s, *it);
            ++it;
        }
    }
    return out;
}

void finish_tick(LivingState& s) {
    s.health = std::min(s.health, maximum(s, Attribute::max_health));
    s.absorption = std::min(s.absorption, maximum(s, Attribute::max_absorption));
}
} // namespace circuit::gameplay::living

namespace circuit::gameplay::player {
namespace attr = circuit::gameplay::attributes;

Attributes attributes(const PlayerInventory& inv, const GameData* data) {
    return attributes(inv, data, nullptr);
}

Attributes attributes(const PlayerInventory& inv, const GameData* data, const contracts::ItemStack* hand) {
    PlayerAvatar fallback;
    fallback.game_mode = 0;
    const auto& p = inv.avatar ? *inv.avatar : fallback;
    auto equipped = living::equipped(inv.slots, p.held);
    if (hand) equipped[static_cast<std::size_t>(equipment::Slot::mainhand)] = *hand;
    Attributes result;
    for (std::size_t i = 0; i < result.size(); ++i)
        result[i] = living::instance_of(p.living, static_cast<attr::Attribute>(i), equipped, p.game_mode == 1, p.sprinting);
    enchanted(data, inv, p, [&](std::size_t slot, const enchantments::Effects& effects, std::int32_t level) {
        for (const auto& effect : effects.attributes) {
            auto& mods = result[static_cast<std::size_t>(effect.attribute)].modifiers;
            const auto& name = effect.ids[slot];
            std::erase_if(mods, [&](const attr::Modifier& m) { return m.id == name; });
            mods.push_back({name, effect.amount.at(level), effect.operation});
        }
    }, hand);
    return result;
}

DigEffects dig_effects(const PlayerInventory& inv, const GameData* data) {
    DigEffects dig;
    if (inv.avatar) {
        const auto& living = inv.avatar->living;
        const auto level = [&](std::string_view name) {
            return living::amplifier(living, effects::id(name).value()).value_or(-1);
        };
        dig.haste = std::max(level("haste"), level("conduit_power"));
        dig.fatigue = level("mining_fatigue");
    }
    const auto all = attributes(inv, data);
    dig.efficiency = static_cast<float>(attr::value(all[static_cast<unsigned>(attr::Attribute::mining_efficiency)]));
    dig.submerged = static_cast<float>(attr::value(all[static_cast<unsigned>(attr::Attribute::submerged_mining_speed)]));
    return dig;
}
} // namespace circuit::gameplay::player

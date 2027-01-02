// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/player.hpp>
#include "item_wear.hpp"
#include "player_internal.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>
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
    {{}, true, true, false},             // fireworks
    {{}, true, true, false},             // trident
    {{}, true, true, false},             // lightning bolt
    {{}, false, true, false},            // flying into a wall
    {{}, true, true, false},             // explosion caused by a living entity
    {{}, true, true, false},             // explosion without a living owner
    {{}, false, true, false},            // sonic boom
    {"fireDamage", true, true, true},    // fireball
    {"fireDamage", true, true, true},    // fireball without a living owner
    {{}, false, true, false},            // instant damage from dragon breath
    {{}, true, true, false},             // wind charge contact
    {{}, true, true, false},             // llama spit
    {{}, true, true, false},             // wither skull
    {{}, true, true, false},             // mob projectile
    {{}, false, true, false},            // guardian indirect magic
    {{}, false, true, false},            // generic
    {{}, false, true, false},            // cramming
    {"fireDamage", true, true, true},    // campfire
    {{}, false, true, false},            // outside the border
    {{}, true, true, false},             // drying out
    {"fallDamage", false, true, false},   // stalagmite
    {{}, true, true, false},             // falling anvil
    {{}, true, true, false},             // falling block
    {{}, true, true, false},             // falling stalactite
    {{}, true, true, false},             // sting
    {{}, true, true, false},             // thrown
    {{}, true, true, false},             // mace smash
    {{}, true, true, false}, // arrow without a source
    {{}, true, true, false}, // bad respawn point without a source
    {{}, false, true, false}, // dragon breath without a source
    {"fallDamage", false, true, false}, // ender pearl without a source
    {{}, true, true, false}, // explosion without a source
    {"fireDamage", true, true, true}, // fireball without a source
    {{}, true, true, false}, // fireworks without a source
    {{}, false, true, false}, // indirect magic without a source
    {{}, true, true, false}, // mob attack without a source
    {{}, true, true, false}, // mob attack no aggro without a source
    {{}, true, true, false}, // mob projectile without a source
    {{}, true, true, false}, // player attack without a source
    {{}, true, true, false}, // player explosion without a source
    {{}, false, true, false}, // sonic boom without a source
    {{}, true, true, false}, // spit without a source
    {{}, true, true, false}, // thorns without a source
    {{}, true, true, false}, // trident without a source
    {"fireDamage", true, true, true}, // unattributed fireball without a source
    {{}, true, true, false}, // wind charge without a source
    {{}, true, true, false}, // wither skull without a source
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

std::string modifier_name(std::string_view id) {
    if (id.starts_with("minecraft:")) id.remove_prefix(10);
    return std::string(id);
}

// The base and the modifiers that commands left.
void add_saved(const LivingState& s, attributes::Instance& instance) {
    if (s.attributes.empty()) return;
    const auto* own = s.attributes.find(attributes::key(instance.attribute));
    if (!own) return;
    instance.base = own->base;
    for (const auto& m : own->modifiers)
        if (!m.derived) instance.modifiers.push_back({modifier_name(m.id), m.amount, m.operation});
}

contracts::SavedAttributes bases_only(const contracts::SavedAttributes& saved) {
    std::vector<contracts::SavedAttribute> kept;
    for (const auto& entry : saved.entries())
        if (entry.base) kept.push_back({entry.key, entry.base, {}});
    return *contracts::SavedAttributes::make(std::move(kept));
}

static attributes::Instance instance_of(const LivingState& s, Attribute a, const Equipment& items, bool creative, bool sprinting,
                                        const GameData* data = nullptr) {
    // A component replaces what the item gives by itself, also an empty one.
    const auto own = [&](const contracts::ItemStack& stack) {
        return !stack.empty() && !(data && data->attributes_of && data->attributes_of(stack.components));
    };
    attributes::Instance instance{a, {}};
    auto& mods = instance.modifiers;
    if (creative && a == Attribute::block_interaction_range) mods.push_back(attributes::creative_block_range);
    if (creative && a == Attribute::entity_interaction_range) mods.push_back(attributes::creative_entity_range);
    if (sprinting && a == Attribute::movement_speed) mods.push_back(attributes::sprinting);
    if (s.frozen_ticks > 0 && a == Attribute::movement_speed)
        mods.push_back({"powder_snow", damage::frost_slowness(s.frozen_ticks), Operation::add_value});
    if (a == Attribute::attack_damage || a == Attribute::attack_speed) {
        const auto& hand = items[static_cast<std::size_t>(Slot::mainhand)];
        if (const auto w = !own(hand) ? std::nullopt : equipment::weapon(hand.item)) {
            if (a == Attribute::attack_damage) mods.push_back({"base_attack_damage", w->damage, Operation::add_value});
            else mods.push_back({"base_attack_speed", w->speed, Operation::add_value});
        }
    }
    if (a == Attribute::armor || a == Attribute::armor_toughness || a == Attribute::knockback_resistance) {
        for (const auto slot : {Slot::feet, Slot::legs, Slot::chest, Slot::head}) {
            const auto& stack = items[static_cast<std::size_t>(slot)];
            const auto* piece = !own(stack) ? nullptr : equipment::wearable(stack.item);
            if (!piece || piece->slot != slot) continue;
            const double value = a == Attribute::armor ? piece->armor : a == Attribute::armor_toughness
                ? piece->toughness : piece->knockback_resistance;
            // Worn armor contributes even an explicit zero toughness modifier.
            if (value || (a != Attribute::knockback_resistance && (piece->armor > 0 || piece->toughness > 0)))
                mods.push_back({std::string(equipment::armor_modifier(slot)), value, Operation::add_value});
        }
    }
    for (const auto& worn : s.worn)
        if (worn.attribute == a && !worn.silent) mods.push_back(worn.modifier);
    add_saved(s, instance);
    for (const auto& effect : s.effects) {
        const auto mod = attributes::effect_modifier(effect.id, effect.levels.front().amplifier);
        if (mod && mod->attribute == a) mods.push_back(mod->modifier);
    }
    return instance;
}

std::vector<attributes::Modifier> worn_modifiers(const Equipment& items, Attribute a, const GameData* data) {
    auto mods = instance_of({}, a, items, false, false, data).modifiers;
    if (data && data->attributes_of)
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (items[i].empty() || items[i].components.empty()) continue;
            for (auto& m : data->attributes_of(items[i].components).value_or(std::vector<attributes::ItemModifier>{}))
                if (m.attribute == a && equipment::in_group(static_cast<Slot>(i), m.group) && std::isfinite(m.modifier.amount))
                    mods.push_back(std::move(m.modifier));
        }
    return mods;
}

double attribute(const LivingState& s, Attribute a, const Equipment& items, bool creative, bool sprinting) {
    const auto instance = instance_of(s, a, items, creative, sprinting);
    return attributes::value(instance);
}

std::optional<std::int32_t> amplifier(const LivingState& s, std::uint8_t id) {
    const auto it = std::ranges::lower_bound(s.effects, id, {}, &Effect::id);
    if (it == s.effects.end() || it->id != id) return std::nullopt;
    return it->levels.front().amplifier;
}

// A spectral arrow with Duration=0 still gives one visible effect entry
// on impact. It expires on the next living turn without a duration pulse.
static bool transient_glow(std::uint8_t id, const effects::Level& level) noexcept {
    static const auto glow = effects::id("glowing").value();
    return id == glow && level == effects::Level{};
}

bool valid_effects(const std::vector<effects::Effect>& list) {
    if (list.size() > effects::count) return false;
    int previous = -1;
    for (const auto& effect : list) {
        if (effect.id >= effects::count || effect.id <= previous || effect.levels.empty() ||
            effect.levels.size() > 256) return false;
        if (!effect.levels.front().duration &&
            (effect.levels.size() != 1 || !transient_glow(effect.id, effect.levels.front()))) return false;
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
    if (!(p.stride.distance >= 0 && p.stride.distance < 0x1p30f) || std::signbit(p.stride.distance) ||
        p.stride.next < 1 || p.stride.next > static_cast<std::int32_t>(p.stride.distance) + 1) return false;
    if (p.loading > client_loading_turns) return false;
    // The last accepted step. Gliders may move 17 blocks at once, and two
    // game rules allow anybody more (player::furthest_move).
    const auto v = p.recent_motion;
    if (!(v.x * v.x + v.y * v.y + v.z * v.z <= player::widest_move * player::widest_move)) return false;
    if (p.glide) {
        const auto m = p.glide->motion;
        if (p.glide->wear_ticks >= 20 || !(m.x * m.x + m.y * m.y + m.z * m.z <= 100.0)) return false;
    }
    const auto boost = p.spin_motion;
    if (!(p.vertical_motion >= -4. && p.vertical_motion <= 0.)) return false;
    // Bound the impulse independently of the pre-existing fall.
    const auto y = boost.y - p.vertical_motion;
    if (boost != contracts::Vec3{} &&
        (p.spin_ticks != 20 || !(boost.x * boost.x + y * y + boost.z * boost.z <= 193. * 193.)))
        return false;
    if (p.spin_ticks) {
        const auto& held = p.spin_weapon;
        const auto version = held.components.protocol();
        if (p.spin_slot < contracts::hotbar_first || p.spin_slot > contracts::offhand_slot ||
            p.spin_ticks > 20 || held.item != items::trident ||
            (!held.components.empty() && version != 769 && version != 772) || !item_wear::fits(held, version))
            return false;
    } else if (p.spin_slot || p.spin_weapon != contracts::ItemStack{}) return false;
    if (!p.portal.valid(p.dimension)) return false;
    if (p.awaiting_credits && (p.dimension != contracts::DimensionId::the_end || p.living.dead || p.portal.active() || p.seen_credits))
        return false;
    if (p.sleeping_at) {
        const auto bed = *p.sleeping_at;
        if (p.dimension != contracts::DimensionId::overworld || p.game_mode == 3 || p.living.dead ||
            p.portal.end_entry || p.portal.nether_entry || p.sleep_timer > 100 ||
            !contracts::within_border(bed) || bed.y < -64 || bed.y >= 320) return false;
        // On 1.21.8 a rider sleeps where they left the vehicle, a few blocks
        // from the pillow (creatures/bed_from_vehicle).
        constexpr double nearby = 8;
        if (!(std::abs(p.position.x - (bed.x + .5)) <= nearby && std::abs(p.position.y - (bed.y + .6875)) <= nearby &&
              std::abs(p.position.z - (bed.z + .5)) <= nearby)) return false;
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
    if (s.dead || id >= effects::count || !level_valid(level) || (!level.duration && !transient_glow(id, level)))
        return false;
    auto it = std::ranges::lower_bound(s.effects, id, {}, &Effect::id);
    if (it == s.effects.end() || it->id != id) it = s.effects.insert(it, Effect{id, {level}});
    else if (!level.duration || !effects::give(*it, level)) return false;
    started(s, *it);
    // Its modifier takes the place of a command's with the same id.
    if (!s.attributes.empty())
        if (const auto change = attributes::effect_modifier(id, level.amplifier))
            s.attributes = s.attributes.without_modifier(attributes::key(change->attribute), "minecraft:" + change->modifier.id);
    return true;
}

bool clear(LivingState& s, std::optional<std::uint8_t> id) {
    return std::erase_if(s.effects, [&](const Effect& e) { return !id || *id == e.id; }) > 0;
}

void heal(LivingState& s, float amount) {
    if (!s.dead && amount > 0) s.health = std::min(maximum(s, Attribute::max_health), s.health + amount);
}

bool fiery(Harm harm) noexcept {
    const auto index = static_cast<unsigned>(harm);
    return index < harm_count && types[index].fire;
}

std::string_view damage_rule(Harm harm) noexcept {
    const auto index = static_cast<unsigned>(harm);
    return index < harm_count ? types[index].game_rule : std::string_view{};
}

std::int32_t damage_units(float amount) noexcept {
    if (!(amount > 0) || !(amount < std::numeric_limits<float>::max())) return 0;
    constexpr auto limit = std::numeric_limits<std::int32_t>::max();
    // The product rounds as binary32 before the integer conversion.
    if (amount >= static_cast<float>(limit) / 10.f) return limit;
    return static_cast<std::int32_t>(std::floor(static_cast<double>(amount * 10.f) + .5));
}

void DamageStatistics::include(const DamageStatistics& other) noexcept {
    const auto plus = [](std::int32_t a, std::int32_t b) {
        return static_cast<std::int32_t>(std::clamp<std::int64_t>(std::int64_t{a} + b, 0,
                                         std::numeric_limits<std::int32_t>::max()));
    };
    taken = plus(taken, other.taken);
    absorbed = plus(absorbed, other.absorbed);
    resisted = plus(resisted, other.resisted);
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
    // A helmet takes a quarter of what falls on it (both official servers).
    const bool struck = (harm == Harm::falling_anvil || harm == Harm::falling_block || harm == Harm::falling_stalactite) &&
                        !items[static_cast<std::size_t>(Slot::head)].empty();
    const auto helmet = struck ? damage::armor_wear(applied) : 0;
    if (struck) applied *= .75f;
    const auto wear = type.armor ? damage::armor_wear(applied) : 0;
    if (type.armor) {
        const auto armor = static_cast<float>(std::floor(attribute(s, Attribute::armor, items)));
        const auto toughness = static_cast<float>(attribute(s, Attribute::armor_toughness, items));
        applied = damage::after_armor(applied, armor, toughness, defense.armor_adjustment);
    }
    float resisted{};
    if (type.resistance) {
        if (const auto level = amplifier(s, resistance)) {
            const auto previous = applied;
            applied = damage::after_resistance(applied, *level);
            resisted = previous - applied;
        }
        if (harm != Harm::sonic_boom && harm != Harm::bare_sonic_boom) applied = damage::after_enchantments(applied, defense.protection);
    }
    const float absorbed = std::min(s.absorption, applied);
    s.absorption -= absorbed;
    applied -= absorbed;
    const float before = s.health;
    s.health = std::max(0.0f, before - applied);
    s.dead = s.health == 0;
    const auto stats = harm == Harm::kill ? DamageStatistics{} :
        DamageStatistics{damage_units(applied), damage_units(absorbed), damage_units(resisted)};
    return {true, fresh, s.dead, before - s.health, absorbed, applied > 0 && type.armor ? 0.1f : 0.0f, wear, type.fire, stats, helmet};
}

bool block(LivingState& s) {
    if (s.hurt_cooldown > 10) return false;
    s.hurt_cooldown = 20;
    s.last_hurt = 0;
    return true;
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
                out.statistics.include(result.statistics);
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
        result[i] = living::instance_of(p.living, static_cast<attr::Attribute>(i), equipped, p.game_mode == 1, p.sprinting, data);
    enchanted(data, inv, p, [&](std::size_t slot, const enchantments::Effects& effects, std::int32_t level) {
        const auto add = [&](const enchantments::AttributeEffect& effect) {
            auto& mods = result[static_cast<std::size_t>(effect.attribute)].modifiers;
            const auto& name = effect.ids[slot];
            std::erase_if(mods, [&](const attr::Modifier& m) { return m.id == name; });
            mods.push_back({name, effect.amount.at(level), effect.operation});
        };
        for (const auto& effect : effects.attributes) add(effect);
        if (effects.soul && p.footsteps.traction && level == p.footsteps.soul) {
            add(effects.soul->speed);
            add(effects.soul->efficiency);
        }
    }, hand);
    return result;
}

void wear(const PlayerInventory& inv, PlayerAvatar& p, const GameData* data) {
    if (!data || !data->attributes_of) return;
    auto& worn = p.living.worn;
    for (std::size_t i = 0; i < equipment::slot_count; ++i) {
        const auto slot = static_cast<equipment::Slot>(i);
        const auto& stack = inv.slots[equipment::inventory_slot(slot, p.held)];
        std::vector<attr::ItemModifier> mods;
        if (!stack.empty() && !stack.components.empty()) mods = data->attributes_of(stack.components).value_or(mods);
        std::erase_if(mods, [&](const attr::ItemModifier& m) {
            return !equipment::in_group(slot, m.group) || m.modifier.id.size() > contracts::SavedAttributes::max_id ||
                !std::isfinite(m.modifier.amount);
        });
        if (mods.size() > LivingState::max_worn / equipment::slot_count) mods.resize(LivingState::max_worn / equipment::slot_count);
        const auto own = [&](const WornModifier& w) { return w.slot == slot; };
        if (std::ranges::equal(worn | std::views::filter(own), mods, [](const WornModifier& w, const attr::ItemModifier& m) {
                return w.attribute == m.attribute && w.modifier == m.modifier;
            })) continue;
        const auto silence = [&](attr::Attribute attribute, std::string_view id) {
            for (auto& w : worn)
                if (w.attribute == attribute && w.modifier.id == id) w.silent = true;
            auto& saved = p.living.attributes;
            if (!saved.empty())
                saved = saved.without_modifier(attr::key(attribute), id.contains(':') ? std::string(id) : "minecraft:" + std::string(id));
        };
        const auto before = worn;
        for (const auto& w : before)
            if (own(w)) silence(w.attribute, w.modifier.id);
        std::erase_if(worn, own);
        for (auto& m : mods) {
            silence(m.attribute, m.modifier.id);
            worn.push_back({slot, m.attribute, std::move(m.modifier)});
        }
    }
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
    dig.breaking = static_cast<float>(attr::value(all[static_cast<unsigned>(attr::Attribute::block_break_speed)]));
    dig.submerged = static_cast<float>(attr::value(all[static_cast<unsigned>(attr::Attribute::submerged_mining_speed)]));
    return dig;
}
} // namespace circuit::gameplay::player

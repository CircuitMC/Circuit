// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/attributes.hpp>
#include <circuit/gameplay/creature_attributes.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/living.hpp>
#include "creature_attribute_data.hpp"
#include <algorithm>

namespace circuit::gameplay {
namespace {
using contracts::AttributeKey;
using contracts::AttributeModifier;
using contracts::AttributeOperation;
constexpr std::string_view spawn_bonus = "minecraft:random_spawn_bonus";

// The amount of an active effect with this modifier, if there is one.
std::optional<double> effect_amount(const Entity& body, AttributeKey key, const AttributeModifier& m) {
    constexpr std::string_view space = "minecraft:";
    if (!m.id.starts_with("minecraft:effect.")) return {};
    for (const auto& effect : body.animal_effects()) {
        if (effect.levels.empty()) continue;
        const auto made = attributes::effect_modifier(effect.id, effect.levels.front().amplifier);
        if (made && attributes::name(made->attribute) == contracts::attribute_name(key) &&
            m.id.substr(space.size()) == made->modifier.id && m.operation == made->modifier.operation)
            return made->modifier.amount;
    }
    return {};
}

std::optional<double> bonus(const Entity& body, AttributeKey key) {
    if (key == AttributeKey::knockback_resistance)
        return body.undead_family() ? body.undead().loadout.get().knockback_bonus : std::nullopt;
    if (key != AttributeKey::follow_range) return {};
    if (body.undead_family()) return body.undead().loadout.get().follow_bonus;
    if (body.has_ground_body()) return body.hostile_mob().follow_bonus;
    if (body.fish_family()) return body.fish().follow_bonus;
    if (body.kind == EntityKind::endermite) return body.endermite().traits.follow_bonus;
    return body.animal_traits().follow_bonus;
}

bool take_bonus(Entity& body, AttributeKey key, const AttributeModifier& m) {
    const bool push = key == AttributeKey::knockback_resistance;
    if (m.id != spawn_bonus || m.operation != (push ? AttributeOperation::add_value : AttributeOperation::add_multiplied_base) ||
        (!push && key != AttributeKey::follow_range)) return false;
    if (body.undead_family()) {
        auto gear = body.undead().loadout.get();
        (push ? gear.knockback_bonus : gear.follow_bonus) = m.amount;
        return body.undead().loadout.set(std::move(gear));
    }
    if (push) return false;
    if (body.has_ground_body()) body.hostile_mob().follow_bonus = m.amount;
    else if (body.fish_family()) body.fish().follow_bonus = m.amount;
    else if (body.kind == EntityKind::endermite) body.endermite().traits.follow_bonus = m.amount;
    else {
        auto traits = body.animal_traits();
        traits.follow_bonus = m.amount;
        return body.set_animal_traits(traits);
    }
    return true;
}
} // namespace

bool import_attributes(Entity& body, std::vector<contracts::SavedAttribute> list, std::int32_t protocol) {
    // Check the list as it came: the fields below accept finite numbers only.
    const auto read = contracts::SavedAttributes::make(list);
    if (!read || !read->supports(protocol) || !body.matches_kind() || !body.living_body()) return false;
    auto next = body;
    for (auto& entry : list) {
        for (auto& m : entry.modifiers)
            m.derived = effect_amount(next, entry.key, m).has_value() || take_bonus(next, entry.key, m);
        if (entry.key == AttributeKey::spawn_reinforcements && entry.base && next.zombie_family()) {
            auto gear = next.undead().loadout.get();
            gear.reinforcements = entry.base;
            if (next.undead().loadout.set(std::move(gear))) entry.base.reset();
        }
    }
    auto kept = contracts::SavedAttributes::make(std::move(list));
    if (!kept || !next.set_saved_attributes(std::move(*kept))) return false;
    body = std::move(next);
    return true;
}

std::vector<contracts::SavedAttribute> export_attributes(const Entity& body) {
    const auto saved = body.saved_attributes().entries();
    std::vector<contracts::SavedAttribute> out(saved.begin(), saved.end());
    for (auto& entry : out) {
        std::erase_if(entry.modifiers, [&](auto& m) {
            if (!m.derived) return false;
            const auto now = m.id == spawn_bonus ? bonus(body, entry.key) : effect_amount(body, entry.key, m);
            if (!now) return true;
            m.amount = *now;
            m.derived = false;
            return false;
        });
        if (entry.key == AttributeKey::spawn_reinforcements && !entry.base && body.zombie_family())
            entry.base = body.undead().loadout.get().reinforcements;
    }
    return out;
}

std::optional<double> own_attribute(const Entity& body, AttributeKey key, std::int32_t protocol) {
    using enum AttributeKey;
    if (!body.matches_kind() || !body.living_body() || !contracts::attribute_exists(key, protocol)) return {};
    if (key == max_health) return body.own_health();
    if (key == spawn_reinforcements && body.zombie_family()) return body.undead().loadout.get().reinforcements.value_or(0.);
    if (equine(body.kind) && (key == movement_speed || key == jump_strength)) {
        const auto& horse = std::get<contracts::MountData>(body.mob().equipped().profile.data);
        return key == movement_speed ? static_cast<double>(horse.speed) : horse.jump;
    }
    if (body.slime_family() && (key == movement_speed || key == attack_damage)) {
        const auto size = body.mob().slime.size;
        return key == attack_damage ? static_cast<double>(size) : static_cast<double>(ground_body(body).speed);
    }
    // Chosen with the bonus when a wither skeleton spawns by itself.
    if (body.kind == EntityKind::wither_skeleton && key == attack_damage && body.undead().loadout.get().follow_bonus) return 4.;
    auto kind = entity_type_name(body.kind, 0);
    if (constexpr std::string_view space = "minecraft:"; kind.starts_with(space)) kind.remove_prefix(space.size());
    const auto it = std::ranges::find_if(detail::kind_attributes, [&](const auto& row) { return row.key == key && row.kind == kind; });
    if (it != detail::kind_attributes.end()) {
        if (it->base == detail::no_attribute || (body.kind == EntityKind::ghast && key == flying_speed && protocol == 769)) return {};
        return it->base;
    }
    switch (key) {
    case armor: case armor_toughness: case attack_knockback: case explosion_knockback_resistance: case knockback_resistance:
    case max_absorption: case movement_efficiency: case oxygen_bonus: case water_movement_efficiency:
    case waypoint_transmit_range: return 0.;
    case burning_time: case fall_damage_multiplier: case scale: return 1.;
    case follow_range: return 16.;
    case gravity: return .08;
    case jump_strength: return static_cast<double>(.42f);
    case movement_speed: return static_cast<double>(.3f);
    case safe_fall_distance: return 3.;
    case step_height: return .6;
    case camera_distance: return 4.;
    default: return {};
    }
}

std::optional<AttributeReading> read_attribute(const Entity& body, AttributeKey key, std::int32_t protocol, const GameData* data) {
    const auto own = own_attribute(body, key, protocol);
    if (!own) return {};
    AttributeReading out{*own, 0, {}};
    const auto add = [&](AttributeModifier m) {
        if (!std::ranges::contains(out.modifiers, m.id, &AttributeModifier::id)) out.modifiers.push_back(std::move(m));
    };
    if (const auto* saved = body.saved_attributes().find(key)) {
        out.base = saved->base.value_or(*own);
        for (auto m : saved->modifiers) {
            if (m.derived) {
                const auto now = m.id == spawn_bonus ? bonus(body, key) : effect_amount(body, key, m);
                if (!now) continue;
                m.amount = *now;
                m.derived = false;
            }
            add(std::move(m));
        }
    }
    if (const auto now = bonus(body, key))
        add({std::string(spawn_bonus), *now, key == AttributeKey::knockback_resistance ? AttributeOperation::add_value
                                                                                       : AttributeOperation::add_multiplied_base});
    const auto whole = [](const std::string& id) { return id.contains(':') ? id : "minecraft:" + id; };
    if (const auto attribute = attributes::by_key(key)) {
        for (const auto& effect : body.animal_effects()) {
            if (effect.levels.empty()) continue;
            const auto made = attributes::effect_modifier(effect.id, effect.levels.front().amplifier);
            if (made && made->attribute == *attribute) add({whole(made->modifier.id), made->modifier.amount, made->modifier.operation});
        }
        living::Equipment gear{};
        const auto wear = [&](const auto& worn) { for (std::size_t i = 0; i < std::min(gear.size(), worn.size()); ++i) gear[i] = worn[i]; };
        if (body.undead_family()) wear(body.undead().loadout.get().equipment);
        else if (equipped_kind(body.kind) && !equine(body.kind)) wear(body.mob().equipped().profile.gear);
        for (auto& m : living::worn_modifiers(gear, *attribute, data)) add({whole(m.id), m.amount, m.operation});
    }
    const auto range = contracts::attribute_range(key);
    out.value = std::clamp(contracts::combine_attribute(out.base, out.modifiers), range.minimum, range.maximum);
    return out;
}

bool write_attributes(Entity& body, contracts::SavedAttributes list) {
    auto next = body;
    if (!next.set_saved_attributes(std::move(list))) return false;
    const auto most = next.maximum_health();
    if (animal_species(next.kind)) {
        // A part of a heart is kept beside the last hit. An unhurt animal gets
        // the loss as that hit, which weighs nothing outside the hurt window.
        auto last = next.animal_last_hit();
        if (!last && !next.animal().injury.landed && most != std::floor(most))
            last = std::max(1.f, static_cast<float>(AnimalInjury::maximum(next.kind)) - std::ceil(most));
        if (next.animal_health() > most && !next.set_animal_health(most, last)) return false;
    } else {
        auto& hp = next.undead_family() ? next.undead().health : next.has_ground_body() ? next.hostile_mob().health :
                   next.fish_family() ? next.fish().health : next.endermite().health;
        hp = std::min(hp, most);
    }
    body = std::move(next);
    return true;
}

bool write_base(Entity& body, AttributeKey key, std::optional<double> base) {
    if (key == AttributeKey::spawn_reinforcements && body.zombie_family()) {
        auto gear = body.undead().loadout.get();
        gear.reinforcements = base;
        return body.undead().loadout.set(std::move(gear));
    }
    auto list = body.saved_attributes().with_base(key, base);
    return list && write_attributes(body, std::move(*list));
}

} // namespace circuit::gameplay

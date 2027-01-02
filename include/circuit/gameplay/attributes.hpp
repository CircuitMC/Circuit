// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/saved_attributes.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Attributes of players. The attributes the server keeps for players, with
// a player's base and each attribute's range (minecraft.wiki "Attribute";
// PrismarineJS minecraft-data attributes.json), the modifiers of creative
// mode, sprinting and status effects, and an attribute's value from its base
// and modifiers, as both official servers send them
// (circuit-clienttest/attributes.js, attributes-join.js and
// attributes-order.js, both versions identical).
namespace circuit::gameplay::attributes {

// In the registry's order, the same on both versions (their ids differ: the
// wire adapter maps them). 1.21.4 has no camera distance.
enum class Attribute : std::uint8_t {
    armor,
    armor_toughness,
    attack_damage,
    attack_knockback,
    attack_speed,
    block_break_speed,
    block_interaction_range,
    burning_time,
    camera_distance,
    explosion_knockback_resistance,
    entity_interaction_range,
    fall_damage_multiplier,
    gravity,
    jump_strength,
    knockback_resistance,
    luck,
    max_absorption,
    max_health,
    mining_efficiency,
    movement_efficiency,
    movement_speed,
    oxygen_bonus,
    safe_fall_distance,
    scale,
    sneaking_speed,
    step_height,
    submerged_mining_speed,
    sweeping_damage_ratio,
    water_movement_efficiency,
};
inline constexpr std::size_t count = 29;
// The name without its namespace, and an attribute by name (with or without "minecraft:").
std::string_view name(Attribute a) noexcept;
std::optional<Attribute> by_name(std::string_view name) noexcept;
// The key of the saved lists, and the attribute of a key if players have it.
contracts::AttributeKey key(Attribute a) noexcept;
std::optional<Attribute> by_key(contracts::AttributeKey key) noexcept;
// Whether the release has the attribute.
bool available(Attribute a, std::int32_t protocol) noexcept;
// A player's base value, as the official servers send it (movement speed
// 0.1 as a float, widened).
double base(Attribute a) noexcept;
// Whether the official servers send the attribute to clients. Attack damage,
// attack knockback and knockback resistance they keep to themselves:
// strength and weakness send no attributes, and netherite armor's knockback
// resistance is not sent (client/armor, survival/modifiers).
bool synced(Attribute a) noexcept;

using Operation = contracts::AttributeOperation;
struct Modifier {
    std::string id; // without "minecraft:"
    double amount{};
    Operation operation{};
    bool operator==(const Modifier&) const = default;
};
// A modifier of an item's attribute_modifiers component and the slot group
// it works in: any, mainhand, offhand, hand, feet, legs, chest, head, armor,
// body or saddle, by this index.
struct ItemModifier {
    Attribute attribute{};
    std::uint8_t group{};
    Modifier modifier;
    bool operator==(const ItemModifier&) const = default;
};
// An attribute a player has, with its modifiers in the order they were added.
struct Instance {
    Attribute attribute{};
    std::vector<Modifier> modifiers;
    std::optional<double> base{}; // set by a command, otherwise the player's own
    bool operator==(const Instance&) const = default;
};
// The base plus the added values, times one plus the multiples of the base,
// times one plus each multiple of the total, within the attribute's range.
double value(const Instance& instance) noexcept;
double base(const Instance& instance) noexcept;

// Creative mode's longer reach of blocks and entities, and sprinting's speed.
inline const Modifier creative_block_range{"creative_mode_block_range", 0.5, Operation::add_value};
inline const Modifier creative_entity_range{"creative_mode_entity_range", 2.0, Operation::add_value};
inline const Modifier sprinting{"sprinting", static_cast<double>(0.3f), Operation::add_multiplied_total};

// The modifier a status effect adds at an amplifier, if any: speed and
// slowness the movement speed, haste and mining fatigue the attack speed (as
// multiples of the total), jump boost the safe fall distance, health boost
// the maximum health, absorption the maximum absorption, luck and bad luck
// the luck (added values), each by the amplifier plus one; strength and
// weakness the attack damage (by minecraft.wiki: the official servers do
// not send it).
struct EffectModifier {
    Attribute attribute{};
    Modifier modifier;
};
std::optional<EffectModifier> effect_modifier(std::uint8_t effect, std::int32_t amplifier) noexcept;

} // namespace circuit::gameplay::attributes

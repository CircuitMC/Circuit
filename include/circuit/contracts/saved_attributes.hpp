// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The attributes that a living entity keeps in a saved world: a base of its
// own where it has one, and its modifiers in order. Creatures store the list
// beside their payload and players may store it in their record.
namespace circuit::contracts {

// The registry of 1.21.8 in its order, which is also the order on disk. New
// names go to the end.
enum class AttributeKey : std::uint8_t {
    armor, armor_toughness, attack_damage, attack_knockback, attack_speed, block_break_speed,
    block_interaction_range, burning_time, camera_distance, explosion_knockback_resistance,
    entity_interaction_range, fall_damage_multiplier, flying_speed, follow_range, gravity, jump_strength,
    knockback_resistance, luck, max_absorption, max_health, mining_efficiency, movement_efficiency,
    movement_speed, oxygen_bonus, safe_fall_distance, scale, sneaking_speed, spawn_reinforcements,
    step_height, submerged_mining_speed, sweeping_damage_ratio, tempt_range, water_movement_efficiency,
    waypoint_transmit_range, waypoint_receive_range, count
};
inline constexpr std::size_t attribute_keys = static_cast<std::size_t>(AttributeKey::count);

// Without the namespace, and by name with or without it.
[[nodiscard]] std::string_view attribute_name(AttributeKey key) noexcept;
// Whether clients are told about it (creatures/saved_attributes).
[[nodiscard]] bool attribute_synced(AttributeKey key) noexcept;
[[nodiscard]] std::optional<AttributeKey> attribute_key(std::string_view name) noexcept;
// 1.21.4 lacks the camera distance and the two waypoint ranges.
[[nodiscard]] bool attribute_exists(AttributeKey key, std::int32_t protocol) noexcept;
struct AttributeRange {
    double minimum{}, maximum{};
    // What is no number is the minimum (commands/overflow).
    [[nodiscard]] constexpr double hold(double value) const noexcept {
        return value != value ? minimum : std::clamp(value, minimum, maximum);
    }
};
[[nodiscard]] AttributeRange attribute_range(AttributeKey key) noexcept;

enum class AttributeOperation : std::uint8_t { add_value, add_multiplied_base, add_multiplied_total };

struct AttributeModifier {
    std::string id; // the whole resource id
    double amount{};
    AttributeOperation operation{};
    // The modifier comes from an effect, or lies in a field that the payload
    // has for it. The entry keeps its place in the list and is not counted.
    bool derived{};
    [[nodiscard]] bool operator==(const AttributeModifier&) const noexcept;
};

// A modifier that is not saved with the attribute: from a payload field, a
// worn piece, an age.
struct AttributeTerm {
    double amount{};
    AttributeOperation operation{};
};

struct SavedAttribute {
    AttributeKey key{};
    // Empty: the value that the kind, or the payload, gives.
    std::optional<double> base{};
    std::vector<AttributeModifier> modifiers{};
    [[nodiscard]] bool operator==(const SavedAttribute&) const noexcept;
};

// The base plus the added values, times one plus the multiples of the base,
// times one plus each multiple of the total. Lists may hold any records with
// an amount and an operation; derived ones are passed over.
template<class... Lists>
[[nodiscard]] double combine_attribute(double base, const Lists&... lists) noexcept {
    const auto each = [&](AttributeOperation operation, auto&& act) {
        [[maybe_unused]] const auto walk = [&](const auto& list) {
            for (const auto& m : list) {
                if constexpr (requires { m.derived; }) if (m.derived) continue;
                if (m.operation == operation) act(m.amount);
            }
        };
        (walk(lists), ...);
    };
    double value = base, times = 1.0;
    each(AttributeOperation::add_value, [&](double amount) { value += amount; });
    each(AttributeOperation::add_multiplied_base, [&](double amount) { times += amount; });
    value *= times;
    each(AttributeOperation::add_multiplied_total, [&](double amount) { value *= 1.0 + amount; });
    if (value != value) {
        // Finite amounts can overflow and then cancel to no number. The
        // official servers add every multiple of the sum by itself, which
        // may stay finite (commands/overflow). A number never comes here.
        value = base;
        each(AttributeOperation::add_value, [&](double amount) { value += amount; });
        const double sum = value;
        each(AttributeOperation::add_multiplied_base, [&](double amount) { value += sum * amount; });
        each(AttributeOperation::add_multiplied_total, [&](double amount) { value *= 1.0 + amount; });
    }
    return value;
}

// An immutable list. Copies share it, and an empty one allocates nothing.
class SavedAttributes {
public:
    // A list beyond these limits is refused as a whole, never cut.
    static constexpr std::size_t max_modifiers = 64; // of one attribute
    static constexpr std::size_t max_id = 256;       // bytes of a modifier id

    SavedAttributes() = default;
    // Empty when a key or a modifier id appears twice, an id is malformed, a
    // number is not finite or a limit is exceeded.
    [[nodiscard]] static std::optional<SavedAttributes> make(std::vector<SavedAttribute> entries);

    [[nodiscard]] std::span<const SavedAttribute> entries() const noexcept;
    [[nodiscard]] bool empty() const noexcept { return !state_; }
    [[nodiscard]] const SavedAttribute* find(AttributeKey key) const noexcept;
    [[nodiscard]] bool supports(std::int32_t protocol) const noexcept;

    // The value within the attribute's range. `own` stands for a missing base,
    // and `more` holds modifiers that are not saved here.
    template<class... Lists>
    [[nodiscard]] double value(AttributeKey key, double own, const Lists&... more) const noexcept {
        const auto range = attribute_range(key);
        const auto* entry = find(key);
        const auto result = entry ? combine_attribute(entry->base.value_or(own), entry->modifiers, more...)
                                  : combine_attribute(own, more...);
        return range.hold(result);
    }

    // Changed copies. A modifier replaces the one with its id in place and is
    // otherwise appended; an attribute that is not listed is appended.
    [[nodiscard]] std::optional<SavedAttributes> with_base(AttributeKey key, std::optional<double> base) const;
    [[nodiscard]] std::optional<SavedAttributes> with_modifier(AttributeKey key, AttributeModifier modifier) const;
    [[nodiscard]] SavedAttributes without_modifier(AttributeKey key, std::string_view id) const;

    [[nodiscard]] bool operator==(const SavedAttributes& other) const noexcept;

private:
    std::shared_ptr<const std::vector<SavedAttribute>> state_;
};

} // namespace circuit::contracts

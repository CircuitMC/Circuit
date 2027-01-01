// SPDX-License-Identifier: AGPL-3.0-only
// Names follow the published registry reports of both releases, the ranges
// the table of minecraft.wiki "Attribute".
#include <circuit/contracts/saved_attributes.hpp>
#include <array>
#include <bit>
#include <cmath>
#include <utility>

namespace circuit::contracts {
namespace {
struct Row {
    std::string_view name;
    double minimum, maximum;
};
constexpr std::array<Row, attribute_keys> rows{{
    {"armor", 0., 30.}, {"armor_toughness", 0., 20.}, {"attack_damage", 0., 2048.}, {"attack_knockback", 0., 5.},
    {"attack_speed", 0., 1024.}, {"block_break_speed", 0., 1024.}, {"block_interaction_range", 0., 64.},
    {"burning_time", 0., 1024.}, {"camera_distance", 0., 32.}, {"explosion_knockback_resistance", 0., 1.},
    {"entity_interaction_range", 0., 64.}, {"fall_damage_multiplier", 0., 100.}, {"flying_speed", 0., 1024.},
    {"follow_range", 0., 2048.}, {"gravity", -1., 1.}, {"jump_strength", 0., 32.}, {"knockback_resistance", 0., 1.},
    {"luck", -1024., 1024.}, {"max_absorption", 0., 2048.}, {"max_health", 1., 1024.}, {"mining_efficiency", 0., 1024.},
    {"movement_efficiency", 0., 1.}, {"movement_speed", 0., 1024.}, {"oxygen_bonus", 0., 1024.},
    {"safe_fall_distance", -1024., 1024.}, {"scale", .0625, 16.}, {"sneaking_speed", 0., 1.},
    {"spawn_reinforcements", 0., 1.}, {"step_height", 0., 10.}, {"submerged_mining_speed", 0., 20.},
    {"sweeping_damage_ratio", 0., 1.}, {"tempt_range", 0., 2048.}, {"water_movement_efficiency", 0., 1.},
    {"waypoint_transmit_range", 0., 60000000.}, {"waypoint_receive_range", 0., 60000000.},
}};

bool same(double a, double b) noexcept { return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b); }

bool resource_id(std::string_view id) noexcept {
    const auto colon = id.find(':');
    if (colon == std::string_view::npos || !colon || colon + 1 == id.size() || id.size() > SavedAttributes::max_id) return false;
    for (std::size_t i = 0; i < id.size(); ++i) {
        const char c = id[i];
        if (i == colon || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' ||
            (c == '/' && i > colon)) continue;
        return false;
    }
    return true;
}

bool valid(const std::vector<SavedAttribute>& entries) noexcept {
    std::array<bool, attribute_keys> seen{};
    for (const auto& entry : entries) {
        const auto key = static_cast<std::size_t>(entry.key);
        if (key >= seen.size() || std::exchange(seen[key], true) || (entry.base && !std::isfinite(*entry.base)) ||
            entry.modifiers.size() > SavedAttributes::max_modifiers) return false;
        for (std::size_t i = 0; i < entry.modifiers.size(); ++i) {
            const auto& m = entry.modifiers[i];
            if (!resource_id(m.id) || !std::isfinite(m.amount) || m.operation > AttributeOperation::add_multiplied_total) return false;
            for (std::size_t j = 0; j < i; ++j) if (entry.modifiers[j].id == m.id) return false;
        }
    }
    return true;
}

SavedAttribute& listed(std::vector<SavedAttribute>& entries, AttributeKey key) {
    const auto it = std::ranges::find(entries, key, &SavedAttribute::key);
    return it == entries.end() ? entries.emplace_back(SavedAttribute{key, {}, {}}) : *it;
}
} // namespace

std::string_view attribute_name(AttributeKey key) noexcept {
    const auto i = static_cast<std::size_t>(key);
    return i < rows.size() ? rows[i].name : std::string_view{};
}

bool attribute_synced(AttributeKey key) noexcept {
    switch (key) {
    case AttributeKey::attack_damage: case AttributeKey::attack_knockback: case AttributeKey::follow_range:
    case AttributeKey::knockback_resistance: case AttributeKey::spawn_reinforcements: case AttributeKey::tempt_range:
        return false;
    default: return static_cast<std::size_t>(key) < rows.size();
    }
}

std::optional<AttributeKey> attribute_key(std::string_view name) noexcept {
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    const auto it = std::ranges::find(rows, name, &Row::name);
    if (it == rows.end()) return {};
    return static_cast<AttributeKey>(it - rows.begin());
}

bool attribute_exists(AttributeKey key, std::int32_t protocol) noexcept {
    return key < AttributeKey::count && (protocol != 769 || (key != AttributeKey::camera_distance &&
        key != AttributeKey::waypoint_transmit_range && key != AttributeKey::waypoint_receive_range));
}

AttributeRange attribute_range(AttributeKey key) noexcept {
    const auto& row = rows[static_cast<std::size_t>(key)];
    return {row.minimum, row.maximum};
}

bool AttributeModifier::operator==(const AttributeModifier& o) const noexcept {
    return id == o.id && same(amount, o.amount) && operation == o.operation && derived == o.derived;
}

bool SavedAttribute::operator==(const SavedAttribute& o) const noexcept {
    return key == o.key && base.has_value() == o.base.has_value() && (!base || same(*base, *o.base)) &&
           modifiers == o.modifiers;
}

std::optional<SavedAttributes> SavedAttributes::make(std::vector<SavedAttribute> entries) {
    if (!valid(entries)) return {};
    SavedAttributes out;
    if (!entries.empty()) out.state_ = std::make_shared<const std::vector<SavedAttribute>>(std::move(entries));
    return out;
}

std::span<const SavedAttribute> SavedAttributes::entries() const noexcept {
    return state_ ? std::span<const SavedAttribute>(*state_) : std::span<const SavedAttribute>{};
}

const SavedAttribute* SavedAttributes::find(AttributeKey key) const noexcept {
    for (const auto& entry : entries()) if (entry.key == key) return &entry;
    return nullptr;
}

bool SavedAttributes::supports(std::int32_t protocol) const noexcept {
    return std::ranges::all_of(entries(), [&](const auto& entry) { return attribute_exists(entry.key, protocol); });
}

std::optional<SavedAttributes> SavedAttributes::with_base(AttributeKey key, std::optional<double> base) const {
    std::vector<SavedAttribute> next(entries().begin(), entries().end());
    listed(next, key).base = base;
    return make(std::move(next));
}

std::optional<SavedAttributes> SavedAttributes::with_modifier(AttributeKey key, AttributeModifier modifier) const {
    std::vector<SavedAttribute> next(entries().begin(), entries().end());
    auto& list = listed(next, key).modifiers;
    const auto it = std::ranges::find(list, modifier.id, &AttributeModifier::id);
    if (it == list.end()) list.push_back(std::move(modifier));
    else *it = std::move(modifier);
    return make(std::move(next));
}

SavedAttributes SavedAttributes::without_modifier(AttributeKey key, std::string_view id) const {
    const auto* entry = find(key);
    if (!entry || std::ranges::find(entry->modifiers, id, &AttributeModifier::id) == entry->modifiers.end()) return *this;
    std::vector<SavedAttribute> next(entries().begin(), entries().end());
    std::erase_if(listed(next, key).modifiers, [&](const auto& m) { return m.id == id; });
    return *make(std::move(next));
}

bool SavedAttributes::operator==(const SavedAttributes& other) const noexcept {
    return state_ == other.state_ || std::ranges::equal(entries(), other.entries());
}

} // namespace circuit::contracts

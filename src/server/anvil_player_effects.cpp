// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_player_effects.hpp"
#include "anvil_effects.hpp"
#include <circuit/gameplay/equipment.hpp>
#include <algorithm>
#include <map>
#include <set>

namespace circuit::server::anvil::players {
namespace {
using protocol::nbt::Tag;
using Type = protocol::nbt::TagType;
namespace attributes = gameplay::attributes;
namespace effects = gameplay::effects;
using Attr = attributes::Attribute;
using Changes = std::map<std::string_view, Tag>;

Changes modifiers(const gameplay::LivingState& living, std::int32_t protocol) {
    Changes fields;
    for (const auto& value : living.effects) {
        const auto amp = value.levels.front().amplifier;
        if (auto m = attributes::effect_modifier(value.id, amp))
            fields.try_emplace(attributes::name(m->attribute), Tag::list(Type::compound)).first->second
                .push(saved_effects::change(m->modifier));
        if (protocol == 772 && value.id == effects::id("invisibility"))
            fields.try_emplace("waypoint_transmit_range", Tag::list(Type::compound)).first->second
                .push(saved_effects::change({"effect.waypoint_transmit_range_hide", -(amp + 1.),
                                             attributes::Operation::add_multiplied_total}));
    }
    return fields;
}

std::optional<double> base(std::string_view name, std::int32_t protocol) {
    if (name == "waypoint_transmit_range" && protocol == 772) return 60000000.;
    if (const auto key = attributes::by_name(name)) return attributes::base(*key);
    return {};
}
} // namespace

std::expected<void, std::string> read_effects(
    gameplay::LivingState& living, const Tag& root, const contracts::VersionBundle& bundle) {
    if (const auto* active = root.find("active_effects")) {
        if (active->type() != Type::list || active->element() != Type::compound ||
            active->items().empty() || active->items().size() > effects::count)
            return std::unexpected("invalid player active_effects list");
        for (const auto& record : active->items()) {
            auto parsed = saved_effects::read_levels(record);
            if (!parsed || !saved_effects::same_record(record, saved_effects::save_levels(*parsed)))
                return std::unexpected("unknown or noncanonical player effect");
            living.effects.push_back(std::move(*parsed));
        }
        std::ranges::sort(living.effects, {}, &effects::Effect::id);
        if (!gameplay::living::valid_effects(living.effects)) return std::unexpected("invalid player effect chain");
    }
    // Equipment, game mode and sprinting supply transient modifiers.
    // Only the visible effect levels have persistent modifier entries.
    auto expected = modifiers(living, bundle.protocol);
    if (const auto* fields = root.find("attributes")) {
        if (fields->type() != Type::list || fields->element() != Type::compound ||
            fields->items().size() > attributes::count + 1) return std::unexpected("invalid player attributes");
        std::set<std::string_view> seen;
        for (const auto& field : fields->items()) {
            const auto* id = field.find("id");
            if (!id || id->type() != Type::string || !id->text().starts_with("minecraft:"))
                return std::unexpected("missing or non-vanilla player attribute id");
            const auto name = std::string_view(id->text()).substr(10);
            const auto value = base(name, bundle.protocol);
            if (!value || !seen.insert(name).second) return std::unexpected("unknown or duplicate attribute " + id->text());
            auto entry = expected.extract(name);
            auto changes = entry.empty() ? Tag::list(Type::compound) : std::move(entry.mapped());
            if (!saved_effects::same_record(field, saved_effects::attribute(name, *value, std::move(changes))))
                return std::unexpected("custom base or mismatched player modifiers for " + id->text());
        }
    }
    if (!expected.empty()) return std::unexpected("missing player modifier for " + std::string(expected.begin()->first));
    return {};
}

void write_effects(const gameplay::PlayerInventory& p, Tag& root, const contracts::VersionBundle& bundle) {
    const auto& living = p.avatar->living;
    if (!living.effects.empty()) {
        auto list = Tag::list(Type::compound);
        for (const auto& effect : living.effects) list.push(saved_effects::save_levels(effect));
        root.set("active_effects", std::move(list));
    }
    auto fields = modifiers(living, bundle.protocol);
    const auto add = [&](Attr key) { fields.try_emplace(attributes::name(key), Tag::list(Type::compound)); };
    add(Attr::entity_interaction_range);
    add(Attr::block_interaction_range);
    add(Attr::movement_speed);
    if (bundle.protocol == 772) fields.try_emplace("waypoint_transmit_range", Tag::list(Type::compound));
    const auto& hand = p.slots[contracts::hotbar_first + p.avatar->held];
    if (!hand.empty() && gameplay::equipment::weapon(hand.item)) {
        add(Attr::attack_damage);
        add(Attr::attack_speed);
    }
    if (std::ranges::any_of(std::span{p.slots}.subspan(5, 4), [](const auto& s) { return !s.empty(); })) {
        add(Attr::armor);
        add(Attr::armor_toughness);
    }
    auto list = Tag::list(Type::compound);
    for (auto& [name, changes] : fields)
        list.push(saved_effects::attribute(name, *base(name, bundle.protocol), std::move(changes)));
    root.set("attributes", std::move(list));
}
} // namespace circuit::server::anvil::players

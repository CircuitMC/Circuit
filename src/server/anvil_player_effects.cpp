// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_player_effects.hpp"
#include "anvil_effects.hpp"
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <array>
#include <cmath>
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
constexpr std::array<std::string_view, 3> operations{"add_value", "add_multiplied_base", "add_multiplied_total"};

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
    if (const auto key = attributes::by_name(name); key && attributes::available(*key, protocol)) return attributes::base(*key);
    return {};
}

// The base and the modifiers that the effects do not explain. Empty when the
// record is malformed or lacks the modifier of an effect.
std::optional<contracts::SavedAttribute> own_changes(const Tag& field, contracts::AttributeKey key, double usual, const Tag& effects) {
    contracts::SavedAttribute out{key, {}, {}};
    const auto* value = field.find("base");
    const auto* list = field.find("modifiers");
    if (!value || value->type() != Type::double_ || field.keys().size() != (list ? 3u : 2u)) return {};
    if (value->real() != usual) out.base = value->real();
    std::size_t matched{};
    if (list) {
        if (list->type() != Type::list || list->element() != Type::compound) return {};
        for (const auto& record : list->items()) {
            const auto *id = record.find("id"), *amount = record.find("amount"), *operation = record.find("operation");
            if (record.keys().size() != 3 || !id || id->type() != Type::string || !amount || amount->type() != Type::double_ ||
                !operation || operation->type() != Type::string) return {};
            const auto known = std::ranges::find_if(effects.items(), [&](const Tag& e) { return *e.find("id") == *id; });
            if (known != effects.items().end()) {
                if (!saved_effects::same_record(record, *known)) return {};
                ++matched;
                continue;
            }
            const auto kind = std::ranges::find(operations, operation->text());
            if (kind == operations.end()) return {};
            out.modifiers.push_back({id->text(), amount->real(), static_cast<attributes::Operation>(kind - operations.begin()), false});
        }
    }
    if (matched != effects.items().size()) return {};
    return out;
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
            fields->items().size() > contracts::attribute_keys) return std::unexpected("invalid player attributes");
        std::set<std::string_view> seen;
        std::vector<contracts::SavedAttribute> saved;
        for (const auto& field : fields->items()) {
            const auto* id = field.find("id");
            if (!id || id->type() != Type::string || !id->text().starts_with("minecraft:"))
                return std::unexpected("missing or non-vanilla player attribute id");
            const auto name = std::string_view(id->text()).substr(10);
            const auto value = base(name, bundle.protocol);
            if (!value || !seen.insert(name).second) return std::unexpected("unknown or duplicate attribute " + id->text());
            auto entry = expected.extract(name);
            auto changes = entry.empty() ? Tag::list(Type::compound) : std::move(entry.mapped());
            if (saved_effects::same_record(field, saved_effects::attribute(name, *value, changes))) continue;
            const auto key = contracts::attribute_key(name);
            auto own = key && attributes::by_key(*key) ? own_changes(field, *key, *value, changes) : std::nullopt;
            if (!own) return std::unexpected("mismatched player modifiers for " + id->text());
            saved.push_back(std::move(*own));
        }
        auto list = contracts::SavedAttributes::make(std::move(saved));
        if (!list) return std::unexpected("too many or invalid player modifiers");
        living.attributes = std::move(*list);
    }
    if (!expected.empty()) return std::unexpected("missing player modifier for " + std::string(expected.begin()->first));
    // The modifiers of items are not in the file. What they allowed is cut
    // when the player is read.
    const auto cut = [&](float& value, Attr limit) {
        const auto most = static_cast<float>(gameplay::living::attribute(living, limit));
        if (std::isfinite(value) && value > most) value = most;
    };
    cut(living.health, Attr::max_health);
    cut(living.absorption, Attr::max_absorption);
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
    for (const auto& saved : living.attributes.entries()) {
        if (!saved.base && saved.modifiers.empty()) continue;
        auto& changes = fields.try_emplace(contracts::attribute_name(saved.key), Tag::list(Type::compound)).first->second;
        for (const auto& m : saved.modifiers) {
            const auto id = Tag::string(m.id);
            if (!m.derived && std::ranges::none_of(changes.items(), [&](const Tag& e) { return *e.find("id") == id; }))
                changes.push(saved_effects::change({m.id, m.amount, m.operation}));
        }
    }
    auto list = Tag::list(Type::compound);
    const auto write = [&](const auto& name, Tag& changes) {
        const auto* own = living.attributes.find(*contracts::attribute_key(name));
        list.push(saved_effects::attribute(name, own && own->base ? *own->base : *base(name, bundle.protocol), std::move(changes)));
    };
    // What commands wrote comes first and in its own order, which a reader keeps.
    for (const auto& saved : living.attributes.entries())
        if (auto field = fields.extract(contracts::attribute_name(saved.key))) write(field.key(), field.mapped());
    for (auto& [name, changes] : fields) write(name, changes);
    root.set("attributes", std::move(list));
}
} // namespace circuit::server::anvil::players

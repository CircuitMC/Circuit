// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_attributes.hpp"
#include "anvil_effects.hpp"
#include "anvil_enderman.hpp"
#include "anvil_undead.hpp"
#include "anvil_village.hpp"
#include <circuit/gameplay/attributes.hpp>
#include <circuit/gameplay/creature_attributes.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace circuit::server::anvil::own_attributes {
namespace {
using contracts::AttributeOperation;
using contracts::SavedAttribute;
using gameplay::Entity;
using gameplay::EntityKind;
using protocol::nbt::Tag;
using Type = protocol::nbt::TagType;
constexpr std::array<std::string_view, 3> operations{"add_value", "add_multiplied_base", "add_multiplied_total"};

const Tag* typed(const Tag& tag, std::string_view key, Type type) {
    const auto* field = tag.find(key);
    return field && field->type() == type ? field : nullptr;
}

std::optional<double> number(const Tag& tag, std::string_view key) {
    const auto* field = typed(tag, key, Type::double_);
    return field && std::isfinite(field->real()) ? std::optional{field->real()} : std::nullopt;
}

// Exactly the fields that a save has, in their exact types.
std::optional<SavedAttribute> parse(const Tag& entry) {
    const auto* id = typed(entry, "id", Type::string);
    const auto base = number(entry, "base");
    const auto key = id ? contracts::attribute_key(id->text()) : std::nullopt;
    const auto* modifiers = entry.find("modifiers");
    if (!key || !base || entry.keys().size() != (modifiers ? 3u : 2u)) return {};
    SavedAttribute out{*key, base, {}};
    if (!modifiers) return out;
    if (modifiers->type() != Type::list || modifiers->element() != Type::compound) return {};
    for (const auto& item : modifiers->items()) {
        const auto* name = typed(item, "id", Type::string);
        const auto* operation = typed(item, "operation", Type::string);
        const auto amount = number(item, "amount");
        const auto at = operation ? std::ranges::find(operations, operation->text()) : operations.end();
        if (!name || !amount || at == operations.end() || item.keys().size() != 3) return {};
        out.modifiers.push_back({name->text(), *amount, static_cast<AttributeOperation>(at - operations.begin())});
    }
    return out;
}

Tag encode(const SavedAttribute& entry, double base) {
    auto modifiers = Tag::list(Type::compound);
    for (const auto& m : entry.modifiers) {
        auto item = Tag::compound();
        item.set("id", Tag::string(m.id));
        item.set("amount", Tag::double_(m.amount));
        item.set("operation", Tag::string(std::string(operations[static_cast<std::size_t>(m.operation)])));
        modifiers.push(std::move(item));
    }
    return saved_effects::attribute(contracts::attribute_name(entry.key), base, std::move(modifiers));
}

// The list that a creature with these effects has without any change. Kinds
// that save nothing before their first turn have an empty one.
Tag natural(const Tag& record, EntityKind kind, int protocol) {
    Entity body{kind};
    if (const auto* active = typed(record, "active_effects", Type::list)) {
        std::vector<gameplay::effects::Effect> effects;
        for (const auto& entry : active->items())
            if (auto effect = saved_effects::read_levels(entry)) effects.push_back(std::move(*effect));
        std::ranges::sort(effects, {}, &gameplay::effects::Effect::id);
        if (!body.set_splash_effects(std::move(effects))) return Tag::list(Type::end);
    }
    if (body.village_family()) return village::natural_attributes(body, protocol);
    if (body.undead_family()) return undead::natural_attributes(body, protocol);
    return hostile_living::natural_attributes(record, body, protocol);
}

// The engine recomputes the modifiers of active effects. A record that names
// other ones, or leaves one out, would change silently, so it is not taken.
bool agrees(const Entity& e, const std::vector<SavedAttribute>& wanted) {
    const auto held = gameplay::export_attributes(e);
    return std::ranges::all_of(wanted, [&](const SavedAttribute& entry) {
        const auto same = std::ranges::find(held, entry.key, &SavedAttribute::key);
        if (same == held.end() || same->modifiers != entry.modifiers) return false;
        return std::ranges::all_of(e.animal_effects(), [&](const auto& effect) {
            if (effect.levels.empty()) return true;
            const auto made = gameplay::attributes::effect_modifier(effect.id, effect.levels.front().amplifier);
            if (!made || gameplay::attributes::name(made->attribute) != contracts::attribute_name(entry.key)) return true;
            const auto id = "minecraft:" + std::string(made->modifier.id);
            return std::ranges::any_of(entry.modifiers, [&](const auto& m) { return m.id == id; });
        });
    });
}

float* health(Entity& e) {
    return e.undead_family() ? &e.undead().health : e.has_ground_body() ? &e.hostile_mob().health :
           e.fish_family() ? &e.fish().health : e.kind == EntityKind::endermite ? &e.endermite().health : nullptr;
}
} // namespace

std::optional<Entity> read(const Tag& record, EntityKind kind, const contracts::VersionBundle& bundle, const Body& body) {
    if (auto ordinary = body(record)) return ordinary;
    const auto* list = typed(record, "attributes", Type::list);
    if (!list || list->element() != Type::compound || list->items().empty() ||
        list->items().size() > contracts::attribute_keys || !bundle.rules || bundle.rules->id != contracts::portal_rules)
        return {};
    std::vector<SavedAttribute> parsed;
    for (const auto& entry : list->items()) {
        auto attribute = parse(entry);
        if (!attribute) return {};
        parsed.push_back(std::move(*attribute));
    }
    const auto with = [&](const Tag& attributes, std::optional<float> hp) {
        auto copy = record;
        copy.set("attributes", attributes);
        if (hp) copy.set("Health", Tag::float_(*hp));
        return copy;
    };
    const auto* saved_health = typed(record, "Health", Type::float_);
    const Entity plain{kind};
    if (!saved_health || !plain.living_body()) return {};
    const auto hp = static_cast<float>(saved_health->real());
    std::optional<float> limited;
    if (const auto own = plain.own_health(); hp > own) limited = own;

    // A list that the reader takes, without any of the changes.
    std::optional<Tag> base;
    for (auto candidate : {Tag::list(Type::end), natural(record, kind, bundle.protocol)})
        if (!base && body(with(candidate, limited))) base = std::move(candidate);
    if (!base) return {};

    // Each entry goes to the reader of the kind if it takes it on its own.
    std::vector<SavedAttribute> kept;
    auto fields = *base;
    const auto replaced = [](const Tag& source, const Tag& entry) {
        auto out = Tag::list(Type::compound);
        bool done = false;
        for (const auto& item : source.items()) {
            const bool same = *item.find("id") == *entry.find("id");
            out.push(same ? entry : item);
            done |= same;
        }
        if (!done) out.push(entry);
        return out;
    };
    for (std::size_t i = 0; i < parsed.size(); ++i) {
        const auto& entry = list->items()[i];
        if (body(with(replaced(*base, entry), limited))) {
            fields = replaced(fields, entry);
            continue;
        }
        // Its modifiers alone may be the change: keep the place of the base.
        auto bare = parsed[i];
        std::erase_if(bare.modifiers, [](const auto& m) {
            return !m.id.starts_with("minecraft:effect.") && m.id != "minecraft:random_spawn_bonus";
        });
        if (bare.modifiers.size() != parsed[i].modifiers.size())
            if (auto tag = encode(bare, *bare.base); body(with(replaced(*base, tag), limited)))
                fields = replaced(fields, tag);
        kept.push_back(std::move(parsed[i]));
    }

    auto out = body(with(fields, {}));
    const bool set_health = !out && limited;
    if (set_health) out = body(with(fields, limited));
    if (!out || (!kept.empty() && (!gameplay::import_attributes(*out, kept, bundle.protocol) || !agrees(*out, kept)))) return {};
    if (set_health) {
        if (auto* field = health(*out)) *field = hp;
        else if (!out->set_animal_health(hp, 0.f)) return {};
    }
    if (gameplay::entity_payload_fault(*out)) return {};
    return out;
}

bool write(Tag& record, const Entity& e) {
    const auto saved = gameplay::export_attributes(e);
    if (saved.empty()) return true;
    auto out = Tag::list(Type::compound);
    const auto* made = typed(record, "attributes", Type::list);
    const auto name = [](const SavedAttribute& entry) {
        return "minecraft:" + std::string(contracts::attribute_name(entry.key));
    };
    const auto listed = [&](std::string_view id) -> const Tag* {
        if (!made) return nullptr;
        for (const auto& item : made->items())
            if (item.find("id")->text() == id) return &item;
        return nullptr;
    };
    bool complete = true;
    if (made)
        for (const auto& item : made->items())
            if (std::ranges::none_of(saved, [&](const auto& entry) { return name(entry) == item.find("id")->text(); }))
                out.push(item);
    for (const auto& entry : saved) {
        const auto* own = listed(name(entry));
        auto base = entry.base;
        if (!base && own) base = own->find("base")->real();
        if (!base && entry.key == contracts::AttributeKey::max_health) base = e.own_health();
        if (!base) {
            complete = false;
            continue;
        }
        auto tag = encode(entry, *base);
        // Modifiers that the kind makes and the list does not name.
        if (const auto* more = own ? own->find("modifiers") : nullptr) {
            auto all = Tag::list(Type::compound);
            for (const auto& item : more->items())
                if (std::ranges::none_of(entry.modifiers, [&](const auto& m) { return m.id == item.find("id")->text(); }))
                    all.push(item);
            if (const auto* mine = tag.find("modifiers"))
                for (const auto& item : mine->items()) all.push(item);
            if (!all.items().empty()) tag.set("modifiers", std::move(all));
        }
        out.push(std::move(tag));
    }
    record.set("attributes", std::move(out));
    return complete;
}
} // namespace circuit::server::anvil::own_attributes

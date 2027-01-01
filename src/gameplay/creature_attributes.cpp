// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/attributes.hpp>
#include <circuit/gameplay/creature_attributes.hpp>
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

} // namespace circuit::gameplay

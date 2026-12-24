// SPDX-License-Identifier: AGPL-3.0-only
#include "consumption_actions.hpp"
#include <circuit/contracts/instrument.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::server::item_consumption {
namespace {
using namespace protocol;
using nbt::Tag;
namespace food = gameplay::food;
namespace effects = gameplay::effects;

// A saved action has passed the codec's complete structural checks.
// Applying a level to a player copies its visible details only.
std::optional<food::ApplyEffects> apply(const Tag& action) {
    food::ApplyEffects group;
    if (const auto* chance = action.find("probability")) group.probability = static_cast<float>(chance->real());
    for (const auto& row : action.find("effects")->items()) {
        const auto id = effects::id(row.find("id")->text());
        if (!id) return {};
        effects::Level level;
        if (const auto* n = row.find("amplifier")) level.amplifier = static_cast<std::uint8_t>(n->integer());
        if (const auto* n = row.find("duration")) level.duration = static_cast<std::int32_t>(n->integer());
        level.ambient = row.find("ambient") != nullptr;
        level.particles = !row.find("show_particles");
        level.icon = row.find("show_icon")->integer() != 0;
        group.effects.emplace_back(*id, level);
    }
    return group;
}

std::optional<food::RemoveEffects> remove(const Tag& action) {
    food::RemoveEffects group;
    const auto* entries = action.find("effects");
    if (entries->type() == nbt::TagType::string) {
        const auto id = effects::id(entries->text());
        if (!id) return {};
        group.effects.push_back(*id);
    } else {
        for (const auto& entry : entries->items()) {
            const auto id = effects::id(entry.text());
            if (!id) return {};
            group.effects.push_back(*id);
        }
    }
    return group;
}

std::optional<food::PlaySound> sound_action(const ComponentCodec& codec, const ComponentContext& context, const Tag& event) {
    // Use the same sound codec as the main use. It resolves registry
    // names in this release and preserves an inline event's fixed range.
    auto fields = Tag::compound();
    fields.set("sound", event);
    const auto raw = codec.from_save(codec.type_id("consumable").value(), fields, context);
    if (!raw) return {};
    Reader reader(*raw);
    if (!reader.f32() || !reader.varint()) return {};
    auto rest = reader.rest();
    const auto sound = contracts::item_sound(codec.protocol(), rest);
    if (!sound) return {};
    return food::PlaySound{{sound->bytes.begin(), sound->bytes.end()}};
}
} // namespace

bool project_actions(std::vector<food::Action>& result, const ComponentCodec& codec, const ComponentContext& context,
                     const contracts::ComponentPatch::Added& field) {
    const auto saved = codec.to_save(field.type, field.value, context);
    if (!saved) return false;
    const bool protection = codec.type_name(field.type) == "death_protection";
    const auto* actions = saved->find(protection ? "death_effects" : "on_consume_effects");
    if (!actions) return true;
    bool moved = false;
    for (const auto& action : actions->items()) {
        const auto& type = action.find("type")->text();
        if (type == "minecraft:apply_effects") {
            auto group = apply(action);
            if (!group) return false;
            result.emplace_back(std::move(*group));
        } else if (type == "minecraft:remove_effects") {
            auto group = remove(action);
            if (!group) return false;
            result.emplace_back(std::move(*group));
        } else if (type == "minecraft:clear_all_effects") {
            result.emplace_back(food::ClearEffects{});
        } else if (type == "minecraft:play_sound") {
            auto sound = sound_action(codec, context, *action.find("sound"));
            if (!sound) return false;
            result.emplace_back(std::move(*sound));
        } else if (type == "minecraft:teleport_randomly") {
            // An ordinary use predicts one destination. Death protection
            // executes its own sequence after the lethal hit.
            if (moved && !protection) return false;
            moved = true;
            const auto* amount = action.find("diameter");
            result.emplace_back(food::Teleport{amount ? static_cast<float>(amount->real()) : 16.f});
        } else return false;
    }
    return true;
}
} // namespace circuit::server::item_consumption

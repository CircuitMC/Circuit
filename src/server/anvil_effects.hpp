// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/attributes.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>

namespace circuit::server::anvil::saved_effects {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace effects = gameplay::effects;
namespace attributes = gameplay::attributes;

inline std::string resource(std::string_view name) {
    return name.contains(':') ? std::string(name) : "minecraft:" + std::string(name);
}

// Effect and modifier lists have stable resource keys but no stable
// ordering across saves. Match every expected key once. Shape, values
// and exact scalar types inside each record still have to match.
inline bool same_record(const Tag& actual, const Tag& expected) {
    if (actual.type() != expected.type()) return false;
    if (expected.type() == TagType::compound) {
        if (actual.keys().size() != expected.keys().size()) return false;
        for (const auto& key : expected.keys()) {
            const auto* part = actual.find(key);
            if (!part || !same_record(*part, *expected.find(key))) return false;
        }
        return true;
    }
    if (expected.type() != TagType::list) return actual == expected;
    if (actual.element() != expected.element() || actual.items().size() != expected.items().size()) return false;
    for (const auto& entry : expected.items()) {
        const auto* id = entry.find("id");
        const auto field = std::ranges::find_if(actual.items(), [&](const auto& item) {
            const auto* key = item.find("id");
            return id && key && *key == *id;
        });
        if (field == actual.items().end() || !same_record(*field, entry)) return false;
    }
    return true;
}

inline Tag save_levels(const effects::Effect& effect) {
    auto value = Tag::compound();
    value.set("id", Tag::string(resource(effects::names()[effect.id])));
    auto* current = &value;
    for (std::size_t i = 0; i < effect.levels.size(); ++i) {
        if (i) current = &current->set("hidden_effect", Tag::compound());
        const auto& level = effect.levels[i];
        if (level.amplifier) current->set("amplifier", Tag::byte(static_cast<std::int8_t>(level.amplifier)));
        if (level.duration) current->set("duration", Tag::int_(level.duration));
        if (level.ambient) current->set("ambient", Tag::boolean(true));
        if (!level.particles) current->set("show_particles", Tag::boolean(false));
        current->set("show_icon", Tag::boolean(level.icon));
    }
    return value;
}

inline Tag change(attributes::Modifier m) {
    auto field = Tag::compound();
    field.set("id", Tag::string(resource(m.id)));
    field.set("amount", Tag::double_(m.amount));
    field.set("operation", Tag::string(m.operation == attributes::Operation::add_value ? "add_value" :
                                       m.operation == attributes::Operation::add_multiplied_base ? "add_multiplied_base"
                                                                                                 : "add_multiplied_total"));
    return field;
}

inline Tag attribute(std::string_view name, double base, Tag modifiers) {
    auto item = Tag::compound();
    item.set("id", Tag::string(resource(name)));
    item.set("base", Tag::double_(base));
    if (!modifiers.items().empty()) item.set("modifiers", std::move(modifiers));
    return item;
}

inline std::optional<effects::Effect> read_levels(const Tag& effect) {
    const auto* name = effect.find("id");
    if (!name || name->type() != TagType::string) return {};
    const auto id = effects::id(name->text());
    if (!id) return {};
    effects::Effect result{*id, {}};
    auto& levels = result.levels;
    for (const auto* node = &effect; node; node = node->find("hidden_effect")) {
        if (node->type() != TagType::compound || levels.size() == 256) return {};
        // Callers also check the encoded types, defaults,
        // namespace and the exact fields on every hidden level.
        const auto flag = [&](std::string_view field, bool fallback) {
            const auto* tag = node->find(field);
            return tag ? tag->integer() != 0 : fallback;
        };
        auto& level = levels.emplace_back();
        // Both releases keep the full unsigned amplifier in a signed byte.
        if (const auto* amp = node->find("amplifier")) level.amplifier = static_cast<std::uint8_t>(amp->integer());
        if (const auto* time = node->find("duration")) level.duration = static_cast<std::int32_t>(time->integer());
        level.ambient = flag("ambient", false);
        level.particles = flag("show_particles", true);
        level.icon = flag("show_icon", true);
    }
    return result;
}
} // namespace circuit::server::anvil::saved_effects

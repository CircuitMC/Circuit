// SPDX-License-Identifier: AGPL-3.0-only
#include "consumption_actions.hpp"
#include <cmath>
#include <limits>
#include <utility>

namespace circuit::server::item_consumption {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

std::optional<float> number(const Tag& t) {
    switch (t.type()) {
    case TagType::byte_: case TagType::short_: case TagType::int_: case TagType::long_:
        return static_cast<float>(t.integer());
    case TagType::float_: case TagType::double_: {
        const auto value = t.real();
        if (!std::isfinite(value)) return {};
        if (value > std::numeric_limits<float>::max()) return std::numeric_limits<float>::infinity();
        if (value < -std::numeric_limits<float>::max()) return -std::numeric_limits<float>::infinity();
        return static_cast<float>(value);
    }
    default: return {};
    }
}

// A command can supply any numeric tag. Integral values narrow to the
// low 32 bits while floating point values saturate at the Int bounds.
std::optional<std::int32_t> integer(const Tag* t) {
    if (!t) return {};
    switch (t->type()) {
    case TagType::byte_: case TagType::short_: case TagType::int_: case TagType::long_:
        return static_cast<std::int32_t>(t->integer());
    case TagType::float_: case TagType::double_: {
        const double value = t->real();
        if (!std::isfinite(value)) return {};
        if (value >= INT32_MAX) return INT32_MAX;
        if (value <= INT32_MIN) return INT32_MIN;
        return static_cast<std::int32_t>(value);
    }
    default: return {};
    }
}

namespace {
std::optional<Tag> level_fields(const Tag& raw, unsigned depth) {
    if (raw.type() != TagType::compound || depth >= 16) return {};
    auto result = Tag::compound();
    if (!depth) {
        const auto* name = raw.find("id");
        if (!name || name->type() != TagType::string) return {};
        result.set("id", *name);
    }
    if (const auto* field = raw.find("duration")) {
        const auto value = integer(field);
        if (!value) return {};
        result.set("duration", Tag::int_(*value));
    }
    if (const auto* field = raw.find("amplifier")) {
        const auto value = integer(field);
        if (!value) return {};
        result.set("amplifier", Tag::byte(static_cast<std::int8_t>(*value)));
    }
    for (auto key : {"ambient", "show_particles", "show_icon"}) {
        if (const auto* field = raw.find(key)) {
            const auto value = integer(field);
            if (!value) return {};
            result.set(key, Tag::boolean(static_cast<std::uint8_t>(*value) != 0));
        }
    }
    if (const auto* hidden = raw.find("hidden_effect")) {
        auto next = level_fields(*hidden, depth + 1);
        if (!next) return {};
        result.set("hidden_effect", std::move(*next));
    }
    return result;
}

std::optional<Tag> action(const Tag& raw) {
    const auto* type = raw.find("type");
    if (!type || type->type() != TagType::string) return {};
    auto name = std::string_view(type->text());
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    auto result = Tag::compound();
    result.set("type", *type);
    const auto* entries = raw.find("effects");
    if (name == "apply_effects") {
        if (!entries || entries->type() != TagType::list || entries->items().size() > 1024) return {};
        auto levels = Tag::list(TagType::compound);
        for (const auto& entry : entries->items()) {
            auto level = level_fields(entry, 0);
            if (!level) return {};
            levels.push(std::move(*level));
        }
        result.set("effects", std::move(levels));
        if (const auto* chance = raw.find("probability")) {
            const auto value = number(*chance);
            if (!value) return {};
            result.set("probability", Tag::float_(*value == 0 ? 0.f : *value));
        }
    } else if (name == "remove_effects") {
        if (!entries) return {};
        result.set("effects", *entries);
    } else if (name == "teleport_randomly") {
        if (const auto* diameter = raw.find("diameter")) {
            const auto value = number(*diameter);
            if (!value) return {};
            result.set("diameter", Tag::float_(*value));
        }
    } else if (name == "play_sound") {
        const auto* event = raw.find("sound");
        if (!event) return {};
        if (event->type() == TagType::string) result.set("sound", *event);
        else {
            const auto* id = event->find("sound_id");
            if (!id) return {};
            auto sound = Tag::compound();
            sound.set("sound_id", *id);
            if (const auto* range = event->find("range")) {
                const auto value = number(*range);
                if (!value) return {};
                sound.set("range", Tag::float_(*value == 0 ? 0.f : *value));
            }
            result.set("sound", std::move(sound));
        }
    } else if (name != "clear_all_effects") return {};
    return result;
}

// Compare the visible levels of an item predicate while retaining every
// hidden detail on the actual stack and in its saved representation.
Tag visible(const Tag& tag) {
    if (tag.type() == TagType::list) {
        auto result = Tag::list(tag.element());
        for (const auto& item : tag.items()) result.push(visible(item));
        return result;
    }
    if (tag.type() != TagType::compound) return tag;
    auto result = Tag::compound();
    for (std::size_t i = 0; i < tag.keys().size(); ++i)
        if (tag.keys()[i] != "hidden_effect") result.set(tag.keys()[i], visible(tag.items()[i]));
    return result;
}
} // namespace

std::optional<Tag> potion_level(const Tag& raw) {
    const auto level = level_fields(raw, 0);
    return level ? std::optional{visible(*level)} : std::nullopt;
}

ComponentContext effect_names() {
    ComponentContext ctx;
    ctx.id_of = [](std::string_view key, std::string_view name) -> std::optional<std::uint32_t> {
        if (key != "mob_effect") return {};
        return gameplay::effects::id(name);
    };
    ctx.name_of = [](std::string_view key, std::uint32_t id) -> std::optional<std::string_view> {
        const auto names = gameplay::effects::names();
        if (key != "mob_effect" || id >= names.size()) return {};
        return names[id];
    };
    return ctx;
}

bool matches(const ComponentCodec& codec, std::uint16_t type, const Bytes& actual, const Bytes& test) {
    if (actual == test) return true;
    const auto names = effect_names();
    const auto a = codec.to_save(type, actual, names);
    const auto b = codec.to_save(type, test, names);
    return a && b && visible(*a) == visible(*b);
}

std::optional<Tag> action_fields(const Tag& raw) {
    if (raw.type() != TagType::list || raw.items().size() > 1024) return {};
    auto fields = Tag::list(TagType::compound);
    for (const auto& entry : raw.items()) {
        auto value = action(entry);
        if (!value) return {};
        fields.push(std::move(*value));
    }
    return fields;
}

void add_defaults(Tag& fields, const gameplay::food::Consumable& item) {
    using enum gameplay::food::Special;
    auto result = Tag::compound();
    if (!item.effects.empty()) {
        result.set("type", Tag::string("minecraft:apply_effects"));
        auto entries = Tag::list(TagType::compound);
        for (const auto& effect : item.effects) {
            auto level = Tag::compound();
            level.set("id", Tag::string("minecraft:" + std::string(effect.effect)));
            level.set("amplifier", Tag::byte(static_cast<std::int8_t>(effect.amplifier)));
            level.set("duration", Tag::int_(effect.duration));
            entries.push(std::move(level));
        }
        result.set("effects", std::move(entries));
        result.set("probability", Tag::float_(item.effects.front().probability));
    } else if (item.special == clear_effects) {
        result.set("type", Tag::string("minecraft:clear_all_effects"));
    } else if (item.special == remove_poison) {
        result.set("type", Tag::string("minecraft:remove_effects"));
        result.set("effects", Tag::string("minecraft:poison"));
    } else if (item.special == teleport) {
        result.set("type", Tag::string("minecraft:teleport_randomly"));
    } else if (item.special == ominous) {
        result.set("type", Tag::string("minecraft:play_sound"));
        result.set("sound", Tag::string("minecraft:item.ominous_bottle.dispose"));
    } else return;
    auto actions = Tag::list(TagType::compound);
    actions.push(std::move(result));
    fields.set("on_consume_effects", std::move(actions));
}
} // namespace circuit::server::item_consumption

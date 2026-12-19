// SPDX-License-Identifier: AGPL-3.0-only
#include "food_actions.hpp"
#include "equippable.hpp"
#include <circuit/contracts/instrument.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace circuit::protocol::detail {
namespace {
using nbt::Tag;
using nbt::TagType;
constexpr std::string_view names[]{"apply_effects", "remove_effects", "clear_all_effects",
                                   "teleport_randomly", "play_sound"};
constexpr std::size_t max_entries = 1024;
constexpr std::string_view registry = "mob_effect";

bool only(const Tag& tag, std::initializer_list<std::string_view> keys) {
    if (tag.type() != TagType::compound) return false;
    for (const auto& key : tag.keys())
        if (std::ranges::find(keys, key) == keys.end()) return false;
    return true;
}

bool list(const Tag& tag, TagType type, std::size_t limit) {
    return tag.type() == TagType::list && tag.items().size() <= limit &&
           (tag.element() == type || (tag.items().empty() && tag.element() == TagType::end));
}

std::optional<bool> flag(const Tag& fields, std::string_view key, bool initial) {
    const auto* b = fields.find(key);
    if (!b) return initial;
    if (b->type() != TagType::byte_ || (b->integer() != 0 && b->integer() != 1)) return {};
    return b->integer() != 0;
}

std::optional<Tag> name_of(Reader& in, const ComponentContext& context) {
    const auto id = in.varint();
    if (!id || *id < 0 || !context.name_of) return {};
    const auto name = context.name_of(registry, static_cast<std::uint32_t>(*id));
    if (!name) return {};
    return Tag::string((name->contains(':') ? "" : "minecraft:") + std::string(*name));
}

bool send_id(Writer& out, const Tag& name, const ComponentContext& context) {
    if (name.type() != TagType::string || !context.id_of) return false;
    const auto id = context.id_of(registry, name.text());
    if (!id || *id > INT32_MAX) return false;
    out.varint(static_cast<std::int32_t>(*id));
    return true;
}

// A hidden level repeats the details only. Its effect id is the id
// of the outer level. Bound the chain and all siblings independently.
std::optional<Tag> save_effect(Reader& in, const ComponentContext& context, std::size_t& left, unsigned depth = 0) {
    if (depth >= 16) return {};
    auto fields = Tag::compound();
    if (!depth) {
        auto name = name_of(in, context);
        if (!name) return {};
        fields.set("id", std::move(*name));
    }
    const auto amplifier = in.varint();
    const auto duration = in.varint();
    const auto ambient = in.u8(), particles = in.u8(), icon = in.u8(), hidden = in.u8();
    if (!amplifier || !std::in_range<std::uint8_t>(*amplifier) || !duration ||
        !ambient || *ambient > 1 || !particles || *particles > 1 || !icon || *icon > 1 ||
        !hidden || *hidden > 1) return {};
    if (*amplifier) fields.set("amplifier", Tag::byte(std::bit_cast<std::int8_t>(static_cast<std::uint8_t>(*amplifier))));
    if (*duration) fields.set("duration", Tag::int_(*duration));
    if (*ambient) fields.set("ambient", Tag::boolean(true));
    if (!*particles) fields.set("show_particles", Tag::boolean(false));
    fields.set("show_icon", Tag::boolean(*icon != 0));
    if (*hidden) {
        if (!left) return {};
        --left;
        auto next = save_effect(in, context, left, depth + 1);
        if (!next) return {};
        fields.set("hidden_effect", std::move(*next));
    }
    return fields;
}

bool load_effect(Writer& out, const Tag& fields, const ComponentContext& context, std::size_t& left, unsigned depth = 0) {
    if (depth >= 16 || !only(fields, {"id", "amplifier", "duration", "ambient", "show_particles",
                                     "show_icon", "hidden_effect"})) return false;
    const auto* name = fields.find("id");
    const auto* hidden = fields.find("hidden_effect");
    if (!depth ? !name || !send_id(out, *name, context) : name != nullptr) return false;
    const auto* amplifier = fields.find("amplifier");
    const auto* duration = fields.find("duration");
    const auto ambient = flag(fields, "ambient", false);
    const auto particles = flag(fields, "show_particles", true);
    const auto icon = flag(fields, "show_icon", particles.value_or(true));
    if ((amplifier && amplifier->type() != TagType::byte_) ||
        (duration && duration->type() != TagType::int_) || !ambient || !particles || !icon) return false;
    out.varint(amplifier ? static_cast<std::uint8_t>(amplifier->integer()) : 0)
       .varint(duration ? static_cast<std::int32_t>(duration->integer()) : 0)
       .boolean(*ambient).boolean(*particles).boolean(*icon).boolean(hidden != nullptr);
    if (!hidden) return true;
    if (!left) return false;
    --left;
    return load_effect(out, *hidden, context, left, depth + 1);
}

// An action can retain an infinite Float range after a Double-to-Float
// command conversion. Such a holder is stored losslessly. It is not
// admitted by the finite-range sound reader used for gameplay.
bool save_sound(Reader& in, std::int32_t protocol, Tag& fields) {
    auto rest = in.rest();
    if (const auto sound = contracts::item_sound(protocol, rest)) {
        auto event = Tag::compound();
        if (!save_item_sound(event, protocol, *sound) || !in.raw(sound->bytes.size())) return false;
        fields.set("sound", *event.find("sound_event"));
        return true;
    }
    const auto holder = in.varint();
    if (!holder || *holder != 0) return false;
    const auto id = in.identifier();
    const auto flag = in.u8();
    const auto range = in.f32();
    if (!id || !id->contains(':') || id->starts_with(':') || !flag || *flag != 1 || !range || !std::isinf(*range))
        return false;
    auto event = Tag::compound();
    event.set("sound_id", Tag::string(*id));
    event.set("range", Tag::float_(*range));
    fields.set("sound", std::move(event));
    return true;
}

bool load_sound(Writer& out, std::int32_t protocol, const Tag& event) {
    const auto* range = event.find("range");
    if (range && range->type() != TagType::float_) return false;
    if (!range || !std::isinf(range->real())) return put_item_sound(out, protocol, event);
    const auto* id = event.find("sound_id");
    if (!id || id->type() != TagType::string || event.keys().size() != 2) return false;
    const auto name = id->text().contains(':') ? id->text() : "minecraft:" + id->text();
    if (!valid_identifier(name) || name.starts_with(':')) return false;
    out.varint(0).string(name).boolean(true).f32(static_cast<float>(range->real()));
    return true;
}

std::optional<Tag> save_action(Reader& in, std::int32_t protocol, const ComponentContext& context, std::size_t& left) {
    const auto type = in.varint();
    if (!type || *type < 0 || static_cast<std::size_t>(*type) >= std::size(names)) return {};
    auto fields = Tag::compound();
    fields.set("type", Tag::string("minecraft:" + std::string(names[*type])));
    switch (*type) {
    case 0: {
        const auto count = in.length(left, 7);
        if (!count) return {};
        left -= *count;
        auto effects = Tag::list(*count ? TagType::compound : TagType::end);
        for (std::size_t i = 0; i < *count; ++i) {
            auto effect = save_effect(in, context, left);
            if (!effect) return {};
            effects.push(std::move(*effect));
        }
        const auto chance = in.f32();
        if (!chance || !std::isfinite(*chance) || *chance < 0 || *chance > 1) return {};
        fields.set("effects", std::move(effects));
        if (*chance != 1) fields.set("probability", Tag::float_(*chance));
        break;
    }
    case 1: {
        // Holder sets encode their explicit length plus one. A zero
        // header denotes a tag, which needs a real tag lookup to resolve.
        const auto count = in.varint();
        if (!count || *count <= 0 || static_cast<std::size_t>(*count - 1) > left) return {};
        left -= static_cast<std::size_t>(*count - 1);
        auto effects = Tag::list(*count == 1 ? TagType::end : TagType::string);
        for (std::int32_t i = 1; i < *count; ++i) {
            auto effect = name_of(in, context);
            if (!effect) return {};
            effects.push(std::move(*effect));
        }
        if (*count == 2) fields.set("effects", effects.items().front());
        else fields.set("effects", std::move(effects));
        break;
    }
    case 2: break;
    case 3: {
        const auto diameter = in.f32();
        if (!diameter || !std::isfinite(*diameter) || *diameter <= 0) return {};
        if (*diameter != 16.f) fields.set("diameter", Tag::float_(*diameter));
        break;
    }
    case 4:
        if (!save_sound(in, protocol, fields)) return {};
        break;
    }
    return fields;
}

bool load_action(Writer& out, std::int32_t protocol, const Tag& fields, const ComponentContext& context, std::size_t& left) {
    const auto* type = fields.find("type");
    if (!type || type->type() != TagType::string) return false;
    auto name = std::string_view(type->text());
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    const auto id = std::ranges::find(names, name);
    if (id == std::end(names)) return false;
    out.varint(static_cast<std::int32_t>(id - names));
    const auto* entries = fields.find("effects");
    if (name == "apply_effects") {
        const auto* chance = fields.find("probability");
        if (!only(fields, {"type", "effects", "probability"}) || !entries || !list(*entries, TagType::compound, left) ||
            (chance && (chance->type() != TagType::float_ || !std::isfinite(chance->real()) ||
                        chance->real() < 0 || chance->real() > 1))) return false;
        left -= entries->items().size();
        out.varint(static_cast<std::int32_t>(entries->items().size()));
        for (const auto& effect : entries->items())
            if (!load_effect(out, effect, context, left)) return false;
        out.f32(chance ? static_cast<float>(chance->real()) : 1.f);
    } else if (name == "remove_effects") {
        if (!only(fields, {"type", "effects"}) || !entries) return false;
        if (entries->type() == TagType::string) {
            if (!left) return false;
            --left;
            return send_id(out.varint(2), *entries, context);
        }
        if (!list(*entries, TagType::string, left)) return false;
        left -= entries->items().size();
        out.varint(static_cast<std::int32_t>(entries->items().size() + 1));
        for (const auto& effect : entries->items())
            if (!send_id(out, effect, context)) return false;
    } else if (name == "clear_all_effects") {
        return only(fields, {"type"});
    } else if (name == "teleport_randomly") {
        const auto* diameter = fields.find("diameter");
        if (!only(fields, {"type", "diameter"}) ||
            (diameter && (diameter->type() != TagType::float_ || !std::isfinite(diameter->real()) ||
                          diameter->real() <= 0))) return false;
        out.f32(diameter ? static_cast<float>(diameter->real()) : 16.f);
    } else {
        const auto* sound = fields.find("sound");
        if (!only(fields, {"type", "sound"}) || !sound || !load_sound(out, protocol, *sound)) return false;
    }
    return true;
}
} // namespace

std::optional<Tag> save_actions(Reader& in, std::int32_t protocol, const ComponentContext& context) {
    const auto count = in.length(max_entries);
    if (!count) return {};
    auto actions = Tag::list(TagType::compound);
    auto left = max_entries;
    for (std::size_t i = 0; i < *count; ++i) {
        auto action = save_action(in, protocol, context, left);
        if (!action) return {};
        actions.push(std::move(*action));
    }
    return actions;
}

bool load_actions(Writer& out, std::int32_t protocol, const Tag* actions, const ComponentContext& context) {
    if (!actions) {
        out.varint(0);
        return true;
    }
    if (!list(*actions, TagType::compound, max_entries)) return false;
    out.varint(static_cast<std::int32_t>(actions->items().size()));
    auto left = max_entries;
    for (const auto& fields : actions->items())
        if (!load_action(out, protocol, fields, context, left)) return false;
    return true;
}
} // namespace circuit::protocol::detail

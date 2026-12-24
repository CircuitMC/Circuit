// SPDX-License-Identifier: AGPL-3.0-only
#include "instrument.hpp"
#include "equippable.hpp"
#include <circuit/contracts/instrument.hpp>
#include <cmath>
#include <limits>

namespace circuit::protocol::detail {
namespace {
using nbt::Tag;
using nbt::TagType;

std::optional<std::string> resource(const Tag& tag) {
    if (tag.type() != TagType::string || !valid_identifier(tag.text())) return {};
    std::string_view raw = tag.text();
    if (raw.starts_with(':')) raw.remove_prefix(1);
    std::string result = raw.contains(':') ? std::string(raw) : "minecraft:" + std::string(raw);
    if (!valid_identifier(result)) return {};
    return result;
}

bool positive(float number) { return std::isfinite(number) && number > 0; }

std::optional<float> single(const Tag* t) {
    if (!t || t->type() != TagType::float_) return {};
    const auto value = static_cast<float>(t->real());
    if (!positive(value)) return {};
    return value;
}

// Inline descriptions are network text tags on both versions. Unlike
// custom_name, the older save form does not add a layer of JSON quoting.
bool text(const Tag& tag) {
    if (tag.type() == TagType::string) return nbt::to_modified_utf8(tag.text()).size() <= 65535;
    if (tag.type() != TagType::compound || tag.keys().size() != 1) return false;
    const auto* key = tag.find("translate");
    return key && key->type() == TagType::string && nbt::to_modified_utf8(key->text()).size() <= 65535;
}

struct Fields {
    contracts::EquipSoundHolder sound;
    float seconds{};
    float range{};
    std::span<const std::byte> description;
};

std::optional<Fields> inline_fields(std::int32_t protocol, std::span<const std::byte> in) {
    const auto sound = contracts::item_sound(protocol, in);
    if (!sound) return {};
    Reader reader(in);
    const auto seconds = reader.f32(), range = reader.f32();
    if (!seconds || !positive(*seconds) || !range || !positive(*range) || !reader.remaining()) return {};
    return Fields{*sound, *seconds, *range, reader.rest()};
}

} // namespace

bool instrument_fields(std::int32_t protocol, std::span<const std::byte> value) {
    // The schema reader has already validated the registry id and the
    // description. Check the semantic bounds without reparsing the text.
    Reader reader(value);
    if (protocol == 772) {
        const auto direct = reader.boolean();
        if (!direct) return false;
        if (!*direct) return reader.identifier() && !reader.remaining();
    }
    const auto id = reader.varint();
    if (!id || *id < 0) return false;
    if (*id) return !reader.remaining();
    return inline_fields(protocol, reader.rest()).has_value();
}

std::optional<Tag> save_instrument(std::int32_t protocol, std::span<const std::byte> value, const ComponentContext& ctx) {
    Reader reader(value);
    // The late-bound id variant shares a save name with a resolved holder.
    // Do not silently change the selected wire form on a round trip.
    if (protocol == 772 && !reader.boolean().value_or(false)) return {};
    const auto id = reader.varint();
    if (!id || *id < 0) return {};
    if (*id) {
        if (!ctx.name_of || reader.remaining()) return {};
        const auto key = ctx.name_of("instrument", static_cast<std::uint32_t>(*id - 1));
        if (!key || !valid_identifier(*key)) return {};
        return Tag::string(std::string(*key));
    }
    const auto fields = inline_fields(protocol, reader.rest());
    if (!fields) return {};
    Reader desc(fields->description);
    auto description = nbt::read_network(desc, {.max_depth = 16, .max_bytes = 65560, .reject_duplicate_keys = true});
    if (!description || desc.remaining() || !text(*description)) return {};
    auto out = Tag::compound();
    if (!save_item_sound(out, protocol, fields->sound)) return {};
    out.set("use_duration", Tag::float_(fields->seconds));
    out.set("range", Tag::float_(fields->range));
    out.set("description", std::move(*description));
    return out;
}

std::optional<Bytes> load_instrument(std::int32_t protocol, const Tag& value, const ComponentContext& ctx) {
    Writer w;
    if (protocol == 772) w.boolean(true);
    if (value.type() == TagType::string) {
        const auto key = resource(value);
        if (!key || !ctx.id_of) return {};
        const auto id = ctx.id_of("instrument", *key);
        if (!id || *id >= std::numeric_limits<std::int32_t>::max()) return {};
        w.varint(static_cast<std::int32_t>(*id + 1));
        return w.take();
    }
    if (value.type() != TagType::compound || value.keys().size() != 4) return {};
    const auto* sound = value.find("sound_event");
    const auto seconds = single(value.find("use_duration")), range = single(value.find("range"));
    const auto* desc = value.find("description");
    if (!sound || !seconds || !range || !desc || !text(*desc)) return {};
    w.varint(0);
    if (!put_item_sound(w, protocol, *sound)) return {};
    w.f32(*seconds).f32(*range);
    nbt::write_network(w, *desc);
    return w.take();
}

std::optional<Tag> save_use_cooldown(std::span<const std::byte> value) {
    auto parsed = contracts::use_cooldown_value(value);
    if (!parsed) return {};
    auto out = Tag::compound();
    out.set("seconds", Tag::float_(parsed->seconds));
    if (!parsed->group.empty()) out.set("cooldown_group", Tag::string(std::move(parsed->group)));
    return out;
}

std::optional<Bytes> load_use_cooldown(const Tag& value) {
    if (value.type() != TagType::compound) return {};
    const auto seconds = single(value.find("seconds"));
    const auto* group = value.find("cooldown_group");
    if (!seconds || value.keys().size() != 1u + (group != nullptr)) return {};
    Writer w;
    w.f32(*seconds).boolean(group != nullptr);
    if (group) {
        const auto key = resource(*group);
        if (!key) return {};
        // The longest names only fit without the namespace that a save adds.
        std::string_view name = *key;
        if (name.size() > 32767 && name.starts_with("minecraft:")) name.remove_prefix(10);
        if (name.size() > 32767) return {};
        w.string(name);
    }
    return w.take();
}

} // namespace circuit::protocol::detail

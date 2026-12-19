// SPDX-License-Identifier: AGPL-3.0-only
#include "equippable.hpp"
#include "content_tables.hpp"
#include "sound_tables.hpp"
#include <circuit/contracts/equippable.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::protocol::detail {
namespace {
using nbt::Tag;
using nbt::TagType;
using Names = std::span<const std::string_view>;
constexpr std::string_view slots[]{"mainhand", "feet", "legs", "chest", "head", "offhand", "body", "saddle"};
constexpr std::string_view generic = "minecraft:item.armor.equip_generic";
constexpr std::string_view snip = "minecraft:item.shears.snip";

std::optional<std::string> resource(std::string_view value) {
    if (!valid_identifier(value)) return {};
    if (value.starts_with(':')) value.remove_prefix(1);
    auto text = value.contains(':') ? std::string(value) : "minecraft:" + std::string(value);
    if (!valid_identifier(text)) return {};
    return text;
}

std::optional<bool> flag(const Tag& value, std::string_view field, bool fallback) {
    const auto* t = value.find(field);
    if (!t) return fallback;
    if (t->type() != TagType::byte_ || (t->integer() != 0 && t->integer() != 1)) return {};
    return t->integer() != 0;
}

std::optional<float> distance(const Tag& tag) {
    double number{};
    switch (tag.type()) {
    case TagType::byte_: case TagType::short_: case TagType::int_: case TagType::long_:
        number = static_cast<double>(tag.integer());
        break;
    case TagType::float_: case TagType::double_: number = tag.real(); break;
    default: return {};
    }
    if (!std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max()) return {};
    return static_cast<float>(number);
}

bool put_sound(Writer& w, Names sounds, const Tag* t, std::string_view fallback) {
    if (!t || t->type() == TagType::string) {
        const auto name = resource(t ? std::string_view(t->text()) : fallback);
        if (!name) return false;
        const auto it = std::ranges::find(sounds, *name);
        if (it == sounds.end()) return false;
        w.varint(static_cast<std::int32_t>(it - sounds.begin() + 1));
        return true;
    }
    if (t->type() != TagType::compound) return false;
    const auto* id = t->find("sound_id");
    const auto* range = t->find("range");
    if (!id || id->type() != TagType::string || t->keys().size() != 1u + (range != nullptr)) return false;
    const auto name = resource(id->text());
    if (!name) return false;
    w.varint(0).string(*name).boolean(range != nullptr);
    if (range) {
        const auto number = distance(*range);
        if (!number) return false;
        w.f32(*number);
    }
    return true;
}

bool put_entities(Writer& w, const ContentTables& tables, const Tag& value) {
    const auto entity = [&](const Tag& t) {
        if (t.type() != TagType::string) return false;
        const auto id = tables.entity_type(t.text());
        if (!id) return false;
        w.varint(*id);
        return true;
    };
    if (value.type() == TagType::string) {
        if (value.text().starts_with('#')) {
            const auto name = resource(std::string_view(value.text()).substr(1));
            if (!name) return false;
            w.varint(0).string(*name);
            return true;
        }
        w.varint(2);
        return entity(value);
    }
    if (value.type() != TagType::list || value.items().size() >= (1u << 16) ||
        (value.element() != TagType::end && value.element() != TagType::string)) return false;
    w.varint(static_cast<std::int32_t>(value.items().size() + 1));
    return std::ranges::all_of(value.items(), entity);
}

bool save_sound(Tag& out, std::string key, Names sounds, const contracts::EquipSoundHolder& sound, std::string_view fallback) {
    if (sound.id >= 0) {
        const auto id = static_cast<std::size_t>(sound.id);
        if (id >= sounds.size()) return false;
        if (sounds[id] != fallback) out.set(std::move(key), Tag::string(std::string(sounds[id])));
    } else {
        auto value = Tag::compound();
        value.set("sound_id", Tag::string(std::string(sound.name)));
        if (sound.range) value.set("range", Tag::float_(*sound.range));
        out.set(std::move(key), std::move(value));
    }
    return true;
}

std::optional<Tag> saved_entities(const ContentTable& table, const contracts::EquipEntitySet& set) {
    if (!set.tag.empty()) return Tag::string("#" + std::string(set.tag));
    Reader r(set.bytes);
    const auto count = r.varint();
    if (!count || *count < 1) return {};
    auto list = Tag::list(TagType::string);
    for (std::int32_t i = 1; i < *count; ++i) {
        const auto id = r.varint();
        if (!id || *id < 0 || static_cast<std::size_t>(*id) >= table.entities.size()) return {};
        const auto& entity = table.entities[static_cast<std::size_t>(*id)];
        if (entity.id != *id) return {};
        auto value = Tag::string(std::string(entity.name));
        if (*count == 2) return value;
        list.push(std::move(value));
    }
    return list;
}
} // namespace

bool put_item_sound(Writer& out, std::int32_t protocol, const Tag& value) {
    return put_sound(out, sound_table(protocol), &value, {});
}

bool save_item_sound(Tag& out, std::int32_t protocol, const contracts::EquipSoundHolder& sound) {
    return save_sound(out, "sound_event", sound_table(protocol), sound, {});
}

std::optional<Tag> save_equippable(std::int32_t protocol, std::span<const std::byte> value) {
    const auto fields = contracts::equippable_value(protocol, value);
    if (!fields) return {};
    const auto sounds = sound_table(protocol);
    auto out = Tag::compound();
    out.set("slot", Tag::string(std::string(slots[static_cast<unsigned>(fields->slot)])));
    if (!save_sound(out, "equip_sound", sounds, fields->equip_sound, generic)) return {};
    if (!fields->asset_id.empty()) out.set("asset_id", Tag::string(std::string(fields->asset_id)));
    if (!fields->camera_overlay.empty()) out.set("camera_overlay", Tag::string(std::string(fields->camera_overlay)));
    if (!fields->allowed_entities.bytes.empty()) {
        auto entities = saved_entities(protocol == 772 ? content_772 : content_769, fields->allowed_entities);
        if (!entities) return {};
        out.set("allowed_entities", std::move(*entities));
    }
    if (!fields->dispensable) out.set("dispensable", Tag::boolean(false));
    if (!fields->swappable) out.set("swappable", Tag::boolean(false));
    if (!fields->damage_on_hurt) out.set("damage_on_hurt", Tag::boolean(false));
    if (protocol == 772) {
        if (fields->equip_on_interact) out.set("equip_on_interact", Tag::boolean(true));
        if (fields->can_be_sheared) out.set("can_be_sheared", Tag::boolean(true));
        if (!save_sound(out, "shearing_sound", sounds, fields->shearing_sound, snip)) return {};
    }
    return out;
}

std::optional<Bytes> load_equippable(std::int32_t protocol, const Tag& value) {
    const auto* tables = ContentTables::for_protocol(protocol);
    if (!tables || value.type() != TagType::compound) return {};
    const bool modern = protocol == 772;
    constexpr std::string_view common[]{"slot", "equip_sound", "asset_id", "camera_overlay", "allowed_entities",
                                       "dispensable", "swappable", "damage_on_hurt"};
    constexpr std::string_view extra[]{"equip_on_interact", "can_be_sheared", "shearing_sound"};
    for (const auto& key : value.keys())
        if (std::ranges::find(common, key) == std::end(common) &&
            (!modern || std::ranges::find(extra, key) == std::end(extra))) return {};
    const auto* slot = value.find("slot");
    if (!slot || slot->type() != TagType::string) return {};
    const auto available = Names{slots}.first(modern ? 8 : 7);
    const auto it = std::ranges::find(available, slot->text());
    if (it == available.end()) return {};
    Writer w;
    w.varint(static_cast<std::int32_t>(it - available.begin()));
    const auto sounds = sound_table(protocol);
    if (!put_sound(w, sounds, value.find("equip_sound"), generic)) return {};
    for (auto name : {"asset_id", "camera_overlay"}) {
        const auto* field = value.find(name);
        w.boolean(field != nullptr);
        if (!field) continue;
        if (field->type() != TagType::string) return {};
        const auto id = resource(field->text());
        if (!id) return {};
        w.string(*id);
    }
    const auto* entities = value.find("allowed_entities");
    w.boolean(entities != nullptr);
    if (entities && !put_entities(w, *tables, *entities)) return {};
    for (auto name : {"dispensable", "swappable", "damage_on_hurt"}) {
        const auto enabled = flag(value, name, true);
        if (!enabled) return {};
        w.boolean(*enabled);
    }
    if (modern) {
        const auto interact = flag(value, "equip_on_interact", false);
        const auto shear = flag(value, "can_be_sheared", false);
        if (!interact || !shear) return {};
        w.boolean(*interact).boolean(*shear);
        if (!put_sound(w, sounds, value.find("shearing_sound"), snip)) return {};
    }
    return w.take();
}

} // namespace circuit::protocol::detail

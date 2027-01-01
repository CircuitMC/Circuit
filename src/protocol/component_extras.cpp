// SPDX-License-Identifier: AGPL-3.0-only
#include "component_extras.hpp"
#include "equippable.hpp"
#include <circuit/contracts/instrument.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::protocol::detail {
namespace {
using nbt::Tag;
using nbt::TagType;
using Names = std::span<const std::string_view>;

constexpr std::size_t max_entries = 1u << 16; // protocol array limit

// Network ids in order; minecraft.wiki names them with the entity data of
// each animal.
constexpr std::string_view villagers[]{"minecraft:desert", "minecraft:jungle", "minecraft:plains", "minecraft:savanna",
                                       "minecraft:snow", "minecraft:swamp", "minecraft:taiga"};
constexpr std::string_view foxes[]{"red", "snow"};
constexpr std::string_view parrots[]{"red_blue", "blue", "green", "yellow_blue", "gray"};
constexpr std::string_view mooshrooms[]{"red", "brown"};
constexpr std::string_view rabbits[]{"brown", "white", "black", "white_splotched", "gold", "salt"};
constexpr std::string_view horses[]{"white", "creamy", "chestnut", "brown", "black", "gray", "dark_brown"};
constexpr std::string_view llamas[]{"creamy", "white", "brown", "gray"};
constexpr std::int32_t evil_rabbit = 99;

Names variants(std::string_view key) {
    if (key == "villager/variant") return villagers;
    if (key == "fox/variant") return foxes;
    if (key == "parrot/variant") return parrots;
    if (key == "mooshroom/variant") return mooshrooms;
    if (key == "rabbit/variant") return rabbits;
    if (key == "horse/variant") return horses;
    if (key == "llama/variant") return llamas;
    return {};
}

std::string full(std::string_view name) {
    return name.contains(':') ? std::string(name) : "minecraft:" + std::string(name);
}
bool whole(const Tag& value) {
    return value.type() == TagType::byte_ || value.type() == TagType::short_ || value.type() == TagType::int_ ||
           value.type() == TagType::long_;
}
std::optional<float> amount(const Tag& value, std::string_view key, std::optional<float> fallback) {
    const auto* field = value.find(key);
    if (!field) return fallback;
    if (whole(*field)) return static_cast<float>(field->integer());
    if (field->type() != TagType::float_ && field->type() != TagType::double_) return {};
    const auto number = static_cast<float>(field->real());
    return std::isfinite(number) ? std::optional(number) : std::nullopt;
}

std::optional<Tag> save_sound(Reader& in) {
    auto rest = in.rest();
    const auto sound = contracts::item_sound(772, rest);
    auto event = Tag::compound();
    if (!sound || !save_item_sound(event, 772, *sound) || !in.raw(in.rest().size() - rest.size())) return {};
    return *event.find("sound_event");
}

constexpr float no_delay = 0, whole_cooldown = 1, front = 90;
struct Reduction {
    float angle{}, base{}, factor{};
};
// Without a list an item blocks all damage from the front.
constexpr Reduction all{front, 0, 1};

// Damage types: a tag, one name or a list of names.
std::optional<Tag> save_types(Reader& in, const ComponentContext& context) {
    const auto size = in.varint();
    if (!size || *size < 0 || std::cmp_greater(*size, max_entries)) return {};
    if (!*size) {
        const auto tag = in.identifier();
        return tag ? std::optional(Tag::string("#" + full(*tag))) : std::nullopt;
    }
    auto names = Tag::list(TagType::string);
    for (std::int32_t i = 1; i < *size; ++i) {
        const auto id = in.varint();
        const auto name = id && *id >= 0 && context.name_of ? context.name_of("damage_type", static_cast<std::uint32_t>(*id)) : std::nullopt;
        if (!name) return {};
        names.push(Tag::string(std::string(*name)));
    }
    if (names.items().size() == 1) return Tag(names.items().front());
    return names;
}
bool load_types(Writer& out, const Tag& value, const ComponentContext& context) {
    if (value.type() == TagType::string && value.text().starts_with('#')) {
        const auto tag = full(std::string_view(value.text()).substr(1));
        if (!valid_identifier(tag)) return false;
        out.varint(0).string(tag);
        return true;
    }
    const auto entry = [&](const Tag& name) {
        const auto id = name.type() == TagType::string && context.id_of ? context.id_of("damage_type", full(name.text())) : std::nullopt;
        if (id) out.varint(static_cast<std::int32_t>(*id));
        return id.has_value();
    };
    if (value.type() == TagType::string) {
        out.varint(2);
        return entry(value);
    }
    if (value.type() != TagType::list || value.items().size() >= max_entries) return false;
    out.varint(static_cast<std::int32_t>(value.items().size() + 1));
    return std::ranges::all_of(value.items(), entry);
}

std::optional<Tag> save_blocking(Reader& in, const ComponentContext& context) {
    const auto delay = in.f32();
    const auto scale = in.f32();
    const auto count = in.length(max_entries, 13);
    if (!delay || !scale || !count) return {};
    auto out = Tag::compound();
    if (*delay != no_delay) out.set("block_delay_seconds", Tag::float_(*delay));
    if (*scale != whole_cooldown) out.set("disable_cooldown_scale", Tag::float_(*scale));
    auto reductions = Tag::list(TagType::compound);
    bool standard = *count == 1;
    for (std::size_t i = 0; i < *count; ++i) {
        const auto angle = in.f32();
        const auto typed = in.boolean();
        if (!angle || !typed) return {};
        auto entry = Tag::compound();
        if (*typed) {
            auto types = save_types(in, context);
            if (!types) return {};
            entry.set("type", std::move(*types));
        }
        const auto base = in.f32();
        const auto factor = in.f32();
        if (!base || !factor) return {};
        entry.set("base", Tag::float_(*base));
        entry.set("factor", Tag::float_(*factor));
        if (*angle != front) entry.set("horizontal_blocking_angle", Tag::float_(*angle));
        standard &= !*typed && *angle == all.angle && *base == all.base && *factor == all.factor;
        reductions.push(std::move(entry));
    }
    if (!standard) out.set("damage_reductions", *count ? std::move(reductions) : Tag::list(TagType::end));
    const auto threshold = in.f32();
    const auto base = in.f32();
    const auto factor = in.f32();
    const auto bypassed = in.boolean();
    if (!threshold || !base || !factor || !bypassed) return {};
    if (*threshold != 1 || *base != 0 || *factor != 1) {
        auto wear = Tag::compound();
        wear.set("threshold", Tag::float_(*threshold));
        wear.set("base", Tag::float_(*base));
        wear.set("factor", Tag::float_(*factor));
        out.set("item_damage", std::move(wear));
    }
    if (*bypassed) {
        const auto tag = in.identifier();
        if (!tag) return {};
        out.set("bypassed_by", Tag::string("#" + full(*tag)));
    }
    for (const auto* key : {"block_sound", "disabled_sound"}) {
        const auto present = in.boolean();
        if (!present) return {};
        if (!*present) continue;
        auto sound = save_sound(in);
        if (!sound) return {};
        out.set(key, std::move(*sound));
    }
    return out;
}

bool load_blocking(Writer& out, const Tag& value, const ComponentContext& context) {
    if (value.type() != TagType::compound) return false;
    const auto delay = amount(value, "block_delay_seconds", no_delay);
    const auto scale = amount(value, "disable_cooldown_scale", whole_cooldown);
    if (!delay || *delay < 0 || !scale || *scale < 0) return false;
    out.f32(*delay).f32(*scale);
    if (const auto* list = value.find("damage_reductions")) {
        if (list->type() != TagType::list || list->items().size() > max_entries) return false;
        out.varint(static_cast<std::int32_t>(list->items().size()));
        for (const auto& entry : list->items()) {
            if (entry.type() != TagType::compound) return false;
            const auto angle = amount(entry, "horizontal_blocking_angle", front);
            const auto base = amount(entry, "base", {});
            const auto factor = amount(entry, "factor", {});
            const auto* types = entry.find("type");
            if (!angle || *angle <= 0 || !base || !factor) return false;
            out.f32(*angle).boolean(types != nullptr);
            if (types && !load_types(out, *types, context)) return false;
            out.f32(*base).f32(*factor);
        }
    } else out.varint(1).f32(all.angle).boolean(false).f32(all.base).f32(all.factor);
    const auto* wear = value.find("item_damage");
    if (wear) {
        if (wear->type() != TagType::compound) return false;
        const auto threshold = amount(*wear, "threshold", {});
        const auto base = amount(*wear, "base", {});
        const auto factor = amount(*wear, "factor", {});
        if (!threshold || *threshold < 0 || !base || !factor) return false;
        out.f32(*threshold).f32(*base).f32(*factor);
    } else out.f32(1).f32(0).f32(1);
    const auto* bypassed = value.find("bypassed_by");
    out.boolean(bypassed != nullptr);
    if (bypassed) {
        if (bypassed->type() != TagType::string || !bypassed->text().starts_with('#')) return false;
        const auto tag = full(std::string_view(bypassed->text()).substr(1));
        if (!valid_identifier(tag)) return false;
        out.string(tag);
    }
    for (const auto* key : {"block_sound", "disabled_sound"}) {
        const auto* sound = value.find(key);
        out.boolean(sound != nullptr);
        if (sound && !put_item_sound(out, 772, *sound)) return false;
    }
    return true;
}
} // namespace

bool extra_component(std::int32_t protocol, std::string_view key) noexcept {
    return protocol == 772 && (key == "blocks_attacks" || key == "break_sound" || key == "provides_trim_material" || !variants(key).empty());
}

std::optional<Tag> save_extra(std::string_view key, std::span<const std::byte> bytes, const ComponentContext& context) {
    Reader in(bytes);
    std::optional<Tag> out;
    if (key == "blocks_attacks") out = save_blocking(in, context);
    else if (key == "break_sound") out = save_sound(in);
    else if (key == "provides_trim_material") {
        const auto held = in.boolean();
        if (!held) return {};
        if (*held) out = save_trim_part(in, true, context);
        else if (const auto name = in.identifier()) out = Tag::string(full(*name));
    } else {
        const auto names = variants(key);
        const auto id = in.varint();
        if (id && *id >= 0 && std::cmp_less(*id, names.size())) out = Tag::string(std::string(names[static_cast<std::size_t>(*id)]));
        else if (id == evil_rabbit && key == "rabbit/variant") out = Tag::string("evil");
    }
    if (in.remaining()) return {};
    return out;
}

std::optional<Bytes> load_extra(std::string_view key, const Tag& value, const ComponentContext& context) {
    Writer out;
    if (key == "blocks_attacks") {
        if (!load_blocking(out, value, context)) return {};
    } else if (key == "break_sound") {
        if (!put_item_sound(out, 772, value)) return {};
    } else if (key == "provides_trim_material") {
        out.boolean(true);
        if (!load_trim_part(out, value, true, context)) return {};
    } else {
        if (value.type() != TagType::string) return {};
        const auto names = variants(key);
        const auto name = key == "villager/variant" ? full(value.text()) : value.text();
        const auto it = std::ranges::find(names, name);
        if (it != names.end()) out.varint(static_cast<std::int32_t>(it - names.begin()));
        else if (key == "rabbit/variant" && name == "evil") out.varint(evil_rabbit);
        else return {};
    }
    return out.take();
}

std::optional<Tag> save_trim_part(Reader& in, bool material, const ComponentContext& context) {
    const auto holder = in.varint();
    if (!holder || *holder < 0) return {};
    if (*holder) {
        const auto name = context.name_of ? context.name_of(material ? "trim_material" : "trim_pattern", static_cast<std::uint32_t>(*holder - 1))
                                          : std::nullopt;
        return name ? std::optional(Tag::string(std::string(*name))) : std::nullopt;
    }
    auto out = Tag::compound();
    if (material) {
        const auto asset = in.string();
        const auto count = in.length(max_entries, 2);
        if (!asset || !count) return {};
        out.set("asset_name", Tag::string(*asset));
        auto other = Tag::compound();
        for (std::size_t i = 0; i < *count; ++i) {
            const auto key = in.string();
            const auto name = in.string();
            if (!key || !name) return {};
            other.set(*key, Tag::string(*name));
        }
        if (*count) out.set("override_armor_materials", std::move(other));
    } else {
        const auto asset = in.identifier();
        if (!asset) return {};
        out.set("asset_id", Tag::string(full(*asset)));
    }
    auto description = nbt::read_network(in);
    if (!description) return {};
    out.set("description", std::move(*description));
    if (!material) {
        const auto decal = in.boolean();
        if (!decal) return {};
        if (*decal) out.set("decal", Tag::boolean(true));
    }
    return out;
}

bool load_trim_part(Writer& out, const Tag& value, bool material, const ComponentContext& context) {
    if (value.type() == TagType::string) {
        const auto id = context.id_of ? context.id_of(material ? "trim_material" : "trim_pattern", full(value.text())) : std::nullopt;
        if (!id || *id >= INT32_MAX) return false;
        out.varint(static_cast<std::int32_t>(*id + 1));
        return true;
    }
    const auto* asset = value.find(material ? "asset_name" : "asset_id");
    const auto* description = value.find("description");
    if (value.type() != TagType::compound || !asset || asset->type() != TagType::string || !valid_identifier(asset->text()) || !description ||
        (description->type() != TagType::string && description->type() != TagType::compound && description->type() != TagType::list)) return false;
    out.varint(0);
    if (material) {
        if (asset->text().contains(':')) return false;
        out.string(asset->text());
        const auto* other = value.find("override_armor_materials");
        if (other && other->type() != TagType::compound) return false;
        out.varint(other ? static_cast<std::int32_t>(other->keys().size()) : 0);
        for (std::size_t i = 0; other && i < other->keys().size(); ++i) {
            const auto key = full(other->keys()[i]);
            const auto& name = other->items()[i];
            if (!valid_identifier(key) || name.type() != TagType::string || !valid_identifier(name.text())) return false;
            out.string(key).string(name.text());
        }
    } else out.string(full(asset->text()));
    nbt::write_network(out, *description);
    if (!material) {
        const auto* decal = value.find("decal");
        if (decal && !whole(*decal)) return false;
        out.boolean(decal && decal->integer());
    }
    return true;
}

} // namespace circuit::protocol::detail

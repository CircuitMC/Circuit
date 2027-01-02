// SPDX-License-Identifier: AGPL-3.0-only
#include "component_records.hpp"
#include <circuit/protocol/nbt_list.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <utility>

namespace circuit::protocol::detail {
namespace {
using nbt::Tag;
using nbt::TagType;

constexpr std::size_t max_records = 1u << 16; // protocol array limit

// The attribute registry in the order of its network ids, from the
// registry report of the official servers. The later release adds three.
constexpr std::string_view attributes_772[] = {
    "armor", "armor_toughness", "attack_damage", "attack_knockback", "attack_speed", "block_break_speed",
    "block_interaction_range", "burning_time", "camera_distance", "explosion_knockback_resistance",
    "entity_interaction_range", "fall_damage_multiplier", "flying_speed", "follow_range", "gravity", "jump_strength",
    "knockback_resistance", "luck", "max_absorption", "max_health", "mining_efficiency", "movement_efficiency",
    "movement_speed", "oxygen_bonus", "safe_fall_distance", "scale", "sneaking_speed", "spawn_reinforcements",
    "step_height", "submerged_mining_speed", "sweeping_damage_ratio", "tempt_range", "water_movement_efficiency",
    "waypoint_transmit_range", "waypoint_receive_range",
};
constexpr bool added_772(std::string_view name) {
    return name == "camera_distance" || name.starts_with("waypoint_");
}
std::optional<std::string_view> attribute_name(std::int32_t protocol, std::int32_t id) {
    std::int32_t i = 0;
    for (const auto name : attributes_772) {
        if (protocol == 769 && added_772(name)) continue;
        if (i++ == id) return name;
    }
    return {};
}
std::optional<std::int32_t> attribute_id(std::int32_t protocol, std::string_view key) {
    if (key.starts_with("minecraft:")) key.remove_prefix(10);
    std::int32_t i = 0;
    for (const auto name : attributes_772) {
        if (protocol == 769 && added_772(name)) continue;
        if (name == key) return i;
        ++i;
    }
    return {};
}

constexpr std::string_view operations[] = {"add_value", "add_multiplied_base", "add_multiplied_total"};
constexpr std::string_view slots[] = {"any", "mainhand", "offhand", "hand", "feet", "legs",
                                      "chest", "head", "armor", "body", "saddle"};
constexpr std::string_view displays[] = {"default", "hidden", "override"};

std::span<const std::string_view> slot_names(std::int32_t protocol) {
    return std::span(slots).first(protocol == 769 ? std::size(slots) - 1 : std::size(slots));
}
template<class Names>
std::optional<std::int32_t> index_of(const Names& names, const Tag* value) {
    if (!value || value->type() != TagType::string) return {};
    const auto it = std::ranges::find(names, value->text());
    if (it == std::ranges::end(names)) return {};
    return static_cast<std::int32_t>(it - std::ranges::begin(names));
}

bool only(const Tag& value, std::initializer_list<std::string_view> keys) {
    return value.type() == TagType::compound && std::ranges::all_of(value.keys(), [&](const auto& key) {
        return std::ranges::find(keys, key) != keys.end();
    });
}
bool integral(const Tag& value) {
    return value.type() == TagType::byte_ || value.type() == TagType::short_ || value.type() == TagType::int_ ||
           value.type() == TagType::long_;
}
std::optional<double> number(const Tag* value) {
    if (!value) return {};
    if (integral(*value)) return static_cast<double>(value->integer());
    if (value->type() == TagType::float_ || value->type() == TagType::double_) return value->real();
    return {};
}
std::optional<std::string_view> word(const Tag* value) {
    if (!value || value->type() != TagType::string) return {};
    return value->text();
}
// A list of at most the protocol's limit. A missing list is empty.
std::optional<std::span<const Tag>> entries(const Tag* value) {
    if (!value) return std::span<const Tag>{};
    if (value->type() != TagType::list || value->items().size() > max_records) return {};
    return std::span(value->items());
}

std::optional<Tag> save_attributes(std::int32_t protocol, Reader& in, const TextForm& text) {
    const auto count = in.length(max_records, 2);
    if (!count) return {};
    auto list = Tag::list(TagType::compound);
    for (std::size_t i = 0; i < *count; ++i) {
        const auto type = in.varint();
        const auto id = in.string();
        const auto amount = in.f64();
        const auto operation = in.varint();
        const auto slot = in.varint();
        if (!type || !id || !amount || !operation || !slot) return {};
        const auto name = attribute_name(protocol, *type);
        const auto places = slot_names(protocol);
        if (!name || *operation < 0 || std::cmp_greater_equal(*operation, std::size(operations)) || *slot < 0 ||
            std::cmp_greater_equal(*slot, places.size())) return {};
        auto entry = Tag::compound();
        entry.set("type", Tag::string("minecraft:" + std::string(*name)));
        entry.set("id", Tag::string(*id));
        entry.set("amount", Tag::double_(*amount));
        entry.set("operation", Tag::string(std::string(operations[*operation])));
        if (*slot) entry.set("slot", Tag::string(std::string(places[*slot])));
        if (protocol != 769) {
            const auto display = in.varint();
            if (!display || *display < 0 || std::cmp_greater_equal(*display, std::size(displays))) return {};
            if (*display) {
                auto shown = Tag::compound();
                shown.set("type", Tag::string(std::string(displays[*display])));
                if (*display == 2) {
                    const auto label = nbt::read_network(in);
                    auto saved = label ? text.save(*label) : std::nullopt;
                    if (!saved) return {};
                    shown.set("value", std::move(*saved));
                }
                entry.set("display", std::move(shown));
            }
        }
        list.push(std::move(entry));
    }
    if (protocol != 769) return list;
    const auto show = in.boolean();
    if (!show) return {};
    auto out = Tag::compound();
    out.set("modifiers", std::move(list));
    if (!*show) out.set("show_in_tooltip", Tag::boolean(false));
    return out;
}

bool load_attributes(std::int32_t protocol, const Tag& value, Writer& out, const TextForm& text) {
    const bool wrapped = protocol == 769 && value.type() == TagType::compound;
    if (wrapped && (!only(value, {"modifiers", "show_in_tooltip"}) || !value.find("modifiers"))) return false;
    const auto list = entries(wrapped ? value.find("modifiers") : &value);
    if (!list) return false;
    out.varint(static_cast<std::int32_t>(list->size()));
    for (const auto& entry : *list) {
        if (!only(entry, {"type", "id", "amount", "operation", "slot", "display"}) ||
            (protocol == 769 && entry.find("display"))) return false;
        const auto type = word(entry.find("type"));
        const auto id = word(entry.find("id"));
        const auto amount = number(entry.find("amount"));
        const auto operation = index_of(operations, entry.find("operation"));
        const auto wire = type ? attribute_id(protocol, *type) : std::nullopt;
        const auto slot = entry.find("slot") ? index_of(slot_names(protocol), entry.find("slot")) : std::optional(0);
        if (!wire || !id || !valid_identifier(*id) || !amount || !std::isfinite(*amount) || !operation || !slot) return false;
        out.varint(*wire).string(id->contains(':') ? std::string(*id) : "minecraft:" + std::string(*id));
        out.f64(*amount).varint(*operation).varint(*slot);
        if (protocol == 769) continue;
        const auto* display = entry.find("display");
        const auto kind = display ? index_of(displays, display->find("type")) : std::optional(0);
        if (!kind || (display && !only(*display, {"type", "value"}))) return false;
        out.varint(*kind);
        if (*kind == 2) {
            const auto* label = display->find("value");
            const auto network = label ? text.load(*label) : std::nullopt;
            if (!network) return false;
            nbt::write_network(out, *network);
        }
    }
    if (protocol == 769) {
        const auto* show = wrapped ? value.find("show_in_tooltip") : nullptr;
        if (show && (show->type() != TagType::byte_ || (show->integer() != 0 && show->integer() != 1))) return false;
        out.boolean(!show || show->integer());
    }
    return true;
}

// The four lists are left out when empty. 1.21.4 stores flags and colors as
// primitive arrays.
std::optional<Tag> save_model(std::int32_t protocol, Reader& in) {
    const bool legacy = protocol == 769;
    auto out = Tag::compound();
    const auto floats = in.length(max_records, 4);
    if (!floats) return {};
    auto list = Tag::list(TagType::float_);
    for (std::size_t i = 0; i < *floats; ++i) {
        const auto v = in.f32();
        if (!v) return {};
        list.push(Tag::float_(*v));
    }
    if (*floats) out.set("floats", std::move(list));
    const auto flags = in.length(max_records);
    if (!flags) return {};
    std::vector<std::int8_t> bits;
    list = Tag::list(TagType::byte_);
    for (std::size_t i = 0; i < *flags; ++i) {
        const auto v = in.boolean();
        if (!v) return {};
        if (legacy) bits.push_back(*v);
        else list.push(Tag::boolean(*v));
    }
    if (*flags) out.set("flags", legacy ? Tag::byte_array(std::move(bits)) : std::move(list));
    const auto strings = in.length(max_records);
    if (!strings) return {};
    list = Tag::list(TagType::string);
    for (std::size_t i = 0; i < *strings; ++i) {
        const auto v = in.string();
        if (!v || nbt::to_modified_utf8(*v).size() > 65535) return {};
        list.push(Tag::string(*v));
    }
    if (*strings) out.set("strings", std::move(list));
    const auto colors = in.length(max_records, 4);
    if (!colors) return {};
    std::vector<std::int32_t> values;
    list = Tag::list(TagType::int_);
    for (std::size_t i = 0; i < *colors; ++i) {
        const auto v = in.i32();
        if (!v) return {};
        if (legacy) values.push_back(*v);
        else list.push(Tag::int_(*v));
    }
    if (*colors) out.set("colors", legacy ? Tag::int_array(std::move(values)) : std::move(list));
    return out;
}

// A list of numbers, or a primitive array of them.
std::optional<std::vector<double>> numbers(const Tag* value) {
    std::vector<double> out;
    if (!value) return out;
    if (value->type() == TagType::byte_array || value->type() == TagType::int_array || value->type() == TagType::long_array) {
        if (value->array().size() > max_records) return {};
        out.assign(value->array().begin(), value->array().end());
        return out;
    }
    const auto list = entries(value);
    if (!list) return {};
    for (const auto& item : *list) {
        const auto v = number(&item);
        if (!v || !std::isfinite(*v)) return {};
        out.push_back(*v);
    }
    return out;
}

bool load_model(const Tag& value, Writer& out) {
    if (!only(value, {"floats", "flags", "strings", "colors"})) return false;
    const auto floats = numbers(value.find("floats"));
    const auto flags = numbers(value.find("flags"));
    const auto strings = entries(value.find("strings"));
    auto colors = std::optional<std::vector<double>>(std::in_place);
    const auto* dyes = value.find("colors");
    if (dyes && dyes->type() == TagType::list && std::ranges::any_of(dyes->items(), [](const Tag& item) { return !number(&nbt::list_element(item)); })) {
        // A color is one number or its three parts from 0 to 1.
        if (dyes->items().size() > max_records) return false;
        for (const auto& item : dyes->items()) {
            const auto& color = nbt::list_element(item);
            if (const auto n = number(&color)) {
                colors->push_back(*n);
                continue;
            }
            const auto parts = color.type() == TagType::list ? numbers(&color) : std::nullopt;
            if (!parts || parts->size() != 3) return false;
            std::uint32_t packed = 255;
            for (const auto part : *parts) {
                if (!(part >= 0 && part <= 1)) return false;
                packed = packed << 8 | static_cast<std::uint32_t>(static_cast<float>(part) * 255);
            }
            colors->push_back(static_cast<std::int32_t>(packed));
        }
    } else colors = numbers(dyes);
    if (!floats || !flags || !strings || !colors) return false;
    out.varint(static_cast<std::int32_t>(floats->size()));
    for (const auto v : *floats) out.f32(static_cast<float>(v));
    out.varint(static_cast<std::int32_t>(flags->size()));
    for (const auto v : *flags) out.boolean(v != 0);
    out.varint(static_cast<std::int32_t>(strings->size()));
    for (const auto& v : *strings) {
        if (v.type() != TagType::string) return false;
        out.string(v.text());
    }
    out.varint(static_cast<std::int32_t>(colors->size()));
    for (const auto v : *colors) {
        if (v < INT32_MIN || v > INT32_MAX || v != std::trunc(v)) return false;
        out.i32(static_cast<std::int32_t>(v));
    }
    return true;
}

// A filterable value: {raw, filtered}, with "filtered" left out when there
// is none. The bare value is accepted when loading.
struct Filtered {
    const Tag* raw{};
    const Tag* filtered{};
};
std::optional<Filtered> filterable(const Tag* value) {
    if (!value) return {};
    if (value->type() != TagType::compound || !value->find("raw")) return Filtered{value};
    if (!only(*value, {"raw", "filtered"})) return {};
    return Filtered{value->find("raw"), value->find("filtered")};
}

std::optional<Tag> save_words(Reader& in) {
    const auto raw = in.string();
    const auto more = in.boolean();
    if (!raw || !more) return {};
    auto out = Tag::compound();
    out.set("raw", Tag::string(*raw));
    if (*more) {
        const auto filtered = in.string();
        if (!filtered) return {};
        out.set("filtered", Tag::string(*filtered));
    }
    return out;
}
bool load_words(const Tag* value, Writer& out, std::size_t limit) {
    const auto parts = filterable(value);
    const auto write = [&](const Tag& part) {
        const auto units = part.type() == TagType::string ? utf16_units(part.text()) : std::unexpected(CodecError::malformed);
        if (!units || *units > limit) return false;
        out.string(part.text());
        return true;
    };
    if (!parts || !write(*parts->raw)) return false;
    out.boolean(parts->filtered != nullptr);
    return !parts->filtered || write(*parts->filtered);
}

std::optional<Tag> save_pages(Reader& in, const TextForm* text) {
    const auto count = in.length(max_records, 2);
    if (!count) return {};
    auto pages = Tag::list(TagType::compound);
    for (std::size_t i = 0; i < *count; ++i) {
        if (!text) {
            auto page = save_words(in);
            if (!page) return {};
            pages.push(std::move(*page));
            continue;
        }
        const auto raw = nbt::read_network(in);
        auto saved = raw ? text->save(*raw) : std::nullopt;
        const auto more = in.boolean();
        if (!saved || !more) return {};
        auto page = Tag::compound();
        page.set("raw", std::move(*saved));
        if (*more) {
            const auto filtered = nbt::read_network(in);
            saved = filtered ? text->save(*filtered) : std::nullopt;
            if (!saved) return {};
            page.set("filtered", std::move(*saved));
        }
        pages.push(std::move(page));
    }
    return pages;
}
bool load_pages(const Tag* value, Writer& out, const TextForm* text) {
    const auto pages = entries(value);
    if (!pages) return false;
    out.varint(static_cast<std::int32_t>(pages->size()));
    for (const auto& held : *pages) {
        const auto& page = nbt::list_element(held);
        if (!text) {
            // A book and quill's page holds up to 1024 characters.
            if (!load_words(&page, out, 1024)) return false;
            continue;
        }
        const auto parts = filterable(&page);
        const auto raw = parts ? text->load(*parts->raw) : std::nullopt;
        if (!raw) return false;
        nbt::write_network(out, *raw);
        out.boolean(parts->filtered != nullptr);
        if (parts->filtered) {
            const auto filtered = text->load(*parts->filtered);
            if (!filtered) return false;
            nbt::write_network(out, *filtered);
        }
    }
    return true;
}

std::optional<Tag> save_written(Reader& in, const TextForm& text) {
    auto title = save_words(in);
    const auto author = in.string();
    const auto generation = in.varint();
    if (!title || !author || !generation) return {};
    auto pages = save_pages(in, &text);
    const auto resolved = in.boolean();
    if (!pages || !resolved) return {};
    auto out = Tag::compound();
    out.set("title", std::move(*title));
    out.set("author", Tag::string(*author));
    if (*generation) out.set("generation", Tag::int_(*generation));
    if (!pages->items().empty()) out.set("pages", std::move(*pages));
    if (*resolved) out.set("resolved", Tag::boolean(true));
    return out;
}
bool load_written(const Tag& value, Writer& out, const TextForm& text) {
    if (!only(value, {"title", "author", "generation", "pages", "resolved"})) return false;
    const auto author = word(value.find("author"));
    const auto* resolved = value.find("resolved");
    const auto generation = value.find("generation") ? number(value.find("generation")) : std::optional(0.);
    if (!author || !generation || !(*generation >= 0 && *generation <= 3) || (resolved && !integral(*resolved)) ||
        !load_words(value.find("title"), out, 32)) return false;
    out.string(*author).varint(static_cast<std::int32_t>(*generation));
    if (!load_pages(value.find("pages"), out, &text)) return false;
    out.boolean(resolved && resolved->integer());
    return true;
}

std::optional<Tag> save_profile(Reader& in) {
    auto out = Tag::compound();
    const auto named = in.boolean();
    if (!named) return {};
    if (*named) {
        const auto name = in.string();
        if (!name) return {};
        out.set("name", Tag::string(*name));
    }
    const auto known = in.boolean();
    if (!known) return {};
    if (*known) {
        const auto id = in.uuid();
        if (!id) return {};
        const auto half = [](std::uint64_t v, int shift) { return static_cast<std::int32_t>(v >> shift); };
        out.set("id", Tag::int_array({half(id->high, 32), half(id->high, 0), half(id->low, 32), half(id->low, 0)}));
    }
    const auto count = in.length(max_records, 3);
    if (!count) return {};
    auto properties = Tag::list(TagType::compound);
    for (std::size_t i = 0; i < *count; ++i) {
        const auto name = in.string();
        const auto value = in.string();
        const auto is_signed = in.boolean();
        if (!name || !value || !is_signed) return {};
        auto property = Tag::compound();
        property.set("name", Tag::string(*name));
        property.set("value", Tag::string(*value));
        if (*is_signed) {
            const auto signature = in.string();
            if (!signature) return {};
            property.set("signature", Tag::string(*signature));
        }
        properties.push(std::move(property));
    }
    if (*count) out.set("properties", std::move(properties));
    return out;
}
bool player_name(std::string_view name) {
    return name.size() <= 16 && std::ranges::all_of(name, [](char c) { return c > 32 && c < 127; });
}
bool load_profile(const Tag& value, Writer& out) {
    if (value.type() == TagType::string) {
        if (!player_name(value.text())) return false;
        out.boolean(true).string(value.text()).boolean(false).varint(0);
        return true;
    }
    if (!only(value, {"name", "id", "properties"})) return false;
    const auto* name = value.find("name");
    const auto* id = value.find("id");
    const auto properties = entries(value.find("properties"));
    if ((name && name->type() != TagType::string) || !properties || (name && !player_name(name->text())) ||
        (id && (id->type() != TagType::int_array || id->array().size() != 4))) return false;
    // A profile with an id alone has an empty name.
    out.boolean(name || id);
    if (name || id) out.string(name ? name->text() : "");
    out.boolean(id != nullptr);
    if (id) {
        const auto join = [&](std::size_t at) {
            return static_cast<std::uint64_t>(static_cast<std::uint32_t>(id->array()[at])) << 32 |
                   static_cast<std::uint32_t>(id->array()[at + 1]);
        };
        out.uuid({join(0), join(2)});
    }
    out.varint(static_cast<std::int32_t>(properties->size()));
    for (const auto& property : *properties) {
        const auto key = word(property.find("name"));
        const auto data = word(property.find("value"));
        const auto* signature = property.find("signature");
        if (!only(property, {"name", "value", "signature"}) || !key || !data ||
            (signature && signature->type() != TagType::string)) return false;
        out.string(*key).string(*data).boolean(signature != nullptr);
        if (signature) out.string(signature->text());
    }
    return true;
}
} // namespace

bool record_component(std::string_view key) noexcept {
    return key == "attribute_modifiers" || key == "custom_model_data" || key == "writable_book_content" ||
           key == "written_book_content" || key == "profile";
}

std::optional<nbt::Tag> save_record(std::int32_t protocol, std::string_view key, std::span<const std::byte> bytes,
                                    const TextForm& text) {
    Reader in(bytes);
    std::optional<Tag> out;
    if (key == "attribute_modifiers") out = save_attributes(protocol, in, text);
    else if (key == "custom_model_data") out = save_model(protocol, in);
    else if (key == "written_book_content") out = save_written(in, text);
    else if (key == "profile") out = save_profile(in);
    else if (key == "writable_book_content") {
        auto pages = save_pages(in, nullptr);
        if (!pages) return {};
        out = Tag::compound();
        if (!pages->items().empty()) out->set("pages", std::move(*pages));
    }
    if (in.remaining()) return {};
    return out;
}

std::optional<Bytes> load_record(std::int32_t protocol, std::string_view key, const nbt::Tag& value, const TextForm& text) {
    Writer out;
    bool ok = false;
    if (key == "attribute_modifiers") ok = load_attributes(protocol, value, out, text);
    else if (key == "custom_model_data") ok = load_model(value, out);
    else if (key == "written_book_content") ok = load_written(value, out, text);
    else if (key == "profile") ok = load_profile(value, out);
    else if (key == "writable_book_content") ok = only(value, {"pages"}) && load_pages(value.find("pages"), out, nullptr);
    if (!ok) return {};
    return out.take();
}

std::optional<std::vector<AttributeRecord>> attribute_records(std::int32_t protocol, std::span<const std::byte> value) {
    Reader in(value);
    const auto count = in.length(max_records, 2);
    if (!count) return {};
    std::vector<AttributeRecord> out;
    out.reserve(*count);
    for (std::size_t i = 0; i < *count; ++i) {
        const auto type = in.varint();
        auto id = in.string();
        const auto amount = in.f64();
        const auto operation = in.varint();
        const auto slot = in.varint();
        if (!type || !id || !amount || !operation || !slot) return {};
        const auto name = attribute_name(protocol, *type);
        if (!name || *operation < 0 || std::cmp_greater_equal(*operation, std::size(operations)) || *slot < 0 ||
            std::cmp_greater_equal(*slot, slot_names(protocol).size())) return {};
        if (protocol != 769) {
            const auto display = in.varint();
            if (!display || (*display == 2 && !nbt::read_network(in))) return {};
        }
        out.push_back({*name, std::string(*id), *amount, static_cast<std::uint8_t>(*operation), static_cast<std::uint8_t>(*slot)});
    }
    return out;
}

} // namespace circuit::protocol::detail

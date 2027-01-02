// SPDX-License-Identifier: AGPL-3.0-only
#include "item_text.hpp"
#include "storage_order.hpp"
#include "text_admission.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/protocol/nbt_list.hpp>
#include <circuit/protocol/text_numbers.hpp>
#include <algorithm>
#include <cmath>
#include <utility>

namespace circuit::server::item_metadata {
namespace {
using namespace protocol;
using auth::Json;
using nbt::Tag;
using nbt::TagType;

std::optional<std::string> color(std::string value) {
    constexpr std::string_view names[]{"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple",
                                       "gold", "gray", "dark_gray", "blue", "green", "aqua", "red", "light_purple",
                                       "yellow", "white"};
    if (std::ranges::contains(names, value)) return value;
    if (value.size() != 7 || value.front() != '#') return {};
    for (std::size_t i = 1; i < value.size(); ++i) {
        auto& c = value[i];
        if (c >= 'a' && c <= 'f') c -= 'a' - 'A';
        if (!(c >= 'A' && c <= 'F') && !(c >= '0' && c <= '9')) return {};
    }
    return value;
}

// Decode JSON syntax for 769 commands without changing the strict
// conversion of stored JSON. The latter must retain every field.
std::optional<Tag> json_value(const Json& value, std::size_t& left, bool legacy, int depth = 0) {
    if (!left || depth > 16) return {};
    --left;
    switch (value.kind()) {
    case Json::Kind::boolean: return Tag::boolean(value.as_bool());
    case Json::Kind::number: return Tag::double_(value.as_number());
    case Json::Kind::string: return Tag::string(value.as_string());
    case Json::Kind::array: {
        std::vector<Tag> values;
        for (const auto& item : value.items()) {
            auto child = json_value(item, left, legacy, depth + 1);
            if (!child) return {};
            values.push_back(std::move(*child));
        }
        return nbt::list_elements(std::move(values));
    }
    case Json::Kind::object: {
        auto result = Tag::compound();
        for (const auto& [key, item] : value.members()) {
            if (key.empty() || result.find(key)) return {};
            if (legacy && key == "with" && item.kind() == Json::Kind::array) {
                std::vector<Tag> parts;
                for (const auto& part : item.items()) {
                    auto child = part.kind() == Json::Kind::number ? std::optional(protocol::text_numbers::smallest(part.as_number()))
                                                                   : json_value(part, left, legacy, depth + 2);
                    if (!child) return {};
                    parts.push_back(std::move(*child));
                }
                result.set(key, protocol::text_numbers::arguments(std::move(parts)));
                continue;
            }
            auto child = json_value(item, left, legacy, depth + 1);
            if (!child) return {};
            // The id of an entity in an event is saved as four numbers.
            if (legacy && key == "id" && item.kind() == Json::Kind::array && item.items().size() == 4) {
                std::vector<std::int32_t> words;
                for (const auto& word : item.items())
                    if (const auto n = word.kind() == Json::Kind::number ? word.as_number() : .5; n == std::trunc(n) && std::abs(n) <= 2147483648.)
                        words.push_back(static_cast<std::int32_t>(std::min(n, 2147483647.)));
                if (words.size() == 4) child = Tag::int_array(std::move(words));
            }
            result.set(key, std::move(*child));
        }
        return result;
    }
    case Json::Kind::null: return {};
    }
    return {};
}

std::optional<Tag> legacy_line(const Tag& value, std::size_t& left) {
    if (value.type() != TagType::string || !left) return {};
    const std::string_view raw(value.text());
    if (auto parsed = Json::parse(raw)) return json_value(*parsed, left, true);
    const auto first = raw.find_first_not_of(" \t\n\r");
    if (first == raw.npos) return {};
    const auto word = raw.substr(first, raw.find_last_not_of(" \t\n\r") - first + 1);
    // A lone unquoted word is also accepted in the old command form.
    if (word.find_first_of(" \t\n\r{}[]:,=\"'\\/#;") != word.npos) return {};
    --left;
    return Tag::string(std::string(word));
}

std::optional<Tag> normalized(const Tag& value, bool legacy, int depth = 0) {
    if (depth > 16) return {};
    if (value.type() == TagType::string) {
        if (nbt::to_modified_utf8(value.text()).size() > 65535) return {};
        return value;
    }
    if (value.type() == TagType::list) {
        if (value.items().empty()) return {};
        auto head = normalized(nbt::list_element(value.items().front()), legacy, depth + 1);
        if (!head || value.items().size() == 1) return head;
        if (head->type() == TagType::string) {
            auto text = Tag::compound();
            text.set("text", std::move(*head));
            head = std::move(text);
        }
        std::vector<Tag> extra;
        if (const auto* parts = head->find("extra"))
            for (const auto& part : parts->items()) extra.push_back(nbt::list_element(part));
        for (std::size_t i = 1; i < value.items().size(); ++i) {
            auto next = normalized(nbt::list_element(value.items()[i]), legacy, depth + 1);
            if (!next) return {};
            extra.push_back(std::move(*next));
        }
        head->set("extra", nbt::list_elements(std::move(extra)));
        return head;
    }
    if (value.type() != TagType::compound ||
        bool(value.find("text")) + bool(value.find("translate")) + bool(value.find("keybind")) != 1) return {};
    auto result = Tag::compound();
    for (std::size_t i = 0; i < value.keys().size(); ++i) {
        const auto& key = value.keys()[i];
        const auto& part = value.items()[i];
        if (key == "text" || key == "translate" || key == "keybind" || key == "insertion" ||
            key == "font" || (key == "fallback" && value.find("translate"))) {
            if (part.type() != TagType::string || nbt::to_modified_utf8(part.text()).size() > 65535) return {};
            if (key == "font") {
                const auto font = part.text().contains(':') ? part.text() : "minecraft:" + part.text();
                if (part.text().empty() || font.starts_with(':') || !valid_identifier(font)) return {};
                result.set(key, Tag::string(font));
            } else result.set(key, part);
        } else if (key == "color") {
            auto name = color(part.text());
            if (!name) return {};
            result.set(key, Tag::string(std::move(*name)));
        } else if (key == "bold" || key == "italic" || key == "underlined" ||
                   key == "strikethrough" || key == "obfuscated") {
            if (part.type() != TagType::byte_ && (legacy || (part.type() != TagType::int_ &&
                part.type() != TagType::short_ && part.type() != TagType::long_))) return {};
            result.set(key, Tag::boolean(static_cast<std::uint8_t>(part.integer()) != 0));
        } else if (key == "extra" || (key == "with" && value.find("translate"))) {
            if (part.type() != TagType::list || part.items().empty()) return {};
            std::vector<Tag> children;
            for (const auto& item : part.items()) {
                auto child = normalized(nbt::list_element(item), legacy, depth + 1);
                if (!child) return {};
                children.push_back(std::move(*child));
            }
            result.set(key, nbt::list_elements(std::move(children)));
        } else if (key == "hoverEvent" || key == "clickEvent" || key == "hover_event" || key == "click_event" ||
                   key == "shadow_color" || key == "type" || key == "selector" || key == "score" || key == "nbt") {
            return {};
        }
    }
    if (result.keys().size() == 1 && result.find("text")) return *result.find("text");
    return result;
}
} // namespace

std::optional<Tag> pack_text(const auth::Json& source, std::int32_t protocol) {
    std::size_t budget = 4096;
    const auto raw = json_value(source, budget, protocol == 769);
    if (!raw) return {};
    if (auto text = normalized(*raw, false)) return text;
    // Rich components outside item-name syntax can still carry translation
    // arguments, events and nested formatting on an advancement.
    const auto* codec = ComponentCodec::for_protocol(protocol);
    if (!codec || raw->type() != TagType::compound) return {};
    return admit_text(*raw, *codec, {});
}

Tag display_text(const auth::Json& source, std::int32_t protocol) {
    return pack_text(source, protocol).value_or(Tag::string(""));
}

// The text codec writes content before formatting. This affects /data
// when several field names occupy the same storage-order bucket.
Tag text_fields(const Tag& tag) {
    if (tag.type() == TagType::list) {
        auto lines = Tag::list(tag.element());
        for (const auto& item : tag.items()) lines.push(text_fields(item));
        return lines;
    }
    if (tag.type() != TagType::compound) return tag;
    auto fields = Tag::compound();
    for (auto name : {"text", "translate", "keybind", "fallback", "with", "extra", "color", "strikethrough",
                      "bold", "obfuscated", "italic", "underlined", "insertion", "font"})
        if (const auto* value = tag.find(name)) fields.set(name, text_fields(*value));
    for (std::size_t i = 0; i < tag.items().size(); ++i)
        if (!fields.find(tag.keys()[i])) fields.set(tag.keys()[i], text_fields(tag.items()[i]));
    return storage_order(fields, false, false);
}

std::optional<Bytes> text_value(const ComponentCodec& codec, std::uint16_t type, const Tag& value,
                                const ComponentContext& context, bool structured) {
    // The tables of packs carry no reader for selectors, events and scores.
    if (!context.admit) return text_value(codec, type, value, admission_context(codec, context), structured);
    const bool legacy = codec.protocol() == 769 && !structured;
    const bool lore = codec.type_name(type) == "lore";
    if (lore && (value.type() != TagType::list || value.items().size() > 256)) return {};
    const auto lines = lore ? std::span{value.items()} : std::span{&value, 1};
    Writer out;
    if (lore) out.varint(static_cast<std::int32_t>(lines.size()));
    std::size_t left = 1024;
    for (const auto& line : lines) {
        const auto& part = lore ? nbt::list_element(line) : line;
        const auto raw = legacy ? legacy_line(part, left) : std::optional{part};
        if (!raw) return {};
        auto tag = normalized(*raw, legacy);
        // Events, selectors, scores and data are kept as they are written.
        if (!tag) tag = admit_text(*raw, codec, context);
        if (!tag) return {};
        nbt::write_network(out, *tag);
        if (out.bytes().size() > 32767) return {};
    }
    auto bytes = codec.canonical_value(type, out.bytes(), context);
    if (!bytes) return {};
    const auto saved = codec.to_save(type, *bytes, context);
    if (!saved) return {};
    // 1.21.4 saves text as JSON, which turns an array into a list.
    if (structured && codec.protocol() == 769) return text_value(codec, type, *saved, context, false);
    if (codec.from_save(type, *saved, context) != *bytes) return {};
    return std::move(*bytes);
}

} // namespace circuit::server::item_metadata

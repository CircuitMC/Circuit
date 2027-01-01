// SPDX-License-Identifier: AGPL-3.0-only
#include "text_admission.hpp"
#include "block_predicate_components.hpp"
#include "dialog.hpp"
#include "entity_selector.hpp"
#include "item_argument.hpp"
#include <circuit/gameplay/maps.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/nbt_list.hpp>
#include <circuit/protocol/nbt_text.hpp>
#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <charconv>
#include <cmath>
#include <string>

namespace circuit::server {
namespace {
using protocol::ComponentCodec;
using protocol::ComponentContext;
using protocol::ContentTables;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

bool number(const Tag* tag) {
    if (!tag) return false;
    switch (tag->type()) {
    case TagType::byte_: case TagType::short_: case TagType::int_: case TagType::long_:
    case TagType::float_: case TagType::double_: return true;
    default: return false;
    }
}
double real(const Tag& tag) {
    return tag.type() == TagType::float_ || tag.type() == TagType::double_ ? tag.real() : static_cast<double>(tag.integer());
}
const std::string* text_of(const Tag* tag) { return tag && tag->type() == TagType::string ? &tag->text() : nullptr; }
bool hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

// The namespace and the path may both be empty: "" names "minecraft:".
bool identifier(std::string_view text) {
    const auto colon = text.find(':');
    const auto path = colon == text.npos ? text : text.substr(colon + 1);
    const auto space = colon == text.npos ? std::string_view{} : text.substr(0, colon);
    const auto name = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'; };
    return std::ranges::all_of(space, name) && std::ranges::all_of(path, [&](char c) { return name(c) || c == '/'; });
}

// Five groups of hexadecimal digits, each at most as long as in the full form.
bool uuid_text(std::string_view text) {
    constexpr std::size_t widths[]{8, 4, 4, 4, 12};
    for (std::size_t i = 0; i < std::size(widths); ++i) {
        const auto dash = i + 1 < std::size(widths) ? text.find('-') : text.size();
        if (dash == text.npos || !dash || dash > widths[i] || !std::ranges::all_of(text.substr(0, dash), hex)) return false;
        text.remove_prefix(std::min(text.size(), dash + 1));
    }
    return text.empty();
}
bool uuid(const Tag* tag) {
    if (const auto* text = text_of(tag)) return uuid_text(*text);
    if (!tag) return false;
    if (tag->type() == TagType::int_array) return tag->array().size() == 4;
    return tag->type() == TagType::list && tag->items().size() == 4 &&
           std::ranges::all_of(tag->items(), [](const Tag& item) { return number(&item); });
}

bool color(const std::string& text) {
    constexpr std::string_view names[]{"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple",
                                       "gold", "gray", "dark_gray", "blue", "green", "aqua", "red", "light_purple",
                                       "yellow", "white"};
    if (std::ranges::contains(names, text)) return true;
    std::string_view digits(text);
    if (!digits.starts_with('#')) return false;
    digits.remove_prefix(1);
    const bool negative = digits.starts_with('-');
    if (negative || digits.starts_with('+')) digits.remove_prefix(1);
    std::uint32_t value{};
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value, 16);
    return !digits.empty() && error == std::errc{} && end == digits.data() + digits.size() && value <= (negative ? 0 : 0xFFFFFF);
}

// The link syntax of RFC 2396 with the two schemes that a client opens.
// Letters outside ASCII are kept as they are.
bool link(std::string_view text) {
    const auto colon = text.find(':');
    if (colon == text.npos) return false;
    std::string scheme(text.substr(0, colon));
    for (auto& c : scheme) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (scheme != "http" && scheme != "https") return false;
    text.remove_prefix(colon + 1);
    const auto characters = [](std::string_view part, bool brackets) {
        for (std::size_t i = 0; i < part.size(); ++i) {
            const auto c = static_cast<unsigned char>(part[i]);
            if (c == '%') {
                if (i + 2 >= part.size() || !hex(part[i + 1]) || !hex(part[i + 2])) return false;
                i += 2;
            } else if (c == 0xC2 && i + 1 < part.size() && static_cast<unsigned char>(part[i + 1]) <= 0xA0) {
                return false; // controls and the no-break space
            } else if (c == 0xE1 || c == 0xE2 || c == 0xE3) {
                // Spaces and separators: U+1680, U+2000 to U+200A, U+2028, U+2029, U+202F, U+205F and U+3000.
                const auto rest = part.substr(i, 3);
                if (rest == "\xE1\x9A\x80" || rest == "\xE2\x81\x9F" || rest == "\xE3\x80\x80" ||
                    (rest.starts_with("\xE2\x80") && rest.size() == 3 &&
                     (static_cast<unsigned char>(rest[2]) <= 0x8A || rest[2] == '\xA8' || rest[2] == '\xA9' || rest[2] == '\xAF')))
                    return false;
            } else if (c < 0x80) {
                constexpr std::string_view marks = "_-!.~'()*,;:$&+=@/?";
                const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
                if (!letter && !marks.contains(static_cast<char>(c)) && !(brackets && (c == '[' || c == ']'))) return false;
            }
        }
        return true;
    };
    if (const auto hash = text.find('#'); hash != text.npos) {
        if (!characters(text.substr(hash + 1), true)) return false;
        text = text.substr(0, hash);
    }
    if (text.empty()) return false;
    if (text.front() != '/') return characters(text, true); // opaque
    std::string_view query;
    if (const auto mark = text.find('?'); mark != text.npos) {
        query = text.substr(mark + 1);
        text = text.substr(0, mark);
    }
    if (text.starts_with("//")) {
        text.remove_prefix(2);
        auto host = text.substr(0, text.find('/'));
        text.remove_prefix(host.size());
        if (host.empty() && text.empty()) return false;
        const auto open = host.find('[');
        if (open != host.npos) {
            const auto close = host.find(']', open);
            if (close == host.npos) return false;
            std::array<unsigned char, 16> address{};
            if (::inet_pton(AF_INET6, std::string(host.substr(open + 1, close - open - 1)).c_str(), address.data()) != 1) return false;
            const auto port = host.substr(close + 1);
            if (!characters(host.substr(0, open), false) || (!port.empty() && port.front() != ':') ||
                port.find_first_not_of("0123456789", 1) != port.npos) return false;
        } else if (!characters(host, false)) return false;
    }
    return characters(text, false) && characters(query, true);
}

// Characters that a client cannot type into its chat field.
bool typed(std::string_view text) {
    return !text.contains("\xC2\xA7") && std::ranges::none_of(text, [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return u < 0x20 || u == 0x7F;
    });
}

class Check {
public:
    Check(const ComponentCodec& codec, const ComponentContext& context)
        : codec_(codec), context_(context), tables_(ContentTables::for_protocol(codec.protocol())),
          modern_(codec.protocol() >= 770) {}

    std::optional<Tag> text(const Tag& tag, int depth = 0) const {
        if (depth > 512) return {};
        if (tag.type() == TagType::string) return tag;
        if (tag.type() == TagType::list) return parts(tag, depth);
        if (tag.type() != TagType::compound) return {};
        auto out = tag;
        if (!content(tag, out, depth) || !style(tag, out, depth)) return {};
        if (const auto* extra = tag.find("extra")) {
            auto list = parts(*extra, depth);
            if (!list) return {};
            out.set("extra", std::move(*list));
        }
        return out;
    }

    // Components in their save form, as an event names them. Empty when they
    // are wrong or cannot be verified, which `wrong` tells apart.
    bool components(const Tag& map, bool& wrong) const {
        if (map.type() != TagType::compound) return !(wrong = true);
        for (std::size_t i = 0; i < map.keys().size(); ++i) {
            std::string_view key = map.keys()[i];
            const bool removed = key.starts_with('!');
            if (removed) key.remove_prefix(1);
            const auto type = codec_.type_id(key);
            if (!type) return !(wrong = true);
            const auto& value = map.items()[i];
            if (removed) {
                if (value.type() != TagType::compound) return !(wrong = true);
                continue;
            }
            if (*type == damage_) {
                // The codec keeps this counter apart from the others.
                if (!number(&value) || value.integer() < 0) return !(wrong = true);
                continue;
            }
            const auto bytes = codec_.from_save(*type, value, context_);
            // Unlike an unsupported component, a malformed item name
            // invalidates the enclosing hover event and the stack.
            if (!bytes && codec_.type_name(*type) == "custom_name") return !(wrong = true);
            if (!bytes || codec_.canonical_value(*type, *bytes, context_) != *bytes) return false;
        }
        return true;
    }
    bool item(const std::string* name) const {
        if (!name || !tables_) return false;
        const auto id = tables_->item_id(name->contains(':') ? *name : "minecraft:" + *name);
        return id && *id > 0;
    }

private:
    const ComponentCodec& codec_;
    const ComponentContext& context_;
    const ContentTables* tables_;
    std::optional<std::uint16_t> damage_{codec_.type_id("damage")};
    bool modern_;

    std::optional<Tag> parts(const Tag& list, int depth) const {
        if (list.type() != TagType::list || list.items().empty()) return {};
        std::vector<Tag> out;
        out.reserve(list.items().size());
        for (const auto& item : list.items()) {
            auto part = text(protocol::nbt::list_element(item), depth + 2);
            if (!part) return {};
            out.push_back(std::move(*part));
        }
        return protocol::nbt::list_elements(std::move(out));
    }

    // The first kind whose fields are complete decides, unless "type" names one.
    bool content(const Tag& tag, Tag& out, int depth) const {
        const auto* type = tag.find("type");
        if (type && type->type() != TagType::string) return false;
        const auto tried = [&](std::string_view name) { return !type || type->text() == name; };
        if (tried("text") && text_of(tag.find("text"))) return true;
        if (tried("translatable") && translate(tag, out, depth)) return true;
        if (tried("keybind") && text_of(tag.find("keybind"))) return true;
        if (tried("score"))
            if (const auto* score = tag.find("score"); score && score->type() == TagType::compound &&
                text_of(score->find("name")) && text_of(score->find("objective"))) return true;
        if (tried("selector") && selector(tag, out, depth)) return true;
        return tried("nbt") && nbt(tag);
    }
    bool translate(const Tag& tag, Tag& out, int depth) const {
        if (!text_of(tag.find("translate"))) return false;
        const auto* with = tag.find("with");
        if (!with || with->type() == TagType::int_array || with->type() == TagType::byte_array ||
            with->type() == TagType::long_array) return true;
        if (with->type() != TagType::list) return false;
        std::vector<Tag> arguments;
        for (const auto& item : with->items()) {
            const auto& value = protocol::nbt::list_element(item);
            auto part = number(&value) ? std::optional(value) : text(value, depth + 2);
            if (!part) return false;
            arguments.push_back(std::move(*part));
        }
        if (!arguments.empty()) out.set("with", protocol::nbt::list_elements(std::move(arguments)));
        return true;
    }
    bool selector(const Tag& tag, Tag& out, int depth) const {
        const auto* pattern = text_of(tag.find("selector"));
        if (!pattern || pattern->empty()) return false;
        if (const auto* separator = tag.find("separator"); separator && !text(*separator, depth + 1)) return false;
        const std::string_view text(*pattern);
        if (text.front() == '@') {
            if (text.size() < 2 || !std::string_view("aenprs").contains(text[1])) return false;
            if (text.size() == 2 || text[2] != '[' || text.substr(2).starts_with("[]")) return true;
            // The text reader consumes one selector, allowing trailing text.
            std::size_t end{};
            if (!tables_ || !selector::read(text, *tables_, end)) return false;
            auto shown = Tag::compound();
            for (std::size_t i = 0; i < tag.keys().size(); ++i)
                if (const auto& key = tag.keys()[i]; key != "selector" && key != "separator" && key != "type") shown.set(key, tag.items()[i]);
            shown.set("text", Tag::string(*pattern));
            out = std::move(shown);
            return true;
        }
        std::string name;
        if (text.front() == '"' || text.front() == '\'') {
            std::size_t i = 1;
            for (; i < text.size() && text[i] != text.front(); ++i) {
                if (text[i] == '\\' && (++i == text.size() || (text[i] != '\\' && text[i] != text.front()))) return false;
                name += text[i];
            }
            if (i == text.size()) return false;
        } else {
            const auto word = [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '-' || c == '.' || c == '+';
            };
            name = text.substr(0, static_cast<std::size_t>(std::ranges::find_if_not(text, word) - text.begin()));
        }
        return uuid_text(name) || (!name.empty() && protocol::utf16_units(name).value_or(17) <= 16);
    }
    static bool nbt(const Tag& tag) {
        if (!text_of(tag.find("nbt"))) return false;
        const auto* source = tag.find("source");
        if (source && source->type() != TagType::string) return false;
        const auto from = [&](std::string_view name) {
            const auto* value = (!source || source->text() == name) ? text_of(tag.find(name)) : nullptr;
            return value && (name != "storage" || identifier(*value));
        };
        return from("entity") || from("block") || from("storage");
    }

    bool style(const Tag& tag, Tag& out, int depth) const {
        if (const auto* value = tag.find("color"); value && (value->type() != TagType::string || !color(value->text()))) return false;
        for (const auto* key : {"bold", "italic", "underlined", "strikethrough", "obfuscated"})
            if (const auto* value = tag.find(key); value && !number(value)) return false;
        if (const auto* value = tag.find("insertion"); value && value->type() != TagType::string) return false;
        if (const auto* value = tag.find("font"); value && (value->type() != TagType::string || !identifier(value->text()))) return false;
        if (const auto* value = tag.find("shadow_color"); value && !number(value)) {
            const bool four = value->type() == TagType::int_array ? value->array().size() == 4 :
                value->type() == TagType::list && value->items().size() == 4 &&
                std::ranges::all_of(value->items(), [](const Tag& item) { return number(&protocol::nbt::list_element(item)); });
            if (!four) return false;
        }
        const auto event = [&](std::string key, auto&& read) {
            const auto* value = tag.find(key);
            if (!value) return true;
            if (value->type() != TagType::compound || !text_of(value->find("action"))) return false;
            auto kept = std::optional(*value);
            if (!read(*value, kept)) return false;
            if (kept) {
                out.set(key, std::move(*kept));
                return true;
            }
            auto rest = Tag::compound();
            for (std::size_t i = 0; i < out.keys().size(); ++i)
                if (out.keys()[i] != key) rest.set(out.keys()[i], out.items()[i]);
            out = std::move(rest);
            return true;
        };
        return event(modern_ ? "hover_event" : "hoverEvent", [&](const Tag& e, auto& kept) { return hover(e, kept, depth + 1); }) &&
               event(modern_ ? "click_event" : "clickEvent", [&](const Tag& e, auto& kept) { return click(e, kept); });
    }

    bool hover(const Tag& event, std::optional<Tag>& kept, int depth) const {
        const auto& action = event.find("action")->text();
        // Before 1.21.5 the value of an action is in "contents", or for text
        // also in the older "value".
        const auto* contents = event.find(modern_ ? "value" : "contents");
        if (action == "show_text") {
            std::string key = modern_ ? "value" : "contents";
            if (!modern_ && !contents) contents = event.find(key = "value");
            if (!contents) return false;
            auto shown = text(*contents, depth + 1);
            if (!shown) return false;
            kept->set(key, std::move(*shown));
            return true;
        }
        const auto* fields = modern_ ? &event : contents;
        if (action == "show_item") {
            if (!modern_ && !contents) {
                // An item in text form. Clients write the other form.
                const auto* value = text_of(event.find("value"));
                const auto stack = value ? storage_literal(*value) : std::nullopt;
                if (!stack || stack->type() != TagType::compound || !item(text_of(stack->find("id")))) return false;
                kept.reset();
                return true;
            }
            if (!modern_ && fields->type() == TagType::string) return item(&fields->text());
            if (fields->type() != TagType::compound || !item(text_of(fields->find("id")))) return false;
            const auto* extra = fields->find("components");
            if (!extra) return true;
            bool wrong{};
            if (!components(*extra, wrong)) kept.reset();
            return !wrong;
        }
        if (action != "show_entity" || !fields || fields->type() != TagType::compound) return false;
        const auto* type = text_of(fields->find(modern_ ? "id" : "type"));
        if (!type || !tables_ || !tables_->entity_type(type->contains(':') ? *type : "minecraft:" + *type) ||
            !uuid(fields->find(modern_ ? "uuid" : "id"))) return false;
        if (const auto* name = fields->find("name")) {
            auto shown = text(*name, depth + 1);
            if (!shown) return !modern_; // ignored by the older release
            if (modern_) kept->set("name", std::move(*shown));
            else {
                auto inner = *fields;
                inner.set("name", std::move(*shown));
                kept->set("contents", std::move(inner));
            }
        }
        return true;
    }

    bool click(const Tag& event, std::optional<Tag>& kept) const {
        const auto& action = event.find("action")->text();
        if (!modern_) {
            constexpr std::string_view actions[]{"open_url", "run_command", "suggest_command", "change_page", "copy_to_clipboard"};
            return std::ranges::contains(actions, action) && text_of(event.find("value"));
        }
        const auto field = [&](std::string_view key) { return text_of(event.find(key)); };
        if (action == "open_url") {
            const auto* url = field("url");
            return url && link(*url);
        }
        if (action == "run_command" || action == "suggest_command") {
            const auto* command = field("command");
            return command && typed(*command);
        }
        if (action == "change_page") {
            const auto* page = event.find("page");
            return number(page) && real(*page) >= 1;
        }
        if (action == "copy_to_clipboard") return field("value") != nullptr;
        if (action == "custom") {
            const auto* id = field("id");
            return id && identifier(*id);
        }
        if (action != "show_dialog") return false;
        const auto* dialog = event.find("dialog");
        if (!dialog || (dialog->type() != TagType::string && dialog->type() != TagType::compound)) return false;
        if (dialog->type() == TagType::string) {
            if (context_.synced && context_.synced("dialog")) return context_.id_of && context_.id_of("dialog", dialog->text()).has_value();
        } else {
            const auto* entries = synced_registries(codec_.protocol());
            if (!entries || !dialog::definition({*entries}, *dialog)) return false;
            // A bare notice has no embedded items, actions or other fields to check.
            const auto* type = text_of(dialog->find("type"));
            const auto* title = dialog->find("title");
            if (type && *type == "minecraft:notice" && title && title->type() == TagType::string && dialog->keys().size() == 2)
                return true;
        }
        kept.reset();
        return true;
    }
};

// NBT that is not text, by component. A release that reads one of these into
// fields refuses other content, on both sides of a connection.
bool data(std::string_view component, const Tag& tag, const Check& check, int protocol) {
    if (component == "recipes")
        return tag.type() == TagType::list && std::ranges::all_of(tag.items(), [](const Tag& id) {
            return id.type() == TagType::string && identifier(id.text());
        });
    constexpr std::string_view compounds[]{"custom_data", "intangible_projectile", "map_decorations", "debug_stick_state",
                                           "lock", "container_loot"};
    if (!std::ranges::contains(compounds, component)) return true;
    if (tag.type() != TagType::compound) return false;
    if (component == "map_decorations")
        return std::ranges::all_of(tag.items(), [](const Tag& mark) {
            if (mark.type() != TagType::compound) return false;
            const auto* type = text_of(mark.find("type"));
            return type && gameplay::decoration_type(*type) && number(mark.find("x")) && number(mark.find("z")) && number(mark.find("rotation"));
        });
    if (component == "debug_stick_state") {
        const auto* tables = ContentTables::for_protocol(protocol);
        for (std::size_t i = 0; i < tag.keys().size(); ++i) {
            const auto& key = tag.keys()[i];
            const auto state = tables ? tables->default_state(key.contains(':') ? key : "minecraft:" + key) : std::nullopt;
            const auto notation = state ? tables->notation(*state) : std::nullopt;
            const auto parsed = notation ? protocol::parse_notation(*notation) : std::nullopt;
            const auto* property = text_of(&tag.items()[i]);
            if (!parsed || !property || std::ranges::none_of(parsed->second, [&](const auto& p) { return p.first == *property; })) return false;
        }
        return true;
    }
    if (component == "container_loot") {
        const auto* table = text_of(tag.find("loot_table"));
        const auto* seed = tag.find("seed");
        return table && identifier(*table) && (!seed || number(seed));
    }
    if (component == "lock") {
        const auto name = [&](const Tag& value) {
            const auto* id = text_of(&value);
            return id && check.item(id);
        };
        if (const auto* items = tag.find("items")) {
            const auto* one = text_of(items);
            if (!(one && one->starts_with('#') && identifier(std::string_view(*one).substr(1))) && !name(*items) &&
                !(items->type() == TagType::list && std::ranges::all_of(items->items(), name))) return false;
        }
        if (const auto* count = tag.find("count"); count && !number(count)) {
            if (count->type() != TagType::compound) return false;
            for (const auto* key : {"min", "max"}) if (const auto* bound = count->find(key); bound && !number(bound)) return false;
        }
        bool wrong{};
        if (const auto* values = tag.find("components"); values && !check.components(*values, wrong)) return false;
        if (const auto* predicates = tag.find("predicates")) {
            if (predicates->type() != TagType::compound) return false;
            if (predicates->keys().empty()) return true;
            if (predicates->keys().size() != 1) return false;
            const auto& key = predicates->keys().front();
            return (key == "damage" || key == "minecraft:damage") &&
                   valid_damage_match(predicates->items().front(), PredicateForm::saved);
        }
    }
    return true;
}

std::optional<Tag> admit(const ComponentCodec& codec, const ComponentContext& context, std::string_view component, const Tag& tag) {
    if (component.empty()) return admit_text(tag, codec, context);
    if (component == "custom_data" && tag.type() == TagType::string) {
        auto parsed = storage_literal(tag.text(), codec.protocol() == 772);
        if (!parsed || parsed->type() != TagType::compound || !protocol::nbt::encodable(*parsed)) return {};
        return parsed;
    }
    return data(component, tag, Check(codec, context), codec.protocol()) ? std::optional(tag) : std::nullopt;
}
} // namespace

std::optional<Tag> admit_text(const Tag& text, const ComponentCodec& codec, const ComponentContext& context) {
    auto kept = Check(codec, context).text(text);
    if (!kept || !protocol::nbt::encodable(*kept)) return {};
    return kept;
}

ComponentContext admission_context(const ComponentCodec& codec, ComponentContext context) {
    // The events in a text can name items, whose components are checked the same way.
    auto inner = context;
    inner.admit = [&codec, context](std::string_view component, const Tag& tag) -> std::optional<Tag> {
        return admit(codec, context, component, tag);
    };
    context.admit = [&codec, inner = std::move(inner)](std::string_view component, const Tag& tag) -> std::optional<Tag> {
        return admit(codec, inner, component, tag);
    };
    return context;
}
} // namespace circuit::server

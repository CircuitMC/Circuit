// SPDX-License-Identifier: AGPL-3.0-only
#include "text_component.hpp"
#include "entity_selector.hpp"
#include "nbt_path.hpp"
#include "predicate_snbt.hpp"
#include "item_argument.hpp"
#include "wire.hpp"
#include <circuit/contracts/command_storage.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/nbt_list.hpp>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <iterator>
#include <utility>

namespace circuit::server::text {
namespace {
bool bare_word(std::string_view text) {
    constexpr std::string_view letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_";
    return !text.empty() && letters.contains(text.front()) && text.find_first_not_of(letters) == text.npos &&
           text != "true" && text != "false" && text != "null";
}

using auth::Json;
using protocol::nbt::TagType;
constexpr int max_depth = 16;

std::optional<std::string> color(const std::string& name) {
    constexpr std::string_view names[]{"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple",
                                       "gold", "gray", "dark_gray", "blue", "green", "aqua", "red", "light_purple",
                                       "yellow", "white"};
    if (std::ranges::contains(names, name)) return name;
    std::uint32_t value{};
    const auto* end = name.data() + name.size();
    if (name.size() < 2 || name.size() > 7 || name[0] != '#') return {};
    const auto [last, error] = std::from_chars(name.data() + 1, end, value, 16);
    if (error != std::errc{} || last != end) return {};
    return std::format("#{:06X}", value);
}

// The members of a compound without the empty wrappers of mixed lists.
const Tag& element(const Tag& tag) {
    const auto* inner = tag.type() == TagType::compound && tag.keys().size() == 1 ? tag.find("") : nullptr;
    return inner ? *inner : tag;
}

Tag as_compound(Tag tag) {
    if (tag.type() == TagType::compound) return tag;
    auto result = Tag::compound();
    result.set("text", std::move(tag));
    return result;
}
Tag simplest(Tag tag) {
    if (tag.type() == TagType::compound && tag.keys().size() == 1)
        if (const auto* text = tag.find("text")) return Tag::string(text->text());
    return tag;
}

void append(Tag& tag, std::vector<Tag> more) {
    if (more.empty()) return;
    std::vector<Tag> parts;
    if (const auto* extra = tag.find("extra"))
        for (const auto& part : extra->items()) parts.push_back(element(part));
    std::ranges::move(more, std::back_inserter(parts));
    tag.set("extra", protocol::nbt::list_elements(std::move(parts)));
}

struct Reader {
    const protocol::ContentTables& tables;
    Fault* why{};
    bool partial{}; // leaves out a colour that is not one
    [[nodiscard]] bool modern() const { return tables.protocol() == 772; }

    // A number or a truth value as the argument of a translation. The JSON
    // of 1.21.4 takes the smallest type that holds it.
    std::optional<Tag> argument(const Json& value) const {
        if (value.kind() == Json::Kind::boolean) return Tag::boolean(value.as_bool());
        if (value.kind() != Json::Kind::number) return {};
        const auto n = value.as_number();
        if (n != std::trunc(n) || std::abs(n) > 9e15) {
            if (!modern() && static_cast<double>(static_cast<float>(n)) == n) return Tag::float_(static_cast<float>(n));
            return Tag::double_(n);
        }
        const auto whole = static_cast<std::int64_t>(n);
        if (!modern() && whole == static_cast<std::int8_t>(whole)) return Tag::byte(static_cast<std::int8_t>(whole));
        if (!modern() && whole == static_cast<std::int16_t>(whole)) return Tag::short_(static_cast<std::int16_t>(whole));
        return whole == static_cast<std::int32_t>(whole) ? Tag::int_(static_cast<std::int32_t>(whole)) : Tag::long_(whole);
    }

    // 1.21.4 sends a list of whole numbers of one type as an array.
    Tag arguments(std::vector<Tag> parts) const {
        const auto all = [&](TagType type) { return !modern() && std::ranges::all_of(parts, [&](const Tag& part) { return part.type() == type; }); };
        const auto numbers = [&]<class T>(T) {
            std::vector<T> out;
            for (const auto& part : parts) out.push_back(static_cast<T>(part.integer()));
            return out;
        };
        if (all(TagType::byte_)) return Tag::byte_array(numbers(std::int8_t{}));
        if (all(TagType::int_)) return Tag::int_array(numbers(std::int32_t{}));
        if (all(TagType::long_)) return Tag::long_array(numbers(std::int64_t{}));
        return protocol::nbt::list_elements(std::move(parts));
    }

    std::optional<std::vector<Tag>> list(const Json* value, int depth, bool arguments = false) const {
        std::vector<Tag> parts;
        if (!value) return parts;
        if (value->kind() != Json::Kind::array) return {};
        for (const auto& item : value->items()) {
            const bool value = item.kind() == Json::Kind::number || item.kind() == Json::Kind::boolean;
            auto part = arguments && value ? argument(item) : component(item, depth + 1);
            if (!part) return {};
            parts.push_back(std::move(*part));
        }
        return parts;
    }

    // Records the first fault, in the words of the official servers.
    bool fault(std::string text) const {
        if (why && why->style.empty()) why->style = std::move(text);
        return false;
    }
    bool no_text(const Json& value) const { return fault(modern() ? "Not a string" : "Not a string: " + shown(value)); }
    bool no_list(const Json& value) const { return fault((modern() ? "Not a list: " : "Not a json array: ") + shown(value)); }
    std::string missing(std::string_view key, const Json& value) const { return std::format("No key {} in MapLike[{}]", key, shown(value)); }
    // A value as the messages quote it: JSON on 1.21.4, SNBT on 1.21.8.
    std::string shown(const Json& value) const {
        switch (value.kind()) {
        case Json::Kind::null: return "null";
        case Json::Kind::boolean: return modern() ? value.as_bool() ? "1b" : "0b" : value.as_bool() ? "true" : "false";
        case Json::Kind::number: {
            const auto n = value.as_number();
            const bool whole = n == std::trunc(n);
            return whole ? std::format("{:.0f}", n) : std::format("{}{}", n, modern() ? "d" : "");
        }
        case Json::Kind::string: return quoted(value.as_string());
        case Json::Kind::array: {
            std::string out = "[";
            for (const auto& item : value.items()) out += (out.size() > 1 ? "," : "") + shown(item);
            return out + ']';
        }
        case Json::Kind::object: break;
        }
        std::vector<const std::pair<std::string, Json>*> members;
        for (const auto& member : value.members()) members.push_back(&member);
        if (modern()) std::ranges::sort(members, {}, [](const auto* member) -> const std::string& { return member->first; });
        std::string out = "{";
        for (const auto* member : members) {
            if (out.size() > 1) out += ',';
            const bool bare = modern() && !member->first.empty() && std::ranges::all_of(member->first, [](unsigned char c) {
                return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '.' || c == '_' || c == '-' || c == '+';
            });
            out += (bare ? member->first : quoted(member->first)) + ':' + shown(member->second);
        }
        return out + '}';
    }
    static std::string quoted(std::string_view text) {
        std::string out = "\"";
        for (const char c : text) {
            if (c == '"' || c == '\\') out += '\\';
            if (c == '\n') out += "\\n";
            else out += c;
        }
        return out + '"';
    }

    // JSON of a command as a tag: whole numbers are ints.
    static std::optional<Tag> plain(const Json& value, int depth = 0) {
        if (depth > max_depth) return {};
        switch (value.kind()) {
        case Json::Kind::null: return {};
        case Json::Kind::boolean: return Tag::boolean(value.as_bool());
        case Json::Kind::number: {
            const auto n = value.as_number();
            return n == std::trunc(n) && std::abs(n) <= INT32_MAX ? Tag::int_(static_cast<std::int32_t>(n)) : Tag::double_(n);
        }
        case Json::Kind::string: return Tag::string(value.as_string());
        case Json::Kind::array: {
            std::vector<Tag> items;
            for (const auto& item : value.items()) {
                auto tag = plain(item, depth + 1);
                if (!tag) return {};
                items.push_back(std::move(*tag));
            }
            return protocol::nbt::list_elements(std::move(items));
        }
        case Json::Kind::object: break;
        }
        auto out = Tag::compound();
        for (const auto& [key, member] : value.members()) {
            auto tag = plain(member, depth + 1);
            if (!tag) return {};
            out.set(key, std::move(*tag));
        }
        return out;
    }
    static std::string full(std::string_view name) { return name.contains(':') ? std::string(name) : "minecraft:" + std::string(name); }

    // The stack of a hover event: its fields go into `out`.
    bool stack(const Tag& item, Tag& out) const {
        const auto* id = item.find("id");
        if (!id || id->type() != TagType::string) return false;
        const auto name = full(id->text());
        if (!tables.item_id(name).value_or(0))
            return fault("Unknown registry key in ResourceKey[minecraft:root / minecraft:item]: " + name);
        const auto* count = item.find("count");
        const auto n = count ? count->integer() : 1;
        out.set("id", Tag::string(name));
        out.set("count", Tag::int_(n >= 1 && n <= 99 ? static_cast<std::int32_t>(n) : 1));
        const auto* components = item.find("components");
        if (!components || components->keys().empty()) return true;
        const auto* codec = protocol::ComponentCodec::for_protocol(tables.protocol());
        if (!codec || components->type() != TagType::compound) return false;
        auto kept = Tag::compound();
        for (const auto& key : components->keys()) {
            // Values that name entries of registries cannot be checked here.
            const auto component = full(key);
            const auto type = codec->type_id(component);
            if (!type || !codec->from_save(*type, *components->find(key), {})) return false;
            kept.set(component, *components->find(key));
        }
        out.set("components", std::move(kept));
        return true;
    }
    std::optional<Tag> identity(const Json& value) const {
        std::array<std::int32_t, 4> words{};
        if (value.kind() == Json::Kind::string) {
            const auto id = selector::loose_uuid(value.as_string());
            if (!id) return {};
            words = {static_cast<std::int32_t>(id->high >> 32), static_cast<std::int32_t>(id->high),
                     static_cast<std::int32_t>(id->low >> 32), static_cast<std::int32_t>(id->low)};
        } else {
            if (value.kind() != Json::Kind::array || value.items().size() != 4) return {};
            for (std::size_t i = 0; i < 4; ++i) {
                if (value.items()[i].kind() != Json::Kind::number) return {};
                words[i] = static_cast<std::int32_t>(static_cast<std::int64_t>(value.items()[i].as_number()));
            }
        }
        return Tag::int_array({words.begin(), words.end()});
    }

    bool click(const Json& event, Tag& out) const {
        const bool now = modern();
        if (event.kind() != Json::Kind::object) return fault((now ? "Not a map: " : "Not a JSON object: ") + shown(event));
        const auto* named = event.find("action");
        if (!named && now) return fault(std::format("Input does not contain a key [action]: MapLike[{}]", shown(event)));
        if (!now && !event.find("value")) return fault(missing("value", event) + (named ? "" : "; " + missing("action", event)));
        if (!named) return fault(missing("action", event));
        if (named->kind() != Json::Kind::string) return no_text(*named);
        const auto& action = named->as_string();
        auto made = Tag::compound();
        made.set("action", Tag::string(action));
        constexpr std::string_view older[]{"open_url", "run_command", "suggest_command", "change_page", "copy_to_clipboard"};
        if (action == "open_file") return fault(now ? "Click event type not allowed: OPEN_FILE" : "Action not allowed: OPEN_FILE");
        if (!std::ranges::contains(older, action) && (!now || (action != "custom" && action != "show_dialog")))
            return fault("Unknown element name:" + action);
        const auto word = [&](const char* key) -> const std::string* {
            const auto* value = event.find(key);
            if (!value) fault(missing(key, event));
            else if (value->kind() != Json::Kind::string) no_text(*value);
            else {
                made.set(key, Tag::string(value->as_string()));
                return &value->as_string();
            }
            return nullptr;
        };
        if (!now) {
            if (!word("value")) return false;
        } else if (action == "open_url") {
            const auto* url = word("url");
            if (!url) return false;
            const auto colon = url->find(':');
            if (colon == url->npos || url->find('/') < colon) return fault(std::format("Missing protocol in URI: {0}: {0}", *url));
            auto scheme = url->substr(0, colon);
            std::ranges::transform(scheme, scheme.begin(), [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c); });
            if (scheme != "http" && scheme != "https") return fault(std::format("Unsupported protocol in URI: {0}: {0}", *url));
        } else if (action == "run_command" || action == "suggest_command") {
            const auto* command = word("command");
            if (!command) return false;
            for (std::size_t i = 0; i < command->size(); ++i) {
                const auto c = static_cast<unsigned char>((*command)[i]);
                if (c < 0x20 || c == 0x7f) return fault(std::format("Disallowed chat character: '{}'", (*command)[i]));
                if (command->compare(i, 2, "\u00a7") == 0) return fault("Disallowed chat character: '\u00a7'");
            }
        } else if (action == "change_page") {
            const auto* page = event.find("page");
            if (!page) return fault(missing("page", event));
            if (page->kind() != Json::Kind::number) return fault("Not a number");
            if (page->as_number() < 1 || page->as_number() > INT32_MAX) return fault(std::format("Value must be positive: {:.0f}", page->as_number()));
            made.set("page", Tag::int_(static_cast<std::int32_t>(page->as_number())));
        } else if (action == "copy_to_clipboard") {
            if (!word("value")) return false;
        } else if (action == "custom") {
            const auto* id = word("id");
            if (!id || !protocol::valid_identifier(full(*id))) return false;
            made.set("id", Tag::string(full(*id)));
            if (const auto* payload = event.find("payload")) {
                auto tag = plain(*payload);
                if (!tag) return false;
                made.set("payload", std::move(*tag));
            }
        } else {
            const auto* dialog = word("dialog");
            constexpr std::string_view known[]{"minecraft:server_links", "minecraft:custom_options", "minecraft:quick_actions"};
            if (!dialog) return false;
            // A dialog of a pack has no check here.
            if (!std::ranges::contains(known, full(*dialog)))
                return fault(std::format("Failed to get element ResourceKey[minecraft:dialog / {}]", full(*dialog)));
            made.set("dialog", Tag::string(full(*dialog)));
        }
        out.set(now ? "click_event" : "clickEvent", std::move(made));
        return true;
    }

    bool hover(const Json& event, Tag& out, int depth) const {
        const bool now = modern();
        // 1.21.4 tries its own form and then the one before.
        const auto twice = [&](const std::string& text) { return fault(now ? text : std::format("Failed to parse either. First: {0}; Second: {0}", text)); };
        if (event.kind() != Json::Kind::object) return twice((now ? "Not a map: " : "Not a JSON object: ") + shown(event));
        const auto* named = event.find("action");
        if (!named) return twice(std::format("Input does not contain a key [action]: MapLike[{}]", shown(event)));
        if (named->kind() != Json::Kind::string) return no_text(*named);
        const auto& action = named->as_string();
        if (action != "show_text" && action != "show_item" && action != "show_entity") return twice("Unknown element name:" + action);
        auto made = Tag::compound();
        const auto* contents = now ? nullptr : event.find("contents");
        const auto* value = event.find("value");
        if (!now && !contents && !value)
            return fault(std::format("Failed to parse either. First: {}; Second: {}", missing("contents", event), missing("value", event)));
        if (action == "show_text") {
            const auto* text = contents ? contents : value;
            if (!text) return fault(missing("value", event));
            auto form = component(*text, depth + 1);
            if (!form) return false;
            made.set(now ? "value" : "contents", std::move(*form));
        } else if (action == "show_item") {
            std::optional<Tag> item;
            if (now) item = plain(event);
            else if (contents && contents->kind() == Json::Kind::string) {
                item = Tag::compound();
                item->set("id", Tag::string(contents->as_string()));
            } else if (contents) item = plain(*contents);
            else if (value->kind() == Json::Kind::string) item = storage_literal(value->as_string(), false);
            auto body = now ? std::move(made) : Tag::compound();
            if (!item || !stack(*item, body)) return now && item && !item->find("id") ? fault(missing("id", event)) : false;
            if (now) made = std::move(body);
            else made.set("contents", std::move(body));
        } else {
            if (!now && (!contents || contents->kind() != Json::Kind::object)) return false; // the form before was not observed
            const auto& body = now ? event : *contents;
            const char* type_key = now ? "id" : "type";
            const char* id_key = now ? "uuid" : "id";
            const auto* type = body.string(type_key);
            const auto* id = body.find(id_key);
            if (!type || !id) return fault(missing(type ? id_key : type_key, body));
            const auto name = full(*type);
            if (!tables.entity_type(name)) {
                const auto unknown = "Unknown registry key in ResourceKey[minecraft:root / minecraft:entity_type]: " + name;
                return fault(now ? unknown : std::format("Failed to parse either. First: {}; Second: {}", unknown, missing("value", event)));
            }
            auto who = identity(*id);
            if (!who) return fault("Failed to parse either. First: Input is not a list of 4 ints; Second: Not a string");
            auto made_body = now ? std::move(made) : Tag::compound();
            made_body.set(type_key, Tag::string(name));
            made_body.set(id_key, std::move(*who));
            if (const auto* label = body.find("name")) {
                auto text = component(*label, depth + 1);
                if (!text) return false;
                made_body.set("name", std::move(*text));
            }
            if (now) made = std::move(made_body);
            else made.set("contents", std::move(made_body));
        }
        made.set("action", Tag::string(action));
        out.set(now ? "hover_event" : "hoverEvent", std::move(made));
        return true;
    }

    bool style(const Json& node, Tag& out, int depth) const {
        // A null is a missing member in the JSON of 1.21.4.
        const auto member = [&](const char* key) {
            const auto* value = node.find(key);
            return value && value->kind() == Json::Kind::null && !modern() ? nullptr : value;
        };
        for (const auto key : {"bold", "italic", "underlined", "strikethrough", "obfuscated"})
            if (const auto* flag = member(key)) {
                if (flag->kind() == Json::Kind::number && modern()) out.set(key, Tag::boolean(static_cast<std::int8_t>(static_cast<std::int64_t>(flag->as_number())) != 0));
                else if (flag->kind() == Json::Kind::boolean) out.set(key, Tag::boolean(flag->as_bool()));
                else return fault(modern() ? "Not a number" : "Not a boolean: " + shown(*flag));
            }
        if (const auto* value = member("color")) {
            if (value->kind() != Json::Kind::string) return no_text(*value);
            const auto& name = value->as_string();
            const auto known = color(name);
            if (!known && !partial) {
                if (!name.starts_with('#')) return fault("Invalid color name: " + name);
                const auto digits = std::string_view(name).substr(1 + name.starts_with("#-"));
                const bool number = !digits.empty() && std::ranges::all_of(digits, [](unsigned char c) { return std::isxdigit(c); });
                return fault((number ? "Color value out of range: " : "Invalid color value: ") + name);
            }
            if (known) out.set("color", Tag::string(*known));
        }
        for (const auto key : {"insertion", "font"})
            if (const auto* value = member(key)) {
                if (value->kind() != Json::Kind::string) return no_text(*value);
                auto text = value->as_string();
                if (key[0] == 'f') {
                    text = full(text);
                    if (!protocol::valid_identifier(text))
                        return fault(std::format("Not a valid resource location: {} Non [a-z0-9/._-] character in path of location: {}", value->as_string(), text));
                }
                out.set(key, Tag::string(std::move(text)));
            }
        if (const auto* value = member("shadow_color")) {
            const auto either = [&](const std::string& second) {
                return fault(std::format("Failed to parse either. First: {}; Second: {}", modern() ? "Not a number" : "Not a number: " + shown(*value), second));
            };
            if (value->kind() == Json::Kind::number) {
                if (!(std::abs(value->as_number()) < 9e18)) return false;
                out.set("shadow_color", Tag::int_(static_cast<std::int32_t>(static_cast<std::int64_t>(value->as_number()))));
            } else if (value->kind() != Json::Kind::array) return either((modern() ? "Not a list: " : "Not a json array: ") + shown(*value));
            else if (value->items().size() != 4) return either("Input is not a list of 4 elements");
            else {
                // Red, green, blue and how opaque it is.
                std::uint32_t parts[4]{};
                for (std::size_t i = 0; i < 4; ++i) {
                    if (value->items()[i].kind() != Json::Kind::number) return false;
                    parts[i] = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::clamp(value->items()[i].as_number(), 0.0, 1.0) * 255)) & 255;
                }
                out.set("shadow_color", Tag::int_(static_cast<std::int32_t>(parts[3] << 24 | parts[0] << 16 | parts[1] << 8 | parts[2])));
            }
        }
        const auto* clicked = member(modern() ? "click_event" : "clickEvent");
        if (clicked && !click(*clicked, out)) return false;
        const auto* over = member(modern() ? "hover_event" : "hoverEvent");
        return !over || hover(*over, out, depth);
    }

    std::optional<Tag> component(const Json& node, int depth) const {
        if (depth > max_depth) return {};
        if (node.kind() == Json::Kind::string) return Tag::string(node.as_string());
        if (node.kind() == Json::Kind::array) {
            auto parts = list(&node, depth);
            if (!parts || parts->empty()) return {};
            auto head = as_compound(std::move(parts->front()));
            parts->erase(parts->begin());
            append(head, std::move(*parts));
            return simplest(std::move(head));
        }
        if (node.kind() != Json::Kind::object) return {};
        for (const auto& [key, value] : node.members())
            if (node.find(key) != &value) return {};
        // An explicit type selects the content. Otherwise the first field
        // present does, in this order.
        std::string kind;
        if (const auto* named = node.find("type")) {
            if (named->kind() != Json::Kind::string) return {};
            kind = named->as_string();
            constexpr std::pair<std::string_view, std::string_view> kinds[]{
                {"text", "text"}, {"translatable", "translate"}, {"keybind", "keybind"}, {"score", "score"}, {"selector", "selector"}, {"nbt", "nbt"}};
            const auto it = std::ranges::find(kinds, std::string_view(kind), &std::pair<std::string_view, std::string_view>::first);
            if (why && depth == 0) {
                if (it == std::end(kinds)) why->content = "Unknown element name:" + kind;
                else if (!node.find(it->second)) why->content = missing(it->second, node);
            }
        } else {
            constexpr std::pair<std::string_view, std::string_view> kinds[]{
                {"text", "text"}, {"translate", "translatable"}, {"keybind", "keybind"},
                {"score", "score"}, {"selector", "selector"}, {"nbt", "nbt"}};
            for (const auto& [field, name] : kinds)
                if (node.find(field)) {
                    kind = name;
                    break;
                }
        }
        auto out = Tag::compound();
        const auto copy = [&](const char* key) {
            const auto* value = node.string(key);
            if (value) out.set(key, Tag::string(*value));
            return value;
        };
        const auto separator = [&] {
            const auto* value = node.find("separator");
            auto part = value ? component(*value, depth + 1) : std::nullopt;
            if (part) out.set("separator", std::move(*part));
            return !value || part;
        };
        if (kind == "text" || kind == "keybind") {
            if (!copy(kind.c_str())) return {};
        } else if (kind == "translatable") {
            if (!copy("translate") || (node.find("fallback") && !copy("fallback"))) return {};
            if (const auto* with = node.find("with")) {
                auto parts = list(with, depth, true);
                if (!parts) return {};
                if (!parts->empty()) out.set("with", arguments(std::move(*parts)));
            }
        } else if (kind == "selector") {
            const auto* token = copy("selector");
            if (!token || selector::check(*token, tables, true) || !separator()) return {};
        } else if (kind == "score") {
            const auto* score = node.find("score");
            const auto* holder = score ? score->string("name") : nullptr;
            const auto* objective = score ? score->string("objective") : nullptr;
            if (!holder || !objective || (holder->starts_with('@') && selector::check(*holder, tables, true))) return {};
            auto target = Tag::compound();
            target.set("name", Tag::string(*holder));
            target.set("objective", Tag::string(*objective));
            out.set("score", std::move(target));
        } else if (kind == "nbt") {
            const auto* path = copy("nbt");
            if (!path) return {};
            const auto steps = nbt_path::parse(*path);
            if (!steps || steps->back().prefix != path->size()) return {};
            constexpr std::string_view sources[]{"block", "entity", "storage"};
            std::string_view chosen;
            if (const auto* named = node.string("source")) chosen = *named;
            else for (const auto name : sources) if (chosen.empty() && node.find(name)) chosen = name;
            if (!std::ranges::contains(sources, chosen) || !copy(std::string(chosen).c_str())) return {};
            if (chosen == "entity" && selector::check(*node.string("entity"), tables, true)) return {};
            if (const auto* flag = node.find("interpret")) {
                if (flag->kind() != Json::Kind::boolean) return {};
                if (flag->as_bool()) out.set("interpret", Tag::boolean(true));
            }
            if (!separator()) return {};
        } else return {};
        if (!style(node, out, depth)) return {};
        if (const auto* extra = node.find("extra")) {
            auto parts = list(extra, depth);
            if (extra->kind() != Json::Kind::array) no_list(*extra);
            else if (extra->items().empty()) fault("List must have contents");
            if (!parts || parts->empty()) return {};
            out.set("extra", protocol::nbt::list_elements(std::move(*parts)));
        }
        return simplest(std::move(out));
    }
};

// A tag as JSON text, to read it once more.
std::string json_text(const Tag& value) {
    std::string out;
    const auto quoted = [](std::string_view text) { return '"' + json_escape(text) + '"'; };
    switch (value.type()) {
    case TagType::string: return quoted(value.text());
    case TagType::compound:
        for (std::size_t i = 0; i < value.keys().size(); ++i)
            out += (i ? "," : "") + quoted(value.keys()[i]) + ":" + json_text(value.items()[i]);
        return "{" + out + "}";
    case TagType::list:
        for (const auto& item : value.items()) out += (out.empty() ? "" : ",") + json_text(item);
        return "[" + out + "]";
    case TagType::int_array:
        for (const auto item : value.array()) out += (out.empty() ? "" : ",") + std::to_string(item);
        return "[" + out + "]";
    case TagType::float_:
    case TagType::double_: return std::format("{}", value.real());
    default: return std::to_string(value.integer());
    }
}

bool own_dynamic(const Tag& tag) { return tag.find("selector") || tag.find("score") || tag.find("nbt"); }

template<class Test> bool any(const Tag& tag, const Test& test) {
    if (tag.type() == TagType::list) return std::ranges::any_of(tag.items(), [&](const Tag& item) { return any(element(item), test); });
    if (tag.type() != TagType::compound) return false;
    if (test(tag)) return true;
    for (const auto key : {"extra", "with", "separator"})
        if (const auto* child = tag.find(key); child && any(*child, test)) return true;
    for (const auto key : {"hover_event", "hoverEvent"})
        if (const auto* event = tag.find(key))
            for (const auto field : {"value", "contents"})
                if (const auto* child = event->find(field); child && any(*child, test)) return true;
    return false;
}

// A read may search a whole level or storage, so it costs more than a part.
constexpr std::size_t read_cost = 128;

struct Resolver {
    const Source& source;
    const protocol::ContentTables& tables;
    using Result = std::expected<Tag, std::string_view>;

    bool afford(const std::vector<Tag>& values) const {
        return std::ranges::all_of(values, [&](const Tag& value) { return source.budget->spend(value); });
    }

    // The entries joined with a separator below one empty text.
    Result join(std::vector<Tag> entries, const Tag* between, int depth) const {
        if (entries.empty()) return Tag::string("");
        if (entries.size() == 1) return std::move(entries.front());
        Tag separator;
        if (between) {
            auto own = run(*between, depth + 1);
            if (!own) return own;
            separator = std::move(*own);
        } else separator = protocol::nbt::colored_text(", ", "gray");
        std::vector<Tag> parts;
        for (auto& entry : entries) {
            if (!parts.empty()) {
                if (!source.budget->spend(separator)) return std::unexpected("");
                parts.push_back(separator);
            }
            parts.push_back(std::move(entry));
        }
        auto result = Tag::compound();
        result.set("extra", protocol::nbt::list_elements(std::move(parts)));
        result.set("text", Tag::string(""));
        return result;
    }

    Result data(const Tag& tag, int depth) const {
        std::string_view kind;
        for (const auto name : {"block", "entity", "storage"}) if (tag.find(name)) kind = name;
        auto found = source.values ? source.values(kind, tag.find(kind)->text(), tag.find("nbt")->text()) : std::nullopt;
        if (!found || !afford(*found)) return std::unexpected("");
        if (found->empty()) return Tag::string("");
        const auto* between = tag.find("separator");
        std::vector<Tag> parts;
        const bool modern = tables.protocol() == 772;
        for (const auto& value : *found) {
            if (tag.find("interpret")) {
                // 1.21.8 reads the value itself, 1.21.4 the JSON in a string.
                std::optional<Tag> own;
                if (modern && value.type() == TagType::string) own = value;
                else if (!modern && value.type() == TagType::string)
                    if (const auto json = Json::parse(value.text(), max_depth)) own = Reader{tables}.component(*json, depth + 1);
                // The reader of 1.21.4 also takes a bare word for a string.
                if (!own && !modern && value.type() == TagType::string && bare_word(value.text())) own = value;
                if (!own) return std::unexpected("");
                auto shown = run(*own, depth + 1);
                if (!shown) return shown;
                parts.push_back(std::move(*shown));
            } else {
                auto text = value.type() == TagType::string ? std::optional(value.text()) : macro_snbt(value, modern);
                if (!text || !source.budget->spend(0, text->size())) return std::unexpected("");
                parts.push_back(Tag::string(std::move(*text)));
            }
        }
        if (parts.size() == 1) return std::move(parts.front());
        if (!between) {
            // The default separator of interpreted values was not observed.
            if (tag.find("interpret")) return std::unexpected("");
            std::string text;
            for (const auto& part : parts) text += (text.empty() && &part == &parts.front() ? "" : ", ") + part.text();
            return Tag::string(std::move(text));
        }
        auto separator = run(*between, depth + 1);
        if (!separator) return separator;
        auto head = as_compound(std::move(parts.front()));
        std::vector<Tag> more;
        for (std::size_t i = 1; i < parts.size(); ++i) {
            if (!source.budget->spend(*separator)) return std::unexpected("");
            more.push_back(*separator);
            more.push_back(std::move(parts[i]));
        }
        append(head, std::move(more));
        return head;
    }

    Result run(const Tag& tag, int depth) const {
        if (depth > max_depth || !source.budget->spend(1 + (own_dynamic(tag) ? read_cost : 0), 0)) return std::unexpected("");
        if (tag.type() != TagType::compound) return tag;
        Result base = Tag::compound();
        if (const auto* selector = tag.find("selector")) {
            auto names = source.names ? source.names(selector->text()) : std::nullopt;
            if (!names || !afford(*names)) return std::unexpected("");
            base = join(std::move(*names), tag.find("separator"), depth);
        } else if (const auto* score = tag.find("score")) {
            if (!source.score) return std::unexpected("");
            const auto value = source.score(score->find("name")->text(), score->find("objective")->text());
            if (!value) return std::unexpected(value.error());
            base = Tag::string(*value ? std::to_string(**value) : "");
        } else if (tag.find("nbt")) base = data(tag, depth);
        if (!base) return base;
        auto out = as_compound(std::move(*base));
        for (std::size_t i = 0; i < tag.keys().size(); ++i) {
            const auto& key = tag.keys()[i];
            const auto& value = tag.items()[i];
            constexpr std::string_view consumed[]{"selector", "score", "nbt", "separator", "interpret", "block", "entity", "storage"};
            if (own_dynamic(tag) && std::ranges::contains(consumed, key)) continue;
            if ((key == "extra" || key == "with") && value.type() == TagType::list) {
                std::vector<Tag> parts;
                for (const auto& item : value.items()) {
                    auto part = run(element(item), depth + 1);
                    if (!part) return part;
                    parts.push_back(std::move(*part));
                }
                if (key == "extra") append(out, std::move(parts));
                else out.set(key, protocol::nbt::list_elements(std::move(parts)));
            } else if (key == "hover_event" || key == "hoverEvent") {
                auto event = value;
                const auto field = event.find("contents") ? "contents" : "value";
                auto shown = run(*event.find(field), depth + 1);
                if (!shown) return shown;
                event.set(field, std::move(*shown));
                out.set(key, std::move(event));
            } else out.set(key, value);
        }
        return simplest(std::move(out));
    }
};
} // namespace

std::optional<std::string> refusal(const Json& value, const protocol::ContentTables& tables) {
    Fault fault;
    const Reader reader{tables, &fault};
    if (reader.component(value, 0)) return {};
    if (!fault.style.empty()) return fault.style;
    if (value.kind() == Json::Kind::array || (value.string("text") && fault.content.empty())) return {};
    const bool modern = reader.modern();
    const auto raw = reader.shown(value);
    const auto last = !fault.content.empty() ? fault.content : value.kind() == Json::Kind::object ? "No matching codec found" :
                      (modern ? "Not a map: " : "Not a JSON object: ") + raw;
    return std::format("Failed to parse either. First: Failed to parse either. First: {}; Second: {}{}; Second: {}",
                       modern ? "Not a string" : "Not a string: " + raw, modern ? "Not a list: " : "Not a json array: ", raw, last);
}
std::optional<std::string> refusal(const Tag& value, const protocol::ContentTables& tables) {
    const auto json = Json::parse(json_text(value), max_depth);
    return json ? refusal(*json, tables) : std::nullopt;
}
std::optional<Tag> read(const Json& node, const protocol::ContentTables& tables, Fault* fault, bool partial) {
    return Reader{tables, fault, partial && tables.protocol() == 772}.component(node, 0);
}

bool Budget::spend(const Tag& tag) noexcept {
    const bool text = tag.type() == TagType::string;
    std::size_t bytes = text ? tag.text().size() : 0;
    for (const auto& key : tag.keys()) bytes += key.size();
    return spend(1, bytes) && std::ranges::all_of(tag.items(), [&](const Tag& item) { return spend(item); });
}

bool dynamic(const Tag& tag) { return any(tag, own_dynamic); }

bool personal(const Tag& tag) {
    return any(tag, [](const Tag& part) {
        const auto* score = part.find("score");
        return score && score->find("name")->text() == "*";
    });
}

std::expected<Tag, std::string_view> resolve(const Tag& tag, const Source& source, const protocol::ContentTables& tables) {
    return Resolver{source, tables}.run(tag, 0);
}
} // namespace circuit::server::text

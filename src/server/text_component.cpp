// SPDX-License-Identifier: AGPL-3.0-only
#include "text_component.hpp"
#include "entity_selector.hpp"
#include "nbt_path.hpp"
#include "predicate_snbt.hpp"
#include <circuit/contracts/command_storage.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/nbt_list.hpp>
#include <algorithm>
#include <charconv>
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
    [[nodiscard]] bool modern() const { return tables.protocol() == 772; }

    std::optional<std::vector<Tag>> list(const Json* value, int depth) const {
        std::vector<Tag> parts;
        if (!value) return parts;
        if (value->kind() != Json::Kind::array) return {};
        for (const auto& item : value->items()) {
            auto part = component(item, depth + 1);
            if (!part) return {};
            parts.push_back(std::move(*part));
        }
        return parts;
    }

    bool style(const Json& node, Tag& out, int depth) const {
        for (const auto key : {"bold", "italic", "underlined", "strikethrough", "obfuscated"})
            if (const auto* flag = node.find(key)) {
                if (flag->kind() != Json::Kind::boolean) return false;
                out.set(key, Tag::boolean(flag->as_bool()));
            }
        if (const auto* value = node.find("color")) {
            const auto name = value->kind() == Json::Kind::string ? color(value->as_string()) : std::nullopt;
            if (!name) return false;
            out.set("color", Tag::string(*name));
        }
        for (const auto key : {"insertion", "font"})
            if (const auto* value = node.find(key)) {
                if (value->kind() != Json::Kind::string || (key[0] == 'f' && !protocol::valid_identifier(value->as_string()))) return false;
                out.set(key, Tag::string(value->as_string()));
            }
        if (const auto* value = node.find("shadow_color")) {
            if (value->kind() != Json::Kind::number || value->as_number() < INT32_MIN || value->as_number() > INT32_MAX) return false;
            out.set("shadow_color", Tag::int_(static_cast<std::int32_t>(value->as_number())));
        }
        if (const auto* event = node.find(modern() ? "click_event" : "clickEvent")) {
            const auto* action = event->string("action");
            if (!action) return false;
            std::string_view field = "value";
            if (modern()) field = *action == "open_url" ? "url" : *action == "run_command" || *action == "suggest_command" ? "command"
                                                                                                                           : "value";
            const auto* value = event->string(field);
            constexpr std::string_view actions[]{"open_url", "run_command", "suggest_command", "copy_to_clipboard"};
            if (!value || !std::ranges::contains(actions, *action)) return false;
            if (field == "url" && !value->starts_with("https://") && !value->starts_with("http://")) return false;
            auto click = Tag::compound();
            click.set("action", Tag::string(*action));
            click.set(std::string(field), Tag::string(*value));
            out.set(modern() ? "click_event" : "clickEvent", std::move(click));
        }
        if (const auto* event = node.find(modern() ? "hover_event" : "hoverEvent")) {
            const auto* action = event->string("action");
            const auto* shown = event->find(modern() ? "value" : "contents");
            if (!shown) shown = event->find("value");
            if (!action || *action != "show_text" || !shown) return false;
            auto text = component(*shown, depth + 1);
            if (!text) return false;
            auto hover = Tag::compound();
            hover.set("action", Tag::string("show_text"));
            hover.set(modern() ? "value" : "contents", std::move(*text));
            out.set(modern() ? "hover_event" : "hoverEvent", std::move(hover));
        }
        return true;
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
                auto parts = list(with, depth);
                if (!parts) return {};
                if (!parts->empty()) out.set("with", protocol::nbt::list_elements(std::move(*parts)));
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
            if (!parts || parts->empty()) return {};
            out.set("extra", protocol::nbt::list_elements(std::move(*parts)));
        }
        return simplest(std::move(out));
    }
};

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
            if (key == "extra" || key == "with") {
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

std::optional<Tag> read(const Json& node, const protocol::ContentTables& tables) { return Reader{tables}.component(node, 0); }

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

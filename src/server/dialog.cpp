// SPDX-License-Identifier: AGPL-3.0-only
#include "dialog_read.hpp"
#include "predicate_snbt.hpp"
#include "function_macro.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/contracts/command_storage.hpp>

namespace circuit::server::dialog {
namespace detail {

std::string id(std::string_view name) {
    std::string full = name.contains(':') ? std::string(name) : "minecraft:" + std::string(name);
    if (!contracts::valid_storage_id(full)) invalid("Invalid resource location: " + full);
    return full;
}

Tag component(const Tag& in, unsigned depth) {
    if (depth > 32) invalid("Text component nested too deeply");
    if (in.type() == Type::string) return in;
    if (in.type() == Type::list) {
        const auto& parts = list(in, true);
        auto base = component(storage_element(parts[0]), depth + 1);
        if (parts.size() == 1) return base;
        if (base.type() == Type::string) {
            auto literal = Tag::compound();
            literal.set("text", std::move(base));
            base = std::move(literal);
        }
        std::vector<Tag> extra;
        if (const auto* previous = base.find("extra"))
            for (auto& part : previous->items()) extra.push_back(storage_element(part));
        for (std::size_t i = 1; i < parts.size(); ++i)
            extra.push_back(component(storage_element(parts[i]), depth + 1));
        base.set("extra", storage_list(std::move(extra)));
        return base;
    }
    object(in);
    if (in.find("text")) {
        const auto& content = text(*in.find("text"));
        if (in.keys().size() == 1) return Tag::string(content);
    } else if (!in.find("translate") && !in.find("keybind") && !in.find("score") &&
               !in.find("selector") && !in.find("nbt")) invalid("No matching text component");
    auto out = in;
    for (const auto* key : {"extra", "with"}) {
        if (const auto* children = in.find(key)) {
            std::vector<Tag> parts;
            for (const auto& entry : list(*children)) {
                const auto& part = storage_element(entry);
                if (std::string_view(key) == "with" && part.type() != Type::compound && part.type() != Type::list)
                    parts.push_back(part);
                else parts.push_back(component(part, depth + 1));
            }
            out.set(key, storage_list(std::move(parts)));
        }
    }
    return out;
}

namespace {
Tag message(const Tag& in) {
    auto out = Tag::compound();
    out.set("contents", component(need(in, "contents")));
    size(in, out, "width", 200);
    return out;
}

Tag item(const Tag& in) {
    object(in);
    const auto name = id(text(need(in, "id")));
    const auto* tables = protocol::ContentTables::for_protocol(772);
    if (!tables || !tables->item_id(name).value_or(0)) invalid("Unknown item: " + name);
    auto out = Tag::compound();
    int maximum = gameplay::items::max_stack(gameplay::items::by_name(name).value_or(0));
    if (const auto* fields = in.find("components")) {
        object(*fields);
        auto parts = Tag::compound();
        const auto* codec = protocol::ComponentCodec::for_protocol(772);
        for (std::size_t i = 0; i < fields->keys().size(); ++i) {
            auto key = std::string_view(fields->keys()[i]);
            const bool remove = key.starts_with('!');
            if (remove) key.remove_prefix(1);
            auto name = id(key);
            if (!codec || !codec->type_id(name)) invalid("Unknown item component: " + name);
            auto value = fields->items()[i];
            if (remove) {
                object(value);
                if (name == "minecraft:max_stack_size") maximum = 1;
                name.insert(name.begin(), '!');
            } else if (name == "minecraft:custom_name" || name == "minecraft:item_name") value = component(value);
            else if (name == "minecraft:max_stack_size") {
                maximum = integer(value, 99);
                value = Tag::int_(maximum);
            }
            parts.set(std::move(name), std::move(value));
        }
        if (!parts.keys().empty()) out.set("components", std::move(parts));
    }
    const auto* count = in.find("count");
    // The optional count falls back to one when outside the codec's
    // 1..99 range. The item's own limit is applied to the decoded count.
    const double requested = count && count->type() >= Type::byte_ && count->type() <= Type::double_ ? number(*count) : 1;
    const auto amount = requested >= 1 && requested <= 99 ? static_cast<int>(requested) : 1;
    if (amount > maximum) invalid(std::format("Item stack with stack size of {} was larger than maximum: {}", amount, maximum));
    out.set("count", Tag::int_(amount));
    out.set("id", Tag::string(name));
    return out;
}

Tag body(const Tag& in) {
    const auto type = id(text(need(in, "type")));
    auto out = Tag::compound();
    if (type == "minecraft:plain_message") out = message(in);
    else if (type == "minecraft:item") {
        out.set("item", item(need(in, "item")));
        if (const auto* desc = in.find("description")) out.set("description", message(*desc));
        size(in, out, "width", 16, 256);
        size(in, out, "height", 16, 256);
        flag(in, out, "show_tooltip", true);
    } else invalid("Unknown dialog body type: " + type);
    out.set("type", Tag::string(type));
    return out;
}

struct Reader {
    const Registry& registry;
    Tag read(const Tag& in, unsigned depth) const;
    Tag reference(const Tag& in, unsigned depth) const {
        if (in.type() == Type::compound) return read(in, depth + 1);
        auto name = id(text(in));
        if (!registry_index(registry.entries, "minecraft:dialog", name))
            invalid("Failed to get element ResourceKey[minecraft:dialog / " + name + "]");
        return Tag::string(std::move(name));
    }

    Tag targets(const Tag& in, unsigned depth) const {
        if (in.type() == Type::string && in.text().starts_with('#')) {
            const auto tag = id(std::string_view(in.text()).substr(1));
            for (const auto& r : registry.tags)
                if (r.registry == "minecraft:dialog")
                    for (const auto& [name, _] : r.tags)
                        if (tag == name) return Tag::string("#" + tag);
            invalid("Missing tag: '" + tag + "' in 'minecraft:dialog'");
        }
        if (in.type() != Type::list) return reference(in, depth);
        if (in.items().size() == 1) return reference(storage_element(in.items()[0]), depth);
        auto values = Tag::list(Type::end);
        for (const auto& entry : in.items()) {
            auto value = reference(storage_element(entry), depth);
            if (values.element() != Type::end && values.element() != value.type()) invalid("Mixed type list");
            values.push(std::move(value));
        }
        return values;
    }

    Tag action(const Tag& in, unsigned depth) const {
        const auto type = id(text(need(in, "type")));
        auto out = Tag::compound();
        if (type == "minecraft:custom" || type == "minecraft:dynamic/custom") {
            const auto* key = type == "minecraft:custom" ? "payload" : "additions";
            if (const auto* payload = in.find(key)) {
                if (type == "minecraft:dynamic/custom") object(*payload);
                out.set(key, *payload);
            }
            out.set("id", Tag::string(id(text(need(in, "id")))));
        } else if (type == "minecraft:show_dialog") {
            out.set("dialog", reference(need(in, "dialog"), depth));
        } else if (type == "minecraft:change_page") {
            out.set("page", Tag::int_(integer(need(in, "page"))));
        } else if (type == "minecraft:dynamic/run_command") {
            const auto& pattern = text(need(in, "template"));
            for (auto start = pattern.find("$("); start != pattern.npos;) {
                const auto close = pattern.find(')', start + 2);
                if (close == pattern.npos ||
                    !function_macro::valid_parameter(std::string_view(pattern).substr(start + 2, close - start - 2)))
                    invalid("Failed to parse template " + pattern);
                start = pattern.find("$(", close + 1);
            }
            out.set("template", Tag::string(pattern));
        } else if (type == "minecraft:open_url") {
            const auto& url = text(need(in, "url"));
            if ((!url.starts_with("https://") && !url.starts_with("http://")) ||
                url.find_first_of(" \r\n\t") != url.npos) invalid("Invalid URL");
            out.set("url", Tag::string(url));
        } else if (type != "minecraft:copy_to_clipboard" && type != "minecraft:run_command" &&
                   type != "minecraft:suggest_command") invalid("Unknown dialog action: " + type);
        out.set("type", Tag::string(type));
        if (type == "minecraft:copy_to_clipboard") out.set("value", Tag::string(text(need(in, "value"))));
        if (type == "minecraft:run_command" || type == "minecraft:suggest_command")
            out.set("command", Tag::string(text(need(in, "command"))));
        return out;
    }

    Tag button(const Tag& in, unsigned depth) const {
        auto out = Tag::compound();
        if (const auto* act = in.find("action")) out.set("action", action(*act, depth));
        if (const auto* tip = in.find("tooltip")) out.set("tooltip", component(*tip));
        size(in, out, "width", 150);
        out.set("label", component(need(in, "label")));
        return out;
    }
};

Tag Reader::read(const Tag& in, unsigned depth) const {
    if (depth > 24) invalid("Dialog nested too deeply");
    object(in);
    const auto type = id(text(need(in, "type")));
    auto out = Tag::compound();
    if (const auto* external = in.find("external_title")) out.set("external_title", component(*external));
    if (const auto* after = in.find("after_action")) {
        const auto& value = text(*after);
        if (value != "close" && value != "none" && value != "wait_for_response") invalid("Unknown after_action: " + value);
        if (value == "none" && (!in.find("pause") || number(*in.find("pause")) != 0))
            invalid("Dialogs that pause the game must use after_action values that unpause it after user action!");
        if (value != "close") out.set("after_action", *after);
    }
    flag(in, out, "can_close_with_escape", true);
    if (const auto* fields = in.find("inputs")) {
        auto values = inputs(*fields);
        if (!values.items().empty()) out.set("inputs", std::move(values));
    }
    if (type == "minecraft:confirmation") {
        out.set("no", button(need(in, "no"), depth));
        out.set("yes", button(need(in, "yes"), depth));
    } else if (type == "minecraft:notice") {
        if (const auto* act = in.find("action")) {
            auto value = button(*act, depth);
            auto ok = Tag::compound();
            ok.set("translate", Tag::string("gui.ok"));
            if (value.keys().size() != 1 || *value.find("label") != ok) out.set("action", std::move(value));
        }
    } else if (type == "minecraft:dialog_list" || type == "minecraft:server_links" || type == "minecraft:multi_action") {
        if (type != "minecraft:multi_action") size(in, out, "button_width", 150);
        size(in, out, "columns", 2, std::numeric_limits<int>::max());
        if (const auto* exit = in.find("exit_action")) out.set("exit_action", button(*exit, depth));
    } else invalid("Unknown registry key in ResourceKey[minecraft:root / minecraft:dialog_type]: " + type);

    if (const auto* parts = in.find("body")) {
        if (parts->type() != Type::list) out.set("body", body(*parts));
        else if (parts->items().size() == 1) out.set("body", body(parts->items().front()));
        else if (!parts->items().empty()) {
            auto bodies = Tag::list(Type::compound);
            for (const auto& part : parts->items()) bodies.push(body(part));
            out.set("body", std::move(bodies));
        }
    }
    out.set("title", component(need(in, "title")));
    out.set("type", Tag::string(type));
    flag(in, out, "pause", true);
    if (type == "minecraft:dialog_list") out.set("dialogs", targets(need(in, "dialogs"), depth));
    if (type == "minecraft:multi_action") {
        auto actions = Tag::list(Type::compound);
        for (const auto& act : list(need(in, "actions"), true)) actions.push(button(act, depth));
        out.set("actions", std::move(actions));
    }
    return out;
}
} // namespace
} // namespace detail

std::expected<Tag, Failure> definition(const Registry& registry, const Tag& in) {
    try {
        return detail::Reader{registry}.read(in, 0);
    } catch (Failure& error) {
        if (error.reason.starts_with("No key ") && in.keys().size() < 16)
            if (auto rendered = macro_snbt(in, true); rendered && rendered->size() < 512)
                error.reason += " in MapLike[" + *rendered + "]";
        return std::unexpected(std::move(error));
    }
}

std::expected<Display, Failure> parse(const Registry& registry, std::string_view input) {
    if (input.starts_with('{')) {
        const auto tag = storage_literal(input, true);
        if (!tag) return std::unexpected(Failure{"Invalid dialog literal"});
        return definition(registry, *tag);
    }
    try {
        auto name = detail::id(input);
        const auto found = registry_index(registry.entries, "minecraft:dialog", name);
        if (!found) return std::unexpected(Failure{{}, std::move(name)});
        return *found;
    } catch (Failure& error) {
        return std::unexpected(std::move(error));
    }
}
} // namespace circuit::server::dialog

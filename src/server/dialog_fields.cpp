// SPDX-License-Identifier: AGPL-3.0-only
#include "dialog_read.hpp"
#include "function_macro.hpp"

namespace circuit::server::dialog::detail {
namespace {

float real(const Tag& tag) {
    const auto value = number(tag);
    if (std::abs(value) > std::numeric_limits<float>::max()) invalid("Expected a finite number");
    return static_cast<float>(value);
}

Tag options(const Tag& in) {
    auto out = Tag::list(Type::compound);
    bool selected = false;
    for (const auto& entry : list(in, true)) {
        const auto& item = storage_element(entry);
        auto option = Tag::compound();
        if (item.type() == Type::string) option.set("id", item);
        else {
            flag(item, option, "initial", false);
            if (option.find("initial") && std::exchange(selected, true)) invalid("Multiple initial values");
            if (const auto* display = item.find("display")) option.set("display", component(*display));
            option.set("id", Tag::string(text(need(item, "id"))));
        }
        out.push(std::move(option));
    }
    return out;
}

Tag field(const Tag& in) {
    const auto type = id(text(need(in, "type")));
    const auto& key = text(need(in, "key"));
    if (!function_macro::valid_parameter(key))
        invalid(key + " is not a valid input name");
    auto out = Tag::compound();
    if (type == "minecraft:text") {
        if (const auto* multi = in.find("multiline")) {
            object(*multi);
            auto settings = Tag::compound();
            size(*multi, settings, "max_lines", 0, std::numeric_limits<int>::max());
            size(*multi, settings, "height", 0, 512);
            out.set("multiline", std::move(settings));
        }
        string(in, out, "initial", "");
        flag(in, out, "label_visible", true);
    } else if (type == "minecraft:boolean") {
        string(in, out, "on_false", "false");
        flag(in, out, "initial", false);
        string(in, out, "on_true", "true");
    } else if (type == "minecraft:single_option") {
        out.set("options", options(need(in, "options")));
        flag(in, out, "label_visible", true);
    } else if (type == "minecraft:number_range") {
        const auto start = real(need(in, "start")), end = real(need(in, "end"));
        if (const auto* value = in.find("initial")) {
            const auto initial = real(*value);
            if (initial < std::min(start, end) || initial > std::max(start, end)) invalid("Initial value outside range");
            out.set("initial", Tag::float_(initial));
        }
        string(in, out, "label_format", "options.generic_value");
        out.set("start", Tag::float_(start));
        out.set("end", Tag::float_(end));
        if (const auto* value = in.find("step")) {
            const float step = real(*value);
            if (step <= 0) invalid("Step must be positive");
            out.set("step", Tag::float_(step));
        }
    } else invalid("Unknown dialog input: " + type);
    if (type != "minecraft:boolean") size(in, out, "width", 200);
    out.set("label", component(need(in, "label")));
    out.set("type", Tag::string(type));
    out.set("key", Tag::string(key));
    if (type == "minecraft:text") {
        size(in, out, "max_length", 32, std::numeric_limits<int>::max());
        const auto* max = out.find("max_length");
        if (const auto* initial = out.find("initial")) {
            const auto length = protocol::utf16_units(initial->text());
            if (!length || *length > static_cast<std::size_t>(max ? max->integer() : 32))
                invalid("Default text length exceeds allowed size");
        }
    }
    return out;
}
} // namespace

Tag inputs(const Tag& in) {
    auto out = Tag::list(Type::compound);
    for (const auto& item : list(in)) out.push(field(item));
    return out;
}
} // namespace circuit::server::dialog::detail

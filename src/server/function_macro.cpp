// SPDX-License-Identifier: AGPL-3.0-only
#include "function_macro.hpp"
#include "macro_names.hpp"
#include "predicate_snbt.hpp"
#include <circuit/contracts/text.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>

namespace circuit::server::function_macro {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

// The enclosing line has already passed UTF-8 validation. A supplementary
// scalar would produce two surrogate code units, neither of which is valid.
bool parameter(std::string_view name) {
    // An empty key resolves like any other missing argument.
    for (std::size_t i = 0; i < name.size();) {
        const auto c = static_cast<unsigned char>(name[i++]);
        if (c >= 0xf0) return false;
        const auto extra = c < 0x80 ? 0 : c < 0xe0 ? 1 : 2;
        unsigned cp = extra == 0 ? c : c & (extra == 1 ? 31u : 15u);
        for (int j = 0; j < extra; ++j) cp = cp * 64 + (name[i++] & 63u);
        if (!valid_character(static_cast<char16_t>(cp))) return false;
    }
    return true;
}

// Both protocols promote Float to Double and format at most 15 decimal
// places. Large integral values use the shortest round-trippable digits
// expanded without an exponent.
std::optional<std::string> decimal(double value) {
    if (!std::isfinite(value)) return {};
    if (value == 0.) return "0";
    std::string sign = value < 0. ? "-" : "";
    value = std::abs(value);
    char buffer[64];
    if (value >= 1e16) {
        const auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::scientific);
        if (error != std::errc{}) return {};
        const auto marker = std::find(buffer, end, 'e');
        if (marker == end) return {};
        auto start = marker + 1;
        if (start != end && *start == '+') ++start;
        unsigned exponent{};
        const auto [last, ec] = std::from_chars(start, end, exponent);
        if (ec != std::errc{} || last != end || exponent > 308) return {};
        std::string digits(buffer, marker);
        std::erase(digits, '.');
        if (digits.size() > exponent + 1) return {};
        digits.resize(exponent + 1, '0');
        return sign + digits;
    }
    const auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed, 15);
    if (error != std::errc{}) return {};
    std::string digits(buffer, end);
    while (digits.back() == '0') digits.pop_back();
    if (digits.back() == '.') digits.pop_back();
    if (digits.starts_with("0.")) digits.erase(0, 1);
    return sign + digits;
}

std::optional<std::string> render(const Tag& value, bool modern) {
    switch (value.type()) {
    case TagType::byte_: case TagType::short_: case TagType::int_: case TagType::long_:
        return std::to_string(value.integer());
    case TagType::float_: case TagType::double_: return decimal(value.real());
    case TagType::string:
        if (value.text().size() > Budget::max_line || !contracts::utf16_length(value.text()) ||
            value.text().find_first_of("\r\n\0", 0, 3) != std::string::npos) return {};
        return value.text();
    default: return macro_snbt(value, modern);
    }
}
} // namespace

bool valid_parameter(std::string_view name) {
    return contracts::utf16_length(name) && parameter(name);
}

std::optional<Line> compile(std::string_view text) {
    if (!text.starts_with('$') || text.size() > max_source || !contracts::utf16_length(text) ||
        text.find_first_of("\r\n\0", 0, 3) != text.npos) return {};
    text.remove_prefix(1);
    Line line{std::string(text), {}};
    std::size_t at{};
    while ((at = text.find("$(", at)) != text.npos) {
        const auto end = text.find(')', at + 2);
        if (end == text.npos || !parameter(text.substr(at + 2, end - at - 2))) return {};
        line.slots.push_back({at, end + 1});
        at = end + 1;
    }
    if (line.slots.empty()) return {};
    return line;
}

bool Bindings::bind(const Tag& arguments) {
    if (arguments.type() != TagType::compound || arguments.keys().size() > budget_.bindings) return false;
    budget_.bindings -= arguments.keys().size();
    for (std::size_t i = 0; i < arguments.keys().size(); ++i)
        if (!values_.emplace(arguments.keys()[i], Entry{&arguments.items()[i]}).second) return false;
    return true;
}

std::expected<std::string, Error> Bindings::expand(const Line& line) {
    if (!budget_.lines || line.slots.size() > budget_.slots) return std::unexpected(Error{Error::limit});
    --budget_.lines;
    budget_.slots -= line.slots.size();
    std::string command;
    const auto append = [&](std::string_view token) {
        if (token.size() > Budget::max_line - command.size() || token.size() > budget_.bytes) return false;
        command.append(token);
        budget_.bytes -= token.size();
        return true;
    };
    const auto text = std::string_view(line.text);
    std::size_t from{};
    for (const auto slot : line.slots) {
        const auto name = line.name(slot);
        const auto found = values_.find(name);
        if (found == values_.end()) return std::unexpected(Error{Error::missing, std::string(name)});
        auto& binding = found->second;
        if (!binding.rendered) {
            binding.rendered = render(*binding.value, modern_);
            if (!binding.rendered) return std::unexpected(Error{Error::invalid, std::string(name)});
        }
        if (!append(text.substr(from, slot.start - from)) || !append(*binding.rendered))
            return std::unexpected(Error{Error::limit});
        from = slot.end;
    }
    if (!append(text.substr(from))) return std::unexpected(Error{Error::limit});
    return command;
}
} // namespace circuit::server::function_macro

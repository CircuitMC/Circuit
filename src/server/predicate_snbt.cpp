// SPDX-License-Identifier: AGPL-3.0-only
#include "predicate_snbt.hpp"
#include "item_argument.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <numeric>
#include <vector>

namespace circuit::server {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

// Supplementary characters sort before U+E000 in a UTF-16 string.
// All other valid UTF-8 byte comparisons retain their ordinary order.
bool key_order(std::string_view a, std::string_view b) {
    const auto [x, y] = std::ranges::mismatch(a, b);
    if (x == a.end() || y == b.end()) return a.size() < b.size();
    const auto rank = [](unsigned char c) { return c == 0xee || c == 0xef ? c + 16 : int(c); };
    return rank(*x) < rank(*y);
}

struct Literal {
    std::string out;
    std::size_t left{1024};
    bool macro{}, modern{};

    bool text(std::string_view value, bool key) {
        if (value.size() > 32767) return false;
        if (key && !value.empty() &&
            value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-") == value.npos) {
            out += value;
            return true;
        }
        const auto quote = value.find_first_of("'\"");
        const char delim = quote != value.npos && value[quote] == '"' ? '\'' : '"';
        out += delim;
        for (const unsigned char c : value) {
            if (c < 32) return false;
            if (c == delim || c == '\\') out += '\\';
            out += static_cast<char>(c);
        }
        out += delim;
        return true;
    }

    template<class T>
    bool real(T number, char suffix) {
        if (!std::isfinite(number)) return false;
        const auto absolute = std::abs(number);
        const bool exponent = absolute != 0 && (absolute < T(.001) || absolute >= T(1e7));
        char buffer[64];
        const auto style = exponent ? std::chars_format::scientific : std::chars_format::fixed;
        const auto [last, ec] = std::to_chars(buffer, buffer + sizeof(buffer), number, style);
        if (ec != std::errc{}) return false;
        const auto e = std::find(buffer, last, 'e');
        out.append(buffer, e);
        if (std::find(buffer, e, '.') == e) out += ".0";
        if (e != last) {
            int power{};
            const auto first = e + 1;
            const auto [end, error] = std::from_chars(first + (first != last && *first == '+'), last, power);
            if (error != std::errc{} || end != last) return false;
            out += "E" + std::to_string(power);
        }
        out += suffix;
        return true;
    }

    bool append(const Tag& value, unsigned depth = 0) {
        if (depth > (macro ? 64u : 16u) || !left || out.size() > (macro ? 65535u : 32767u)) return false;
        --left;
        const auto type = value.type();
        switch (type) {
        case TagType::string: return text(value.text(), false);
        case TagType::byte_: case TagType::short_: case TagType::int_: case TagType::long_:
            out += std::to_string(value.integer());
            if (type != TagType::int_) out += type == TagType::byte_ ? 'b' : type == TagType::short_ ? 's' : 'L';
            return true;
        case TagType::float_: return real(static_cast<float>(value.real()), 'f');
        case TagType::double_: return real(value.real(), 'd');
        case TagType::int_array: case TagType::byte_array: case TagType::long_array: {
            if (value.array().size() > left) return false;
            left -= value.array().size();
            const char letter = type == TagType::int_array ? 'I' : type == TagType::byte_array ? 'B' : 'L';
            out += '[';
            out += letter;
            out += ';';
            for (std::size_t i = 0; i < value.array().size(); ++i) {
                if (i) out += ',';
                out += std::to_string(value.array()[i]);
                if (letter != 'I') out += letter;
            }
            out += ']';
            return true;
        }
        case TagType::compound: case TagType::list: {
            const bool map = type == TagType::compound;
            std::vector<std::size_t> order;
            if (map && macro) {
                if (value.keys().size() > left) return false;
                order.resize(value.keys().size());
                std::iota(order.begin(), order.end(), 0);
                std::ranges::sort(order, [&](auto a, auto b) { return key_order(value.keys()[a], value.keys()[b]); });
            }
            out += map ? '{' : '[';
            for (std::size_t n = 0; n < value.items().size(); ++n) {
                const auto i = order.empty() ? n : order[n];
                if (n) out += ',';
                if (map) {
                    if (!text(value.keys()[i], true)) return false;
                    out += ':';
                }
                const auto& item = value.items()[i];
                if (!append(!map && modern && macro ? storage_element(item) : item, depth + 1)) return false;
            }
            out += map ? '}' : ']';
            return true;
        }
        default: return false;
        }
    }
};
} // namespace

std::optional<std::string> predicate_snbt(const Tag& tag, bool modern) {
    if (tag.type() != TagType::compound) return {};
    auto canonical = protocol::nbt::canonical(tag);
    Literal result;
    if (!result.append(canonical) || result.out.size() > 32767) return {};
    const auto check = storage_literal(result.out, modern);
    if (!check || protocol::nbt::canonical(*check) != canonical) return {};
    return std::move(result.out);
}

std::optional<std::string> macro_snbt(const Tag& tag, bool modern) {
    Literal result{{}, 4096, true, modern};
    if (!result.append(tag) || result.out.size() > 65535) return {};
    return std::move(result.out);
}

} // namespace circuit::server

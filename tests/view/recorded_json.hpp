// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <format>
#include <string>
#include <vector>

// One plain text form for the values of a recording and for what Circuit
// sends, so that both can be compared and shown. Keys are sorted, and the
// number types of NBT fall together as in the recordings.
namespace circuit::test::recorded {
inline std::string joined(std::vector<std::string> parts, std::string_view open, std::string_view close) {
    std::string out(open);
    for (std::size_t i = 0; i < parts.size(); ++i) out += (i ? "," : "") + parts[i];
    return out += close;
}
inline std::string shown(double value) { return std::format("{:.7g}", value); }
inline std::string shown(const auth::Json& value) {
    using Kind = auth::Json::Kind;
    std::vector<std::string> parts;
    switch (value.kind()) {
    case Kind::null: return "null";
    case Kind::boolean: return value.as_bool() ? "1" : "0";
    case Kind::number: return shown(value.as_number());
    case Kind::string: return "'" + value.as_string() + "'";
    case Kind::array:
        for (const auto& item : value.items()) parts.push_back(shown(item));
        return joined(std::move(parts), "[", "]");
    case Kind::object:
        for (const auto& [key, item] : value.members()) parts.push_back(key + ":" + shown(item));
        std::ranges::sort(parts);
        return joined(std::move(parts), "{", "}");
    }
    return {};
}
inline std::string shown(const protocol::nbt::Tag& tag) {
    using protocol::nbt::TagType;
    std::vector<std::string> parts;
    switch (tag.type()) {
    case TagType::end: return "null";
    case TagType::float_: case TagType::double_: return shown(tag.real());
    case TagType::string: return "'" + tag.text() + "'";
    case TagType::byte_array: case TagType::int_array: case TagType::long_array:
        for (const auto value : tag.array()) parts.push_back(shown(static_cast<double>(value)));
        return joined(std::move(parts), "[", "]");
    case TagType::list:
        for (const auto& item : tag.items()) parts.push_back(shown(item));
        return joined(std::move(parts), "[", "]");
    case TagType::compound:
        for (std::size_t i = 0; i < tag.keys().size(); ++i) parts.push_back(tag.keys()[i] + ":" + shown(tag.items()[i]));
        std::ranges::sort(parts);
        return joined(std::move(parts), "{", "}");
    default: return shown(static_cast<double>(tag.integer()));
    }
}
inline std::string hex(std::span<const std::byte> bytes) {
    std::string out;
    for (const auto value : bytes) out += std::format("{:02x}", static_cast<unsigned>(value));
    return out;
}
// The bytes of a `sent` field, where `61*300` stands for 300 equal ones.
inline protocol::Bytes unpacked(std::string_view text) {
    const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    protocol::Bytes out;
    for (std::size_t at = 0; at < text.size();) {
        const auto part = text.substr(at, std::min(text.find(' ', at), text.size()) - at);
        at += part.size() + 1;
        if (const auto star = part.find('*'); star != part.npos) {
            out.resize(out.size() + std::stoul(std::string(part.substr(star + 1))), std::byte(digit(part[0]) * 16 + digit(part[1])));
            continue;
        }
        for (std::size_t i = 0; i + 1 < part.size(); i += 2) out.push_back(std::byte(digit(part[i]) * 16 + digit(part[i + 1])));
    }
    return out;
}
} // namespace circuit::test::recorded

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string_view>

namespace circuit::server::density_json {
using auth::Json;
using Kind = Json::Kind;

[[noreturn]] inline void unsupported(std::string_view name) {
    throw std::invalid_argument("unsupported density preset: " + std::string(name));
}

inline const Json& field(const Json& parent, std::string_view name) {
    const auto* entry = parent.find(name);
    if (!entry || std::ranges::count_if(parent.members(), [&](const auto& v) { return v.first == name; }) != 1)
        unsupported(name);
    return *entry;
}

inline const Json& object(const Json& parent, std::string_view name, std::size_t count) {
    const auto& entry = field(parent, name);
    if (entry.kind() != Kind::object || entry.members().size() != count) unsupported(name);
    return entry;
}

inline const std::vector<Json>& array(const Json& parent, std::string_view name, std::size_t count) {
    const auto& entry = field(parent, name);
    if (entry.kind() != Kind::array || entry.items().size() != count) unsupported(name);
    return entry.items();
}

inline const std::string& text(const Json& parent, std::string_view name) {
    const auto& value = field(parent, name);
    if (value.kind() != Kind::string) unsupported(name);
    return value.as_string();
}

inline void expect(const Json& parent, std::string_view name, std::string_view value) {
    if (text(parent, name) != value) unsupported(name);
}

inline void flag(const Json& parent, std::string_view name, bool value) {
    const auto& entry = field(parent, name);
    if (entry.kind() != Kind::boolean || entry.as_bool() != value) unsupported(name);
}

inline double number(const Json& parent, std::string_view name, double lo, double hi) {
    const auto& entry = field(parent, name);
    if (entry.kind() != Kind::number || !(lo <= entry.as_number() && entry.as_number() <= hi)) unsupported(name);
    return entry.as_number();
}

inline int integer(const Json& parent, std::string_view name, int lo, int hi) {
    const auto value = number(parent, name, lo, hi);
    if (std::trunc(value) != value) unsupported(name);
    return static_cast<int>(value);
}

} // namespace circuit::server::density_json

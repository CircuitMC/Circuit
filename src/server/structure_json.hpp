// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <circuit/contracts/command_storage.hpp>
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace circuit::server::structure_json {
using auth::Json;
using Kind = Json::Kind;

[[noreturn]] inline void bad(std::string_view cause) {
    throw std::invalid_argument("structure placement: " + std::string(cause));
}

inline const Json& field(const Json& parent, std::string_view key) {
    const auto* item = parent.find(key);
    if (!item) bad("missing " + std::string(key));
    return *item;
}

inline void fields(const Json& obj, std::initializer_list<std::string_view> allowed = {}) {
    if (obj.kind() != Kind::object || obj.members().size() > 128) bad("expected a bounded object");
    std::set<std::string_view> seen;
    for (const auto& [name, value] : obj.members())
        if (!seen.insert(name).second || (allowed.size() && std::ranges::find(allowed, name) == allowed.end()))
            bad("duplicate or unknown field " + name);
}

inline const std::string& text(const Json& value) {
    if (value.kind() != Kind::string) bad("expected string");
    return value.as_string();
}

inline std::string id(const std::string& name) {
    auto value = name.contains(':') ? name : "minecraft:" + name;
    if (!contracts::valid_storage_id(value)) bad("invalid resource name");
    return value;
}

inline int integer(const Json& input, int low, int high) {
    if (input.kind() != Kind::number) bad("missing integer");
    const auto n = input.as_number();
    if (!std::isfinite(n) || n < low || n > high || std::trunc(n) != n) bad("invalid integer");
    return static_cast<int>(n);
}

using Resources = std::map<std::string, std::string>;
inline Json load(const Resources* resources, const std::string& key, std::size_t& budget) {
    if (!resources || !resources->contains(key)) bad("missing definition " + key);
    const auto& bytes = resources->at(key);
    if (bytes.size() > (1u << 20) || bytes.size() > budget) bad("excessive resource bytes");
    budget -= bytes.size();
    auto body = Json::parse(bytes);
    if (!body) bad(key + " " + body.error());
    return std::move(*body);
}
} // namespace circuit::server::structure_json

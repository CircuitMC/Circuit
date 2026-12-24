// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "dialog.hpp"
#include "item_argument.hpp"
#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <utility>

namespace circuit::server::dialog::detail {
using Type = protocol::nbt::TagType;

[[noreturn]] inline void invalid(std::string why) { throw Failure{std::move(why)}; }
inline void object(const Tag& in) {
    if (in.type() != Type::compound) invalid("Expected a map");
}
inline const Tag& need(const Tag& in, std::string_view key) {
    if (const auto* field = in.find(key)) return *field;
    invalid("No key " + std::string(key));
}
inline const std::string& text(const Tag& t) {
    if (t.type() != Type::string) invalid("Expected a string");
    return t.text();
}
inline const auto& list(const Tag& t, bool nonempty = false) {
    if (t.type() != Type::list) invalid("Expected a list");
    if (nonempty && t.items().empty()) invalid("List must have contents");
    return t.items();
}
inline double number(const Tag& t) {
    if (t.type() >= Type::byte_ && t.type() <= Type::long_) return static_cast<double>(t.integer());
    if ((t.type() == Type::float_ || t.type() == Type::double_) && std::isfinite(t.real())) return t.real();
    invalid("Expected a number");
}
inline int integer(const Tag& t, int high = std::numeric_limits<int>::max(), int low = 1) {
    const auto n = number(t);
    if (n < low || n > high || std::trunc(n) != n)
        invalid(std::format("Value must be within range [{};{}]: {}", low, high, n));
    return static_cast<int>(n);
}
inline void size(const Tag& in, Tag& out, std::string key, int fallback, int high = 1024) {
    if (const auto* t = in.find(key)) {
        const int n = integer(*t, high);
        if (n != fallback) out.set(std::move(key), Tag::int_(n));
    }
}
inline void flag(const Tag& in, Tag& out, std::string key, bool fallback) {
    if (const auto* t = in.find(key)) {
        const bool value = number(*t) != 0;
        if (value != fallback) out.set(std::move(key), Tag::boolean(value));
    }
}
inline void string(const Tag& in, Tag& out, std::string key, std::string_view fallback) {
    if (const auto* t = in.find(key); t && text(*t) != fallback) out.set(std::move(key), *t);
}
std::string id(std::string_view name);
Tag component(const Tag&, unsigned depth = 0);
Tag inputs(const Tag&);
} // namespace circuit::server::dialog::detail

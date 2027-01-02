// SPDX-License-Identifier: AGPL-3.0-only
#include "nbt_path.hpp"
#include "item_argument.hpp"
#include <circuit/contracts/command_storage.hpp>
#include <algorithm>
#include <charconv>
#include <utility>

namespace circuit::server::nbt_path {
using protocol::nbt::TagType;
using contracts::StorageValue;

namespace {
std::size_t quote_end(std::string_view text) {
    for (std::size_t i = 1; i < text.size(); ++i) {
        if (text[i] == text.front()) return i;
        if (text[i] == '\\') ++i;
    }
    return text.npos;
}

std::size_t bracket_end(std::string_view text, char open = '[', char close = ']') {
    std::size_t depth = 1;
    for (std::size_t i = 1; i < text.size(); ++i) {
        if (text[i] == '\'' || text[i] == '"') {
            const auto end = quote_end(text.substr(i));
            if (end == text.npos) return text.npos;
            i += end;
        } else if (text[i] == open) ++depth;
        else if (text[i] == close && !--depth) return i;
    }
    return text.npos;
}
} // namespace

std::optional<Path> parse(std::string_view token, bool tests) {
    const auto original = token;
    Path path;
    while (!token.empty() && !token.starts_with(' ')) {
        if (path.size() == StorageValue::max_depth) return {};
        Step step{Step::field, {}};
        if (tests && token.starts_with('{') && (path.empty() || path.back().kind == Step::field)) {
            const auto end = bracket_end(token, '{', '}');
            auto pattern = end == token.npos ? std::nullopt : server::storage_literal(token.substr(0, end + 1));
            if (!pattern || pattern->type() != TagType::compound) return {};
            step.kind = Step::test;
            step.pattern = std::move(*pattern);
            token.remove_prefix(end + 1);
        } else if (token.starts_with('[')) {
            const auto end = bracket_end(token);
            if (end == token.npos || path.empty()) return {};
            const auto index = token.substr(1, end - 1);
            if (index.empty()) step.kind = Step::all;
            else if (index.starts_with('{')) {
                auto predicate = server::storage_literal(index);
                if (!predicate || predicate->type() != TagType::compound) return {};
                step.kind = Step::filter;
                step.pattern = std::move(*predicate);
            } else {
                const auto [last, ec] = std::from_chars(index.data(), index.data() + index.size(), step.position);
                if (ec != std::errc{} || last != index.data() + index.size()) return {};
                step.kind = Step::index;
            }
            token.remove_prefix(end + 1);
        } else {
            if (!path.empty()) {
                if (!token.starts_with('.')) return {};
                token.remove_prefix(1);
                // A dot behind the last step changes nothing.
                if (token.empty() || token.starts_with(' ')) {
                    ++path.back().prefix;
                    break;
                }
            }
            if (token.starts_with('"') || token.starts_with('\'')) {
                const auto end = quote_end(token);
                if (end == token.npos) return {};
                auto key = server::storage_literal(token.substr(0, end + 1));
                if (!key || key->type() != TagType::string) return {};
                step.key = key->text();
                token.remove_prefix(end + 1);
            } else {
                step.key = token.substr(0, token.find_first_of(tests ? ".[{ " : ".[ "));
                if (step.key.empty() || step.key.find_first_of(" {}]\"'") != std::string::npos) return {};
                token.remove_prefix(step.key.size());
            }
        }
        step.prefix = original.size() - token.size();
        path.push_back(std::move(step));
    }
    if (path.empty()) return {};
    return path;
}

bool matches(const Tag& value, const Tag& pattern) {
    if (value.type() != pattern.type()) return false;
    if (pattern.type() == TagType::list) {
        if (pattern.items().empty()) return value.items().empty();
        return std::ranges::all_of(pattern.items(), [&](const Tag& wanted) {
            return std::ranges::any_of(value.items(), [&](const Tag& item) { return matches(item, wanted); });
        });
    }
    if (pattern.type() != TagType::compound) return pattern == value;
    for (std::size_t i = 0; i < pattern.keys().size(); ++i) {
        const auto* field = value.find(pattern.keys()[i]);
        if (!field || !matches(*field, pattern.items()[i])) return false;
    }
    return true;
}

bool selected(const Step& step, const Tag& value, std::size_t i, std::size_t length) {
    if (step.kind == Step::all) return true;
    if (step.kind == Step::filter) return matches(value, step.pattern);
    const auto at = step.position < 0 ? step.position + static_cast<int>(length) : step.position;
    return std::cmp_equal(at, i);
}

bool array(const Tag& value) {
    return value.type() == TagType::int_array || value.type() == TagType::long_array ||
           value.type() == TagType::byte_array;
}

namespace {
Tag number(const Tag& value, std::size_t index) {
    const auto n = value.array()[index];
    if (value.type() == TagType::byte_array) return Tag::byte(static_cast<std::int8_t>(n));
    if (value.type() == TagType::int_array) return Tag::int_(static_cast<std::int32_t>(n));
    return Tag::long_(n);
}

} // namespace

std::expected<Values, std::size_t> select(Tag root, std::span<const Step> path) {
    Values selected_values;
    selected_values.push_back(std::move(root));
    for (const auto& step : path) {
        Values next;
        for (const auto& parent : selected_values) {
            if (step.kind == Step::field) {
                if (const auto* value = parent.find(step.key)) next.push_back(*value);
            } else if (step.kind == Step::test) {
                if (matches(parent, step.pattern)) next.push_back(parent);
            } else if (parent.type() == TagType::list) {
                const auto& items = parent.items();
                for (std::size_t i = 0; i < items.size(); ++i) {
                    const auto& child = server::storage_element(items[i]);
                    if (selected(step, child, i, items.size())) next.push_back(child);
                }
            } else if (array(parent)) {
                const auto length = parent.array().size();
                for (std::size_t i = 0; i < length; ++i) {
                    if (!selected(step, Tag{}, i, length)) continue;
                    if (next.size() >= StorageValue::max_tags) return std::unexpected(std::size_t{});
                    next.push_back(number(parent, i));
                }
            }
            if (next.size() > StorageValue::max_tags) return std::unexpected(std::size_t{});
        }
        if (next.empty()) return std::unexpected(step.prefix);
        selected_values = std::move(next);
    }
    return selected_values;
}
} // namespace circuit::server::nbt_path

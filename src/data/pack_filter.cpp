// SPDX-License-Identifier: AGPL-3.0-only
#include "pack_filter.hpp"
#include <array>

namespace circuit::data {
namespace {
constexpr std::size_t max_pattern = 256;
constexpr std::string_view literals = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_/-";
constexpr std::string_view escapes = R"(\.^$?*+-_[]{}()|/)";
} // namespace

std::expected<PackFilter::Pattern, std::string> PackFilter::Pattern::compile(const auth::Json* expression) {
    Pattern out;
    if (!expression) return out; // An omitted field matches every value.
    if (expression->kind() != auth::Json::Kind::string) return std::unexpected("filter pattern must be a string");
    std::string_view s = expression->as_string();
    if (s.size() > max_pattern) return std::unexpected("filter pattern exceeds 256 bytes");
    if (s.starts_with('^')) {
        out.start = true;
        s.remove_prefix(1);
    }
    while (!s.empty()) {
        if (s == "$") {
            out.end = true;
            break;
        }
        char c = s.front();
        s.remove_prefix(1);
        if (c == '.') c = 0;
        else if (c == '\\') {
            if (s.empty() || !escapes.contains(s.front())) return std::unexpected("unsupported filter pattern escape");
            c = s.front();
            s.remove_prefix(1);
        } else if (!literals.contains(c)) return std::unexpected("unsupported filter pattern syntax");

        const bool star = s.starts_with('*'), plus = s.starts_with('+'), question = s.starts_with('?');
        if (star || plus || question) s.remove_prefix(1);
        out.atoms.push_back({c, star || question, star || plus});
    }
    return out;
}

std::expected<bool, std::string> PackFilter::Pattern::matches(std::string_view text, std::size_t& budget) const {
    const auto width = atoms.size() + 1;
    if (text.size() >= budget / width) return std::unexpected("filter matching budget exceeded");
    budget -= width * (text.size() + 1);

    // One row of the prefix match table. The next character either extends
    // a repeat, advances one atom or starts a new unanchored match. No
    // recursive matching or backtracking on operator-supplied expressions.
    std::array<bool, max_pattern + 1> row{};
    row[0] = true;
    for (std::size_t i = 0; i < atoms.size(); ++i) row[i + 1] = row[i] && atoms[i].optional;
    for (char c : text) {
        if (!end && row[atoms.size()]) return true;
        bool previous = row[0];
        row[0] = !start;
        for (std::size_t i = 0; i < atoms.size(); ++i) {
            const auto& a = atoms[i];
            const bool prior = row[i + 1];
            const bool consumes = (a.value == 0 || a.value == c) && (previous || (a.repeat && prior));
            row[i + 1] = consumes || (a.optional && row[i]);
            previous = prior;
        }
    }
    return row[atoms.size()];
}

std::expected<PackFilter, std::string> PackFilter::parse(const auth::Json& filter) {
    const auto* rules = filter.find("block");
    if (!rules || rules->kind() != auth::Json::Kind::array) return std::unexpected("filter.block must be an array");
    if (rules->items().size() > 128) return std::unexpected("filter.block exceeds 128 entries");
    PackFilter out;
    for (const auto& rule : rules->items()) {
        if (rule.kind() != auth::Json::Kind::object) return std::unexpected("filter.block entry must be an object");
        for (const auto& field : rule.members())
            if (field.first != "namespace" && field.first != "path") return std::unexpected("unknown filter.block field");
        auto name = Pattern::compile(rule.find("namespace"));
        if (!name) return std::unexpected(name.error());
        auto path = Pattern::compile(rule.find("path"));
        if (!path) return std::unexpected(path.error());
        out.namespaces_.push_back(std::move(*name));
        out.paths_.push_back(std::move(*path));
    }
    return out;
}

std::expected<bool, std::string> PackFilter::blocks(std::string_view name, std::string_view path, std::size_t& budget) const {
    const auto any = [&](const std::vector<Pattern>& patterns, std::string_view text) -> std::expected<bool, std::string> {
        for (const auto& pattern : patterns) {
            auto matched = pattern.matches(text, budget);
            if (!matched || *matched) return matched;
        }
        return false;
    };
    auto ns = any(namespaces_, name);
    if (!ns || !*ns) return ns;
    return any(paths_, path);
}

} // namespace circuit::data

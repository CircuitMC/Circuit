// SPDX-License-Identifier: AGPL-3.0-only
#include "pack_filter.hpp"
#include <array>
#include <charconv>
#include <optional>

namespace circuit::data {
namespace {
constexpr std::size_t max_pattern = 256;
constexpr std::string_view literals = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_/-";
constexpr std::string_view escapes = R"(\.^$?*+-_[]{}()|/&)";

using Characters = std::bitset<128>;
struct Unit {
    Characters characters;
    std::optional<unsigned> literal; // Only a single literal can be a range endpoint.
};

Characters interval(unsigned first, unsigned last) {
    Characters out;
    for (auto c = first; c <= last; ++c) out.set(c);
    return out;
}

std::expected<Unit, std::string> read_unit(std::string_view& s, bool in_class) {
    const auto unsupported = std::unexpected("invalid or unsupported filter pattern");
    if (s.empty()) return unsupported;
    auto c = static_cast<unsigned char>(s.front());
    s.remove_prefix(1);
    if (c == '\\') {
        if (s.empty()) return unsupported;
        c = static_cast<unsigned char>(s.front());
        s.remove_prefix(1);
        static const auto digits = interval('0', '9');
        static const auto word = digits | interval('a', 'z') | interval('A', 'Z') | Characters{}.set('_');
        static const auto space = interval('\t', '\r') | Characters{}.set(' ');
        switch (c) {
        case 'd': return Unit{digits, {}};
        case 'D': return Unit{~digits, {}};
        case 'w': return Unit{word, {}};
        case 'W': return Unit{~word, {}};
        case 's': return Unit{space, {}};
        case 'S': return Unit{~space, {}};
        case 't': c = '\t'; break;
        case 'n': c = '\n'; break;
        case 'r': c = '\r'; break;
        case 'f': c = '\f'; break;
        case 'x': case 'u': {
            const std::size_t n = c == 'x' ? 2 : 4;
            if (s.size() < n) return unsupported;
            unsigned value{};
            const auto result = std::from_chars(s.data(), s.data() + n, value, 16);
            if (result.ec != std::errc{} || result.ptr != s.data() + n || value > 127) return unsupported;
            c = static_cast<unsigned char>(value);
            s.remove_prefix(n);
            break;
        }
        default:
            if (!escapes.contains(static_cast<char>(c))) return unsupported;
        }
    } else if (in_class) {
        // Reject Java's nested classes and intersections as a whole.
        if (c < 32 || c >= 127 || c == '[' || (c == '&' && s.starts_with('&'))) return unsupported;
    } else if (c == '.') {
        return Unit{~Characters{}, {}};
    } else if (!literals.contains(static_cast<char>(c))) return unsupported;
    return Unit{Characters{}.set(c), c};
}

// Compile a class once, so matching any class still takes one transition.
std::expected<Characters, std::string> read_atom(std::string_view& s) {
    if (!s.starts_with('[')) {
        const auto unit = read_unit(s, false);
        if (!unit) return std::unexpected(unit.error());
        return unit->characters;
    }
    s.remove_prefix(1);
    const bool negate = s.starts_with('^');
    if (negate) s.remove_prefix(1);
    Characters out;
    // A ']' in the first position is literal. A '-' immediately before
    // the closing bracket is literal as well.
    do {
        const auto first = read_unit(s, true);
        if (!first) return std::unexpected(first.error());
        if (s.size() >= 2 && s[0] == '-' && s[1] != ']') {
            s.remove_prefix(1);
            const auto last = read_unit(s, true);
            if (!last || !first->literal || !last->literal || *first->literal > *last->literal)
                return std::unexpected("invalid or unsupported filter pattern range");
            out |= interval(*first->literal, *last->literal);
        } else out |= first->characters;
    } while (!s.starts_with(']'));
    s.remove_prefix(1);
    return negate ? ~out : out;
}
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
        auto characters = read_atom(s);
        if (!characters) return std::unexpected(characters.error());
        const bool star = s.starts_with('*'), plus = s.starts_with('+'), question = s.starts_with('?');
        if (star || plus || question) s.remove_prefix(1);
        out.atoms.push_back({*characters, star || question, star || plus});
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
    for (unsigned char c : text) {
        if (c >= 128) return std::unexpected("filter requires ASCII input");
        if (!end && row[atoms.size()]) return true;
        bool previous = row[0];
        row[0] = !start;
        for (std::size_t i = 0; i < atoms.size(); ++i) {
            const auto& a = atoms[i];
            const bool prior = row[i + 1];
            const bool consumes = a.characters[c] && (previous || (a.repeat && prior));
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

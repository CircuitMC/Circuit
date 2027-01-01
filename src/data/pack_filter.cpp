// SPDX-License-Identifier: AGPL-3.0-only
#include "pack_filter.hpp"
#include <charconv>
#include <optional>
#include <vector>

namespace circuit::data {
namespace {
constexpr std::size_t max_pattern = 256, max_steps = 4096;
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
        // A nested class and an intersection are read by the caller.
        if (c < 32 || c >= 127 || c == '[' || (c == '&' && s.starts_with('&'))) return unsupported;
    } else if (c == '.') {
        return Unit{~Characters{}, {}};
    } else if (!literals.contains(static_cast<char>(c))) return unsupported;
    return Unit{Characters{}.set(c), c};
}

// Compile a class once, so matching any class still takes one transition.
// The opening bracket is gone already.
std::expected<Characters, std::string> read_class(std::string_view& s, int depth = 0) {
    const auto unsupported = std::unexpected("invalid or unsupported filter pattern");
    if (depth > 16) return unsupported;
    const bool negate = s.starts_with('^');
    if (negate) s.remove_prefix(1);
    Characters all = ~Characters{}, out;
    bool empty = true;
    // A ']' in the first position is literal. A '-' immediately before
    // the closing bracket is literal as well.
    while (empty || !s.starts_with(']')) {
        if (s.starts_with("&&")) {
            if (empty || s.starts_with("&&]")) return unsupported;
            s.remove_prefix(2);
            all &= out;
            out.reset();
            continue;
        }
        if (s.starts_with('[')) {
            s.remove_prefix(1);
            const auto inner = read_class(s, depth + 1);
            if (!inner) return inner;
            out |= *inner;
            empty = false;
            continue;
        }
        const auto first = read_unit(s, true);
        if (!first) return std::unexpected(first.error());
        empty = false;
        if (s.size() >= 2 && s[0] == '-' && s[1] != ']') {
            s.remove_prefix(1);
            const auto last = read_unit(s, true);
            if (!last || !first->literal || !last->literal || *first->literal > *last->literal)
                return std::unexpected("invalid or unsupported filter pattern range");
            out |= interval(*first->literal, *last->literal);
        } else out |= first->characters;
    }
    s.remove_prefix(1);
    all &= out;
    return negate ? ~all : all;
}

// Alternatives of sequences of repeated atoms, written out as steps from the
// end to the front: each part is given the step that follows it.
template <class Step>
class Builder {
public:
    Builder(std::string_view text, std::vector<Step>& steps) : s_(text), steps_(steps) {}

    struct Node {
        enum Kind { characters, start, end, sequence, either, repeat } kind{};
        Characters set{};
        std::vector<Node> parts{};
        unsigned low{}, high{}; // of a repeat
        bool limited{true};
    };

    std::optional<Node> read() {
        auto all = alternatives(0);
        if (!all || !s_.empty()) return {};
        return all;
    }
    std::optional<std::uint16_t> write(const Node& node, std::uint16_t next) {
        switch (node.kind) {
        case Node::characters: return step({Step::characters, node.set, next});
        case Node::start: return step({Step::start, {}, next});
        case Node::end: return step({Step::end, {}, next});
        case Node::sequence:
            for (auto i = node.parts.size(); i-- > 0;) {
                const auto at = write(node.parts[i], next);
                if (!at) return {};
                next = *at;
            }
            return next;
        case Node::either: {
            std::optional<std::uint16_t> way;
            for (auto i = node.parts.size(); i-- > 0;) {
                const auto at = write(node.parts[i], next);
                if (!at) return {};
                way = way ? step({Step::fork, {}, *at, *way}) : at;
                if (!way) return {};
            }
            return way;
        }
        case Node::repeat: {
            const auto& part = node.parts.front();
            if (!node.limited) {
                const auto loop = step({Step::fork, {}, next, next});
                const auto body = loop ? write(part, *loop) : loop;
                if (!body) return {};
                steps_[*loop].next = *body;
                next = *loop;
            } else {
                const auto out = next;
                for (auto i = node.low; i < node.high; ++i) {
                    const auto body = write(part, next);
                    const auto fork = body ? step({Step::fork, {}, *body, out}) : body;
                    if (!fork) return {};
                    next = *fork;
                }
            }
            for (unsigned i = 0; i < node.low; ++i) {
                const auto at = write(part, next);
                if (!at) return {};
                next = *at;
            }
            return next;
        }
        }
        return {};
    }

private:
    std::string_view s_;
    std::vector<Step>& steps_;

    bool take(std::string_view word) {
        if (!s_.starts_with(word)) return false;
        s_.remove_prefix(word.size());
        return true;
    }
    std::optional<std::uint16_t> step(Step made) {
        if (steps_.size() >= max_steps) return {};
        steps_.push_back(std::move(made));
        return static_cast<std::uint16_t>(steps_.size() - 1);
    }
    std::optional<Node> alternatives(int depth) {
        Node all{.kind = Node::either};
        do {
            Node row{.kind = Node::sequence};
            while (!s_.empty() && s_.front() != '|' && s_.front() != ')') {
                auto part = repeated(depth);
                if (!part) return {};
                row.parts.push_back(std::move(*part));
            }
            all.parts.push_back(std::move(row));
        } while (take("|"));
        return all;
    }
    std::optional<Node> atom(int depth) {
        if (take("^")) return Node{.kind = Node::start};
        if (take("$")) return Node{.kind = Node::end};
        if (take("(")) {
            // Looking around, flags and atomic groups are left out.
            if (depth >= 32 || (s_.starts_with('?') && !take("?:"))) return {};
            auto inner = alternatives(depth + 1);
            if (!inner || !take(")")) return {};
            return inner;
        }
        const auto set = take("[") ? read_class(s_) : read_unit(s_, false).transform([](const Unit& u) { return u.characters; });
        if (!set) return {};
        return Node{.set = *set};
    }
    std::optional<unsigned> number() {
        unsigned value{};
        const auto [end, error] = std::from_chars(s_.data(), s_.data() + s_.size(), value);
        if (error != std::errc{} || value > max_steps) return {};
        s_.remove_prefix(static_cast<std::size_t>(end - s_.data()));
        return value;
    }
    std::optional<Node> repeated(int depth) {
        auto part = atom(depth);
        if (!part) return {};
        Node many{.kind = Node::repeat};
        if (take("*")) many.limited = false;
        else if (take("+")) many.low = 1, many.limited = false;
        else if (take("?")) many.high = 1;
        else if (take("{")) {
            const auto low = number();
            if (!low) return {};
            many.low = many.high = *low;
            if (take(",")) {
                if (s_.starts_with('}')) many.limited = false;
                else if (const auto high = number(); high && *high >= *low) many.high = *high;
                else return {};
            }
            if (!take("}")) return {};
        } else return part;
        // A lazy search finds the same texts. A possessive one does not.
        (void)take("?");
        if (!s_.empty() && std::string_view("*+?{").contains(s_.front())) return {};
        many.parts.push_back(std::move(*part));
        return many;
    }
};
} // namespace

std::expected<PackFilter::Pattern, std::string> PackFilter::Pattern::compile(const auth::Json* expression) {
    Pattern out;
    out.steps.push_back({Step::found});
    if (!expression) return out; // An omitted field matches every value.
    if (expression->kind() != auth::Json::Kind::string) return std::unexpected("filter pattern must be a string");
    const std::string_view s = expression->as_string();
    if (s.size() > max_pattern) return std::unexpected("filter pattern exceeds 256 bytes");
    Builder<Step> builder(s, out.steps);
    const auto read = builder.read();
    if (!read) return std::unexpected("invalid or unsupported filter pattern");
    const auto first = builder.write(*read, 0);
    if (!first) return std::unexpected("filter pattern is too long with its repetitions");
    // The last step is where a search begins.
    if (*first + 1u != out.steps.size()) out.steps.push_back({Step::fork, {}, *first, *first});
    return out;
}

std::expected<bool, std::string> PackFilter::Pattern::matches(std::string_view text, std::size_t& budget) const {
    const auto width = steps.size();
    if (text.size() >= budget / width) return std::unexpected("filter matching budget exceeded");
    budget -= width * (text.size() + 1);

    // All ways are followed together, one character at a time. No recursive
    // matching or backtracking on operator-supplied expressions.
    std::vector<std::size_t> visited(steps.size(), SIZE_MAX);
    std::vector<std::uint16_t> now, then, open;
    const auto follow = [&](std::uint16_t from, std::size_t at, std::vector<std::uint16_t>& into) {
        open.push_back(from);
        while (!open.empty()) {
            const auto i = open.back();
            open.pop_back();
            if (visited[i] == at) continue;
            visited[i] = at;
            const auto& step = steps[i];
            switch (step.kind) {
            case Step::found: return true;
            case Step::characters: into.push_back(i); break;
            case Step::fork:
                open.push_back(step.other);
                open.push_back(step.next);
                break;
            case Step::start: if (at == 0) open.push_back(step.next); break;
            case Step::end: if (at == text.size()) open.push_back(step.next); break;
            }
        }
        return false;
    };
    for (std::size_t at = 0;; ++at) {
        // A search starts anew at every character.
        if (follow(static_cast<std::uint16_t>(steps.size() - 1), at, now)) return true;
        if (at == text.size()) return false;
        const auto c = static_cast<unsigned char>(text[at]);
        if (c >= 128) return std::unexpected("filter requires ASCII input");
        then.clear();
        for (const auto i : now)
            if (steps[i].set[c] && follow(steps[i].next, at + 1, then)) return true;
        std::swap(now, then);
    }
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

// SPDX-License-Identifier: AGPL-3.0-only
#include "command_node.hpp"
#include "../server/access_command.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <ranges>
#include <span>
#include <stdexcept>

namespace circuit::view {
namespace {
using menu_detail::Node;
using menu_detail::Parser;

constexpr std::string_view legacy_tree =
#include "command_tree_1_21_4.inc"
    ;
constexpr std::string_view modern_tree =
#include "command_tree_1_21_8.inc"
    ;

struct Row {
    Node node;
    std::uint8_t level{}; // beyond what the parent requires
};

std::int32_t number(std::string_view text) {
    std::int32_t value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) throw std::logic_error("invalid command table");
    return value;
}

Row parse_row(std::string_view line) {
    std::array<std::string_view, 8> f;
    std::size_t count{};
    for (const auto part : std::views::split(line, ' ')) {
        if (count == f.size()) throw std::logic_error("invalid command table");
        f[count++] = std::string_view(part.begin(), part.end());
    }
    if (count != f.size()) throw std::logic_error("invalid command table");
    const auto has = [&](std::size_t i) { return f[i] != "."; };
    Row row;
    auto& node = row.node;
    node.flags = static_cast<std::uint8_t>(number(f[0]));
    if (has(1)) node.name = f[1];
    if (has(2)) {
        // Usage lines only need to know that this is an argument.
        node.parser = node.name == "gamemode" ? Parser::mode : Parser::resource;
        auto& recorded = node.recorded.emplace(number(f[2]));
        if (has(3))
            for (std::size_t i = 0; i + 1 < f[3].size(); i += 2) {
                unsigned value{};
                std::from_chars(f[3].data() + i, f[3].data() + i + 2, value, 16);
                recorded.properties.push_back(static_cast<std::byte>(value));
            }
        if (has(4)) recorded.suggestions = f[4];
    }
    if (has(5)) node.redirect = number(f[5]);
    if (has(6)) row.level = static_cast<std::uint8_t>(number(f[6]));
    if (has(7))
        for (const auto part : std::views::split(f[7], ',')) {
            const std::string_view span(part.begin(), part.end());
            const auto dash = span.find('-');
            const auto first = number(span.substr(0, dash));
            const auto last = dash == span.npos ? first : number(span.substr(dash + 1));
            for (auto i = first; i <= last; ++i) node.children.push_back(i);
        }
    return row;
}

std::vector<Row> parse_table(std::string_view text) {
    std::vector<Row> rows;
    for (const auto part : std::views::split(text, '\n'))
        if (const std::string_view line(part.begin(), part.end()); !line.empty()) rows.push_back(parse_row(line));
    return rows;
}
} // namespace

bool unknown_command(const contracts::VersionBundle& bundle, std::string_view line) {
    static const auto legacy = parse_table(legacy_tree), modern = parse_table(modern_tree);
    if (bundle.protocol != 772 && bundle.protocol != 769) return false;
    const auto& rows = bundle.protocol == 772 ? modern : legacy;
    const auto trimmed = line.find_last_not_of(' ');
    line = line.substr(0, trimmed == line.npos ? 0 : trimmed + 1);
    for (std::int32_t at = 0;;) {
        if (rows[at].node.redirect >= 0) at = rows[at].node.redirect;
        const auto& children = rows[at].node.children;
        const auto space = line.find(' ');
        const auto word = line.substr(0, space);
        const auto next = std::ranges::find(children, word, [&](auto i) { return std::string_view(rows[i].node.name); });
        // An argument can carry the same name as the word. Its flag is two.
        if (next == children.end() || (rows[*next].node.flags & 3) != 1)
            return std::ranges::none_of(children, [&](auto i) { return (rows[i].node.flags & 3) == 2; });
        at = *next;
        if (space == line.npos) return !(rows[at].node.flags & 4);
        line.remove_prefix(space + 1);
    }
}

// The smaller menu uses the same loot parsers as the full operator tree.
// This branch has no redirects and no extra permission levels below its root.
void append_loot_arguments(const contracts::VersionBundle& bundle, std::vector<Node>& nodes, std::int32_t root) {
    const auto rows = parse_table(bundle.protocol == 772 ? modern_tree : legacy_tree);
    const auto loot = std::ranges::find(rows.front().node.children, "loot", [&](auto id) { return rows[id].node.name; });
    if (loot == rows.front().node.children.end()) throw std::logic_error("missing loot branch");
    const auto append = [&](auto& self, std::int32_t parent, std::int32_t source) -> void {
        for (const auto index : rows[source].node.children) {
            const auto next = static_cast<std::int32_t>(nodes.size());
            nodes[parent].children.push_back(next);
            nodes.push_back(rows[index].node);
            nodes.back().children.clear();
            self(self, next, index);
        }
    };
    append(append, root, *loot);
}

std::vector<Node> recorded_tree(const contracts::VersionBundle& bundle, const ExtraCommands& extra) {
    const bool modern = bundle.protocol == 772;
    auto rows = parse_table(modern ? modern_tree : legacy_tree);
    const auto child = [&](std::int32_t parent, std::string_view name) {
        const auto& children = rows[parent].node.children;
        const auto found = std::ranges::find(children, name, [&](auto i) { return std::string_view(rows[i].node.name); });
        return found == children.end() ? -1 : *found;
    };
    const auto hide = [&](std::string_view path) {
        std::int32_t parent{};
        for (auto split = path.find(' '); split != path.npos && parent >= 0; split = path.find(' ')) {
            parent = child(parent, path.substr(0, split));
            path.remove_prefix(split + 1);
        }
        if (parent < 0) return;
        if (const auto last = child(parent, path); last >= 0) std::erase(rows[parent].node.children, last);
    };
    if (!extra.packs) for (auto path : {"reload", "datapack"}) hide(path);
    if (!extra.recipes) for (auto path : {"recipe", "advancement"}) hide(path);
    if (!extra.loot) hide("loot");
    if (extra.minecart_improvements) {
        // The experiment adds one rule at its place in the rule list.
        const auto rule = child(0, "gamerule");
        const auto value = static_cast<std::int32_t>(rows.size());
        Row argument;
        argument.node.name = "value";
        argument.node.flags = 6;
        argument.node.parser = Parser::integer;
        argument.node.range = gameplay::game_rule_range("minecartMaxSpeed");
        rows.push_back(std::move(argument));
        Row literal;
        literal.node.name = "minecartMaxSpeed";
        literal.node.flags = 5;
        literal.node.children = {value};
        rows.push_back(std::move(literal));
        auto& children = rows[rule].node.children;
        const auto at = std::ranges::find_if(children, [&](auto i) { return rows[i].node.name > "minecartMaxSpeed"; });
        children.insert(at, value + 1);
    }
    std::erase_if(rows.front().node.children, [&](auto i) { return server::access::required(rows[i].node.name) > extra.permission; });
    for (auto& row : rows) std::erase_if(row.node.children, [&](auto i) { return rows[i].level > extra.permission; });

    // Breadth first, as the server numbers what is left.
    std::vector<std::int32_t> order{0}, indices(rows.size(), -1);
    indices.front() = 0;
    const auto enqueue = [&](std::int32_t id) {
        if (indices[id] >= 0) return;
        indices[id] = static_cast<std::int32_t>(order.size());
        order.push_back(id);
    };
    for (std::size_t i = 0; i < order.size(); ++i) {
        const auto& node = rows[order[i]].node;
        for (const auto next : node.children) enqueue(next);
        if (node.redirect >= 0) enqueue(node.redirect);
    }
    std::vector<Node> result;
    result.reserve(order.size());
    for (const auto index : order) {
        auto& node = rows[index].node;
        for (auto& next : node.children) next = indices[next];
        if (node.redirect >= 0) node.redirect = indices[node.redirect];
        result.push_back(std::move(node));
    }
    return result;
}
} // namespace circuit::view

// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "difficulty.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/packets.hpp>
#include <stdexcept>

namespace circuit::view {
namespace {

// Parser IDs in both observed protocols. Literals carry no parser on the wire.
enum class Parser : std::int32_t { literal = -1, boolean = 0, integer = 3, column = 9 };

struct Node {
    std::string_view name;
    std::uint8_t flags{};
    Parser parser{Parser::literal};
    gameplay::GameRuleRange range{};
    std::vector<std::int32_t> children{};

    void write(protocol::Writer& out) const {
        out.u8(flags).varint(static_cast<std::int32_t>(children.size()));
        for (auto child : children) out.varint(child);
        if (!name.empty()) out.string(name);
        if (parser == Parser::literal) return;
        out.varint(static_cast<std::int32_t>(parser));
        if (parser == Parser::integer) {
            const bool low = range.min != INT32_MIN, high = range.max != INT32_MAX;
            out.u8((low ? 1 : 0) | (high ? 2 : 0));
            if (low) out.i32(range.min);
            if (high) out.i32(range.max);
        }
    }
};
} // namespace

net::Bytes local_command_tree(const contracts::VersionBundle& bundle, std::optional<std::uint8_t> difficulty) {
    const auto* ids = protocol::PacketIds::for_protocol(bundle.protocol);
    if (!ids) throw std::invalid_argument("unknown protocol for local command tree");
    const bool modern = bundle.protocol == 772;
    std::vector<Node> nodes(1); // root
    const auto add = [&](std::int32_t parent, std::string_view name, bool executable = false,
                         Parser parser = Parser::literal, gameplay::GameRuleRange range = {}) {
        const auto index = static_cast<std::int32_t>(nodes.size());
        nodes[parent].children.push_back(index);
        std::uint8_t flags = parser == Parser::literal ? 1 : 2;
        if (executable) flags |= 4;
        if (modern && parent == 0) flags |= 0x20; // allows restricted
        nodes.push_back({name, flags, parser, range});
        return index;
    };

    // Keep the original order of the supported branches and their children.
    // The version schema already lists rules in declaration order.
    const auto settings = difficulty ? add(0, "difficulty", true) : 0;
    const auto force = add(0, "forceload");
    const auto rule = add(0, "gamerule");
    if (difficulty)
        for (auto name : difficulty_names) add(settings, name, true);
    const auto load = add(force, "add");
    const auto remove = add(force, "remove");
    const auto query = add(force, "query", true);
    std::vector<std::pair<std::int32_t, const contracts::GameRule*>> rules;
    for (const auto& r : bundle.schema.game_rules)
        if (!r.experimental) rules.emplace_back(add(rule, r.name, true), &r);

    // In 769 the unbounded integer leaf is shared with an earlier command
    // outside this projection. It still precedes the column arguments.
    const auto shared = static_cast<std::int32_t>(nodes.size());
    if (!modern) nodes.push_back({"value", 6, Parser::integer});
    const auto from = add(load, "from", true, Parser::column);
    const auto clear_from = add(remove, "from", true, Parser::column);
    add(remove, "all", true);
    add(query, "pos", true, Parser::column);
    for (const auto& [parent, r] : rules) {
        if (r->type == contracts::GameRuleType::boolean) {
            add(parent, "value", true, Parser::boolean);
        } else {
            const auto range = gameplay::game_rule_range(r->name);
            if (!modern && range.min == INT32_MIN && range.max == INT32_MAX)
                nodes[parent].children.push_back(shared);
            else add(parent, "value", true, Parser::integer, range);
        }
    }
    add(from, "to", true, Parser::column);
    add(clear_from, "to", true, Parser::column);

    protocol::Writer out;
    out.varint(ids->id(protocol::State::play, protocol::Bound::clientbound, "commands"));
    out.varint(static_cast<std::int32_t>(nodes.size()));
    for (const auto& node : nodes) node.write(out);
    return out.varint(0).take();
}

} // namespace circuit::view

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_help.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/codec.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::view {
namespace menu_detail {

// The later parser IDs shift by one between these protocols.
enum class Parser : std::int32_t {
    tick_rate = -4, phrase = -3, word = -2, literal = -1, boolean = 0, decimal = 1, scale = 2, integer = 3, greedy = 5, entity = 6, profile = 7, position = 8, column = 9, vector = 10, block = 12,
    stack = 14, predicate = 15, color = 16, component = 17, style = 18, message = 19, nbt = 20, nbt_tag = 21, nbt_path = 22, objective = 23, criteria = 24, operation = 25, particle = 26, angle = 27, rotation = 28, scoreboard_slot = 29, score_holder = 30, team = 32, item_slot = 33, resource = 35,
    anchor = 37, mode = 41, time = 42, place = 43, structure = 44, attribute = 45, recipe = 46, advancement = 47, loot_table = 50, dialog = 54, hex_color = 55
};

struct Node {
    std::string name;
    std::uint8_t flags{};
    Parser parser{Parser::literal};
    gameplay::GameRuleRange range{};
    std::vector<std::int32_t> children{};
    std::int32_t redirect{-1};
    std::uint8_t entity_flags{};
    // Declarations taken from a recorded tree keep their parser as it was
    // sent: the id, its properties and the suggestion type.
    struct Recorded {
        std::int32_t id;
        std::vector<std::byte> properties;
        std::string suggestions;
    };
    std::optional<Recorded> recorded{};

    void write(protocol::Writer& out, bool modern) const {
        out.u8(flags).varint(static_cast<std::int32_t>(children.size()));
        for (auto child : children) out.varint(child);
        if (redirect >= 0) out.varint(redirect);
        if (!name.empty()) out.string(name);
        if (parser == Parser::literal) return;
        if (recorded) {
            out.varint(recorded->id).raw(recorded->properties);
            if (flags & 0x10) out.string("minecraft:" + recorded->suggestions);
            return;
        }
        const auto id = static_cast<std::int32_t>(parser == Parser::advancement ? Parser::recipe : parser);
        if (parser == Parser::tick_rate) out.varint(1).u8(3).f32(1.0f).f32(10000.0f);
        else if (parser == Parser::word) out.varint(5).varint(0);
        else if (parser == Parser::phrase) out.varint(5).varint(1);
        else if (parser == Parser::loot_table) out.varint(modern ? 52 : 50);
        else if (parser == Parser::hex_color) out.varint(17);
        else out.varint(id + (modern && parser >= Parser::component ? 1 : 0));
        if (parser == Parser::greedy) out.varint(2); // brigadier:string, greedy phrase
        if (parser == Parser::entity || parser == Parser::score_holder) out.u8(entity_flags);
        if (parser == Parser::scale) out.u8(0); // unbounded Brigadier double
        if (parser == Parser::place) out.string("minecraft:point_of_interest_type");
        if (parser == Parser::structure) out.string("minecraft:worldgen/structure");
        if (parser == Parser::attribute) out.string("minecraft:attribute");
        if (parser == Parser::recipe) out.string("minecraft:recipe");
        if (parser == Parser::advancement) out.string("minecraft:advancement");
        if (parser == Parser::time) out.i32(range.min);
        if (parser == Parser::decimal) {
            out.u8(range.max == INT32_MAX ? 1 : 3).f32(0);
            if (range.max != INT32_MAX) out.f32(static_cast<float>(range.max));
        }
        if (parser == Parser::integer) {
            const bool low = range.min != INT32_MIN, high = range.max != INT32_MAX;
            out.u8((low ? 1 : 0) | (high ? 2 : 0));
            if (low) out.i32(range.min);
            if (high) out.i32(range.max);
        }
        if (flags & 0x10)
            out.string(name == "sound" ? "minecraft:available_sounds" : "minecraft:ask_server");
    }
};
} // namespace menu_detail

struct CommandHelp {
    std::vector<menu_detail::Node> nodes;
    bool messages;
    ExtraCommands extra;
    bool adventure;
};

// The recorded tree of the target version without the commands Circuit does
// not have and those above the player's level, numbered like the original.
[[nodiscard]] std::vector<menu_detail::Node> recorded_tree(const contracts::VersionBundle&, const ExtraCommands&);
// Whether a line cannot be a command of the official server: one of its
// literals is unknown, or it ends too early. Arguments are not read.
[[nodiscard]] bool unknown_command(const contracts::VersionBundle&, std::string_view line);
void append_loot_arguments(const contracts::VersionBundle&, std::vector<menu_detail::Node>&, std::int32_t root);
} // namespace circuit::view

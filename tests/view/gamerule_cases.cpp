// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

const Tag& field(const Tag& tag, std::string_view name) {
    const auto* value = tag.find(name);
    require(value != nullptr, name);
    return *value;
}

std::vector<Tag> messages(Host& h) {
    std::vector<Tag> result;
    for (const auto& packet : h.selected({h.packet("system_chat")})) {
        protocol::Reader in(packet);
        require(in.varint() == h.packet("system_chat"), "system message");
        result.push_back(protocol::nbt::read_network(in).value());
        require(in.boolean() == false && !in.remaining(), "complete reply outside the action bar");
    }
    return result;
}

std::string translation(const Tag& tag) {
    auto out = field(tag, "translate").text();
    if (const auto* args = tag.find("with")) {
        const bool bounds = out.starts_with("argument.integer.");
        require(args->element() == (bounds ? TagType::int_ : TagType::string), "typed command arguments");
        for (const auto& value : args->items()) out += " " + (bounds ? std::to_string(value.integer()) : value.text());
    }
    return out;
}

const Tag& red_part(const Tag& tag) {
    const auto& parts = field(tag, "extra").items();
    require(field(tag, "color").text() == "red" && field(tag, "text").text().empty() && parts.size() == 1,
            "red wrapper around error or context");
    return parts.front();
}

std::string context(const Tag& tag, std::string_view input, bool modern) {
    const auto& line = red_part(tag);
    const auto& click = field(line, modern ? "click_event" : "clickEvent");
    require(field(line, "color").text() == "gray" && field(line, "text").text().empty() &&
            field(click, "action").text() == "suggest_command" &&
            field(click, modern ? "command" : "value").text() == "/" + std::string(input), "suggest original command");
    const auto& parts = field(line, "extra").items();
    require(!parts.empty() && translation(parts.back()) == "command.context.here" &&
            field(parts.back(), "italic").integer() == 1 && field(parts.back(), "color").text() == "red", "cursor marker");
    std::string out;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        const auto& text = field(parts[i], "text").text();
        if (const auto* underline = parts[i].find("underlined")) {
            require(underline->integer() == 1 && field(parts[i], "color").text() == "red", "red underlined suffix");
            out += "[" + text + "]";
        } else out += text;
    }
    return out;
}

CIRCUIT_TEST("gamerule matches both versions' command replies and error contexts in input order") {
    // gamerule-compare.js, including significant spaces. Brackets mark the underlined suffix.
    struct Example { std::string_view input, response, hint{}; };
    constexpr Example examples[]{
        {"gamerule spawnChunkRadius", "commands.gamerule.query spawnChunkRadius 2"},
        {"gamerule spawnChunkRadius 33", "argument.integer.big 32 33", "...unkRadius [33]"},
        {"gamerule spawnChunkRadius -1", "argument.integer.low 0 -1", "...unkRadius [-1]"},
        {"gamerule spawnChunkRadius 3", "commands.gamerule.set spawnChunkRadius 3"},
        {"gamerule spawnChunkRadius 2", "commands.gamerule.set spawnChunkRadius 2"},
        {"gamerule randomTickSpeed -5", "commands.gamerule.set randomTickSpeed -5"},
        {"gamerule randomTickSpeed 3", "commands.gamerule.set randomTickSpeed 3"},
        {"gamerule randomTickSpeed x", "parsing.int.expected", "...TickSpeed [x]"},
        {"gamerule randomTickSpeed 5x", "command.expected.separator", "...ickSpeed 5[x]"},
        {"gamerule randomTickSpeed 2147483648", "parsing.int.invalid 2147483648", "...TickSpeed [2147483648]"},
        {"gamerule randomTickSpeed 1.5", "parsing.int.invalid 1.5", "...TickSpeed [1.5]"},
        {"gamerule randomTickSpeed -2147483648", "commands.gamerule.set randomTickSpeed -2147483648"},
        {"gamerule randomTickSpeed", "commands.gamerule.query randomTickSpeed -2147483648"},
        {"gamerule randomTickSpeed 3", "commands.gamerule.set randomTickSpeed 3"},
        {"gamerule doDaylightCycle maybe", "parsing.bool.invalid maybe", "...ightCycle [maybe]"},
        {"gamerule doDaylightCycle TRUE", "parsing.bool.invalid TRUE", "...ightCycle [TRUE]"},
        {"gamerule doDaylightCycle 1", "parsing.bool.invalid 1", "...ightCycle [1]"},
        {"gamerule doDaylightCycle false", "commands.gamerule.set doDaylightCycle false"},
        {"gamerule doDaylightCycle", "commands.gamerule.query doDaylightCycle false"},
        {"gamerule doDaylightCycle true", "commands.gamerule.set doDaylightCycle true"},
        {"gamerule noSuchRule 1", "command.unknown.argument", "gamerule [noSuchRule 1]"},
        {"gamerule noSuchRule", "command.unknown.argument", "gamerule [noSuchRule]"},
        {"gamerule spawnChunkRadius 3 4", "command.unknown.argument", "...kRadius 3 [4]"},
        {"gamerule minecartMaxSpeed 4", "command.unknown.argument", "gamerule [minecartMaxSpeed 4]"},
        {"gamerule", "command.unknown.command", "gamerule"},
        {"gamerule keepInventory true", "commands.gamerule.set keepInventory true"},
        {"gamerule keepInventory false", "commands.gamerule.set keepInventory false"},
        {"gamerule doDaylightCycle \"true\"", "commands.gamerule.set doDaylightCycle true"},
        {"gamerule doDaylightCycle \"maybe\"", "parsing.bool.invalid maybe", "...ightCycle [\"maybe\"]"},
        {"gamerule doDaylightCycle \"tru", "parsing.quote.expected.end", "...Cycle \"tru"},
        {"gamerule doDaylightCycle \"a\\qb\"", "parsing.quote.escape q", "...tCycle \"a\\[qb\"]"},
        {"gamerule doDaylightCycle 'false'", "commands.gamerule.set doDaylightCycle false"},
        {"gamerule doDaylightCycle true!", "command.expected.separator", "...Cycle true[!]"},
        {"gamerule doDaylightCycle tr-ue", "parsing.bool.invalid tr-ue", "...ightCycle [tr-ue]"},
        {"gamerule doDaylightCycle \"\"", "parsing.bool.expected", "...htCycle \"\""},
        {"gamerule randomTickSpeed -", "parsing.int.invalid -", "...TickSpeed [-]"},
        {"gamerule randomTickSpeed +5", "parsing.int.expected", "...TickSpeed [+5]"},
        {"gamerule randomTickSpeed 007", "commands.gamerule.set randomTickSpeed 7"},
        {"gamerule randomTickSpeed 3 ", "command.unknown.argument", "...ickSpeed 3[ ]"},
        {"gamerule randomTickSpeed ", "command.unknown.argument", "...mTickSpeed[ ]"},
        {"gamerule  randomTickSpeed", "command.unknown.argument", "gamerule [ randomTickSpeed]"},
        {"gamerule randomTickSpeedx 5", "command.unknown.argument", "gamerule [randomTickSpeedx 5]"},
        {"gamerule ", "command.unknown.argument", "gamerule[ ]"},
        {"gamerule doDaylightCycle true", "commands.gamerule.set doDaylightCycle true"},
        {"gamerule randomTickSpeed 3", "commands.gamerule.set randomTickSpeed 3"},
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.selected({});
        const auto start = h.queue.next_admission();
        for (const auto& e : examples) h.command(e.input);
        h.tick();
        const auto replies = messages(h);
        require(replies.size() == 72, "45 replies and 27 contexts");
        std::size_t at = 0;
        for (const auto& e : examples) {
            const auto& reply = replies.at(at++);
            require(translation(e.hint.empty() ? reply : red_part(reply)) == e.response, e.input);
            if (!e.hint.empty()) require(context(replies.at(at++), e.input, h.bundle.protocol == 772) == e.hint, e.input);
        }
        require(h.queue.next_admission() == start + 15 && h.engine->dump().game_rules.empty(),
                "only valid sets enter the queue, ending at defaults");
    }
}

CIRCUIT_TEST("gamerule uses restored values, respects the command gate and checks version-specific rules") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        WorldDump initial{};
        initial.next_entity_id = 1;
        initial.entity_namespace = ns;
        initial.game_rules = {{"randomTickSpeed", 7}};
        for (const bool enabled : {false, true}) {
            Host h(version, player_rules, &initial, 1, enabled);
            h.join();
            h.tick();
            h.selected({});
            h.command("gamerule randomTickSpeed");
            h.command("gamerule randomTickSpeed 9x");
            h.command("gamerule randomTickSpeed");
            h.command("gamerule keepInventory 'true'");
            h.command("gamerule locatorBar");
            h.tick();
            const auto replies = messages(h);
            const auto stored = h.engine->dump().game_rules;
            if (!enabled) {
                require(replies.empty() && stored == initial.game_rules, "no commands without explicit opt-in");
                continue;
            }
            require(replies.size() == (h.bundle.protocol == 769 ? 7u : 6u), "version-specific reply count");
            require(translation(replies.at(0)) == "commands.gamerule.query randomTickSpeed 7" &&
                    translation(replies.at(3)) == translation(replies[0]), "invalid write leaves restored value intact");
            require(stored.at("randomTickSpeed") == 7 && stored.at("keepInventory") == 1, "persist validated changes");
            if (h.bundle.protocol == 769)
                require(translation(red_part(replies.at(5))) == "command.unknown.argument", "no locator bar on 769");
            else require(translation(replies.at(5)) == "commands.gamerule.query locatorBar true", "locator bar on 772");
        }
    }
}

CIRCUIT_TEST("gamerule queries share admitted changes between players but replies stay with the sender") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, identity_rules, nullptr, 0, true);
        h.join();
        auto other = h.network.connect(h.bundle.protocol);
        h.network.admit({other, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(other->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.selected({});
        std::size_t offset{};
        h.selected(other->id(), offset, {});
        h.command("gamerule spawnChunkRadius 0");
        h.network.receive(other->id(), h.play("chat_command").string("gamerule spawnChunkRadius 32", 32767).take());
        h.command("gamerule spawnChunkRadius");
        h.tick();
        const auto first = messages(h);
        require(first.size() == 2 && translation(first.front()) == "commands.gamerule.set spawnChunkRadius 0" &&
                translation(first.back()) == "commands.gamerule.query spawnChunkRadius 32", "same-batch world view");
        require(h.selected(other->id(), offset, {h.packet("system_chat")}).size() == 1 &&
                h.engine->dump().game_rules.at("spawnChunkRadius") == 32, "no leaked queries or replies");
    }
}
} // namespace
} // namespace circuit::test::avatar

// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include <limits>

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

CIRCUIT_TEST("local game rule and clock replies follow sendCommandFeedback without an operator menu") {
    // tests/fixtures/commands/talk_quiet-*.txt on both official servers.
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.selected({});
        h.command("gamerule sendCommandFeedback false");
        h.command("time query daytime");
        h.command("gamerule sendCommandFeedback");
        h.tick();
        require(messages(h).empty() && h.engine->dump().game_rules.at("sendCommandFeedback") == 0,
                "the write and both queries are quiet");
        h.command("gamerule doDaylightCycle maybe");
        h.command("gamerule sendCommandFeedback true");
        h.tick();
        const auto replies = messages(h);
        require(replies.size() == 3 && translation(red_part(replies[0])) == "parsing.bool.invalid maybe" &&
                translation(replies[2]) == "commands.gamerule.set sendCommandFeedback true",
                "errors stay visible and enabling feedback confirms itself");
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

void local_refusal(const Tag& reply) {
    require(!reply.find("translate") && field(reply, "color").text() == "red" &&
            field(reply, "text").text().starts_with("Circuit"), "local rejection without a game success or syntax error");
}

CIRCUIT_TEST("gamerule checks the world spawn ticket when a saved player returns far from spawn") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto home : {Vec3{world_border - 255.5, 0, 0.5}, Vec3{0.5, 0, -world_border + 255.5}}) {
            WorldDump initial{};
            initial.next_entity_id = 1;
            initial.entity_namespace = ns;
            auto& saved = initial.players.emplace_back();
            saved.player = player;
            saved.avatar.emplace().position = spawn;
            Host h(version, player_rules, &initial);
            int calls = 0;
            view::Sessions::Config config{2, 2, 1, 64, 1000, [&](const auto&) {
                ++calls;
                return home;
            }};
            config.allow_local_commands = true;
            view::Sessions sessions(h.bundle, std::move(config), h.queue);
            sessions.restore(initial);
            const auto tick = [&] {
                sessions.process(h.network, h.out, *h.engine);
                sessions.prepare_tick(*h.engine);
                h.engine->advance(h.queue.drain());
                sessions.publish(*h.engine, h.out);
                h.out.flush();
            };
            h.join();
            tick();
            require(sessions.find(h.id)->position == spawn, "return at the saved position");
            h.selected({});
            const auto first = h.queue.next_admission();
            h.command("gamerule spawnChunkRadius 32");
            h.command("gamerule spawnChunkRadius");
            tick();
            const auto refused = messages(h);
            require(refused.size() == 2 && translation(refused.back()) == "commands.gamerule.query spawnChunkRadius 2" &&
                    h.queue.next_admission() == first && h.engine->dump().game_rules.empty(), "no change beyond the border");
            local_refusal(refused.front());

            // The outer loaded column for radius 14 still fits. Radius 15 crosses the border.
            h.command("gamerule spawnChunkRadius 14");
            h.command("gamerule spawnChunkRadius 15");
            h.command("gamerule spawnChunkRadius");
            tick();
            const auto edge = messages(h);
            require(edge.size() == 3 && translation(edge[0]) == "commands.gamerule.set spawnChunkRadius 14" &&
                    translation(edge[2]) == "commands.gamerule.query spawnChunkRadius 14" &&
                    h.engine->dump().game_rules.at("spawnChunkRadius") == 14, "retain the last representable radius");
            local_refusal(edge[1]);
            h.command("gamerule spawnChunkRadius 0");
            tick();
            require(translation(messages(h).at(0)) == "commands.gamerule.set spawnChunkRadius 0" &&
                    h.engine->dump().game_rules.at("spawnChunkRadius") == 0 && calls == 1,
                    "disabling the ticket is allowed without resolving spawn again");
        }
    }
}

// The start ticket of the new spawn must fit whatever radius follows, also
// when the queue was emptied into a tick that has not run yet.
CIRCUIT_TEST("gamerule checks the world spawn that an earlier command of the same tick chose") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const bool deferred : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto menu = view::operator_menu(bundle, 2, true, true, {.spawnpoint = true});
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, menu.help);
        h.join();
        h.tick();
        h.selected({});
        h.command("setworldspawn 29999744 64 0");
        h.sessions.process(h.network, h.out, *h.engine);
        std::vector<Command> waiting;
        if (deferred) waiting = h.queue.drain();
        h.command("gamerule spawnChunkRadius 15");
        h.command("execute if entity @s run gamerule spawnChunkRadius 15");
        h.sessions.process(h.network, h.out, *h.engine);
        for (auto& c : h.queue.drain()) waiting.push_back(std::move(c));
        h.sessions.prepare_tick(*h.engine);
        h.engine->advance(waiting);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto state = h.engine->dump();
        require(state.world_spawn && state.world_spawn->position.x == 29999744, "the spawn moved");
        require(!state.game_rules.contains("spawnChunkRadius"), "the radius that does not fit there was refused");
        h.command("gamerule spawnChunkRadius 14");
        h.tick();
        require(h.engine->dump().game_rules.at("spawnChunkRadius") == 14, "one that fits is accepted");
    }
}

CIRCUIT_TEST("gamerule refuses a full command queue without changing the same-batch query") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.selected({});
        h.queue = CommandQueue(1, h.queue.next_admission());
        h.command("gamerule spawnChunkRadius 3");
        h.command("gamerule spawnChunkRadius 4");
        h.command("gamerule spawnChunkRadius");
        h.command("gamerule doDaylightCycle false");
        h.command("gamerule doDaylightCycle");
        h.tick();
        const auto replies = messages(h);
        require(replies.size() == 5 && translation(replies[0]) == "commands.gamerule.set spawnChunkRadius 3" &&
                translation(replies[2]) == "commands.gamerule.query spawnChunkRadius 3" &&
                translation(replies[4]) == "commands.gamerule.query doDaylightCycle true" &&
                h.engine->dump().game_rules == std::map<std::string, std::int32_t>{{"spawnChunkRadius", 3}},
                "only the admitted change is visible");
        local_refusal(replies[1]);
        local_refusal(replies[3]);
        h.command("gamerule doDaylightCycle false");
        h.tick();
        require(translation(messages(h).at(0)) == "commands.gamerule.set doDaylightCycle false" &&
                !h.engine->globals().daylight_cycle, "normal updates resume after draining the queue");
        h.queue = CommandQueue(1, UINT64_MAX);
        h.command("gamerule doDaylightCycle true");
        h.command("gamerule doDaylightCycle");
        h.tick();
        const auto exhausted = messages(h);
        require(exhausted.size() == 2 && translation(exhausted.back()) == "commands.gamerule.query doDaylightCycle false" &&
                !h.engine->globals().daylight_cycle, "exhaustion cannot publish a speculative value");
        local_refusal(exhausted.front());
    }
}
} // namespace
} // namespace circuit::test::avatar

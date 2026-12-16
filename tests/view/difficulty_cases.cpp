// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

const Tag& field(const Tag& tag, std::string_view name) {
    const auto* value = tag.find(name);
    require(value != nullptr, name);
    return *value;
}

const Tag& only(const Tag& tag, std::string_view name, TagType type) {
    const auto& list = field(tag, name);
    require(list.type() == TagType::list && list.element() == type && list.items().size() == 1, "typed list");
    return list.items().front();
}

const Tag& red(const Tag& line) {
    require(field(line, "color").text() == "red" && field(line, "text").text().empty(), "red error");
    return only(line, "extra", TagType::compound);
}

Tag message(const Bytes& packet, int id) {
    protocol::Reader in(packet);
    require(in.varint() == id, "system message");
    auto text = protocol::nbt::read_network(in).value();
    require(in.boolean() == false && !in.remaining(), "complete reply outside action bar");
    return text;
}

void difficulty(const Tag& reply, std::string_view key, std::string_view name) {
    require(field(reply, "translate").text() == key &&
            field(only(reply, "with", TagType::compound), "translate").text() ==
                "options.difficulty." + std::string(name), "translated difficulty");
}

struct Server {
    Host& h;
    view::Sessions sessions;
    int change, chat, commands;

    Server(Host& host, bool enabled = true, std::uint8_t initial = 1)
        : h(host), sessions(h.bundle, [&] {
              view::Sessions::Config config{2, 2, 1, 64, 1000, start};
              config.allow_local_commands = enabled;
              config.difficulty = initial;
              if (enabled) config.local_command_tree = h.out.share(view::local_command_tree(h.bundle, initial));
              return config;
          }(), h.queue), change(h.packet("change_difficulty")), chat(h.packet("system_chat")), commands(h.packet("commands")) {
        sessions.restore(h.engine->dump());
        h.queue.admit(SetDifficulty{initial}).value();
        h.join();
        tick();
    }

    Bytes update(std::uint8_t value) const {
        return protocol::Writer().varint(h.bundle.protocol == 769 ? 11 : 10).u8(value).u8(0).take();
    }

    void tick() {
        sessions.process(h.network, h.out, *h.engine);
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
    }
};

CIRCUIT_TEST("difficulty changes broadcast before success and same-batch queries see the last admitted value") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        Server s(h);
        const auto joined = h.selected({s.change, s.commands});
        require(joined.size() == 2 && joined[0] == s.update(1), "initial value before command declarations");
        // All five operator branches, retaining node order and shared arguments.
        require(storage::sha256_hex(joined[1]) == (h.bundle.protocol == 769
            ? "85478c7b69c00cf39ddfd7b38bf6bacbae7c0637760190a6dfd950b5b9f0b899"
            : "57bbbf2b8911bbe8e0a1d6b9a6dca9e46bc728625b11ec37bec310a79039a13d"),
            "complete difficulty, forceload, gamerule, time and weather projection");

        const auto bob = h.network.connect(h.bundle.protocol);
        h.network.admit({bob, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        s.tick();
        std::size_t offset{};
        require(h.selected(bob->id(), offset, {s.change, s.commands}) == joined, "same initial settings for second player");
        h.selected({});
        const auto first = h.queue.next_admission();
        for (auto input : {"difficulty", "difficulty easy", "difficulty peaceful", "difficulty", "difficulty peaceful",
                           "difficulty hard", "difficulty", "difficulty normal", "difficulty"}) h.command(input);
        s.tick();
        const auto packets = h.selected({s.change, s.chat});
        require(packets.size() == 12 && h.queue.next_admission() == first + 3, "only three changes submitted");
        const auto reply = [&](int i) { return message(packets.at(i), s.chat); };
        const auto duplicate = [&](int i, std::string_view name) {
            const auto line = reply(i);
            const auto& error = red(line);
            require(field(error, "translate").text() == "commands.difficulty.failure" &&
                    only(error, "with", TagType::string).text() == name, "duplicate has plain name and no state change");
        };
        difficulty(reply(0), "commands.difficulty.query", "easy");
        duplicate(1, "easy");
        require(packets[2] == s.update(0) && packets[6] == s.update(3) && packets[9] == s.update(2), "unlocked changes");
        difficulty(reply(3), "commands.difficulty.success", "peaceful");
        difficulty(reply(4), "commands.difficulty.query", "peaceful");
        duplicate(5, "peaceful");
        difficulty(reply(7), "commands.difficulty.success", "hard");
        difficulty(reply(8), "commands.difficulty.query", "hard");
        difficulty(reply(10), "commands.difficulty.success", "normal");
        difficulty(reply(11), "commands.difficulty.query", "normal");
        require(h.engine->dump().difficulty == 2 && h.selected(bob->id(), offset, {s.change, s.chat}) ==
                std::vector<Bytes>{s.update(0), s.update(3), s.update(2)}, "observer receives changes only");

        h.queue.admit(PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}).value();
        s.tick();
        h.input(h.play("client_command").varint(0).take());
        s.tick();
        require(h.selected({s.change, s.commands}) == std::vector<Bytes>{s.update(2), joined[1]} &&
                h.selected(bob->id(), offset, {s.change}).empty(), "resync only the respawned player before declarations");
    }
}

CIRCUIT_TEST("difficulty rejects unknown and extra arguments at the observed cursor") {
    struct Example { std::string_view input, prefix, suffix; };
    constexpr Example examples[]{
        {"difficulty HARD", "ifficulty ", "HARD"},
        {"difficulty foo", "ifficulty ", "foo"},
        {"difficulty hard x", "ulty hard ", "x"},
        {"difficulty hard ", "culty hard", " "},
        {"difficulty  hard", "ifficulty ", " hard"},
        {"difficulty -1", "ifficulty ", "-1"},
        {"difficulty ", "difficulty", " "},
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        Server s(h);
        const bool modern = h.bundle.protocol == 772;
        h.selected({});
        const auto first = h.queue.next_admission();
        for (const auto& e : examples) h.command(e.input);
        s.tick();
        const auto packets = h.selected({s.change, s.chat});
        require(packets.size() == 2 * std::size(examples) && h.queue.next_admission() == first &&
                h.engine->dump().difficulty == 1, "syntax errors never change the state");
        std::size_t index{};
        for (const auto& e : examples) {
            const auto error = message(packets[index++], s.chat);
            require(field(red(error), "translate").text() == "command.unknown.argument", "unknown argument");
            const auto context = message(packets[index++], s.chat);
            const auto& line = red(context);
            const auto& click = field(line, modern ? "click_event" : "clickEvent");
            require(field(click, "action").text() == "suggest_command" &&
                    field(click, modern ? "command" : "value").text() == "/" + std::string(e.input),
                    "preserve whitespace in the version-specific suggestion");
            const auto& parts = field(line, "extra").items();
            const std::size_t start = e.input.size() > e.prefix.size() + e.suffix.size();
            require(parts.size() == start + 3 && (!start || field(parts[0], "").text() == "...") &&
                    field(parts[start], "").text() == e.prefix && field(parts[start + 1], "text").text() == e.suffix &&
                    field(parts[start + 1], "underlined").integer() == 1 &&
                    field(parts.back(), "translate").text() == "command.context.here", "plain prefix and marked suffix");
        }
    }
}

CIRCUIT_TEST("difficulty refuses a full queue without changing advertised state or a prior admission") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        Server s(h);
        h.selected({});
        const auto first = h.queue.next_admission();
        h.queue = CommandQueue(1, first);
        h.command("difficulty hard");
        h.command("difficulty normal");
        h.command("difficulty");
        s.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto packets = h.selected({s.change, s.chat});
        require(packets.size() == 4 && packets.front() == s.update(3) && h.queue.next_admission() == first + 1,
                "one admission and broadcast");
        difficulty(message(packets[1], s.chat), "commands.difficulty.success", "hard");
        const auto refused = message(packets[2], s.chat);
        require(field(refused, "text").text().starts_with("Circuit") && field(refused, "color").text() == "red",
                "a local refusal without a success message");
        difficulty(message(packets[3], s.chat), "commands.difficulty.query", "hard");
        h.engine->advance(h.queue.drain());
        require(h.engine->dump().difficulty == 3, "only the first setting reached the engine");
    }
}

CIRCUIT_TEST("difficulty sync is independent of command permissions and absent from old embedded joins") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        Server s(h, false, 0);
        require(h.selected({s.change, s.commands}) == std::vector<Bytes>{s.update(0), h.wire.empty_commands()},
                "without command permission the client still learns the current difficulty");
        h.command("difficulty hard");
        h.command("difficulty");
        s.tick();
        require(h.selected({s.change, s.chat}).empty() && h.engine->dump().difficulty == 0, "no local command access");
        Host embedded(version, player_rules, nullptr, 0, true);
        embedded.join();
        embedded.tick();
        require(embedded.selected({s.change}).empty(), "no initial sync without a server setting");
    }
}

} // namespace
} // namespace circuit::test::avatar

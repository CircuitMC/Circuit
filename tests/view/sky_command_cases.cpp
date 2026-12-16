// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

const Tag& field(const Tag& tag, std::string_view name) {
    const auto* value = tag.find(name);
    require(value != nullptr, name);
    return *value;
}

Tag message(const Host& h, const Bytes& packet) {
    protocol::Reader in(packet);
    require(in.varint() == h.packet("system_chat"), "system chat");
    auto body = protocol::nbt::read_network(in).value();
    require(in.boolean() == false && !in.remaining(), "full chat packet outside the action bar");
    return body;
}

const Tag& red(const Tag& tag) {
    const auto& extra = field(tag, "extra");
    require(field(tag, "text").text().empty() && field(tag, "color").text() == "red" &&
            extra.element() == TagType::compound && extra.items().size() == 1, "single red error");
    return extra.items().front();
}

void numbers(const Host& h, const Tag& reply, std::initializer_list<std::int64_t> expected) {
    const auto& args = field(reply, "with");
    if (h.bundle.protocol == 769) {
        require(args.type() == TagType::int_array && std::ranges::equal(args.array(), expected), "769 integer array");
    } else {
        require(args.element() == TagType::int_ && std::ranges::equal(args.items(), expected, {}, &Tag::integer),
                "772 integer list");
    }
}

void reply(const Host& h, const Bytes& packet, std::string_view key, std::int64_t value) {
    const auto text = message(h, packet);
    require(field(text, "translate").text() == key, "time feedback");
    numbers(h, text, {value});
}

CIRCUIT_TEST("sky commands broadcast the clock before private replies and query pending 64-bit days") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto bob = h.network.connect(h.bundle.protocol);
        h.network.admit({bob, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.command("gamerule doDaylightCycle false");
        h.tick();
        std::size_t offset{};
        h.selected(bob->id(), offset, {});
        h.selected({});
        const auto age = h.engine->time();
        const std::vector types{h.packet("set_time"), h.packet("system_chat")};
        for (auto line : {"time set 30000", "time query day", "time query daytime", "time query gametime",
                          "time add 2147483647", "time add 2147483647", "time query day"})
            h.command(line);
        h.tick();
        constexpr std::int64_t first = 30000LL + INT32_MAX, last = first + INT32_MAX;
        const std::vector clocks{h.wire.set_time(age, 30000, false), h.wire.set_time(age, first, false),
                                 h.wire.set_time(age, last, false)};
        require(h.selected(bob->id(), offset, types) == clocks, "observer sees only the three changes");
        const auto actual = h.selected(types);
        require(actual.size() == 10 && actual[0] == clocks[0] && actual[5] == clocks[1] && actual[7] == clocks[2],
                "immediate updates before feedback");
        reply(h, actual[1], "commands.time.set", 30000);
        reply(h, actual[2], "commands.time.query", 1);
        reply(h, actual[3], "commands.time.query", 6000);
        reply(h, actual[4], "commands.time.query", age);
        reply(h, actual[6], "commands.time.set", first % 24000);
        reply(h, actual[8], "commands.time.set", last % 24000);
        reply(h, actual[9], "commands.time.query", last / 24000);
        require(h.engine->globals().day_time == last, "both additions persisted");
    }
}

CIRCUIT_TEST("sky commands round single precision times half up and saturate before applying them") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.command("gamerule doDaylightCycle false");
        h.tick();
        h.selected({});
        const std::pair<std::string_view, int> samples[]{
            {"day", 1000}, {"noon", 6000}, {"night", 13000}, {"midnight", 18000}, {".5d", 12000},
            {"1.5", 2}, {"2.5", 3}, {"0.4t", 0}, {"-0.5", 0}, {"-.5", 0}, {"-0.4", 0}, {"0.025s", 1},
            {"0.0001d", 2}, {"16777217", 16777216}, {"99999999999", INT32_MAX}, {"100000d", INT32_MAX},
            {"9999999999999999999999999999999999999999999999999999999", INT32_MAX},
            {"0.0000000000000000000000000000000000000000000000000000000000001", 0}};
        for (const auto& [input, _] : samples) h.command("time set " + std::string(input));
        h.tick();
        const auto responses = h.selected({h.packet("system_chat")});
        require(responses.size() == std::size(samples), "one reply to each accepted input");
        std::size_t i{};
        for (const auto& [_, value] : samples) reply(h, responses[i++], "commands.time.set", value);
    }
}

CIRCUIT_TEST("sky commands use ticks for unsuffixed weather and keep timers exact with the cycle stopped") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.command("gamerule doWeatherCycle false");
        h.tick();
        h.selected({});
        const std::pair<std::string_view, int> samples[]{
            {"clear 300", 300}, {"rain 100", 100}, {"thunder 200", 200}, {"rain 1.5", 2}, {"rain 0.5", 1},
            {"rain 1.5t", 2}, {"rain 1.5s", 30}, {"rain 1.5d", 36000}, {"clear 1000000d", INT32_MAX},
            {"clear 1", 1}, {"clear 2", 2}, {"thunder", 0}, {"clear", 0}, {"rain", 0}};
        for (const auto& [request, ticks] : samples) {
            h.command("weather " + std::string(request));
            h.tick();
            const auto kind = request.substr(0, request.find(' '));
            const auto replies = h.selected({h.packet("system_chat")});
            require(replies.size() == 1, "one weather reply");
            const auto text = message(h, replies.front());
            require(field(text, "translate").text() == "commands.weather.set." + std::string(kind) && !text.find("with"),
                    "weather reply without arguments");
            const auto weather = h.engine->globals().weather;
            const bool clear = kind == "clear";
            const auto duration = clear ? weather.clear_time : weather.rain_time;
            require((ticks ? duration == ticks : duration > 0) && weather.raining == !clear &&
                    weather.thundering == (kind == "thunder") && weather.thunder_time == weather.rain_time &&
                    (clear ? weather.rain_time : weather.clear_time) == 0, "timer and flags after a weather command");
        }
    }
}

CIRCUIT_TEST("sky commands report typed errors with exact suggestions and never enqueue a malformed request") {
    struct Case {
        std::string_view input, key, suffix;
        int minimum{-1}, value{};
        std::string_view invalid{};
    };
    const Case cases[]{
        {"time", "command.unknown.command", ""},
        {"time set", "command.unknown.command", ""},
        {"time query x", "command.unknown.argument", "x"},
        {"time  set 1", "command.unknown.argument", " set 1"},
        {"time set day ", "command.unknown.argument", " "},
        {"time set 100 ", "command.unknown.argument", " "},
        {"time set noon  extra", "command.unknown.argument", " extra"},
        {"time query daytime extra", "command.unknown.argument", "extra"},
        {"time set  1", "parsing.float.expected", " 1"},
        {"time set Day", "parsing.float.expected", "Day"},
        {"time add day", "parsing.float.expected", "day"},
        {"time set \"5\"", "parsing.float.expected", "\"5\""},
        {"time set 1.2.3x", "parsing.float.invalid", "1.2.3x", -1, 0, "1.2.3"},
        {"time set --1", "parsing.float.invalid", "--1", -1, 0, "--1"},
        {"time set 5\"", "command.expected.separator", "\""},
        {"time set 1t😀", "command.expected.separator", "😀"},
        {"time set 1e3", "argument.time.invalid_unit", ""},
        {"time set 5dd", "argument.time.invalid_unit", ""},
        {"time add -5", "argument.time.tick_count_too_low", "", 0, -5},
        {"time set -1.5", "argument.time.tick_count_too_low", "", 0, -1},
        {"time set -99999999999", "argument.time.tick_count_too_low", "", 0, INT32_MIN},
        {"weather", "command.unknown.command", ""},
        {"weather rain ", "command.unknown.argument", " "},
        {"weather rain  1", "parsing.float.expected", " 1"},
        {"weather Rain", "command.unknown.argument", "Rain"},
        {"weather thunder 0.5s extra", "command.unknown.argument", "extra"},
        {"weather thunder 1x", "argument.time.invalid_unit", ""},
        {"weather thunder 0", "argument.time.tick_count_too_low", "", 1, 0},
        {"weather rain 0.4", "argument.time.tick_count_too_low", "", 1, 0},
        {"weather rain -0.5", "argument.time.tick_count_too_low", "", 1, 0}};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.selected({});
        const auto before = h.queue.next_admission();
        for (const auto& test : cases) h.command(test.input);
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto lines = h.selected({h.packet("set_time"), h.packet("system_chat")});
        require(lines.size() == 2 * std::size(cases) && h.queue.next_admission() == before,
                "two lines, no admissions or time updates");
        std::size_t index{};
        for (const auto& test : cases) {
            const auto text = message(h, lines[index++]);
            const auto& error = red(text);
            require(field(error, "translate").text() == test.key, test.input);
            if (test.minimum >= 0) numbers(h, error, {test.minimum, test.value});
            else if (!test.invalid.empty()) {
                const auto& args = field(error, "with");
                require(args.element() == TagType::string && args.items().size() == 1 &&
                        args.items()[0].text() == test.invalid, "bad number before the unit");
            } else require(!error.find("with"), "no spurious arguments");
            const auto context = message(h, lines[index++]);
            const auto& line = red(context);
            const bool modern = h.bundle.protocol == 772;
            const auto& click = field(line, modern ? "click_event" : "clickEvent");
            require(field(click, "action").text() == "suggest_command" &&
                    field(click, modern ? "command" : "value").text() == "/" + std::string(test.input),
                    "exact suggestion preserves spaces and punctuation");
            const auto& extra = field(line, "extra").items();
            const auto cursor = test.input.size() - test.suffix.size();
            const std::size_t skip = cursor > 10 ? 1 : 0;
            require(extra.size() == skip + 2 + !test.suffix.empty() && (!skip || field(extra[0], "").text() == "...") &&
                    field(extra[skip], "").text() == test.input.substr(skip ? cursor - 10 : 0, std::min(cursor, std::size_t{10})) &&
                    field(extra.back(), "translate").text() == "command.context.here", "observed cursor and plain prefix");
            if (!test.suffix.empty())
                require(field(extra[skip + 1], "text").text() == test.suffix &&
                        field(extra[skip + 1], "underlined").integer() == 1, "unread suffix");
        }
    }
}

CIRCUIT_TEST("sky commands keep pending time when the queue fills and respect the local permission") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (const bool enabled : {false, true}) {
            Host h(version, player_rules, nullptr, 1, enabled);
            h.join();
            h.tick();
            h.selected({});
            const auto first = h.queue.next_admission();
            h.queue = CommandQueue(1, first);
            for (auto cmd : {"time set 10", "time set 20", "weather clear 5", "time query daytime"}) h.command(cmd);
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            const auto lines = h.selected({h.packet("system_chat"), h.packet("set_time")});
            if (!enabled) {
                require(lines.empty() && h.queue.next_admission() == first, "no local command effects");
                continue;
            }
            require(lines.size() == 5 && h.queue.next_admission() == first + 1, "only the first change was admitted");
            require(lines[0] == h.wire.set_time(h.engine->time(), 10, true), "one immediate clock update");
            reply(h, lines[1], "commands.time.set", 10);
            for (std::size_t i : {2, 3}) require(field(message(h, lines[i]), "color").text() == "red", "queue error");
            reply(h, lines[4], "commands.time.query", 10);
        }
    }
}

} // namespace
} // namespace circuit::test::avatar

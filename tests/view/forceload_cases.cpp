// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

const Tag& field(const Tag& tag, std::string_view key) {
    const auto* found = tag.find(key);
    require(found != nullptr, key);
    return *found;
}

// Keep the argument types as sent by both releases, including the unnamed
// compound wrappers used for heterogeneous NBT lists.
std::string render(const Tag& line, bool modern) {
    const bool red = line.find("color");
    if (red) {
        require(field(line, "color").text() == "red", "red failure");
        if (!line.find("extra")) {
            require(field(line, "text").text().starts_with("Circuit "), "local refusal");
            return "local";
        }
    }
    const auto& reply = red ? field(line, "extra").items().at(0) : line;
    if (reply.find("click_event") || reply.find("clickEvent")) {
        const auto& click = field(reply, modern ? "click_event" : "clickEvent");
        require(field(click, "action").text() == "suggest_command" &&
                field(click, modern ? "command" : "value").text().starts_with("/forceload"), "versioned suggestion");
        const auto& parts = field(reply, "extra").items();
        std::string context;
        for (const auto& part : parts) {
            if (part.find("translate")) {
                require(field(part, "translate").text() == "command.context.here", "cursor marker");
                continue;
            }
            const auto& text = field(part, part.find("underlined") ? "text" : "").text();
            context += part.find("underlined") ? "[" + text + "]" : text;
        }
        return context;
    }
    auto result = (red ? "!" : "") + field(reply, "translate").text();
    if (auto args = reply.find("with")) {
        for (const auto& item : args->items()) {
            const auto& value = item.type() == TagType::compound ? field(item, "") : item;
            if (value.type() == TagType::string) result += " " + value.text();
            else if (value.type() == TagType::int_) result += " i" + std::to_string(value.integer());
            else {
                require(value.type() == TagType::long_, "long argument");
                result += " l" + std::to_string(value.integer());
            }
        }
    }
    return result;
}

void replies(Host& h, const std::vector<std::string>& expected) {
    const auto messages = h.selected({h.packet("system_chat")});
    require(messages.size() == expected.size(), "system chat count");
    for (std::size_t i = 0; i < messages.size(); ++i) {
        protocol::Reader reader(messages[i]);
        require(reader.varint() == h.packet("system_chat"), "system chat");
        const auto got = render(protocol::nbt::read_network(reader).value(), h.bundle.protocol == 772);
        require(got == expected[i], "received " + got + " expected " + expected[i]);
        require(reader.boolean() == false && !reader.remaining(), "outside the action bar");
    }
}

void connect(Host& h) {
    h.join();
    h.tick();
    h.selected({});
}

CIRCUIT_TEST("forceload reaches both surrounding rings and reports same-batch changes in packed order") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        connect(h);
        const auto ticket = h.sessions.next_ticket();
        for (const auto* text : {"query", "remove all", "query -1 -1", "add 320 0", "add 320 0", "add -20 -20 20 20",
                                 "query 330 5", "query 400 0", "remove 0 0", "add 0 0 300 300", "query"})
            h.command(std::string("forceload ") + text);
        h.tick();
        replies(h, {
            "!commands.forceload.added.none minecraft:overworld",
            "commands.forceload.removed.all minecraft:overworld",
            "!commands.forceload.query.failure [-1, -1] minecraft:overworld",
            "commands.forceload.added.single [20, 0] minecraft:overworld",
            "!commands.forceload.added.failure",
            "commands.forceload.added.multiple i16 minecraft:overworld [-2, -2] [1, 1]",
            "commands.forceload.query.success [20, 0] minecraft:overworld",
            "!commands.forceload.query.failure [25, 0] minecraft:overworld",
            "commands.forceload.removed.single [0, 0] minecraft:overworld",
            "!commands.forceload.toobig i256 l361",
            "commands.forceload.list.multiple i16 minecraft:overworld [0, -2], [1, -2], [-2, -2], [-1, -2], "
            "[0, -1], [1, -1], [-2, -1], [-1, -1], [1, 0], [20, 0], [-2, 0], [-1, 0], [0, 1], [1, 1], [-2, 1], [-1, 1]"
        });
        const auto state = h.engine->dump();
        require(std::ranges::count(state.tickets, TicketType::forced, &gameplay::Ticket::type) == 16 &&
                h.sessions.next_ticket() == ticket + 17, "only new columns get tickets");
        for (int offset = 0; offset < 3; ++offset) {
            const auto& chunks = state.overworld().chunks;
            auto col = std::ranges::find_if(chunks, [&](const auto& c) { return c.pos == ChunkPos{20 + offset, 0}; });
            require(col != chunks.end() && col->load == 31 + offset && col->simulation == 31 + offset, "ticket rings");
        }

        for (const auto* text : {"remove -20 -20 20 20", "remove -20 -20 20 20", "query", "add 319 15 320 -1",
                                 "add 319 15 320 -1", "query", "remove 321 0 319 0", "remove 319 -1 320 -1", "query"})
            h.command(std::string("forceload ") + text);
        h.tick();
        replies(h, {
            "commands.forceload.removed.multiple i15 minecraft:overworld [-2, -2] [1, 1]",
            "!commands.forceload.removed.failure",
            "commands.forceload.list.single minecraft:overworld [20, 0]",
            "commands.forceload.added.multiple i3 minecraft:overworld [19, -1] [20, 0]",
            "!commands.forceload.added.failure",
            "commands.forceload.list.multiple i4 minecraft:overworld [19, -1], [20, -1], [19, 0], [20, 0]",
            "commands.forceload.removed.multiple i2 minecraft:overworld [19, 0] [20, 0]",
            "commands.forceload.removed.multiple i2 minecraft:overworld [19, -1] [20, -1]",
            "!commands.forceload.added.none minecraft:overworld"
        });
    }
}

CIRCUIT_TEST("forceload restores only permanent overworld columns and leaves unrelated tickets intact") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        WorldDump state{};
        state.next_entity_id = 1;
        state.entity_namespace = ns;
        state.tickets = {{1200, {-32, 32}, 0, TicketType::forced}, {1201, {64, -65}, 0, TicketType::forced},
                         {1202, {63, -65}, 0, TicketType::forced}, {1203, {64, -65}, 0, TicketType::forced},
                         {1204, {63, -65}, 1, TicketType::forced}, {1205, {63, -65}, 0, TicketType::portal, 30},
                         {1206, {63, -65}, 0, TicketType::forced, 31, 100}, {1207, {0, 0}, 0, TicketType::forced, 32},
                         {1208, {-32, 32}, 0, TicketType::forced, 31, 0, DimensionId::the_end}};
        Host h(version, player_rules, &state, 1, true);
        connect(h);
        require(h.sessions.find(h.id)->ticket > 1208, "session IDs follow restored tickets");
        for (const auto* text : {"query", "query -512 512", "query -513 511", "query 1024 -1025",
                                 "remove 1024 -1025 1023 -1025", "query", "remove all", "query", "remove all"})
            h.command(std::string("forceload ") + text);
        h.tick();
        replies(h, {
            "commands.forceload.list.multiple i3 minecraft:overworld [63, -65], [64, -65], [-32, 32]",
            "commands.forceload.query.success [-32, 32] minecraft:overworld",
            "!commands.forceload.query.failure [-33, 31] minecraft:overworld",
            "commands.forceload.query.success [64, -65] minecraft:overworld",
            "commands.forceload.removed.multiple i2 minecraft:overworld [63, -65] [64, -65]",
            "commands.forceload.list.single minecraft:overworld [-32, 32]",
            "commands.forceload.removed.all minecraft:overworld",
            "!commands.forceload.added.none minecraft:overworld",
            "commands.forceload.removed.all minecraft:overworld"
        });
        const auto remain = h.engine->dump().tickets;
        require(remain.size() == 7 && std::equal(state.tickets.begin() + 4, state.tickets.end(), remain.begin()),
                "untouched other tickets plus the two player tickets");
    }
}

CIRCUIT_TEST("forceload validates complete rectangles and commits changes atomically") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        connect(h);
        const auto next = h.sessions.next_ticket();
        const auto process = [&] {
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
        };
        h.command("forceload add 0 0 4096 0");
        h.command("forceload add 29999952 0 29999968 0");
        h.command("forceload add -29999984 0");
        h.command("forceload add 30000000 0");
        h.command("forceload add -30000001 0");
        h.command("forceload query");
        process();
        replies(h, {"!commands.forceload.toobig i256 l257", "local", "local", "!argument.pos.outofworld",
                    "!argument.pos.outofworld", "!commands.forceload.added.none minecraft:overworld"});
        require(!h.queue.size() && h.sessions.next_ticket() == next, "no partial range");
        h.queue = CommandQueue(2, 20);
        h.queue.admit(SetDifficulty{2}).value();
        h.command("forceload add 0 0 16 0");
        h.command("forceload query");
        process();
        replies(h, {"local", "!commands.forceload.added.none minecraft:overworld"});
        require(h.sessions.next_ticket() == next && h.queue.next_admission() == 21 && h.queue.size() == 1 &&
                std::holds_alternative<SetDifficulty>(h.queue.drain().front().body), "keep unrelated admissions and IDs");
        h.queue = CommandQueue(256, INT64_MAX - 1);
        h.command("forceload add 0 0 16 0");
        process();
        replies(h, {"local"});
        require(!h.queue.size() && h.queue.next_admission() == INT64_MAX - 1, "signed admission bound");
        h.queue = CommandQueue(256, 30);
        h.command("forceload add 0 0 255 255");
        process();
        replies(h, {"commands.forceload.added.multiple i256 minecraft:overworld [0, 0] [15, 15]"});
        const auto additions = h.queue.drain();
        require(additions.size() == 256 && h.sessions.next_ticket() == next + 256, "maximum inclusive rectangle");
        for (std::size_t i = 0; i < additions.size(); ++i) {
            const auto& add = std::get<AddTicket>(additions[i].body);
            require(add.ticket == next + i && add.radius == 0 && add.type == TicketType::forced && add.level == 31 &&
                    !add.lifetime && additions[i].dimension == level, "new permanent tickets in the overworld");
        }
        h.queue = CommandQueue(255, 300);
        h.command("forceload remove all");
        h.command("forceload query 0 0");
        process();
        replies(h, {"local", "commands.forceload.query.success [0, 0] minecraft:overworld"});
        require(!h.queue.size() && h.queue.next_admission() == 300, "rollback failed removal");
        h.queue = CommandQueue(256, 300);
        h.command("forceload remove all");
        process();
        replies(h, {"commands.forceload.removed.all minecraft:overworld"});
        require(h.queue.size() == 256, "retry removes the entire set");
    }
}

CIRCUIT_TEST("forceload respects the local command gate and signed ticket counter") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Host disabled(version, identity_rules);
        connect(disabled);
        disabled.command("forceload add 1 1");
        disabled.tick();
        replies(disabled, {});
        require(std::ranges::none_of(disabled.engine->dump().tickets, [](auto t) { return t.type == TicketType::forced; }),
                "permission required");
        WorldDump state{};
        state.next_entity_id = 1;
        state.entity_namespace = ns;
        state.tickets = {{INT32_MAX - 4, {0, 0}, 0, TicketType::portal, 30}};
        Host h(version, identity_rules, &state, 1, true);
        connect(h);
        h.command("forceload add 0 0 16 0");
        h.command("forceload add 0 0");
        h.command("forceload add 16 0");
        h.tick();
        replies(h, {"local", "commands.forceload.added.single [0, 0] minecraft:overworld", "local"});
        require(h.sessions.next_ticket() == INT32_MAX, "next ticket still representable in a checkpoint");
        const auto original = h.id;
        h.join();
        h.tick();
        require(h.network.delivered(h.id).kicked && !h.sessions.find(h.id) && h.sessions.find(original) &&
                h.sessions.next_ticket() == INT32_MAX, "no replacement or partial player ticket pair on exhaustion");
    }
}
CIRCUIT_TEST("forceload resolves relative offsets at the player and reports syntax errors with context") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, identity_rules, nullptr, 1, true);
        connect(h);
        h.command("tp -8.5 0 -7.5");
        h.tick();
        h.confirm(2);
        h.tick();
        h.selected({});
        for (const auto* text : {"add ~ ~", "query ~ ~", "remove ~ ~", "query", "add ~-7 ~8", "query ~-7 ~8",
                                 "query -16 0", "remove ~-7 ~8", "query", "add -30000000 -30000000 30000000 30000000",
                                 "query 30000000 0", "query -30000001 0", "add -2147483648 0", "add 2147483647 0"})
            h.command(std::string("forceload ") + text);
        h.tick();
        replies(h, {
            "commands.forceload.added.single [-1, -1] minecraft:overworld",
            "commands.forceload.query.success [-1, -1] minecraft:overworld",
            "commands.forceload.removed.single [-1, -1] minecraft:overworld",
            "!commands.forceload.added.none minecraft:overworld",
            "commands.forceload.added.single [-1, 0] minecraft:overworld",
            "commands.forceload.query.success [-1, 0] minecraft:overworld",
            "commands.forceload.query.success [-1, 0] minecraft:overworld",
            "commands.forceload.removed.single [-1, 0] minecraft:overworld",
            "!commands.forceload.added.none minecraft:overworld",
            "!argument.pos.outofworld",
            "!commands.forceload.query.failure [1875000, 0] minecraft:overworld",
            "!commands.forceload.query.failure [-1875001, 0] minecraft:overworld",
            "!argument.pos.outofworld", "!argument.pos.outofworld"
        });
        const auto first = h.queue.next_admission();
        h.command("forceload");
        for (const auto* text : {"add", "add 0", "add 1.5 0", "query ~0.5 ~-0.2", "query ^ ^", "query foo 0",
                                 "query 0 0 ", "query 0 0 0", "other", "query 0", "query 0 A", "query ~-0.5 ~-0.5",
                                 "query -2147483649 0", "add +1 0", "remove all 1", "query  1 1"})
            h.command(std::string("forceload ") + text);
        h.tick();
        replies(h, {
            "!command.unknown.command", "forceload",
            "!command.unknown.command", "...ceload add",
            "!argument.pos2d.incomplete", "...eload add [0]",
            "!parsing.int.invalid 1.5", "...eload add [1.5 0]",
            "!commands.forceload.query.failure [-1, -1] minecraft:overworld",
            "!argument.pos.mixed", "...oad query [^ ^]",
            "!parsing.int.expected", "...oad query [foo 0]",
            "!command.unknown.argument", "... query 0 0[ ]",
            "!command.unknown.argument", "...query 0 0 [0]",
            "!command.unknown.argument", "forceload [other]",
            "!argument.pos2d.incomplete", "...oad query [0]",
            "!parsing.int.expected", "...d query 0 [A]",
            "!commands.forceload.query.failure [-1, -1] minecraft:overworld",
            "!parsing.int.invalid -2147483649", "...oad query [-2147483649 0]",
            "!parsing.int.expected", "...eload add [+1 0]",
            "!command.unknown.argument", "...emove all [1]",
            "!command.unknown.argument", "... query  1 [1]"
        });
        require(first == h.queue.next_admission(), "syntax errors and queries never change tickets");
    }
}

CIRCUIT_TEST("forceload bounds a combined list without capping individual queries") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        connect(h);
        // Exercise the wire limit without loading thousands of columns.
        for (int i = 0; i < 16; ++i) {
            const int x = 17000000 + i * 4096;
            h.command(std::format("forceload add {} 17000000 {} 17000000", x, x + 4095));
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            h.selected({});
            require(h.queue.drain().size() == 256, "separate valid ranges");
        }
        h.command("forceload query");
        h.command("forceload query 17000000 17000000");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        replies(h, {"local", "commands.forceload.query.success [1062500, 1062500] minecraft:overworld"});
    }
}

CIRCUIT_TEST("forceload save decision follows the last visited column on 1.21.4") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        connect(h);
        const bool modern = h.bundle.data_version == 4440;
        const auto check = [&](const char* args, bool changed) {
            h.command(std::string("forceload ") + args);
            h.tick();
            h.selected({});
            require(h.sessions.save_forced_chunks() == (modern || changed), args);
        };
        check("add 0 0", true);
        check("add 0 0", false);
        check("query", false);
        check("add 16 0", true);
        check("remove 32 0", false);
        check("add 0 0 4096 0", false);
        check("remove all", true);
        check("add 0 0", true);
        check("add -1 0 0 0", false);
        check("add 0 0 16 0", true);
        check("query 48 0", true);
        check("add 1.5 0", true);
        check("remove 0 0 32 0", false);
        check("remove all", true);
        check("remove all", true);
        check("add 0 0 4096 0", true);
        check("add 0 0", true);
        check("add 0 0 -1 -1", false);
        check("add 16 16 0 0", true);
        check("remove 32 0 16 0", false);
    }
}
} // namespace
} // namespace circuit::test::avatar

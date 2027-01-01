// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <limits>

namespace circuit::test::avatar {
namespace {
using Sessions = view::Sessions;
using Notice = Sessions::TickNotice;
using protocol::Reader;
using protocol::Writer;
using protocol::nbt::TagType;

std::string repeat(std::string_view unit, int count) {
    std::string text;
    text.reserve(unit.size() * count);
    for (int i = 0; i < count; ++i) text += unit;
    return text;
}

void description(const server::Wire& wire, const std::string& text, std::size_t modified) {
    const auto bytes = wire.server_data(text);
    Reader in(bytes);
    require(in.varint() == (wire.protocol() == 769 ? 0x50 : 0x4f), "server data packet id");
    const auto root = protocol::nbt::read_network(in).value();
    require(in.boolean() == false && !in.remaining(), "no server icon or trailing fields");
    if (modified <= UINT16_MAX) {
        require(root.type() == TagType::string && root.text() == text && bytes.size() == 5 + modified,
                "a single modified UTF-8 string when representable");
    } else {
        const auto* head = root.find("text");
        const auto* parts = root.find("extra");
        require(root.keys().size() == 2 && head && head->type() == TagType::string && parts &&
                parts->element() == TagType::compound && parts->items().size() == 1, "a single literal child");
        const auto& child = parts->items().front();
        const auto* tail = child.find("text");
        require(child.keys().size() == 1 && tail && tail->type() == TagType::string &&
                !head->text().empty() && !tail->text().empty() && !head->text().ends_with("\xc2\xa7") &&
                head->text() + tail->text() == text, "complete characters and formatting pairs");
    }
    for (int threshold : {-1, 0, 256, 100000}) {
        protocol::FrameDecoder decoder;
        decoder.set_compression(threshold);
        decoder.feed(protocol::encode_frame(bytes, threshold)).value();
        require(decoder.next().value() == bytes && !decoder.buffered(), "one exact frame");
    }
}

CIRCUIT_TEST("current play server data preserves empty, maximum and modified UTF-8 descriptions") {
    for (int protocol : {769, 772}) {
        const server::Wire wire(protocol);
        const auto wide = [](int n) { return repeat("\xe0\xa0\x80", n); };
        description(wire, "", 0);
        description(wire, "Circuit", 7);
        description(wire, std::string("a\0b", 3), 4);
        description(wire, std::string(32767, 'a'), 32767);
        description(wire, std::string(16384, '\0'), 32768);
        description(wire, std::string(32767, '\0'), 65534);
        description(wire, wide(21845), 65535);
        description(wire, wide(21845) + "a", 65536);
        description(wire, repeat("\xf0\x9f\x8c\x8a", 16383) + "!", 98299);
        description(wire, wide(16382) + "\xc2\xa7" "b" + wide(16383), 98298);
        description(wire, wide(32767), 98301);
        for (const auto& invalid : {std::string(32768, 'x'), repeat("\xf0\x9f\x8c\x8a", 16384),
                                    std::string("\xc0\x80"), std::string("\xed\xa0\x80"), std::string("\xf0\x9f")}) {
            bool refused = false;
            try { (void)wire.server_data(invalid); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused, "invalid or overlong description rejected before framing");
        }
    }
}

CIRCUIT_TEST("current play initial border and clock packets carry the observed fields in order") {
    for (int protocol : {769, 772}) {
        const server::Wire wire(protocol);
        const auto bytes = wire.initialize_border();
        Reader in(bytes);
        require(in.varint() == (protocol == 769 ? 0x26 : 0x25) && in.f64() == 0 && in.f64() == 0 &&
                in.f64() == 59'999'968 && in.f64() == 59'999'968 && in.varlong() == 0 &&
                in.varint() == 29'999'984 && in.varint() == 5 && in.varint() == 15 && !in.remaining(),
                "observed border, portal cap, warning distance and time");
        require(wire.ticking_state(20, false) == Writer().u8(0x78).i32(0x41a00000).u8(0).take() &&
                wire.ticking_state(12.5f, true) == Writer().u8(0x78).i32(0x41480000).u8(1).take() &&
                wire.ticking_step(500) == Writer().u8(0x79).u8(0xf4).u8(3).take() &&
                wire.ticking_step(0) == Writer().u8(0x79).u8(0).take(), "observed clock changes");
    }
}

struct Admission {
    Host h;
    Sessions sessions;

    Admission(const char* version, std::optional<std::string> text, bool op = false,
              view::ChunkProjection projection = view::ChunkProjection::current)
        : h(version, player_rules), sessions(h.bundle, [&] {
              Sessions::Config config{2, 2, 1, 64, 1000, start};
              config.difficulty = 1;
              config.motd = std::move(text);
              config.allow_local_commands = op;
              config.chunk_projection = projection;
              if (op) config.local_command_tree = h.out.share(view::local_command_tree(h.bundle, 1));
              return config;
          }(), h.queue) {
        sessions.restore(h.engine->dump());
    }

    void tick() {
        sessions.process(h.network, h.out, *h.engine);
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
    }

    std::vector<Bytes> order(std::initializer_list<std::string_view> names) {
        std::vector<int> expected;
        for (auto name : names) expected.push_back(h.packet(name));
        auto selected = expected;
        for (auto name : {"server_data", "initialize_border", "ticking_state", "ticking_step", "entity_event"})
            selected.push_back(h.packet(name));
        auto result = h.selected(std::move(selected));
        std::vector<int> actual;
        for (const auto& packet : result) actual.push_back(protocol::open_packet(packet)->id);
        require(actual == expected, "admission synchronization sequence");
        return result;
    }
};

CIRCUIT_TEST("login reserves the data pack name binding before admitting or replacing a player") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        auto data = std::make_shared<server::ServerData>(server::load_server_data(h.bundle, {}).value());
        data->packs.emplace();
        Sessions::Config config{2, 2, 1, 64, 1000, start};
        config.data = data;
        config.force_game_mode = true;
        Sessions sessions(h.bundle, config, h.queue);
        sessions.restore(h.engine->dump());
        const auto attempt = [&](unsigned room) {
            h.queue = CommandQueue(room, h.queue.next_admission());
            h.join();
            sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
        };
        attempt(4);
        require(h.network.delivered(h.id).kicked == "The server is busy" && !sessions.size() &&
                !h.queue.size() && sessions.next_ticket() == 1000, "no partial arrival");
        attempt(5);
        const auto original = h.id;
        require(sessions.find(original) && h.queue.size() == 5, "exact fit for two tickets, presence, mode and name");
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.engine->player(player)->profile.command_name == "Alice", "the pack can resolve the name");
        attempt(9);
        require(h.network.delivered(h.id).kicked == "The server is busy" && !h.network.delivered(original).kicked &&
                sessions.find(original) && sessions.size() == 1 && !h.queue.size() && sessions.next_ticket() == 1002,
                "a short queue cannot displace the current player");
        attempt(10);
        require(h.network.delivered(original).kicked == "translate:multiplayer.disconnect.duplicate_login" &&
                sessions.find(h.id) && sessions.size() == 1 && h.queue.size() == 10, "departure and full replacement fit together");
    }
}

CIRCUIT_TEST("current play admissions order settings, then restore the same world without repeating server data") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool op : {false, true}) {
        const std::string message = op ? "Local" : "";
        Admission admission(version, message, op);
        auto& [h, sessions] = admission;
        sessions.ticking({12.5f, true, 500}, Notice::state, h.out);
        h.join();
        admission.tick();
        const auto joined = admission.order({"login", "change_difficulty", "player_abilities", "set_held_slot",
            "entity_event", "commands", "player_position", "server_data", "player_info_update", "player_info_update",
            "initialize_border", "set_time", "set_default_spawn_position", "game_event", "ticking_state",
            "ticking_step", "set_chunk_cache_center"});
        require(joined[4] == h.wire.entity_event(sessions.find(h.id)->number, op ? 28 : 24) &&
                joined[5] == (op ? view::local_command_tree(h.bundle, 1) : h.wire.empty_commands()),
                "own entity status and existing permission policy");
        require(joined[7] == h.wire.server_data(message) && joined[10] == h.wire.initialize_border() &&
                joined[14] == h.wire.ticking_state(12.5f, true) && joined[15] == h.wire.ticking_step(500),
                "configured description, static border and current pending steps");
        h.queue.admit(PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}).value();
        admission.tick();
        h.selected({});
        sessions.ticking({12.5f, true, 498}, Notice::none, h.out);
        h.input(h.play("client_command").varint(0).take());
        admission.tick();
        const auto again = admission.order({"respawn", "player_position", "set_default_spawn_position", "change_difficulty",
            "set_experience", "initialize_border", "set_time", "set_default_spawn_position", "game_event",
            "ticking_state", "ticking_step", "entity_event", "commands", "set_experience"});
        const auto sky = h.engine->globals();
        require(again[2] == again[7] && again[3] == joined[1] && again[5] == joined[10] &&
                again[6] == h.wire.set_time(h.engine->time(), sky.day_time, sky.daylight_cycle) && again[9] == joined[14] &&
                again[10] == h.wire.ticking_step(498) && again[11] == joined[4] && again[12] == joined[5],
                "respawn samples current time and steps, then restores permissions");
    }
}

CIRCUIT_TEST("current play clock notifications follow successful controls and skip natural step completion") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Admission admission(version, "Local");
        auto& [h, sessions] = admission;
        h.join();
        admission.tick();
        const std::vector<int> clock{h.packet("ticking_state"), h.packet("ticking_step")};
        require(h.selected(clock) == std::vector<Bytes>{h.wire.ticking_state(20, false), h.wire.ticking_step(0)},
                "normal startup state");
        sessions.ticking({12.5f, true, 0}, Notice::state, h.out);
        sessions.ticking({12.5f, true, 0}, Notice::state, h.out);
        sessions.ticking({12.5f, true, 500}, Notice::steps, h.out);
        sessions.ticking({12.5f, true, 489}, Notice::none, h.out);
        const auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        admission.tick();
        const auto state = h.wire.ticking_state(12.5f, true);
        std::size_t read{};
        require(h.selected(clock) == std::vector<Bytes>{state, state, h.wire.ticking_step(500)} &&
                h.selected(peer->id(), read, clock) == std::vector<Bytes>{state, h.wire.ticking_step(489)},
                "new peers receive the current remainder, earlier notifications stay with existing peers");
        sessions.ticking({12.5f, true, 0}, Notice::state, h.out);
        sessions.ticking({12.5f, true, 12}, Notice::steps, h.out);
        sessions.ticking({12.5f, true, 2}, Notice::steps, h.out);
        sessions.ticking({12.5f, true, 0}, Notice::none, h.out);
        sessions.ticking({12.5f, false, 0}, Notice::state, h.out);
        sessions.ticking({12.5f, true, 0}, Notice::state, h.out);
        h.out.flush();
        const std::vector<Bytes> both{h.wire.ticking_step(0), state, h.wire.ticking_step(12), h.wire.ticking_step(2),
                                      h.wire.ticking_state(12.5f, false), state};
        require(h.selected(clock) == both && h.selected(peer->id(), read, clock) == both,
                "cancellation before state, replacements in order, sprint and restoration");
        for (auto invalid : {Sessions::Ticking{std::numeric_limits<float>::quiet_NaN()},
                             Sessions::Ticking{0}, Sessions::Ticking{10001}, Sessions::Ticking{20, false, 1},
                             Sessions::Ticking{20, true, UINT32_MAX}}) {
            bool refused = false;
            try { sessions.ticking(invalid, Notice::state, h.out); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused && !h.out.pending(), "invalid state has no effect on recipients");
        }
        h.network.leave(peer->id());
        admission.tick();
        const auto replacement = h.network.connect(h.bundle.protocol);
        require(replacement->id().slot == peer->id().slot && replacement->id() != peer->id(), "reused inactive slot");
        sessions.ticking({20, false, 0}, Notice::state, h.out);
        require(h.out.pending() == 1, "removed peer is no longer a clock recipient");
        h.out.flush();
    }
}

CIRCUIT_TEST("current play settings stay absent without configuration or on a first-generation recording") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool legacy : {false, true}) {
        const auto projection = legacy ? view::ChunkProjection::first_generation : view::ChunkProjection::current;
        Admission admission(version, legacy ? std::optional<std::string>{"Local"} : std::nullopt, false, projection);
        auto& [h, sessions] = admission;
        h.join();
        admission.tick();
        admission.order({"player_abilities", "set_held_slot", "change_difficulty", "commands"});
        sessions.ticking({20, true, 0}, Notice::state, h.out);
        sessions.ticking({20, true, 50}, Notice::steps, h.out);
        require(!h.out.pending(), "no later clock events");
    }
}

} // namespace
} // namespace circuit::test::avatar

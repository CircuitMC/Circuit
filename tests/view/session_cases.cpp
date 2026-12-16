// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/sessions.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/net_fakes.hpp"
#include "../support/scenario.hpp"

namespace {
using namespace circuit;
using namespace circuit::test;
using net::ConnId;
constexpr auto ignore = [](auto, const auto&, const auto&) {};
constexpr Vec3 west{-0.5, 5, 1}, east{16.5, 5, 1};
const server::PlayerListEntry alice{{1, 1}, "alice", {{"textures", "t", "sig"}, {"other", "v", std::nullopt}}};
const server::PlayerListEntry bob{{1, 2}, "bob", {}};

struct Service {
    const VersionBundle& bundle;
    CommandQueue queue;
    view::Sessions sessions;
    server::Wire wire;
    MemoryNetwork net;
    MemoryOutbox out{net};

    explicit Service(const char* version, std::size_t capacity = 64, std::uint8_t cap = 3, std::uint8_t sim = 2)
        : bundle(**BundleRegistry::select_for_simulation(version)), queue(capacity),
          sessions(bundle, {2, cap, sim, 64, 1000, [](const net::Identity& p) { return p.name == "alice" ? west : east; }}, queue),
          wire(bundle.protocol) {}

    net::JoinRequest join(const server::PlayerListEntry& p, bool allow = false) {
        net::JoinRequest request{net.connect(bundle.protocol), {p.uuid.text(), p.name, p.uuid == alice.uuid, {}},
                                 "fr_fr", static_cast<std::uint8_t>(p.uuid == alice.uuid ? 99 : 1), 66, 0, allow};
        for (const auto& property : p.properties)
            request.identity.properties.push_back({property.name, property.value, property.signature});
        net.admit(request);
        return request;
    }
    net::Bytes packet(ConnId id, std::size_t i) {
        protocol::FrameDecoder decoder;
        decoder.set_compression(net.threshold());
        decoder.feed(net.delivered(id).frames.at(i)).value();
        return decoder.next().value().value();
    }
    protocol::Writer play(std::string_view name) {
        protocol::Writer w;
        w.varint(wire.serverbound(protocol::State::play, name));
        return w;
    }
    net::Bytes settings(std::int8_t distance = 1, bool allow = true, int chat = 0) {
        return play("client_information").string("en_us").i8(distance).varint(chat).boolean(true)
            .u8(17).varint(1).boolean(false).boolean(allow).varint(0).take();
    }
};

struct Batch final : net::Inbox {
    net::InboundBatch next;
    net::InboundBatch take_batch() override { return std::exchange(next, {}); }
};
} // namespace

CIRCUIT_TEST("play sessions send the initial view before chunks and continue batches during a freeze") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Service s(version);
        auto engine = make_engine(s.bundle, 1);
        const auto a = s.join(alice).peer->id(), b = s.join(bob).peer->id();
        require(s.sessions.take(s.net, s.out, ignore) == 2 && s.queue.size() == 4, "two admissions with ticket pairs");
        const auto* player = s.sessions.find(a);
        require(player && player->verified && !s.sessions.find(b)->verified && player->locale == "fr_fr" &&
                player->skin_parts == 66 && player->main_hand == 0 && player->awaiting_position, "initial settings");
        s.sessions.publish(*engine, s.out);
        require(s.out.pending() == 11 && s.net.delivered(a).frames.empty(), "caller controls flushing");
        s.out.flush();
        const auto dimension = server::registry_index(*server::synced_registries(s.bundle.protocol),
                                                     "minecraft:dimension_type", "minecraft:overworld").value();
        for (auto id : {a, b}) {
            const auto& wire = s.wire;
            require(s.packet(id, 0) == wire.join_game({1, 2, 3, 2, dimension, 0}), "server radius for both clients");
            require(s.packet(id, 2) == wire.game_event(13, 0) &&
                    s.packet(id, 3) == wire.chunk_center(id == a ? -1 : 1, 0) &&
                    s.packet(id, 4) == wire.player_position(1, id == a ? west : east, 0, 0), "waiting, center, position");
        }
        require(s.packet(a, 1) == s.wire.player_info_add({alice}) && s.packet(a, 5) == s.wire.player_info_add({bob}) &&
                s.packet(b, 1) == s.wire.player_info_add({alice, bob}), "signed and unsigned properties in both rosters");
        s.sessions.prepare_tick();
        s.sessions.prepare_tick();
        const auto commands = s.queue.drain();
        require(commands.size() == 6 &&
                std::get<AddTicket>(commands[0].body) == AddTicket{1000, {-1, 0}, 3, TicketType::player_loading, 31} &&
                std::get<AddTicket>(commands[1].body) == AddTicket{1001, {-1, 0}, 0, TicketType::player_simulation, 29} &&
                std::get<AddTicket>(commands[2].body) == AddTicket{1002, {1, 0}, 3, TicketType::player_loading, 31} &&
                std::get<PlayerPresence>(commands[4].body) == PlayerPresence{{1, 1}, west}, "ticket and presence order");
        engine->advance(commands);
        s.sessions.publish(*engine, s.out);
        s.out.flush();
        require(s.packet(a, 6) == s.wire.chunk_batch_start() && s.packet(a, 39) == s.wire.chunk_batch_finished(32) &&
                s.packet(b, 5) == s.wire.chunk_batch_start() && s.packet(b, 38) == s.wire.chunk_batch_finished(32),
                "full first batches without repeating centers");
        const auto time = engine->time();
        require(s.sessions.take(s.net, s.out, ignore) == 2, "unchanged cutoff");
        s.sessions.publish(*engine, s.out);
        s.out.flush();
        // The observed radii 3 and 2 cover 81 and 49 columns respectively.
        require(engine->time() == time && s.packet(a, 73) == s.wire.chunk_batch_finished(32) &&
                s.packet(b, 57) == s.wire.chunk_batch_finished(17), "finish only the smaller camera");
        s.sessions.publish(*engine, s.out);
        s.out.flush();
        require(engine->time() == time && s.packet(a, 92) == s.wire.chunk_batch_finished(17) &&
                s.net.delivered(b).frames.size() == 58, "continue the larger view without advancing");
    }
}

CIRCUIT_TEST("play sessions detach one prefix and process input before leave even if already closed") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Service s(version);
        const auto a = s.join(alice).peer->id(), b = s.join(bob).peer->id();
        const auto move = s.play("move_player_pos").f64(0.5).f64(5).f64(1).u8(1).take();
        s.net.receive(a, move);
        s.net.receive(a, s.play("accept_teleportation").varint(2).take());
        s.net.receive(a, move);
        s.net.receive(b, s.settings());
        s.net.receive(a, s.play("accept_teleportation").varint(1).take());
        s.net.receive(a, move);
        std::vector<std::pair<std::uint64_t, ConnId>> order;
        auto dispatch = [&](std::uint64_t arrival, const view::Sessions::Player& p, const server::Intent& intent) {
            order.emplace_back(arrival, p.id);
            if (auto* m = std::get_if<server::intent::Move>(&intent)) {
                require(p.position == west && s.sessions.position(a, m->position.value()), "only accepted movement");
                s.net.receive(b, s.play("swing").varint(0).take());
                s.net.receive(a, s.play("swing").varint(1).take());
            } else {
                require(std::holds_alternative<server::intent::Swing>(intent), "gameplay intent");
                if (p.id == b) require(p.skin_parts == 17 && p.main_hand == 1, "settings updated before swing");
            }
        };
        require(s.sessions.take(s.net, s.out, dispatch) == 8 && order == decltype(order){{8, a}}, "frozen prefix");
        require(s.sessions.find(a)->position == Vec3{0.5, 5, 1} && s.queue.size() == 8, "moved ticket pair");
        s.net.leave(a);
        require(s.sessions.take(s.net, s.out, dispatch) == 11 && order == decltype(order){{8, a}, {9, b}, {10, a}},
                "next prefix in publication order");
        s.out.flush();
        require(!s.sessions.find(a) && s.packet(b, 5) == s.wire.player_info_remove({alice.uuid}), "removed from roster");
        s.sessions.prepare_tick();
        const auto commands = s.queue.drain();
        require(commands.size() == 12 && std::get<AddTicket>(commands[6].body).center == ChunkPos{0, 0} &&
                std::get<PlayerPresence>(commands[10].body) == PlayerPresence{{1, 1}, {}, false, false} &&
                std::get<PlayerPresence>(commands[11].body) == PlayerPresence{{1, 2}, east}, "resume without ghost");
    }
}

CIRCUIT_TEST("play sessions ignore superseded generations and validate a batch before use") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Service s(version);
        const auto old = s.join(alice);
        const auto a = old.peer->id();
        s.net.leave(a);
        const auto fresh = s.join(alice).peer->id();
        require(a.slot == fresh.slot && a.generation < fresh.generation &&
                s.sessions.take(s.net, s.out, ignore) == 3, "same slot in a single prefix");
        s.out.flush();
        const auto size = s.queue.size();
        Batch fake;
        fake.next = {6, {{4, a, old}, {5, a, s.settings()}, {6, a, net::Leave{}}}};
        require(s.sessions.take(fake, s.out, ignore) == 6 && !s.sessions.position(a, east) &&
                !s.sessions.find(a) && s.sessions.find(fresh)->skin_parts == 66 &&
                !s.sessions.find(fresh)->allow_server_listings && s.sessions.find(fresh)->view_distance == 3 &&
                !s.out.pending() && s.queue.size() == size, "old join, input and close have no effect");
        for (net::InboundBatch invalid : std::vector<net::InboundBatch>{
                 {8, {{7, fresh, s.settings()}}}, {9, {{7, fresh, s.settings()}, {9, fresh, net::Leave{}}}},
                 {8, {{7, fresh, s.settings()}, {8, fresh, old}}}}) {
            fake.next = std::move(invalid);
            bool refused{};
            try { s.sessions.take(fake, s.out, ignore); } catch (const std::logic_error&) { refused = true; }
            require(refused && s.sessions.find(fresh)->skin_parts == 66, "no dispatch on invalid prefix");
        }
    }
}

CIRCUIT_TEST("play sessions enforce capacity, replace a UUID and isolate malformed input") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Service s(version);
        const auto a = s.join(alice).peer->id(), b = s.join(bob).peer->id();
        const auto extra = s.join({{1, 3}, "extra", {}}).peer->id();
        const auto replacement = s.join(alice).peer->id();
        s.sessions.take(s.net, s.out, ignore);
        s.out.flush();
        require(s.net.delivered(extra).kicked == "The server is full" && !s.sessions.find(extra) &&
                s.net.delivered(a).kicked == "You logged in from another location" && !s.sessions.find(a) &&
                s.sessions.find(replacement)->ticket == 1004 && s.packet(b, 5) == s.wire.player_info_remove({alice.uuid}) &&
                s.packet(b, 6) == s.wire.player_info_add({alice}), "duplicate replaces prior login even at capacity");
        auto bad = s.settings();
        bad.pop_back();
        s.net.receive(b, std::move(bad));
        s.net.receive(b, s.play("swing").varint(1).take());
        s.net.receive(replacement, s.play("swing").varint(0).take());
        std::vector<ConnId> seen;
        s.sessions.take(s.net, s.out, [&](auto, const auto& p, const auto&) { seen.push_back(p.id); });
        require(seen == std::vector{replacement}, "discard remaining input only from the malformed session");
        s.out.flush();
        require(s.net.delivered(b).kicked && !s.sessions.find(b) && s.sessions.find(replacement), "bad settings isolated");
        Service full(version, 1);
        const auto id = full.join(bob).peer->id();
        bool refused{};
        try { full.sessions.take(full.net, full.out, ignore); } catch (const std::overflow_error&) { refused = true; }
        require(refused && !full.sessions.find(id) && !full.queue.size() && !full.out.pending(), "no half ticket pair");
    }
}

CIRCUIT_TEST("play sessions check both full ticket reaches before replacing a login or moving a view") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Service s(version);
        Vec3 spawn = west;
        view::Sessions sessions(s.bundle, {2, 3, 4, 64, 1000, [&](const auto&) { return spawn; }}, s.queue);
        const auto a = s.join(alice).peer->id();
        s.net.receive(a, s.play("accept_teleportation").varint(1).take());
        sessions.take(s.net, s.out, ignore);
        s.out.flush();
        spawn = {0, 5, world_border - 6 * 16.0};
        const auto replacement = s.join(alice).peer->id();
        sessions.take(s.net, s.out, ignore);
        s.out.flush();
        require(s.net.delivered(replacement).kicked && sessions.find(a) && !sessions.find(replacement) &&
                !sessions.position(a, spawn) && !sessions.position(a, {-spawn.z - 1, 5, 0}) &&
                sessions.find(a)->position == west && s.queue.size() == 2, "no side effects at either edge");
        require(sessions.position(a, {-spawn.z, 5, spawn.z - 1}) && s.queue.size() == 6, "last valid center");

        Service edge(version);
        view::Sessions narrow(edge.bundle, {2, 10, 4, 64, 1000, [](const auto&) {
            return Vec3{world_border - 12 * 16.0, 5, 0};
        }}, edge.queue);
        const auto small = edge.join(bob).peer->id();
        narrow.take(edge.net, edge.out, ignore);
        edge.out.flush();
        require(edge.net.delivered(small).kicked && !narrow.find(small) && !edge.queue.size(),
                "a small client preference cannot make a server ticket fit at login");

        Service tight(version, 5);
        const auto b = tight.join(alice).peer->id();
        tight.net.receive(b, tight.play("accept_teleportation").varint(1).take());
        tight.sessions.take(tight.net, tight.out, ignore);
        require(!tight.sessions.position(b, {world_border - 5 * 16.0, 5, 0}), "loading reach exceeds border");
        bool refused{};
        try { tight.sessions.position(b, east); } catch (const std::overflow_error&) { refused = true; }
        require(refused && tight.sessions.find(b)->position == west && tight.queue.size() == 2, "move group rolled back");
    }
}

CIRCUIT_TEST("play sessions report the same initial game mode on login and both player lists") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Service s(version);
        view::Sessions::Config config{2, 3, 2, 64, 1000, [](const auto&) { return west; }, 1};
        view::Sessions creative(s.bundle, config, s.queue);
        const auto a = s.join(alice).peer->id(), b = s.join(bob).peer->id();
        creative.take(s.net, s.out, ignore);
        s.out.flush();
        const auto dimension = server::registry_index(*server::synced_registries(s.bundle.protocol),
                                                     "minecraft:dimension_type", "minecraft:overworld").value();
        auto first = alice, second = bob;
        first.game_mode = second.game_mode = 1;
        require(s.packet(a, 0) == s.wire.join_game({1, 2, 3, 2, dimension, 1}) &&
                s.packet(b, 0) == s.wire.join_game({1, 2, 3, 2, dimension, 1}) &&
                s.packet(a, 1) == s.wire.player_info_add({first}) && s.packet(a, 5) == s.wire.player_info_add({second}) &&
                s.packet(b, 1) == s.wire.player_info_add({first, second}), "creative mode throughout");
        config.initial_game_mode = 2;
        bool refused{};
        try { view::Sessions invalid(s.bundle, config, s.queue); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "unsupported game mode");
    }
}

CIRCUIT_TEST("view distance and status consent require a complete play settings packet") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Service s(version);
        auto decode = [&](const net::Bytes& bytes) {
            auto packet = protocol::open_packet(bytes).value();
            return s.wire.parse_play(packet.id, packet.fields);
        };
        for (int distance : {-128, -1, 0, 2, 10, 32, 127}) {
            for (bool allow : {true, false}) {
                const auto bytes = s.settings(static_cast<std::int8_t>(distance), allow);
                const auto result = decode(bytes);
                const auto& settings = std::get<server::intent::ClientInformation>(result.value().value());
                require(settings.skin_parts == 17 && settings.main_hand == 1 && settings.view_distance == distance &&
                        settings.allow_server_listings == allow, "retain signed preference and explicit consent");
                auto truncated = bytes;
                for (int tail = 0; tail < 3; ++tail) {
                    truncated.pop_back();
                    require(!decode(truncated), "reject a partial settings suffix");
                }
                auto trailing = bytes;
                trailing.push_back(std::byte{0});
                require(!decode(trailing), "reject trailing fields");
                for (int tail = 1; tail <= 3; ++tail) {
                    auto malformed = bytes;
                    malformed[bytes.size() - tail] = std::byte{3};
                    require(!decode(malformed), "reject invalid filter, consent or particle preference");
                }
            }
        }
        require(!decode(s.settings(8, true, 3)) && !decode(s.settings(8, true, -1)), "reject invalid chat visibility");
    }
}

CIRCUIT_TEST("view distance separates the server loading cap from the signed camera preference") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (const std::uint8_t cap : {10, 2}) {
            Service s(version, 64, cap, 4);
            const bool narrow = cap == 10;
            const auto id = s.join(narrow ? bob : alice, narrow).peer->id();
            s.net.receive(id, s.play("accept_teleportation").varint(1).take());
            s.sessions.take(s.net, s.out, ignore);
            s.out.flush();
            const auto commands = s.queue.drain();
            require(s.sessions.find(id)->allow_server_listings == narrow, "retain configuration consent");
            require(s.sessions.find(id)->view_distance == 2 && commands.size() == 2 &&
                    std::get<AddTicket>(commands[0].body).radius == cap &&
                    std::get<AddTicket>(commands[1].body).level == 27, "fixed server loading and simulation radii");
            const auto dimension = server::registry_index(*server::synced_registries(s.bundle.protocol),
                                                          "minecraft:dimension_type", "minecraft:overworld").value();
            require(s.packet(id, 0) == s.wire.join_game({1, 2, cap, 4, dimension, 0}), "login advertises the server cap");
            const auto next = s.queue.next_admission();
            for (int preference : {10, 4, 1, -128, 127, 2}) {
                s.net.receive(id, s.settings(static_cast<std::int8_t>(preference), preference > 0));
                s.sessions.take(s.net, s.out, ignore);
                const auto* p = s.sessions.find(id);
                require(p && p->view_distance == std::clamp(preference, 2, static_cast<int>(cap)) &&
                        p->allow_server_listings == (preference > 0) && p->main_hand == 1 && p->skin_parts == 17 &&
                        s.queue.next_admission() == next && !s.out.pending(), "resize only the camera");
            }
            const auto border = world_border - 16.0 * (std::max<int>(cap, 4) + 2);
            require(!s.sessions.position(id, {border, 5, 0}) && !s.sessions.position(id, {0, 5, -border - 1}) &&
                    s.queue.size() == 0, "a small camera cannot cross the server ticket boundary");
            require(s.sessions.position(id, {-border, 5, border - 1}), "last valid server center");
            const auto moved = s.queue.drain();
            require(moved.size() == 4 && std::get<AddTicket>(moved[2].body).radius == cap,
                    "movement retains the full server loading radius");
        }
    }
}

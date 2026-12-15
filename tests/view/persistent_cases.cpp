// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/sessions.hpp"
#include "../support/check.hpp"
#include "../support/net_fakes.hpp"
#include "../support/scenario.hpp"
#include <circuit/entity/identity.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit;
using namespace circuit::test;
using net::Bytes;
constexpr auto level = DimensionId::overworld;
constexpr entity::Uuid ns{89, 17};
constexpr PlayerKey player{1, 5};
constexpr Vec3 spawn{0.5, 0., 0.5};
constexpr auto start = [](const auto&) { return spawn; };

struct Host {
    const VersionBundle& bundle;
    CommandQueue queue;
    std::unique_ptr<runtime::Engine> engine;
    view::Sessions sessions;
    server::Wire wire;
    MemoryNetwork network;
    MemoryOutbox out{network};
    net::ConnId id{};
    std::size_t read{};

    Host(const char* version, std::string_view rules, const WorldDump* state = nullptr, std::uint8_t mode = 0)
        : bundle(**BundleRegistry::select_for_replay(version, rules)),
          sessions(bundle, {2, 2, 1, 64, 1000, start, mode}, queue), wire(bundle.protocol) {
        WorldDump initial{};
        initial.next_entity_id = 1;
        initial.entity_namespace = ns;
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        engine = runtime::server_engine_factory()(bundle, 7, options, state ? state : &initial);
        sessions.restore(engine->dump());
    }

    protocol::Writer play(std::string_view name) const {
        protocol::Writer writer;
        writer.varint(wire.serverbound(protocol::State::play, name));
        return writer;
    }
    void input(Bytes packet) { network.receive(id, std::move(packet)); }
    void confirm(int number) { input(play("accept_teleportation").varint(number).take()); }
    void join() {
        auto peer = network.connect(bundle.protocol);
        id = peer->id();
        network.admit({peer, {protocol::Uuid{player.hi, player.lo}.text(), "Alice", false, {}}, "en_us", 2, 127, 1});
        confirm(1);
    }
    void move(double x) {
        input(play("move_player_pos_rot").f64(x).f64(0).f64(0.5).f32(90).f32(0).u8(1).take());
    }
    void tick(std::vector<CommandBody> extra = {}) {
        sessions.process(network, out, *engine);
        for (auto& body : extra) queue.admit(std::move(body)).value();
        sessions.prepare_tick(*engine);
        engine->advance(queue.drain());
        sessions.publish(*engine, out);
        out.flush();
    }
    int packet(std::string_view name) const {
        return wire.ids().id(protocol::State::play, protocol::Bound::clientbound, name);
    }
    std::vector<Bytes> selected(std::vector<int> types) {
        std::vector<Bytes> result;
        const auto& frames = network.delivered(id).frames;
        while (read < frames.size()) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(network.threshold());
            decoder.feed(frames.at(read++)).value();
            auto body = decoder.next().value().value();
            if (std::ranges::find(types, protocol::open_packet(body)->id) != types.end()) result.push_back(std::move(body));
        }
        return result;
    }
};

CIRCUIT_TEST("persistent view snapshots the complete transient stack at birth and return") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host first(version, identity_rules);
        const auto named_stone = named(items::stone, 3, "Temp", 0, first.bundle.protocol);
        const SpawnItem item{{4.5, 2., 4.5}, {}, named_stone};
        const auto uuid = entity::birth_identity(ns, {1}, [](auto) { return false; })->uuid;
        const auto check = [&](Host& host, EntityId id) {
            const auto appeared = host.engine->appearance(level, id);
            require(appeared.has_value(), id.value == 1 ? "transient appearance" : "return appearance");
            require(appeared->uuid == uuid, id.value == 1 ? "born UUID" : "returned UUID");
            require(appeared->item().stack == named_stone, id.value == 1 ? "born stack" : "returned stack");
            require(!host.engine->entity(level, id), id.value == 1 ? "transient removed" : "merge on return");
            const auto packets = host.selected({host.packet("add_entity"), host.packet("set_entity_data"), host.packet("remove_entities")});
            const auto* tables = protocol::ContentTables::for_protocol(host.bundle.protocol);
            require(packets.size() >= 3 &&
                    packets[0] == host.wire.spawn_entity(2, {uuid.high, uuid.low}, tables->entity_type("minecraft:item").value(),
                                                          appeared->position, 0, 0, 0, 0, appeared->velocity) &&
                    packets[1] == host.wire.item_metadata(2, {tables->item_id("minecraft:stone").value(), 3, 0, named_stone.components}) &&
                    packets[2] == host.wire.remove_entities({2}), "ordered spawn metadata and removal");
        };
        first.join();
        first.tick();
        first.tick({item, RemoveEntity{{1}}});
        check(first, {1});

        Host saved(version, identity_rules);
        // The returning column is suspended. A larger stack next door
        // crosses a block boundary on its second tick and absorbs the
        // returned item before the latter has taken its own first tick.
        saved.tick({ticket(1, {}, 1), ticket(10, {3, 0}, 0)});
        saved.tick({SpawnItem{{15.9, 1., 0.5}, {}, named_stone}});
        saved.tick({RemoveTicket{1}});
        auto larger = named_stone;
        larger.count = 5;
        saved.tick({ticket(2, {}, 1), SpawnItem{{16.1, 1.08, 0.5}, {}, larger}});
        const auto state = saved.engine->dump();
        const auto& entities = state.overworld().entities;
        require(entities.size() == 2 && entities[0].returns == state.time + 1 && entities[1].tick_count == 1,
                "pending return beside an active stack");
        Host returning(version, identity_rules, &state);
        returning.join();
        returning.tick();
        check(returning, {3});
        require(returning.engine->entity(level, {2})->item().stack.count == 8, "merged into the active neighbour");
    }
}

CIRCUIT_TEST("persistent view waits for the movement verdict before reach checks and confirms corrections by number") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1);
        h.join();
        h.tick();
        auto initial = h.selected({h.packet("player_position"), h.packet("set_health")});
        require(initial.size() == 2 && initial[0] == h.wire.player_position(1, spawn, 0, 0) &&
                initial[1] == h.wire.set_health(20, 20, 5), "initial status and position");
        h.move(8.5);
        const auto stone = protocol::ContentTables::for_protocol(h.bundle.protocol)->item_id("minecraft:stone").value();
        h.input(h.play("set_creative_mode_slot").i16(36).varint(1).varint(stone).varint(0).varint(0).take());
        h.input(h.play("use_item_on").varint(0).position({8, -1, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                     .boolean(false).boolean(false).varint(7).take());
        h.tick();
        const Vec3 accepted{8.5, 0., 0.5};
        require(h.sessions.find(h.id)->position == accepted && h.engine->player(player)->avatar->position == accepted &&
                h.engine->block(level, {8, 0, 2}) == blocks::air(), "unconfirmed origin cannot place in this batch");
        h.move(4.5);
        h.move(8.5);
        h.input(h.play("use_item_on").varint(0).position({8, -1, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                     .boolean(false).boolean(false).varint(8).take());
        h.tick();
        require(h.engine->block(level, {8, 0, 2}) == blocks::air(), "a second move cannot clear the admission barrier");
        h.move(20.5);
        h.tick();
        const auto correction = h.selected({h.packet("player_position")});
        require(correction == std::vector<Bytes>{h.wire.player_position(2, accepted, 90, 0)} &&
                h.sessions.find(h.id)->awaiting_position, "rejected move returns the committed position");
        h.confirm(1);
        h.move(9.5);
        h.tick();
        require(h.engine->player(player)->avatar->position == accepted, "old confirmation is stale");
        h.confirm(2);
        h.move(16.5);
        h.input(h.play("set_carried_item").i16(2).take());
        h.tick();
        h.tick();
        const auto avatar = h.engine->player(player)->avatar.value();
        require(avatar.position == Vec3{16.5, 0., 0.5} && avatar.held == 2 && avatar.game_mode == 1,
                "held-slot presence uses the committed destination");
        h.network.leave(h.id);
        h.tick();
        const auto saved = h.engine->dump();
        require(saved.overworld().presences.empty() && saved.tickets.empty(), "disconnected after save");
        Host again(version, player_rules, &saved);
        again.join();
        again.tick();
        const auto* p = again.sessions.find(again.id);
        require(p && p->profile.game_mode == 1 && p->held == 2 && p->position == avatar.position && p->yaw == 90,
                "login keeps saved mode, held slot, position and rotation");
        again.selected({again.packet("player_position")});
        again.tick({place({17, 0, 0}, blocks::stone())});
        again.move(17.5);
        again.tick();
        require(again.selected({again.packet("player_position")}) ==
                std::vector<Bytes>{again.wire.player_position(2, avatar.position, 90, 0)},
                "collision returns the saved camera to the player");
    }
}

CIRCUIT_TEST("persistent view rejects unsupported saved players before assigning tickets or altering the avatar") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto refused = [&](const WorldDump& saved) {
            Host again(version, player_rules, &saved);
            const auto before = again.engine->player(player);
            again.join();
            again.sessions.process(again.network, again.out, *again.engine);
            again.out.flush();
            require(again.network.delivered(again.id).kicked && !again.sessions.size() && !again.queue.size() &&
                    again.sessions.next_ticket() == 1000 && again.engine->player(player) == before, "refuse without changes");
        };
        Host dead(version, player_rules);
        dead.join();
        dead.tick();
        require(dead.engine->player(player)->avatar->game_mode == 0, "survival default");
        dead.tick({PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}});
        require(!dead.sessions.size() && dead.network.delivered(dead.id).kicked, "disconnect on death");
        dead.tick();
        const auto saved = dead.engine->dump();
        require(dead.engine->player(player)->avatar->living.dead && saved.tickets.empty(), "death retained without tickets");
        refused(saved);
        for (bool spectator : {false, true}) {
            Host unsupported(version, player_rules);
            const auto dimension = spectator ? level : DimensionId::the_nether;
            unsupported.queue.admit(PlayerPresence{player, spawn, spectator}, dimension).value();
            unsupported.queue.admit(PlayerPresence{player, {}, false, false}, dimension).value();
            unsupported.tick();
            require(unsupported.engine->player(player)->avatar->dimension == dimension, "save a disconnected player");
            refused(unsupported.engine->dump());
        }
    }
}

CIRCUIT_TEST("persistent view publishes the lit lamp before all four acknowledgements for a single creative batch") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1);
        h.join();
        h.tick();
        const std::vector<int> kinds{h.packet("block_update"), h.packet("block_changed_ack")};
        h.selected(kinds);
        const auto& tables = *protocol::ContentTables::for_protocol(h.bundle.protocol);
        const auto give = [&](int held, std::string_view name) {
            h.input(h.play("set_creative_mode_slot").i16(36 + held).varint(1).varint(tables.item_id(name).value())
                        .varint(0).varint(0).take());
            h.input(h.play("set_carried_item").i16(held).take());
        };
        const auto use = [&](int x, int y, int sequence) {
            h.input(h.play("use_item_on").varint(0).position({x, y, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                        .boolean(false).boolean(false).varint(sequence).take());
        };
        give(0, "minecraft:stone");
        h.tick();
        use(1, -1, 1);
        give(1, "minecraft:redstone_lamp");
        use(3, -1, 2);
        give(2, "minecraft:lever");
        use(2, -1, 3);
        use(2, 0, 4);
        h.tick();
        const auto packets = h.selected(kinds);
        const auto& mapping = *evidence::ContentMapping::for_game_version(h.bundle.schema.content_release);
        const server::BlockPalette palette(tables, mapping);
        const auto lever = blocks::lever(true, Direction::south, blocks::LeverFace::floor);
        require(h.engine->block(level, {2, 0, 2}) == lever && h.engine->block(level, {3, 0, 2}) == blocks::lamp(true),
                "lever and lamp powered");
        const std::vector<Bytes> updates{
            h.wire.block_update({1, 0, 2}, palette.wire(blocks::stone())),
            h.wire.block_update({2, 0, 2}, palette.wire(lever)),
            h.wire.block_update({3, 0, 2}, palette.wire(blocks::lamp(true)))};
        require(packets.size() == 7 && std::ranges::is_permutation(std::span(packets).first(3), updates),
                "only final states, including lit lamp");
        for (int i = 0; i < 4; ++i)
            require(packets[3 + i] == h.wire.block_changed_ack(1 + i), "acknowledgements in click order");
    }
}

CIRCUIT_TEST("persistent view keeps the last movement verdict and selected slot across a same-batch departure") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool accepted : {true, false}) for (bool reconnect : {false, true}) {
            Host h(version, player_rules, nullptr, 1);
            h.join();
            h.tick();
            const auto old = h.id;
            h.move(accepted ? 8.5 : 20.5);
            h.input(h.play("set_carried_item").i16(2).take());
            h.network.leave(old);
            if (reconnect) {
                h.join();
                require(h.id.slot == old.slot && h.id.generation > old.generation, "same slot, new generation");
                h.move(3.5); // The provisional confirmation must not permit movement.
            }
            h.tick();
            const auto avatar = h.engine->player(player)->avatar.value();
            const Vec3 expected = accepted ? Vec3{8.5, 0., 0.5} : spawn;
            const auto yaw = accepted ? 90.0f : 0.0f;
            require(avatar.position == expected && avatar.held == 2 && avatar.yaw == yaw,
                    "departure keeps the simulation verdict and later slot");
            const auto state = h.engine->dump();
            if (!reconnect) {
                require(state.overworld().presences.empty() && state.tickets.empty(), "no residual presence or tickets");
                Host later(version, player_rules, &state);
                later.join();
                later.tick();
                const auto* p = later.sessions.find(later.id);
                require(p && p->position == expected && p->held == 2 && p->yaw == yaw, "subsequent login restores final state");
                continue;
            }
            const auto* p = h.sessions.find(h.id);
            require(p && !h.sessions.find(old) && p->position == expected && p->held == 2 && p->yaw == yaw &&
                    p->awaiting_position && state.overworld().presences.size() == 1 && state.tickets.size() == 2,
                    "replacement sees only the resolved avatar");
            const auto packets = h.selected({h.packet("player_position"), h.packet("set_held_slot")});
            require(packets == std::vector<Bytes>{h.wire.player_position(1, spawn, 0, 0), h.wire.set_held_slot(2),
                                                  h.wire.player_position(2, expected, yaw, 0)}, "authoritative second teleport");
            const int at = static_cast<int>(expected.x);
            const auto stone = protocol::ContentTables::for_protocol(h.bundle.protocol)->item_id("minecraft:stone").value();
            h.input(h.play("set_creative_mode_slot").i16(38).varint(1).varint(stone).varint(0).varint(0).take());
            const auto place = [&](int sequence) {
                h.input(h.play("use_item_on").varint(0).position({at, -1, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                             .boolean(false).boolean(false).varint(sequence).take());
            };
            h.confirm(1);
            place(11);
            h.tick();
            require(h.engine->block(level, {at, 0, 2}) == blocks::air(), "late first confirmation cannot enable placement");
            h.confirm(2);
            place(12);
            h.tick();
            require(h.engine->block(level, {at, 0, 2}) == blocks::stone(), "placement after the position correction");
        }
    }
}

CIRCUIT_TEST("persistent view preserves interleaved peer admissions when a login replaces a moving player") {
    constexpr PlayerKey bob{2, 6};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{bob.hi, bob.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        const auto old = h.id;
        h.move(8.5);
        h.network.receive(peer->id(), h.play("set_carried_item").i16(2).take());
        h.join(); // A duplicate UUID before the previous socket has left.
        h.network.receive(peer->id(), h.play("set_carried_item").i16(4).take());
        h.input(h.play("set_carried_item").i16(5).take());
        h.sessions.process(h.network, h.out, *h.engine);
        h.sessions.prepare_tick(*h.engine);
        const auto commands = h.queue.drain();
        std::vector<PlayerResume> order;
        for (const auto& command : commands)
            if (const auto* slot = std::get_if<PlayerResume>(&command.body)) order.push_back(*slot);
        require(std::holds_alternative<PlayerMove>(commands.at(0).body) &&
                order == std::vector<PlayerResume>{{bob, 2}, {player, 0}, {bob, 4}, {player, 5}},
                "restore and slot commands retain global order");
        h.engine->advance(commands);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto a = h.engine->player(player)->avatar.value();
        require(h.network.delivered(old).kicked && a.position == Vec3{8.5, 0, 0.5} && a.yaw == 90 &&
                a.held == 5 && h.engine->player(bob)->avatar->held == 4, "only the replaced generation leaves");
    }
}
} // namespace

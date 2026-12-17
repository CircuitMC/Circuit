// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {
using Sessions = view::Sessions;
using protocol::Uuid;
using protocol::Writer;

constexpr Uuid alice{player.hi, player.lo}, bob{2, 6}, carol{3, 7};
constexpr int waypoint = 0x83;

Bytes marker(Uuid target, int operation, BlockPos pos = {}) {
    Writer w;
    w.u8(0x83).u8(1).u8(operation).u8(1).uuid(target).string("minecraft:default", 17).u8(0).u8(operation == 1 ? 0 : 1);
    if (operation != 1) w.varint(pos.x).varint(pos.y).varint(pos.z);
    return w.take();
}

struct Locator {
    Host h;
    Sessions sessions;
    std::map<net::ConnId, std::size_t> read;

    Locator(const char* release = "java-1.21.8", bool live = true, bool legacy = false, const WorldDump* state = nullptr)
        : h(release, player_rules, state), sessions(h.bundle, [&] {
              Sessions::Config c{4, 2, 1, 64, 1000, start};
              c.allow_local_commands = true;
              if (live) c.motd = "";
              if (legacy) c.chunk_projection = view::ChunkProjection::first_generation;
              return c;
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
    net::ConnId add(Uuid who = bob, std::string name = "Bob") {
        const auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {who.text(), name, false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        tick();
        return peer->id();
    }
    std::vector<Bytes> take(net::ConnId id, std::vector<int> packets = {waypoint}) {
        return h.selected(id, read[id], packets);
    }
    void alone() {
        h.join();
        tick();
        require(take(h.id).empty(), "no self waypoint");
    }
};

CIRCUIT_TEST("local waypoints preserve protocol 769, standalone and legacy session traffic") {
    for (auto [v, live, legacy] : {std::tuple{"java-1.21.4", true, false}, {"java-1.21.8", false, false},
                                  {"java-1.21.8", true, true}}) {
        Locator pair(v, live, legacy);
        pair.alone();
        const auto b = pair.add();
        require(pair.take(pair.h.id).empty() && pair.take(b).empty(), "no markers on either side");
        pair.h.network.leave(b);
        pair.tick();
        require(pair.take(pair.h.id).empty(), "no marker on leave");
    }
}

CIRCUIT_TEST("local waypoints use admission order and remove old generations before the roster entry") {
    Locator world;
    auto& h = world.h;
    world.alone();
    auto b = world.add();
    require(world.take(h.id) == std::vector<Bytes>{marker(bob, 0)} && world.take(b) == std::vector<Bytes>{marker(alice, 0)},
            "entry establishes both directions independently of server listing");
    auto c = world.add(carol, "Carol");
    const int center = h.packet("set_chunk_cache_center"), menu = h.packet("container_set_content");
    const auto initial = world.take(c, {center, waypoint, menu});
    require(initial.size() >= 4 && protocol::open_packet(initial.front())->id == center &&
            initial[1] == marker(alice, 0) && initial[2] == marker(bob, 0) && protocol::open_packet(initial[3])->id == menu,
            "initial trackers between center and inventory");
    require(world.take(h.id) == std::vector<Bytes>{marker(carol, 0)} && world.take(b) == std::vector<Bytes>{marker(carol, 0)},
            "existing players receive only the newcomer");
    h.network.leave(b);
    world.tick();
    require(world.take(h.id, {waypoint, h.packet("player_info_remove")}) ==
            std::vector<Bytes>{marker(bob, 1), h.wire.player_info_remove({bob})}, "remove waypoint before roster entry");
    require(world.take(c) == std::vector<Bytes>{marker(bob, 1)}, "other receiver also retires the target");
    auto back = world.add();
    require(back != b && world.take(back) == std::vector<Bytes>{marker(alice, 0), marker(carol, 0)} &&
            world.take(c) == std::vector<Bytes>{marker(bob, 0)}, "return is a new relationship");
}

CIRCUIT_TEST("local waypoints follow accepted movement and suppress hidden positions and repeats") {
    Locator world;
    auto& h = world.h;
    world.alone();
    const auto b = world.add();
    (void)world.take(b);
    (void)world.take(h.id);
    h.move(-0.125);
    world.tick();
    require(world.take(b) == std::vector<Bytes>{marker(alice, 2, {-1, 0, 0})}, "negative coordinates round down");
    h.move(-0.25);
    world.tick();
    require(world.take(b).empty(), "motion inside the same block");
    h.input(h.play("player_input").u8(0x20).take());
    world.tick();
    require(world.take(b) == std::vector<Bytes>{marker(alice, 1)}, "sneaking removes the position");
    h.move(1.25);
    world.tick();
    require(world.take(b).empty(), "no update while hidden");
    h.input(h.play("player_input").u8(0).take());
    world.tick();
    require(world.take(b) == std::vector<Bytes>{marker(alice, 0, {1, 0, 0})}, "standing shows the accepted position");
    world.tick();
    require(world.take(b).empty() && world.take(h.id).empty(), "no steady state repeats");
}

CIRCUIT_TEST("local waypoints honor locatorBar and restore both directions on respawn") {
    Locator world;
    auto& h = world.h;
    world.alone();
    const auto b = world.add();
    (void)world.take(b);
    (void)world.take(h.id);
    h.command("gamerule locatorBar false");
    world.tick();
    require(world.take(b) == std::vector<Bytes>{marker(alice, 1)} && world.take(h.id) == std::vector<Bytes>{marker(bob, 1)},
            "turn off both directions");
    world.tick();
    require(world.take(b).empty(), "disabled remains silent");
    h.command("gamerule locatorBar true");
    world.tick();
    require(world.take(b) == std::vector<Bytes>{marker(alice, 0)} && world.take(h.id) == std::vector<Bytes>{marker(bob, 0)},
            "restore the current roster");
    h.queue.admit(PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}).value();
    world.tick();
    h.input(h.play("client_command").varint(0).take());
    world.tick();
    const int header = h.packet("respawn"), center = h.packet("set_chunk_cache_center");
    const auto sequence = world.take(h.id, {waypoint, header, center});
    require(sequence.size() == 4 && sequence[0] == marker(bob, 1) && protocol::open_packet(sequence[1])->id == header &&
            protocol::open_packet(sequence[2])->id == center && sequence[3] == marker(bob, 0), "untrack before respawn and track after center");
    require(world.take(b) == std::vector<Bytes>{marker(alice, 1), marker(alice, 0)}, "peer sees the replacement once");
}

CIRCUIT_TEST("local waypoints carry signed block coordinates and reject the older codec") {
    const server::Wire modern(772), older(769);
    constexpr Uuid id{0xa572efd863953415ULL, 0x9f45e914388c2b3eULL};
    require(modern.player_waypoint(id, {-18, -60, 32}, false) == marker(id, 0, {-18, -60, 32}) &&
            modern.player_waypoint(id, {-1, -60, 0}, true) == marker(id, 2, {-1, -60, 0}) &&
            modern.untrack_player(id) == marker(id, 1), "signed VarInts and an empty removal retain the same UUID and icon");
    for (int operation : {0, 1, 2}) {
        bool rejected = false;
        try {
            if (operation == 1) (void)older.untrack_player(id);
            else (void)older.player_waypoint(id, {}, operation == 2);
        } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "protocol 769 has no player waypoint");
    }
}

CIRCUIT_TEST("local waypoints restore the saved rule and hide equipped players without leaking positions") {
    WorldDump state{};
    state.next_entity_id = 1;
    state.entity_namespace = ns;
    state.game_rules["locatorBar"] = 0;
    Locator world("java-1.21.8", true, false, &state);
    auto& h = world.h;
    world.alone();
    const auto b = world.add();
    require(world.take(h.id).empty() && world.take(b).empty(), "saved rule suppresses both directions on login");
    h.command("gamerule locatorBar true");
    world.tick();
    require(world.take(b) == std::vector<Bytes>{marker(alice, 0)}, "active changes restore the current player");
    for (auto item : {items::carved_pumpkin, items::skeleton_skull, items::player_head}) {
        h.queue.admit(SetPlayerSlot{player, 5, {item, 1}}).value();
        world.tick();
        require(world.take(b) == std::vector<Bytes>{marker(alice, 1)}, "head covering suppresses the subject");
        h.queue.admit(SetPlayerSlot{player, 5, {}}).value();
        world.tick();
        require(world.take(b) == std::vector<Bytes>{marker(alice, 0)}, "removing the head covering restores the subject");
    }
    h.command("effect give Alice minecraft:invisibility 90 0 true");
    world.tick();
    require(world.take(b) == std::vector<Bytes>{marker(alice, 1)}, "effect hides the subject independently of particles");
    auto c = world.add(carol, "Carol");
    require(world.take(c) == std::vector<Bytes>{marker(bob, 0)}, "new viewer never receives the hidden position");
    h.command("effect clear Alice minecraft:invisibility");
    world.tick();
    require(world.take(c) == std::vector<Bytes>{marker(alice, 0)}, "newly visible subject added");
}

CIRCUIT_TEST("local waypoints remove exact positions beyond the camera and restore them on return") {
    Locator world;
    auto& h = world.h;
    world.alone();
    auto b = world.add();
    (void)world.take(h.id);
    (void)world.take(b);
    h.command("tp Alice -17.5 0 32.5");
    world.tick();
    require(world.take(b) == std::vector<Bytes>{marker(alice, 0, {-18, 0, 32})}, "observed diagonal camera remains local");
    h.confirm(2);
    h.command("tp Alice 48.5 0 0.5");
    world.tick();
    require(world.take(b) == std::vector<Bytes>{marker(alice, 1)} &&
            world.take(h.id) == std::vector<Bytes>{marker(bob, 1)}, "neither viewer retains an out-of-scope block");
    h.confirm(3);
    h.command("tp Alice 0.5 0 0.5");
    world.tick();
    require(world.take(b) == std::vector<Bytes>{marker(alice, 0)} &&
            world.take(h.id) == std::vector<Bytes>{marker(bob, 0)}, "local positions restored once");
}

CIRCUIT_TEST("local waypoints revoke spectator visibility when the viewer returns to creative") {
    Locator world;
    auto& h = world.h;
    world.alone();
    const auto b = world.add();
    (void)world.take(b);
    (void)world.take(h.id);
    h.command("gamemode spectator Bob");
    world.tick();
    require(world.take(h.id) == std::vector<Bytes>{marker(bob, 1)} && world.take(b).empty(),
            "a spectator can see the ordinary player but is hidden from them");
    h.command("gamemode spectator Alice");
    world.tick();
    require(world.take(h.id) == std::vector<Bytes>{marker(bob, 0)}, "two spectators can see one another");
    h.command("gamemode creative Alice");
    world.tick();
    require(world.take(h.id) == std::vector<Bytes>{marker(bob, 1)}, "local visibility revoked with the observer's new mode");
    h.network.receive(b, h.play("move_player_pos").f64(1.5).f64(0).f64(0.5).u8(1).take());
    world.tick();
    require(world.take(h.id).empty(), "hidden spectator motion remains private");
    h.command("gamemode creative Bob");
    world.tick();
    require(world.take(h.id) == std::vector<Bytes>{marker(bob, 0, {1, 0, 0})}, "ordinary target becomes visible again");
}

CIRCUIT_TEST("local waypoints ignore rejected motion and leave no targets across a replaced connection") {
    Locator world;
    auto& h = world.h;
    world.alone();
    const auto b = world.add();
    (void)world.take(h.id);
    (void)world.take(b);
    h.move(2000);
    world.tick();
    require(h.engine->player(player)->avatar->position == spawn && world.take(b).empty(),
            "a rejected movement packet never sets a marker");
    const auto replacement = world.add();
    require(b != replacement && world.take(h.id) == std::vector<Bytes>{marker(bob, 1), marker(bob, 0)} &&
            world.take(replacement) == std::vector<Bytes>{marker(alice, 0)}, "duplicate profile retires its previous generation");
    h.network.leave(b);
    world.tick();
    require(world.take(h.id).empty() && world.take(replacement).empty(), "a stale close cannot remove the new target");
}
} // namespace
} // namespace circuit::test::avatar

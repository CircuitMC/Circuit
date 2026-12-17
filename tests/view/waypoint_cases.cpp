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

std::vector<int> motion(const Host& h) {
    return {waypoint, h.packet("entity_position_sync"), h.packet("rotate_head")};
}

void walk(Host& h, net::ConnId id, double x) {
    h.network.receive(id, h.play("move_player_pos").f64(x).f64(0).f64(0.5).u8(1).take());
}

Bytes body(const Host& h, int number, double x) {
    return h.wire.entity_position(number, {x, 0, 0.5}, 0, 0, false);
}

CIRCUIT_TEST("local waypoint positions precede known body motion and never repeat inside a block") {
    Locator world;
    auto& h = world.h;
    world.alone();
    const auto b = world.add();
    const int n = world.sessions.find(h.id)->number;
    const auto head = h.wire.head_rotation(n, 0);
    (void)world.take(b);
    (void)world.take(h.id);
    for (const auto& [x, block] : {std::pair{1.5, 1}, {2.5, 2}, {1.5, 1}, {0.5, 0}, {-0.125, -1}, {0.5, 0}}) {
        walk(h, h.id, x);
        world.tick();
        require(world.take(b, motion(h)) == std::vector<Bytes>{marker(alice, 2, {block, 0, 0}), body(h, n, x), head},
                "the accepted block precedes the matching body and head");
        require(world.take(h.id, motion(h)).empty(), "no echo to the moving player");
    }
    walk(h, h.id, 0.75);
    world.tick();
    require(world.take(b, motion(h)) == std::vector<Bytes>{body(h, n, 0.75), head}, "same block keeps motion only");
    walk(h, h.id, 0.75);
    world.tick();
    require(world.take(b).empty(), "zero displacement keeps the marker");
    h.input(h.play("player_input").u8(0x20).take());
    world.tick();
    require(world.take(b, motion(h)) == std::vector<Bytes>{body(h, n, 0.75), head, marker(alice, 1)},
            "withdrawal stays after motion");
    walk(h, h.id, 1.25);
    world.tick();
    require(world.take(b, motion(h)) == std::vector<Bytes>{body(h, n, 1.25), head}, "hidden body can move without a marker");
    h.input(h.play("player_input").u8(0).take());
    world.tick();
    require(world.take(b, motion(h)) == std::vector<Bytes>{marker(alice, 0, {1, 0, 0}), body(h, n, 1.25), head},
            "standing restores the accepted block before the existing body moves");
    world.sessions.publish(*h.engine, h.out);
    h.out.flush();
    world.tick();
    require(world.take(b, motion(h)).empty(), "neither a repeated publish nor an idle tick repeats the update");
}

CIRCUIT_TEST("local waypoint teleports keep adjacent updates and larger tracks before motion") {
    Locator world;
    auto& h = world.h;
    world.alone();
    const auto b = world.add();
    const int n = world.sessions.find(h.id)->number;
    const auto head = h.wire.head_rotation(n, 0);
    (void)world.take(b);
    h.command("tp Alice 1.5 0 0.5");
    world.tick();
    require(world.take(b, motion(h)) == std::vector<Bytes>{marker(alice, 2, {1, 0, 0}), body(h, n, 1.5), head},
            "adjacent teleport uses update");
    h.confirm(2);
    h.command("tp Alice 5.5 0 0.5");
    world.tick();
    require(world.take(b, motion(h)) == std::vector<Bytes>{marker(alice, 0, {5, 0, 0}), body(h, n, 5.5), head},
            "larger teleport uses track");
    h.confirm(3);
    world.tick();
    require(world.take(b).empty(), "confirmation never retracks the destination");
}

CIRCUIT_TEST("local waypoints precede both movers in admission order across slot reuse") {
    Locator world;
    auto& h = world.h;
    world.alone();
    const auto old = world.add();
    const auto c = world.add(carol, "Carol");
    const int retired = world.sessions.find(old)->number;
    (void)world.take(h.id);
    h.network.leave(old);
    world.tick();
    require(world.take(h.id, {h.packet("remove_entities"), waypoint, h.packet("player_info_remove")}) ==
            std::vector<Bytes>{h.wire.remove_entities({retired}), marker(bob, 1), h.wire.player_info_remove({bob})},
            "departing body, locator and profile retire in that order");
    const auto b = world.add();
    require(b.slot == old.slot && b.generation != old.generation && b < c, "body order is now opposite to admission order");
    const int bn = world.sessions.find(b)->number, cn = world.sessions.find(c)->number;
    const auto bh = h.wire.head_rotation(bn, 0), ch = h.wire.head_rotation(cn, 0);
    (void)world.take(h.id);
    (void)world.take(b);
    (void)world.take(c);
    h.network.leave(old);
    walk(h, b, 1.5);
    walk(h, c, 2.5);
    world.tick();
    const auto first = marker(carol, 2, {2, 0, 0}), second = marker(bob, 2, {1, 0, 0});
    require(world.take(h.id, motion(h)) == std::vector<Bytes>{first, second, body(h, bn, 1.5), bh, body(h, cn, 2.5), ch},
            "both updates precede their body packets without changing either stream's order");
    require(world.take(b, motion(h)) == std::vector<Bytes>{first, body(h, cn, 2.5), ch} &&
            world.take(c, motion(h)) == std::vector<Bytes>{second, body(h, bn, 1.5), bh},
            "each recipient sees its peer only");
    world.tick();
    require(world.take(h.id).empty() && world.take(b).empty() && world.take(c).empty(), "no replay from final reconciliation");
}

CIRCUIT_TEST("local waypoints never overtake an earlier withdrawal for the same observer") {
    Locator world;
    auto& h = world.h;
    world.alone();
    const auto b = world.add();
    const auto c = world.add(carol, "Carol");
    const int bn = world.sessions.find(b)->number, cn = world.sessions.find(c)->number;
    (void)world.take(h.id);
    (void)world.take(b);
    h.network.receive(b, h.play("player_input").u8(0x20).take());
    walk(h, c, 1.5);
    world.tick();
    const auto update = marker(carol, 2, {1, 0, 0});
    require(world.take(h.id, motion(h)) == std::vector<Bytes>{body(h, bn, 0.5), h.wire.head_rotation(bn, 0),
                body(h, cn, 1.5), h.wire.head_rotation(cn, 0), marker(bob, 1), update},
            "a deferred removal keeps following markers in their old positions");
    require(world.take(b, motion(h)) == std::vector<Bytes>{update, body(h, cn, 1.5), h.wire.head_rotation(cn, 0)},
            "a separate observer with no withdrawal still gets early motion");
}

CIRCUIT_TEST("local waypoint motion respects simultaneous camera changes and a distant recipient") {
    Locator world;
    auto& h = world.h;
    world.alone();
    const auto b = world.add();
    const auto c = world.add(carol, "Carol");
    const int an = world.sessions.find(h.id)->number, bn = world.sessions.find(b)->number;
    h.command("tp Carol 48.5 0 0.5");
    world.tick();
    h.network.receive(c, h.play("accept_teleportation").varint(2).take());
    world.tick();
    (void)world.take(h.id);
    (void)world.take(b);
    (void)world.take(c);
    walk(h, h.id, -0.125);
    walk(h, b, 1.5);
    world.tick();
    require(world.take(h.id, motion(h)) == std::vector<Bytes>{body(h, bn, 1.5), h.wire.head_rotation(bn, 0),
                marker(bob, 2, {1, 0, 0})}, "a changed camera keeps its roster pass");
    const auto observer = world.take(b, motion(h));
    require(world.take(c, motion(h)) == std::vector<Bytes>{body(h, bn, 1.5), h.wire.head_rotation(bn, 0)},
            "the outer watched column carries Bob's motion without either precise marker");
    h.command("tp Carol 0.5 0 0.5");
    world.tick();
    require(world.take(c) == std::vector<Bytes>{marker(alice, 0, {-1, 0, 0}), marker(bob, 0, {1, 0, 0})},
            "moving the receiver alone rebuilds its in-scope roster in order");
    h.network.receive(c, h.play("accept_teleportation").varint(3).take());
    world.tick();
    h.command("tp Carol 80.5 0 0.5");
    world.tick();
    h.network.receive(c, h.play("accept_teleportation").varint(4).take());
    world.tick();
    require(world.take(c) == std::vector<Bytes>{marker(alice, 1), marker(bob, 1)}, "both markers leave the distant camera");
    walk(h, h.id, -1.125);
    walk(h, b, 2.5);
    world.tick();
    require(world.take(c, motion(h)).empty(), "neither target leaks outside the recipient's columns");
    require(observer == std::vector<Bytes>{marker(alice, 2, {-1, 0, 0}), body(h, an, -0.125),
                h.wire.head_rotation(an, 0)}, "the other camera still has a known moving subject");
}

CIRCUIT_TEST("local waypoint lifecycle never advances a replacement marker past its new body") {
    Locator world;
    auto& h = world.h;
    world.alone();
    const auto b = world.add();
    const int n = world.sessions.find(h.id)->number;
    const auto events = std::vector{waypoint, h.packet("remove_entities"), h.packet("add_entity")};
    (void)world.take(b);
    h.queue.admit(PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}).value();
    world.tick();
    require(world.take(b, events) == std::vector<Bytes>{marker(alice, 1)}, "death conceals the target immediately");
    h.input(h.play("client_command").varint(0).take());
    world.tick();
    const auto frames = world.take(b, events);
    require(frames.size() == 3 && frames[0] == h.wire.remove_entities({n}) &&
            protocol::open_packet(frames[1])->id == h.packet("add_entity") &&
            frames[2] == marker(alice, 0), "old body leaves and new body enters before the replacement marker");
    h.confirm(2);
    world.tick();
    require(world.take(b).empty(), "the reintroduced actor is tracked only once");
}

CIRCUIT_TEST("local waypoint ordering leaves older and embedded body traffic byte identical") {
    for (auto [v, live, legacy] : {std::tuple{"java-1.21.4", true, false}, {"java-1.21.8", false, false},
                                  {"java-1.21.8", true, true}}) {
        Locator world(v, live, legacy);
        auto& h = world.h;
        world.alone();
        const auto b = world.add();
        (void)world.take(b);
        const int n = world.sessions.find(h.id)->number;
        walk(h, h.id, 1.5);
        world.tick();
        require(world.take(b, motion(h)) == std::vector<Bytes>{body(h, n, 1.5), h.wire.head_rotation(n, 0)},
                "the original motion and head rotation remain consecutive");
    }
}

CIRCUIT_TEST("local waypoint motion keeps a spectator's attached camera on the original publication path") {
    Locator world;
    auto& h = world.h;
    world.alone();
    const auto b = world.add();
    const int n = world.sessions.find(h.id)->number;
    h.command("gamemode spectator Bob");
    world.tick();
    (void)world.take(b);
    (void)world.take(h.id);
    h.network.receive(b, h.play("interact").varint(n).varint(1).boolean(false).take());
    world.tick();
    require(world.take(b, {h.packet("set_camera"), waypoint}) == std::vector<Bytes>{h.wire.set_camera(n)},
            "the spectator is following the moving body");
    h.network.receive(b, h.play("accept_teleportation").varint(2).take());
    walk(h, h.id, 1.5);
    world.tick();
    require(world.take(b, motion(h)) == std::vector<Bytes>{body(h, n, 1.5), h.wire.head_rotation(n, 0),
                marker(alice, 2, {1, 0, 0})}, "camera follow defers the existing marker until after the body");
    require(world.take(h.id).empty(), "following the player discloses no spectator position");
}

CIRCUIT_TEST("local waypoint motion cannot outrun a disabled rule or an invisible player") {
    Locator world;
    auto& h = world.h;
    world.alone();
    const auto b = world.add();
    const int n = world.sessions.find(h.id)->number;
    const auto head = h.wire.head_rotation(n, 0);
    (void)world.take(b);
    h.command("gamerule locatorBar false");
    walk(h, h.id, 1.5);
    world.tick();
    require(world.take(b, motion(h)) == std::vector<Bytes>{body(h, n, 1.5), head, marker(alice, 1)},
            "rule disable withdraws the old location without exposing the new block");
    h.command("gamerule locatorBar true");
    walk(h, h.id, 2.5);
    world.tick();
    require(world.take(b, motion(h)) == std::vector<Bytes>{body(h, n, 2.5), head, marker(alice, 0, {2, 0, 0})},
            "re-enabling starts a new sample after motion");
    h.command("effect give Alice minecraft:invisibility 90 0 true");
    walk(h, h.id, 3.5);
    world.tick();
    require(world.take(b, motion(h)) == std::vector<Bytes>{body(h, n, 3.5), head, marker(alice, 1)},
            "the accepted effect suppresses the same tick's new position");
    walk(h, h.id, 4.5);
    world.tick();
    require(world.take(b, motion(h)) == std::vector<Bytes>{body(h, n, 4.5), head}, "no location while invisible");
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

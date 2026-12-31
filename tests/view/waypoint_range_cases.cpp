// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <numbers>

namespace circuit::test::avatar {
namespace {
using Frames = std::vector<Bytes>;
constexpr protocol::Uuid alice{player.hi, player.lo};
constexpr int locator_packet = 0x83;

struct Range {
    Host h;
    view::Sessions sessions;
    std::map<net::ConnId, std::size_t> indices;
    int next{2};

    Range(const char* version = "java-1.21.8", bool recording = false)
        : h(version, portal_rules), sessions(h.bundle, [&] {
              view::Sessions::Config settings{4, 4, 2, 64, 1000, start};
              settings.allow_local_commands = true;
              settings.motd = "";
              if (recording) settings.chunk_projection = view::ChunkProjection::first_generation;
              return settings;
          }(), h.queue) {
        sessions.restore(h.engine->dump());
        h.join();
        tick();
        require(take(h.id).empty(), "no self marker");
    }

    void tick() {
        sessions.process(h.network, h.out, *h.engine);
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
    }

    net::ConnId join(std::uint8_t radius, protocol::Uuid id = {2, 6}, const char* name = "Bob") {
        const auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {id.text(), name, false, {}}, "en_us", radius, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        tick();
        return peer->id();
    }

    void move(std::string_view xz) {
        h.command("tp Alice " + std::string(xz));
        tick();
        require(sessions.find(h.id)->awaiting_position, "teleport approved");
        h.confirm(next++);
        tick();
        require(!sessions.find(h.id)->awaiting_position, "position acknowledged");
    }

    Frames take(net::ConnId id) { return h.selected(id, indices[id], {locator_packet}); }
};

CIRCUIT_TEST("locator edits replace a marker at rest and honor both halves of the range") {
    Range w;
    auto& wire = w.h.wire;
    const auto guest = w.join(4);
    (void)w.take(guest);
    (void)w.take(w.h.id);
    const LocatorIcon icon{"", -5588020};
    for (int i = 0; i < 2; ++i) {
        w.h.command("waypoint modify @s color hex abc");
        w.tick();
        require(w.take(guest) == Frames{wire.untrack_player(alice), wire.player_waypoint(alice, {0, 0, 0}, false, icon)},
                "even a repeated color removes and reintroduces the marker");
        require(w.take(w.h.id).empty(), "no self marker after a command");
    }
    w.h.command("attribute Bob waypoint_receive_range base set 4");
    w.tick();
    require(w.take(guest).empty(), "same position remains inside the radius");
    w.move("4.5 0 0.5");
    require(w.take(guest) == Frames{wire.untrack_player(alice)}, "range excludes equality");
    w.move("4.4 0 0.5");
    require(w.take(guest) == Frames{wire.player_waypoint(alice, {4, 0, 0}, false, icon)},
            "sub-block crossing restores the same block position");
    w.h.command("attribute Alice waypoint_transmit_range base set 0");
    w.tick();
    require(w.take(guest) == Frames{wire.untrack_player(alice)}, "sender can disable its marker");
    w.h.command("attribute Alice waypoint_transmit_range base reset");
    w.tick();
    require(w.take(guest) == Frames{wire.player_waypoint(alice, {4, 0, 0}, false, icon)},
            "range reset retains icon");
}

CIRCUIT_TEST("worn heads hide a player and zero only the effective waypoint transmit range") {
    Range w;
    auto& h = w.h;
    const auto guest = w.join(4);
    (void)w.take(guest);
    h.command("attribute Alice waypoint_transmit_range base set 24");
    h.queue.admit(SetPlayerSlot{player, 36, {items::creeper_head, 1}}).value();
    w.tick();
    require(w.take(guest).empty(), "holding a head leaves the marker alone");
    for (auto item : {items::creeper_head, items::dragon_head, items::piglin_head,
                      items::wither_skeleton_skull, items::zombie_head}) {
        h.queue.admit(SetPlayerSlot{player, 5, {item, 1}}).value();
        w.tick();
        require(w.take(guest) == Frames{h.wire.untrack_player(alice)}, "withdraw the covered player");
        (void)h.selected({});
        h.command("attribute Alice waypoint_transmit_range get");
        h.command("attribute Alice waypoint_transmit_range base get");
        w.tick();
        const auto replies = h.selected({h.packet("system_chat")});
        const auto range = [&](std::size_t index) {
            auto packet = protocol::open_packet(replies.at(index)).value();
            const auto reply = protocol::nbt::read_network(packet.fields).value();
            const auto* args = reply.find("with");
            require(args && args->items().size() == 3 && args->items().back().find(""), "range reply");
            return args->items().back().find("")->real();
        };
        require(replies.size() == 2 && range(0) == 0. && range(1) == 24., "preserve the configured base");
        h.queue.admit(SetPlayerSlot{player, 5, {items::iron_helmet, 1}}).value();
        w.tick();
        require(w.take(guest) == Frames{h.wire.player_waypoint(alice, {0, 0, 0}, false)},
                "a helmet restores transmission");
    }
}

CIRCUIT_TEST("a living waypoint is tracked independently of the ordinary player roster") {
    Range w;
    w.h.command("summon cow 4 0 4 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b}");
    w.tick();
    require(w.take(w.h.id).empty(), "living actors have zero default transmit range");
    const auto state = w.h.engine->dump();
    const auto& entities = state.overworld().entities;
    require(entities.size() == 1 && entities.front().kind == EntityKind::cow, "one persistent cow");
    const auto& cow = entities.front();
    const protocol::Uuid who{cow.uuid.high, cow.uuid.low};
    const auto& wire = w.h.wire;
    w.h.command("attribute @e[type=cow,limit=1] waypoint_transmit_range base set 32");
    w.tick();
    require(w.take(w.h.id) == Frames{wire.player_waypoint(who, {4, 0, 4}, false)}, "range enables a new source");
    w.h.command("waypoint modify @e[type=cow,limit=1] style set demo:star");
    w.tick();
    require(w.take(w.h.id) == Frames{wire.untrack_player(who),
            wire.player_waypoint(who, {4, 0, 4}, false, LocatorIcon{"demo:star"})}, "inline actor icon");
    w.h.command("attribute @e[type=cow,limit=1] waypoint_transmit_range base reset");
    w.tick();
    require(w.take(w.h.id) == Frames{wire.untrack_player(who)}, "actor resets to its own default of zero");
}
CIRCUIT_TEST("locator precision depends on each receiver and excludes the outer corners") {
    Range w;
    auto& wire = w.h.wire;
    auto a = w.join(2);
    auto b = w.join(4, {3, 7}, "Carol");
    (void)w.take(a);
    (void)w.take(b);
    w.move("48.5 0 0.5");
    require(w.take(a) == Frames{wire.chunk_waypoint(alice, 3, 0, false)} &&
            w.take(b) == Frames{wire.player_waypoint(alice, {48, 0, 0}, false)}, "each receiver sees its own resolution");
    w.move("64.5 0 0.5");
    require(w.take(a) == Frames{wire.chunk_waypoint(alice, 4, 0, true)} &&
            w.take(b) == Frames{wire.player_waypoint(alice, {64, 0, 0}, false)}, "neighboring column updates");
    w.move("64.5 0 64.5");
    require(w.take(a) == Frames{wire.chunk_waypoint(alice, 4, 4, false)} &&
            w.take(b) == Frames{wire.chunk_waypoint(alice, 4, 4, false)}, "a diagonal outside the precise range");
    w.move("-63.5 0 -47.5");
    require(w.take(a) == Frames{wire.chunk_waypoint(alice, -4, -3, false)} &&
            w.take(b) == Frames{wire.player_waypoint(alice, {-64, 0, -48}, false)}, "signed neighboring diagonal");
    w.move("-32.0 0 -32.0");
    require(w.take(a) == Frames{wire.player_waypoint(alice, {-32, 0, -32}, false)} &&
            w.take(b) == Frames{wire.player_waypoint(alice, {-32, 0, -32}, false)}, "negative column edge");
    w.tick();
    require(w.take(a).empty() && w.take(b).empty(), "idle step sends no repeats");
}

CIRCUIT_TEST("locator directions react to turns but suppress small changes and repeated motion") {
    Range w;
    auto& wire = w.h.wire;
    auto b = w.join(2);
    (void)w.take(b);
    constexpr auto east = -std::numbers::pi_v<float> / 2;
    w.move("512.5 0 0.5");
    require(w.take(b) == Frames{wire.azimuth_waypoint(alice, east, false)}, "east carries no column");
    w.move("1024.5 0 0.5");
    w.move("512.5 0 4.5");
    require(w.take(b).empty(), "same or small bearing change");
    w.move("0.5 0 720.5");
    require(w.take(b) == Frames{wire.azimuth_waypoint(alice, 0, true)}, "south");
    w.move("-721.5 0 0.5");
    require(w.take(b) == Frames{wire.azimuth_waypoint(alice, -east, true)}, "west");
    w.move("0.5 0 -720.5");
    require(w.take(b) == Frames{wire.azimuth_waypoint(alice, std::numbers::pi_v<float>, true)}, "north");
    w.move("-512.5 0 -255.5");
    require(w.take(b) == Frames{wire.azimuth_waypoint(alice, 2.033663749694824f, true)}, "oblique bearing");
    w.move("239.5 0 239.5");
    require(w.take(b) == Frames{wire.azimuth_waypoint(alice, -.785398006439209f, true)}, "diagonal bearing");
    w.move("8.5 0 0.5");
    require(w.take(b) == Frames{wire.player_waypoint(alice, {8, 0, 0}, false)}, "restored nearby position");
}

CIRCUIT_TEST("locator bearings switch back at the measured horizontal radius and use the last transmitted angle") {
    Range w;
    auto& wire = w.h.wire;
    const auto b = w.join(2);
    (void)w.take(b);
    w.move("512.5 0 0.5");
    require(w.take(b) == Frames{wire.azimuth_waypoint(alice, -std::numbers::pi_v<float> / 2, false)}, "fresh direction");
    w.move("512.5 0 4.75");
    require(w.take(b).empty(), "under half a degree since the last update");
    w.move("512.5 0 5.0");
    const auto changed = w.take(b);
    require(changed.size() == 1, "successive changes add up");
    auto current = protocol::open_packet(changed.front()).value();
    auto& fields = current.fields;
    require(current.id == locator_packet && fields.varint().value() == 2 && fields.boolean().value() &&
            fields.uuid().value() == alice && fields.string(17).value() == "minecraft:default" &&
            !fields.boolean().value() && fields.varint().value() == 3 &&
            fields.f32().value() == -1.5620090961456299f && fields.remaining() == 0, "updated eastward bearing");
    w.move("336.5 0 0.5");
    require(w.take(b) == Frames{wire.azimuth_waypoint(alice, -std::numbers::pi_v<float> / 2, true)}, "distant turn");
    w.move("332.5 0 5.5");
    const auto skew = w.take(b);
    require(skew.size() == 1, "one update for the offset");
    auto change = protocol::open_packet(skew.front()).value();
    auto& bearing = change.fields;
    require(change.id == locator_packet && bearing.varint().value() == 2 && bearing.boolean().value() &&
            bearing.uuid().value() == alice && bearing.string(17).value() == "minecraft:default" &&
            !bearing.boolean().value() && bearing.varint().value() == 3 &&
            bearing.f32().value() == -1.5557363033294678f && bearing.remaining() == 0,
            "offset remains directional");
    w.move("332.5 0 0.5");
    require(w.take(b) == Frames{wire.chunk_waypoint(alice, 20, 0, false)}, "at the radius the column becomes available");
}

CIRCUIT_TEST("a returning receiver gets the visible column before the position") {
    Range w;
    auto& h = w.h;
    auto& wire = h.wire;
    constexpr protocol::Uuid bob{2, 6};
    const auto b = w.join(2, bob);
    h.command("gamerule locatorBar false");
    w.tick();
    w.move("512.5 0 0.5");
    (void)w.take(h.id);
    (void)w.take(b);
    h.command("gamerule locatorBar true");
    w.tick();
    require(w.take(h.id) == Frames{wire.azimuth_waypoint(bob, std::numbers::pi_v<float> / 2, false)},
            "mark the stationary player to the west");
    w.move("32.5 0 0.5");
    require(w.take(h.id) == Frames{wire.chunk_waypoint(bob, 0, 0, false)}, "coarse until camera catches up");
    w.move("8.5 0 0.5");
    require(w.take(h.id) == Frames{wire.player_waypoint(bob, {0, 0, 0}, false)}, "the column is now in range");
    w.move("47.5 0 0.5");
    (void)w.take(b);
    w.move("48.5 0 0.5");
    require(w.take(b) == Frames{wire.chunk_waypoint(alice, 3, 0, false)},
            "a single step out of range cannot disclose a new exact position");
}

CIRCUIT_TEST("a coarse locator obeys hiding, rule suspension and connection generation") {
    Range w;
    auto& h = w.h;
    auto& wire = h.wire;
    const auto b = w.join(2);
    (void)w.take(b);
    w.move("72.5 0 0.5");
    const Frames coarse{wire.chunk_waypoint(alice, 4, 0, false)};
    const Frames gone{wire.untrack_player(alice)};
    require(w.take(b) == coarse, "initial coarse marker");
    h.command("effect give Alice minecraft:invisibility 90 0 true");
    w.tick();
    require(w.take(b) == gone, "invisible subjects disappear");
    h.command("effect clear Alice minecraft:invisibility");
    w.tick();
    require(w.take(b) == coarse, "visible again");
    h.command("gamerule locatorBar false");
    w.tick();
    require(w.take(b) == gone, "rule off");
    w.move("512.5 0 0.5");
    require(w.take(b).empty(), "no changes with rule off");
    h.command("gamerule locatorBar true");
    w.tick();
    const Frames east{wire.azimuth_waypoint(alice, -std::numbers::pi_v<float> / 2, false)};
    require(w.take(b) == east, "rule on restores the current direction");
    h.input(h.play("player_input").u8(0x20).take());
    w.tick();
    require(w.take(b) == gone, "crouching removes even the bearing");
    h.input(h.play("player_input").u8(0).take());
    w.tick();
    require(w.take(b) == east, "track after standing");
    h.network.leave(b);
    w.tick();
    const auto replacement = w.join(2);
    require(b.slot == replacement.slot && b.generation != replacement.generation && w.take(replacement) == east,
            "a new subscription has its own cache");
    h.network.leave(b);
    w.tick();
    require(w.take(replacement).empty(), "stale close cannot retire a replacement");
    h.network.leave(h.id);
    w.tick();
    require(w.take(replacement) == gone, "source departure removes the new subscription");
}

CIRCUIT_TEST("locator direction and chunk payloads stay absent from 769 and first generation projections") {
    for (const auto& [version, legacy] : {std::pair{"java-1.21.4", false}, std::pair{"java-1.21.8", true}}) {
        Range w(version, legacy);
        const auto b = w.join(2);
        w.move("72.5 0 0.5");
        w.move("512.5 0 0.5");
        require(w.take(b).empty() && w.take(w.h.id).empty(), "no marker packet on either connection");
    }
}
} // namespace
} // namespace circuit::test::avatar

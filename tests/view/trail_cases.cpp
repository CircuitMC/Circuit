// SPDX-License-Identifier: AGPL-3.0-only
// The rhythm of movement packets, against recordings of official servers
// (tools/probe/topics/seen/cadence): a player who walks, a display and a
// pig that a command moves in every tick, and single teleports.
#include "../../src/view/trail.hpp"
#include "../support/check.hpp"
#include <circuit/protocol/framing.hpp>
#include <array>
#include <vector>

namespace circuit::test {
namespace {
using view::Trail;

struct Watched {
    server::Wire wire;
    int moves{}, syncs{};
    std::vector<int> full;
    explicit Watched(int protocol) : wire(protocol, {}) {}
    bool is(const protocol::Bytes& packet, std::string_view name) const {
        return protocol::open_packet(packet)->id == wire.ids().id(protocol::State::play, protocol::Bound::clientbound, name);
    }
    void tell(int tick, const Trail::Update& update) {
        if (update.move.empty()) return;
        if (is(update.move, "entity_position_sync")) {
            ++syncs;
            full.push_back(tick);
        } else ++moves;
    }
};

CIRCUIT_TEST("a moving body is told in the turns of its kind and in full after 401 updates") {
    for (int protocol : {769, 772}) {
        for (const auto& [interval, ticks, moves, syncs] : {std::array{1, 1300, 1297, 3}, std::array{3, 1300, 433, 1}, std::array{2, 560, 280, 0}}) {
            Watched seen(protocol);
            Trail::Pose pose{{.5, -60, .5}};
            Trail trail(pose);
            for (int tick = 0; tick < ticks; ++tick) {
                pose.at.x += .01;
                seen.tell(tick, trail.advance(seen.wire, 7, pose, static_cast<unsigned>(interval)));
            }
            require(seen.syncs == syncs && seen.moves == moves, "the recorded numbers of packets");
            if (interval == 1) require(seen.full == std::vector{400, 801, 1202}, "401 updates apart");
        }
    }
}

CIRCUIT_TEST("a body at rest moves by nothing once in sixty ticks") {
    Watched seen(772);
    const Trail::Pose pose{{.5, -60, .5}};
    Trail trail(pose);
    for (int tick = 0; tick < 420; ++tick) seen.tell(tick, trail.advance(seen.wire, 7, pose, 2));
    require(seen.moves == 7 && !seen.syncs, "seven in 420 ticks");
}

CIRCUIT_TEST("a short way fits a relative packet up to the last unit below eight blocks") {
    for (const auto& [way, full] : {std::pair{7.9997, false}, std::pair{7.9999, true}, std::pair{8., true}, std::pair{-8., false}}) {
        server::Wire wire(772, {});
        Watched seen(772);
        Trail::Pose pose{{0, -60, .5}, 0, 0, 0, true};
        Trail trail(pose);
        (void)trail.advance(wire, 7, pose, 1);
        pose.at.x += way;
        seen.tell(1, trail.advance(wire, 7, pose, 1));
        require(seen.syncs == full && seen.moves == !full, "the bound of the packet");
    }
}

CIRCUIT_TEST("turns, landings and the head are told apart") {
    server::Wire wire(769, {});
    Watched seen(769);
    Trail::Pose pose{{0, -60, 0}, 0, 0, 0, true};
    Trail trail(pose);
    (void)trail.advance(wire, 7, pose, 1);
    pose.yaw = 45;
    auto turned = trail.advance(wire, 7, pose, 1);
    require(seen.is(turned.move, "move_entity_rot") && turned.head.empty(), "the body turns first");
    pose.head = 45;
    turned = trail.advance(wire, 7, pose, 1);
    require(turned.move.empty() && turned.head == wire.head_rotation(7, 45), "then the head");
    pose.at.x = 1;
    pose.yaw = 90;
    require(seen.is(trail.advance(wire, 7, pose, 1).move, "move_entity_pos_rot"), "both in one packet");
    pose.grounded = false;
    require(seen.is(trail.advance(wire, 7, pose, 1).move, "entity_position_sync"), "a jump is told in full");
    require(trail.advance(wire, 7, pose, 1).empty(), "nothing new");
}

CIRCUIT_TEST("viewers of a rider are told the turns only, and the place again after the ride") {
    server::Wire wire(772, {});
    Watched seen(772);
    Trail::Pose pose{{0, -60, 0}, 0, 0, 0, true};
    Trail trail(pose);
    (void)trail.advance(wire, 7, pose, 2);
    pose.riding = true;
    for (int tick = 1; tick < 130; ++tick) {
        pose.at.x += .01;
        require(trail.advance(wire, 7, pose, 2).empty(), "the vehicle tells the way");
    }
    pose.yaw = 90;
    auto turned = trail.advance(wire, 7, pose, 2);
    require(seen.is(turned.move, "move_entity_rot"), "a turn on the seat");
    pose.riding = false;
    (void)trail.advance(wire, 7, pose, 2);
    require(seen.is(trail.advance(wire, 7, pose, 2).move, "entity_position_sync"), "the place after getting off");
}
} // namespace
} // namespace circuit::test

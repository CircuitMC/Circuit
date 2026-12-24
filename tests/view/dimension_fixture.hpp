// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "avatar_fixture.hpp"

namespace circuit::view {
// Supply an accepted movement notification between two publications.
// This does not implement a movement command or teleport the game avatar.
struct SessionViewProbe {
    static const auto& books(const Sessions& sessions) { return sessions.books_; }
    static bool notify(Sessions& sessions, net::ConnId id, contracts::DimensionId dimension, contracts::Vec3 position) {
        auto it = sessions.players_.find(id);
        return it != sessions.players_.end() && sessions.relocate_camera(it->second, position, dimension);
    }
    static bool linked(const Sessions& sessions, net::ConnId viewer, net::ConnId subject) {
        const auto it = sessions.followers_.find(subject);
        const bool watching = sessions.clients_.at(viewer).others.contains(subject);
        test::require(watching == (it != sessions.followers_.end() && it->second.contains(viewer)), "player indices agree");
        return watching;
    }
    static auto audience(const Sessions& sessions, contracts::DimensionId dimension, contracts::Vec3 position) {
        return sessions.nearby(position, 16, dimension);
    }
    // Project a real advance separately from avatar and ticket ownership.
    // The engine here supplies the worlds, the notification supplies the camera.
    static void project(Sessions& sessions, const runtime::Engine& engine, net::Outbox& out) {
        Sessions::PickupRemovals slots;
        std::vector<Sessions::PistonAction> actions;
        Sessions::CageUpdates cages;
        Sessions::BucketUpdates buckets;
        std::vector<EntityView::ShotUpdate> volley;
        std::vector<EntityView::BirthUpdate> released;
        sessions.view_.publish(engine, out, [&](const auto& changes) {
            sessions.blocks(engine, out, changes, actions, cages, buckets);
        }, [&] {
            sessions.ordered(engine, out, {}, slots, actions, cages, {}, volley, released);
        });
        test::require(volley.empty() && released.empty(), "no projectile or birth in this world projection");
        test::require(cages.empty() && buckets.empty(), "no cage or bucket updates in the fixture");
        test::require(slots.empty(), "no inventory action in this world projection");
    }
    static bool delayed(const Sessions& sessions, net::ConnId id) {
        const auto& request = sessions.clients_.at(id).digging;
        return request && request->delayed;
    }
    static bool column(const Sessions& sessions, net::ConnId id, contracts::ChunkKey key) {
        return sessions.view_.columns().watching(id, key);
    }
};
} // namespace circuit::view

namespace circuit::test::avatar::worlds {
using Probe = view::SessionViewProbe;
using Id = net::ConnId;
constexpr auto nether = DimensionId::the_nether, end = DimensionId::the_end;
constexpr protocol::Uuid alice{player.hi, player.lo}, bob{2, 6}, carol{3, 7};

struct Fixture {
    Host h;
    view::Sessions sessions;
    std::map<Id, std::size_t> cursors;
    Id a{}, b{};

    Fixture(const char* version, std::string_view rules = portal_rules,
            view::ChunkProjection projection = view::ChunkProjection::current)
        : h(version, rules), sessions(h.bundle, [&] {
            view::Sessions::Config cfg{4, 2, 1, 64, 1000, start};
            cfg.motd = "";
            cfg.chunk_projection = projection;
            cfg.allow_local_commands = true;
            return cfg;
        }(), h.queue) {
        sessions.restore(h.engine->dump());
        h.queue.admit(AddTicket{11, {}, 0, TicketType::forced, 31}, nether).value();
        h.queue.admit(AddTicket{12, {}, 0, TicketType::forced, 31}, end).value();
        a = join(alice, "Alice");
        b = join(bob, "Bob");
        tick();
        flush();
        require(Probe::linked(sessions, a, b) && Probe::linked(sessions, b, a), "both players in view");
        clear();
    }

    Id join(protocol::Uuid uuid, std::string name) {
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {uuid.text(), name, false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        return peer->id();
    }
    void tick() {
        sessions.process(h.network, h.out, *h.engine);
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        flush();
    }
    void flush() {
        sessions.publish(*h.engine, h.out);
        h.out.flush();
    }
    void clear() {
        for (auto id : {a, b}) cursors[id] = h.network.delivered(id).frames.size();
    }
    std::vector<Bytes> take(Id id, const std::vector<int>& packets) {
        return h.selected(id, cursors[id], packets);
    }
    bool move(Id id, DimensionId dimension, Vec3 pos = spawn) {
        return Probe::notify(sessions, id, dimension, pos);
    }
};
} // namespace circuit::test::avatar::worlds

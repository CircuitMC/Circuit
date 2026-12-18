// SPDX-License-Identifier: AGPL-3.0-only
#include "dimension_fixture.hpp"

namespace circuit::test::avatar::worlds {
namespace {
int number(const Bytes& spawn_packet) {
    return protocol::open_packet(spawn_packet).value().fields.varint().value();
}

CIRCUIT_TEST("world transfers isolate identical coordinates and restore tracking when the destination is shared") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Fixture f(version);
        const auto a = f.a, b = f.b;
        const auto n = f.sessions.find(a)->number, m = f.sessions.find(b)->number;
        const auto& w = f.h.wire;
        const auto markers = f.h.bundle.protocol == 772;
        const auto center = f.h.packet("set_chunk_cache_center"), added = f.h.packet("add_entity");
        const std::vector ids{center, added, f.h.packet("remove_entities"), f.h.packet("player_info_remove"), 0x83};
        const auto prior = f.h.queue.next_admission();
        for (auto destination : {nether, end, level}) {
            const auto origin = f.sessions.find(a)->dimension;
            require(f.move(a, destination) && f.sessions.find(a)->dimension == destination &&
                    f.sessions.find(a)->position == spawn && f.h.queue.next_admission() == prior, "view change only");
            require(!Probe::linked(f.sessions, a, b) && !Probe::linked(f.sessions, b, a) &&
                    !Probe::column(f.sessions, a, {origin, {}}), "detach both player indices and old columns immediately");
            require(Probe::audience(f.sessions, destination, spawn) == std::vector{a} &&
                    Probe::audience(f.sessions, origin, spawn) == std::vector{b}, "separate audiences before publication");
            f.flush();
            require(Probe::column(f.sessions, a, {destination, {}}) && !Probe::column(f.sessions, b, {destination, {}}),
                    "only the new observer watches this column");
            std::vector<Bytes> left{w.remove_entities({n})}, arrived{w.chunk_center(0, 0)};
            if (markers) {
                left.push_back(w.untrack_player(alice));
                arrived.push_back(w.untrack_player(bob));
            }
            require(f.take(b, ids) == left && f.take(a, ids) == arrived, "one departure, no roster removal");
            require(f.move(a, destination), "repeat notification");
            f.flush();
            require(f.take(a, ids).empty() && f.take(b, ids).empty(), "no duplicate center or removal");
            require(f.move(b, destination), "second observer follows");
            f.flush();
            auto first = f.take(a, ids), second = f.take(b, ids);
            require(Probe::linked(f.sessions, a, b) && Probe::linked(f.sessions, b, a), "tracking rebuilt in both directions");
            require(first.size() == 1u + markers && second.size() == 2u + markers &&
                    second[0] == w.chunk_center(0, 0), "only the arriving player gets a center");
            const auto check = [&](const auto& packets, int entity, protocol::Uuid who) {
                const auto body = std::ranges::find_if(packets, [&](const auto& packet) {
                    return protocol::open_packet(packet)->id == added;
                });
                require(body != packets.end() && number(*body) == entity, "same network number in a fresh world");
                if (markers)
                    require(std::ranges::count(packets, w.player_waypoint(who, {0, 0, 0}, false)) == 1, "one new marker");
            };
            check(first, m, bob);
            check(second, n, alice);
            f.flush();
            require(f.take(a, ids).empty() && f.take(b, ids).empty(), "stationary snapshots stay quiet");
        }
    }
}

CIRCUIT_TEST("two players changing worlds in the same publication never inherit retired player edges") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Fixture f(version);
        const auto a = f.a, b = f.b, c = f.join(carol, "Carol");
        f.tick();
        f.clear();
        f.cursors[c] = f.h.network.delivered(c).frames.size();
        const int n = f.sessions.find(a)->number, m = f.sessions.find(b)->number;
        require(f.move(b, end) && !Probe::linked(f.sessions, a, b) && !Probe::linked(f.sessions, b, c) &&
                Probe::linked(f.sessions, c, a), "the first transfer only detaches the mover");
        require(f.move(a, end) && !Probe::linked(f.sessions, c, a) && !Probe::linked(f.sessions, a, b),
                "the second transfer cannot carry a stale link");
        f.flush();
        const std::vector ids{f.h.packet("remove_entities"), f.h.packet("add_entity")};
        const auto before = f.take(c, ids);
        const auto after_a = f.take(a, ids), after_b = f.take(b, ids);
        require(before == std::vector<Bytes>{f.h.wire.remove_entities({m, n})}, "old recipient loses both players in order");
        require(after_a.size() == 1 && after_b.size() == 1 && number(after_a.front()) == m && number(after_b.front()) == n,
                "new world receives fresh introductions without old removals");
        require(f.move(b, level) && f.move(b, end), "two changes before the next publication");
        f.flush();
        const auto again = f.take(a, ids);
        require(again.size() == 2 && again.front() == f.h.wire.remove_entities({m}) && number(again.back()) == m &&
                f.take(c, ids).empty(), "return through an unpublished world removes the old body before introduction");
    }
}

CIRCUIT_TEST("camera transfer refuses invalid destinations and historical modes without changing subscriptions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto [rules, projection] : {std::pair{player_rules, view::ChunkProjection::current},
                                        std::pair{portal_rules, view::ChunkProjection::first_generation},
                                        std::pair{portal_rules, view::ChunkProjection::current}}) {
            Fixture f(version, rules, projection);
            const auto before = f.h.queue.next_admission();
            if (projection == view::ChunkProjection::first_generation || rules != portal_rules)
                require(!f.move(f.a, end), "historical session remains in the overworld");
            require(!f.move(f.a, static_cast<DimensionId>(255)) && !f.move(f.a, end, {world_border - 1., 0, 0}) &&
                    !f.move(f.a, end, {0, std::numeric_limits<double>::quiet_NaN(), 0}), "invalid requests fail");
            f.flush();
            const auto* p = f.sessions.find(f.a);
            require(p->dimension == level && p->position == spawn && f.h.queue.next_admission() == before &&
                    Probe::column(f.sessions, f.a, {level, {}}) && Probe::linked(f.sessions, f.a, f.b) &&
                    Probe::linked(f.sessions, f.b, f.a), "failed notification leaves player, tickets and views intact");
            for (auto id : {f.a, f.b})
                require(f.take(id, {f.h.packet("set_chunk_cache_center"), f.h.packet("remove_entities"),
                                    f.h.packet("add_entity"), 0x83}).empty(), "no failed transition packets");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar::worlds

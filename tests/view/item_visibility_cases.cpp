// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/entities.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/net_fakes.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <limits>

namespace {
using namespace circuit;
using namespace circuit::test;
using view::EntityView;

constexpr auto ow = DimensionId::overworld;

CIRCUIT_TEST("command and ordinary items share an inclusive horizontal tracking limit on sent columns") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(v, player_rules);
        WorldDump state;
        state.entity_namespace = entity::Uuid{415, 27};
        state.next_entity_id = 1;
        auto engine = restore_engine(bundle, 41, state);
        Admissions admit;
        engine->advance(admit({AddTicket{1, {6, 0}, 0, TicketType::unknown, 33},
                               AddTicket{2, {4, 5}, 0, TicketType::unknown, 33},
                               AddTicket{3, {0, 6}, 0, TicketType::unknown, 33}}));
        MemoryNetwork network;
        MemoryOutbox out{network};
        auto peer = network.connect(bundle.protocol);
        const auto viewer = peer->id();
        net::JoinRequest request;
        request.peer = peer;
        network.admit(std::move(request));
        EntityView view(bundle, 30);
        const auto camera = [](double x, std::uint32_t cap = 128) {
            return EntityView::Camera{ow, {x, -60, 8.5}, 10, cap};
        };
        require(view.join(peer, camera(8.49)), "observer");
        view.publish(*engine, out);
        out.flush();
        require(view.columns().watching(viewer, {ow, {6, 0}}), "outside the range but inside a sent column");
        engine->advance(admit({SpawnItem{{104.5, -50, 8.5}, {}, {items::stone, 1}, 10000, 0, true},
                               SpawnItem{{104.5, 155, 8.5}, {}, {items::stone, 1}},
                               SpawnItem{{66.1, -50, 85.3}, {}, {items::stone, 1}},
                               SpawnItem{{8.5, -50, 104.5}, {}, {items::stone, 1}}}));
        const auto target = EntityView::Target{ow, EntityId{1}};
        const auto first = engine->entity(ow, target.second).value();
        view.announce(ow, first, out);
        require(!view.network_id(viewer, target) && !out.pending(), "no transient birth outside range");
        view.publish(*engine, out);
        require(view.visible(viewer).empty() && !out.pending(), "no tracked items just beyond the circle");
        view.move(viewer, camera(8.5));
        view.publish(*engine, out);
        require(view.visible(viewer).size() == 4, "same radius across heights and axes");
        const auto number = view.network_id(viewer, target).value();
        out.flush();
        view.move(viewer, camera(8.51));
        view.publish(*engine, out);
        require(view.visible(viewer).size() == 3 && view.resolve(viewer, number) == target, "south leaves the circle");
        out.flush();
        view.move(viewer, camera(8.49));
        view.publish(*engine, out);
        require(!view.resolve(viewer, number) && view.visible(viewer).empty(), "retired number is not interactable");
        out.flush();
        view.move(viewer, camera(8.5));
        view.publish(*engine, out);
        require(view.resolve(viewer, number) == target, "live item re-enters with the original number");
        out.flush();
        view.move(viewer, camera(8.5, 95));
        view.publish(*engine, out);
        require(view.visible(viewer).empty(), "manual lower cap remains binding");
    }
}

CIRCUIT_TEST("item tracking uses the effective client view without changing other entities or historical rules") {
    constexpr std::pair<std::string_view, view::ChunkProjection> profiles[]{
        std::pair{identity_rules, view::ChunkProjection::current},
        std::pair{player_rules, view::ChunkProjection::first_generation},
        std::pair{player_rules, view::ChunkProjection::current},
    };
    for (auto v : {"java-1.21.4", "java-1.21.8"}) for (const auto& [rules, projection] : profiles) {
        const auto& bundle = **BundleRegistry::select_for_replay(v, rules);
        WorldDump state;
        state.entity_namespace = entity::Uuid{416, 28};
        state.next_entity_id = 1;
        auto engine = restore_engine(bundle, 41, state);
        Admissions admit;
        std::vector<CommandBody> tickets;
        for (unsigned n = 2; n <= 6; ++n)
            tickets.emplace_back(AddTicket{n, {static_cast<int>(n), 0}, 0, TicketType::unknown, 33});
        engine->advance(admit(std::move(tickets)));
        MemoryNetwork network;
        MemoryOutbox out{network};
        auto peer = network.connect(bundle.protocol);
        net::JoinRequest request;
        request.peer = peer;
        network.admit(std::move(request));
        const auto id = peer->id();
        const bool limited = rules == player_rules && projection == view::ChunkProjection::current;
        EntityView view(bundle, 10, std::numeric_limits<std::size_t>::max(), nullptr, projection);
        require(view.join(peer, {ow, {8.5, -60, 8.5}, 10, 128}), "observer");
        for (std::uint8_t n : {2, 3, 4, 5, 6, 7, 10}) {
            const int chunks = std::min<int>(6, n);
            view.move(id, {ow, {8.49, -60, 8.5}, n, 128});
            view.publish(*engine, out);
            out.flush();
            require(view.columns().watching(id, {ow, {chunks, 0}}), "map data present at the distance boundary");
            Entity e;
            e.id = {1000u + n};
            e.uuid = {7, e.id.value};
            e.position = {8.5 + 16 * chunks, -60, 8.5};
            e.item().stack = {items::stone, 1};
            view.announce(ow, e, out);
            require(view.network_id(id, {ow, e.id}).has_value() != limited, "just outside the item cap");
            e.set_kind(EntityKind::primed_tnt);
            e.id = {2000u + n};
            e.uuid = {8, e.id.value};
            e.tnt().fuse = 80;
            view.announce(ow, e, out);
            require(view.network_id(id, {ow, e.id}).has_value(), "TNT retains the explicit tracking cap");
            out.flush();
            view.move(id, {ow, {8.5, -60, 8.5}, n, 128});
            view.publish(*engine, out);
            e.set_kind(EntityKind::item);
            e.id = {3000u + n};
            e.uuid = {9, e.id.value};
            e.item().stack = {items::stone, 1};
            view.announce(ow, e, out);
            require(view.network_id(id, {ow, e.id}).has_value(), "boundary is visible at each distance");
            out.flush();
        }
    }
}
CIRCUIT_TEST("item view settings hold existing watchers but births use the new limit immediately") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(v, player_rules);
        WorldDump state;
        state.entity_namespace = entity::Uuid{417, 29};
        state.next_entity_id = 1;
        auto engine = restore_engine(bundle, 41, state);
        Admissions admit;
        engine->advance(admit({AddTicket{1, {6, 0}, 0, TicketType::unknown, 33}}));
        MemoryNetwork network;
        MemoryOutbox out{network};
        auto peer = network.connect(bundle.protocol);
        const auto viewer = peer->id();
        net::JoinRequest request;
        request.peer = peer;
        network.admit(std::move(request));
        EntityView view(bundle, 10);
        auto camera = EntityView::Camera{ow, {8.5, -60, 8.5}, 10, 128};
        require(view.join(peer, camera), "observer");
        const auto publish = [&] {
            view.publish(*engine, out);
            out.flush();
        };
        const auto move = [&](std::uint8_t radius) {
            camera.view_distance = radius;
            view.move(viewer, camera);
            publish();
        };
        const auto target = [](std::uint64_t n) { return EntityView::Target{ow, EntityId{n}}; };
        const auto add = [&](std::uint64_t n, double y) {
            engine->advance(admit({SpawnItem{{104.5, y, 8.5}, {}, {items::stone, 1}, 10000, 0, true}}));
            view.announce(ow, engine->entity(ow, target(n).second).value(), out);
            publish();
        };
        publish();
        add(1, -50);
        const auto first = view.network_id(viewer, target(1)).value();
        move(5);
        require(view.columns().watching(viewer, {ow, {6, 0}}) && view.resolve(viewer, first) == target(1),
                "setting alone keeps a visible item in an already sent column");
        add(2, -40);
        require(view.visible(viewer).size() == 1 && !view.network_id(viewer, target(2)), "a new item sees the smaller limit");
        move(5);
        require(view.visible(viewer).empty() && !view.resolve(viewer, first), "same-position teleport refreshes tracking");
        move(6);
        add(3, -30);
        require(view.visible(viewer).size() == 1 && view.network_id(viewer, target(3)).has_value(),
                "raising the setting only affects fresh items before movement");
        move(6);
        require(view.visible(viewer).size() == 3 && view.resolve(viewer, first) == target(1), "re-entry");
        move(5);
        camera.position.y += 1;
        move(5);
        require(view.visible(viewer).empty(), "even a vertical move applies the smaller limit");
        move(6);
        camera.position.y -= 1;
        move(6);
        require(view.visible(viewer).size() == 3, "vertical move applies the larger limit");
        move(2);
        require(!view.columns().watching(viewer, {ow, {6, 0}}) && view.visible(viewer).empty() &&
                !view.resolve(viewer, first), "a forgotten column must not leak a stale interaction target");
        move(6);
        require(view.visible(viewer).size() == 3, "restoring a sent column restores the previous tracking range");
        move(2);
        move(2);
        move(10);
        require(view.columns().watching(viewer, {ow, {6, 0}}) && view.visible(viewer).empty() &&
                !view.resolve(viewer, first), "a larger preference does not reveal an old item when its column returns");
        add(4, -20);
        require(view.visible(viewer).size() == 1 && view.network_id(viewer, target(4)).has_value(),
                "new drops in the same column use the raised limit");
        camera.position.x += .01;
        move(10);
        require(view.visible(viewer).size() == 4, "movement brings back previously hidden items");
    }
}

CIRCUIT_TEST("experience bottle tracking includes the horizontal boundary and respects a smaller view") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t radius : {2, 8}) {
        const auto& bundle = **BundleRegistry::select_for_replay(v, portal_rules);
        WorldDump state;
        state.entity_namespace = entity::Uuid{415, 27};
        state.next_entity_id = 1;
        auto engine = restore_engine(bundle, 41, state);
        Admissions admit;
        const int chunks = radius == 2 ? 2 : 4;
        engine->advance(admit({AddTicket{1, {chunks, 0}, 0, TicketType::unknown, 33}}));
        MemoryNetwork network;
        MemoryOutbox out{network};
        auto peer = network.connect(bundle.protocol);
        const auto viewer = peer->id();
        net::JoinRequest request;
        request.peer = peer;
        network.admit(std::move(request));
        EntityView view(bundle, 30);
        require(view.join(peer, {ow, {.5, -60, .5}, radius, 128}), "observer");
        view.publish(*engine, out);
        out.flush();
        require(view.columns().watching(viewer, {ow, {chunks, 0}}), "the column covers both positions");
        gameplay::Entity bottle(gameplay::EntityKind::experience_bottle);
        bottle.experience_bottle().thrown.emplace().owner = {1, 2};
        bottle.id = {1};
        bottle.position = {16. * chunks + .501, 80, .5};
        view.announce(ow, bottle, out);
        require(view.visible(viewer).empty() && !out.pending(), "one milliblock outside the viewing radius");
        bottle.position.x = 16. * chunks + .5;
        view.announce(ow, bottle, out);
        require(view.visible(viewer) == std::vector<EntityId>{{1}} && out.pending(), "the boundary includes high shots");
    }
}

} // namespace

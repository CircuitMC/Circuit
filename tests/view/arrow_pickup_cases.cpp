// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"

namespace circuit::test::avatar {
namespace {
WorldDump arrows(const char* version) {
    Host start(version, portal_rules);
    start.tick({ticket(7, {}, 1)});
    auto state = start.engine->dump();
    auto& arrows = state.level(level).entities;
    for (std::uint64_t i = 1; i <= 6; ++i) {
        auto& e = arrows.emplace_back(EntityKind::arrow);
        e.assign_spawn_id({i});
        e.uuid = {91, i};
        e.position = {0.5, static_cast<double>(0.05f), 0.5};
        auto& a = e.arrow();
        a.in_ground = true;
        if (i == 1) continue; // Ordinary summoned arrow, no bow shot.
        a.shot.emplace().owner = {19, 2};
        if (i == 2) a.shot->creative_only = true;
        if (i == 3) a.shot->shake = 7;
        if (i == 4) {
            a.in_ground = false;
            e.position.y = 1.0;
            e.velocity.z = 0.25;
        }
        if (i == 5) e.position.z = 2.5;
    }
    state.next_entity_id = 7;
    return state;
}

CIRCUIT_TEST("arrow pickup requests require a visible settled player shot and respect creative-only recovery") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto state = arrows(version);
        for (const auto mode : {0, 1, 2, 3}) {
            Host h(version, portal_rules, &state, static_cast<std::uint8_t>(mode), false, {}, false, 2, false,
                   engine_under_test());
            h.join();
            h.tick();
            require(h.selected({h.packet("add_entity")}).size() == 6, "six distinct visible arrows");
            h.sessions.prepare_tick(*h.engine);
            std::vector<EntityId> admitted;
            for (const auto& command : h.queue.drain()) {
                if (const auto* pickup = std::get_if<PickUp>(&command.body)) {
                    require(pickup->player == player && pickup->selected == hotbar_first &&
                                pickup->creative == (mode == 1),
                            "the observing player supplies the request");
                    admitted.push_back(pickup->entity);
                }
            }
            std::vector<EntityId> expected;
            if (mode == 1) expected.push_back({2});
            if (mode != 3) expected.push_back({6});
            require(admitted == expected, "ordinary, shaking, flying and distant arrows stay put");
        }
    }
}

CIRCUIT_TEST("settled arrow pickup tests the current pose and the original single precision dimensions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (int pose : {0, 5, 3}) {
            Host terrain(version, portal_rules);
            terrain.tick({ticket(7, {}, 1)});
            std::vector<CommandBody> layout;
            for (int x : {1, 2})
                for (int y = 0; y < 3; ++y) layout.emplace_back(place({x, y, 0}, blocks::stone()));
            if (pose == 3) layout.emplace_back(place({0, 1, 0}, blocks::stone()));
            terrain.tick(std::move(layout));
            require(terrain.engine->block(level, {1, 2, 0}) == blocks::stone() &&
                        (terrain.engine->block(level, {0, 1, 0}) == blocks::stone()) == (pose == 3),
                    "the supporting wall and low ceiling are present before restoring the arrows");
            auto state = terrain.engine->dump();
            for (Vec3 at : {Vec3{2.05, .35, .5}, Vec3{2.0501, .35, .5}, Vec3{1.35, 1.1, .5},
                            Vec3{1.35, 1.101, .5}, Vec3{1.35, 1.999, .5}, Vec3{1.35, 2., .5},
                            Vec3{1.35, 2.29999995, .5}, Vec3{1.35, 2.29999996, .5}}) {
                auto& e = state.level(level).entities.emplace_back(EntityKind::arrow);
                e.assign_spawn_id({state.next_entity_id++});
                e.uuid = {90, e.id.value};
                e.position = at;
                e.arrow().in_ground = true;
                e.arrow().shot.emplace().owner = {99, 7};
            }
            Host h(version, portal_rules, &state, 0, false, {}, false, 2, false, engine_under_test());
            h.join();
            h.tick();
            require(h.selected({h.packet("add_entity")}).size() == 8, "all eight support points are visible");
            for (std::uint64_t id = 1; id <= 8; ++id)
                require(h.engine->entity(level, {id})->arrow().in_ground, "none of the test arrows fell free");
            if (pose == 5 || pose == 3) {
                if (h.bundle.protocol == 769) h.input(h.play("player_command").varint(1).varint(0).varint(0).take());
                h.input(h.play("player_input").u8(0x20).take());
            }
            h.sessions.process(h.network, h.out, *h.engine);
            h.sessions.prepare_tick(*h.engine);
            const auto commands = h.queue.drain();
            std::vector<EntityId> requests{{1}, {3}};
            if (pose != 3) requests.insert(requests.end(), {{4}, {5}});
            if (pose == 0) requests.insert(requests.end(), {{6}, {7}});
            std::vector<EntityId> chosen;
            for (const auto& c : commands)
                if (auto* take = std::get_if<PickUp>(&c.body)) chosen.push_back(take->entity);
            require(chosen == requests, "a forced crawl overrides shift and shortens the pickup volume");
            h.engine->advance(commands);
            for (const auto id : requests)
                require(!h.engine->entity(level, id), "the authoritative envelope accepts the same set");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("creature cauldron feedback orders lava wounds, death, burning and the next tracked fire bit") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::chicken, EntityKind::endermite}) {
            const bool dead = kind == EntityKind::chicken;
            const bool mite = kind == EntityKind::endermite;
            Host setup(game, portal_rules);
            setup.tick({ticket(7, {}, 1), SetDifficulty{2}, SetGameRule{"doMobLoot", 0}});
            auto state = setup.engine->dump();
            auto& body = state.level(level).entities.emplace_back(kind);
            body.assign_spawn_id({state.next_entity_id++});
            body.uuid = {9, body.id.value};
            body.seeded = true;
            body.position = {4.5, .5, 3.5};
            if (!mite) {
                body.animal().no_gravity = body.animal().timers.no_ai = true;
                if (dead) body.animal().timers.egg_lay_time = 6200;
            }
            Host h(game, portal_rules, &state, 1, false, {}, false, 2, false, engine_under_test());
            h.join();
            h.tick();
            const auto spawned = h.selected({h.packet("add_entity")});
            require(spawned.size() == 1, "one established target");
            const auto id = protocol::open_packet(spawned[0])->fields.varint().value();
            const auto frames = [&] {
                return h.selected({h.packet("set_entity_data"), h.packet("damage_event"), h.packet("sound"),
                                   h.packet("entity_event")});
            };
            const auto flag = [&](bool fire) {
                server::Wire::PlayerData bits{};
                bits.flags = fire ? 1 : 0;
                return h.wire.player_data(id, bits);
            };
            const auto sound = [&](const Bytes& frame, int holder) {
                auto p = protocol::open_packet(frame).value();
                return p.id == h.packet("sound") && p.fields.varint() == holder && p.fields.varint() == (mite ? 5 : 6);
            };
            const auto pot = [&](std::string_view name) {
                const auto block = registry::find_block(h.bundle.schema.content_release, name).value();
                return place({4, 0, 3}, BlockState::registered(registry::block(block).default_state));
            };
            h.tick({pot("lava_cauldron")});
            const auto hit = frames();
            const auto injury = std::ranges::find(hit, h.wire.damage_event(id, 24));
            const auto burn = std::ranges::find_if(hit, [&](const auto& frame) {
                return sound(frame, h.bundle.protocol == 769 ? 599 : 612);
            });
            require(injury < burn && burn != hit.end() && std::ranges::find(hit, flag(true)) == hit.end(),
                    "lava precedes the burn sound and the fire bit is not yet set");
            if (dead) {
                const auto animation = std::ranges::find(hit, h.wire.entity_event(id, 3));
                require(injury < animation && animation < burn, "death status before the generic burn");
            }
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            require(frames().empty(), "the frozen final state cannot advance a pending flag or repeat sounds");
            h.tick();
            require(std::ranges::count(frames(), flag(true)) == 1, "second turn displays fire even at a constant timer");
            if (dead) continue;
            h.tick({pot("water_cauldron")});
            const auto cool = frames();
            require(std::ranges::find(cool, flag(false)) == cool.end(), "contact still displays the opening fire");
            require(std::ranges::count_if(cool, [&](const auto& frame) { return sound(frame, 617); }) ==
                    (h.bundle.protocol == 772 ? 1 : 0), "only the newer release sounds the quench");
            h.tick();
            require(std::ranges::count(frames(), flag(false)) == 1, "next turn clears only the fire bit");
        }
    }
}

} // namespace
} // namespace circuit::test::avatar

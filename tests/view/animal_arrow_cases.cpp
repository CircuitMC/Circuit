// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/arrow_effects.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/potions.hpp>
#include <algorithm>
#include <array>

namespace circuit::test::avatar {
namespace {

WorldDump shooting_range(const char* version, const protocol::ComponentCodec& codec) {
    Host seed(version, portal_rules);
    seed.tick({ticket(7, {}, 1), SetGameRule{"doMobLoot", 0}});
    auto state = seed.engine->dump();
    auto& entities = state.level(level).entities;
    const auto add = [&](EntityKind kind, Vec3 at) -> Entity& {
        auto& e = entities.emplace_back(kind);
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = {7, e.id.value};
        e.position = at;
        return e;
    };
    for (int row = 0; row < 5; ++row) {
        auto& e = add(row == 1 ? EntityKind::chicken : EntityKind::cow, {8.5, 0, 1.5 + row * 3});
        e.animal().no_gravity = e.animal().timers.no_ai = true;
        if (row == 1) e.animal().timers.egg_lay_time = 6400;
    }
    const auto arrow = [&](int row, double speed) -> ArrowPayload& {
        // End turn one outside even the expanded cow hitbox. On turn two
        // the slowest arrow enters the cow and the fast one passes through
        // the smaller chicken hitbox even without any collision margin.
        auto& e = add(EntityKind::arrow, {8.5 - speed - .84, .3, 1.5 + row * 3});
        e.velocity = {speed, 0, 0};
        e.arrow().shot.emplace().owner = player;
        return e.arrow();
    };
    for (auto speed : {.45, .95, 1.45}) arrow(0, speed);
    arrow(1, 2.2);
    arrow(2, .95).fire = 100;
    arrow(3, .95).shot->projectile = {items::spectral_arrow, 1};
    const auto poison = codec.with_potion({}, potions::id("minecraft:poison").value(), {}).value();
    arrow(4, .95).shot->projectile = {items::tipped_arrow, 1, 0, poison};
    return state;
}

CIRCUIT_TEST("animal arrow hits preserve cause, direct identity, protection, retirement and later effects") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto protocol = BundleRegistry::select_for_replay(version, portal_rules).value()->protocol;
        const auto& codec = *protocol::ComponentCodec::for_protocol(protocol);
        auto config = std::make_shared<server::ServerData>();
        config->registries = *server::synced_registries(protocol);
        auto rules = std::make_shared<GameData>();
        rules->arrow_effects_of = [&](const ItemStack& ammo) { return server::arrow_effects(codec, ammo); };
        config->game = rules;
        const auto state = shooting_range(version, codec);
        Host h(version, portal_rules, &state, 0, false, config, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const auto login = h.selected({h.packet("login"), h.packet("add_entity")});
        require(login.size() == 13, "five targets, seven flying arrows and the player's login");
        const auto owner = protocol::open_packet(login.front())->fields.i32().value();
        std::array<int, 13> ids{};
        for (std::size_t i = 1; i < ids.size(); ++i)
            ids[i] = protocol::open_packet(login[i])->fields.varint().value();
        const auto frames = [&] {
            return h.selected({h.packet("set_entity_data"), h.packet("damage_event"), h.packet("entity_event"),
                               h.packet("sound"), h.packet("game_event"), h.packet("remove_entities"),
                               h.packet("set_entity_motion")});
        };
        const auto metadata = [&](int target, int health, int arrows) {
            server::Wire::PlayerData data{};
            if (health >= 0) data.health = health;
            if (!health) data.pose = 7;
            if (arrows >= 0) data.arrows = arrows;
            return h.wire.player_data(ids[target], data);
        };
        const auto index = [](const auto& stream, const Bytes& packet) {
            const auto it = std::ranges::find(stream, packet);
            require(it != stream.end() && std::ranges::count(stream, packet) == 1, "one exact packet");
            return it - stream.begin();
        };
        h.tick();
        const auto impact = frames();
        const auto wounds = std::ranges::count_if(impact, [&](const auto& bytes) {
            return protocol::open_packet(bytes)->id == h.packet("damage_event");
        });
        require(wounds == 5, "the two protected strikes do not retrigger damage");
        const auto hit = index(impact, h.wire.damage_event(ids[1], 0, owner, ids[6]));
        const auto removed = index(impact, h.wire.remove_entities({ids[6]}));
        const auto three = index(impact, metadata(1, 7, 3));
        require(hit < removed && removed < three &&
                index(impact, h.wire.remove_entities({ids[8]})) < three, "one count for three simultaneous impacts");
        const auto death = index(impact, h.wire.entity_event(ids[2], 3));
        require(index(impact, h.wire.damage_event(ids[2], 0, owner, ids[9])) < death &&
                death < index(impact, h.wire.remove_entities({ids[9]})) &&
                death < index(impact, metadata(2, 0, 1)), "death precedes projectile retirement and the dying pose");
        for (int n = 3; n <= 5; ++n) index(impact, metadata(n, 8, 1));
        const auto sound = [&](int holder, int x, int z) {
            return std::ranges::count_if(impact, [&](const Bytes& bytes) {
                auto p = protocol::open_packet(bytes).value();
                return p.id == h.packet("sound") && p.fields.varint() == holder && p.fields.varint() == 6 &&
                    p.fields.i32() == x && p.fields.i32() == 0 && p.fields.i32() == z;
            });
        };
        require(sound(protocol == 769 ? 370 : 372, 68, 12) == 1 && sound(protocol == 769 ? 307 : 309, 68, 36) == 1,
                "one adult wound sound and one chicken death sound at the two contact points");
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(frames().empty(), "a second publication has no previous injury or sound");
        h.tick();
        const auto next = frames();
        server::Wire::PlayerData flame{};
        flame.flags = 1;
        index(next, h.wire.player_data(ids[3], flame));
        server::Wire::PlayerData glow{};
        glow.flags = 64;
        glow.particles.emplace().push_back({"entity_effect", 0xff94a061});
        index(next, h.wire.player_data(ids[4], glow));
        server::Wire::PlayerData poison{};
        poison.particles.emplace().push_back({"entity_effect", 0xff87a363});
        index(next, h.wire.player_data(ids[5], poison));
        for (int target : {3, 4, 5}) {
            const auto speed = h.wire.entity_motion(ids[target], {3136. / 8000, 0, 0});
            const auto& data = target == 3 ? flame : target == 4 ? glow : poison;
            if (protocol == 769) {
                require(index(next, speed) < index(next, h.wire.player_data(ids[target], data)),
                        "the damped motion precedes the first effect");
            } else {
                for (const auto& body : next) {
                    auto packet = protocol::open_packet(body).value();
                    require(packet.id != h.packet("set_entity_motion") || packet.fields.varint() != ids[target],
                            "unchanged velocity is silent");
                }
            }
        }
        std::vector<Bytes> later;
        for (int i = 2; i <= 21; ++i) {
            h.tick();
            const auto step = frames();
            later.insert(later.end(), step.begin(), step.end());
            if (i == 13) index(step, h.wire.damage_event(ids[5], 27));
            if (i == 14) index(step, metadata(5, 7, -1));
        }
        index(later, metadata(5, 7, -1));
        require(index(later, h.wire.entity_event(ids[2], 60)) < index(later, h.wire.remove_entities({ids[2]})),
                "retire a dying chicken after its final status");
        index(later, h.wire.damage_event(ids[3], 31));
        index(later, h.wire.damage_event(ids[5], 27));
    }
}

CIRCUIT_TEST("animal arrow crossing a chicken reaches the earlier expanded target one turn sooner") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto protocol = BundleRegistry::select_for_replay(version, portal_rules).value()->protocol;
        auto state = shooting_range(version, *protocol::ComponentCodec::for_protocol(protocol));
        auto& entities = state.level(level).entities;
        std::erase_if(entities, [](const Entity& target) { return target.id.value != 2 && target.id.value != 9; });
        auto& arrow = entities.back();
        // On turn two the tip reaches x=8.088, 0.412 from the chicken's
        // center. The earlier release expands the hitbox by another 0.3.
        arrow.position.x = 8.5 - 2 * arrow.velocity.x - .39;
        Host h(version, portal_rules, &state, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        auto initial = h.selected({h.packet("login"), h.packet("add_entity")});
        require(initial.size() == 3, "chicken and arrow precede the crossing");
        auto owner = protocol::open_packet(initial[0])->fields.i32().value();
        auto target = protocol::open_packet(initial[1])->fields.varint().value();
        auto shot = protocol::open_packet(initial[2])->fields.varint().value();
        const std::vector<Bytes> hit{h.wire.damage_event(target, 0, owner, shot), h.wire.entity_event(target, 3),
                                     h.wire.remove_entities({shot})};
        for (int turn : {2, 3}) {
            h.tick();
            auto packets = h.selected({h.packet("damage_event"), h.packet("entity_event"), h.packet("remove_entities")});
            if (turn == (protocol == 769 ? 2 : 3)) require(packets == hit, "one lethal hit on entry");
            else require(packets.empty(), "no premature or repeated impact");
        }
    }
}

} // namespace
} // namespace circuit::test::avatar

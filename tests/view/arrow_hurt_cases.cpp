// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <bit>

namespace circuit::test::avatar {
namespace {

struct ArrowParty : Host {
    struct Peer {
        net::ConnId id{};
        std::size_t cursor{};
        int number{};
    };
    static constexpr PlayerKey victim{2, 9};
    Peer shooter, target, witness;
    int arrow{};
    float release_health{};

    ArrowParty(const char* version, bool shield = false)
        : Host(version, portal_rules, nullptr, 0, false, {}, false, 3, false, engine_under_test()) {
        join();
        shooter.id = id;
        const auto admit = [&](Peer& peer, PlayerKey key, const char* name) {
            auto c = network.connect(bundle.protocol);
            peer.id = c->id();
            network.admit({c, {protocol::Uuid{key.hi, key.lo}.text(), name, false, {}}, "en_us", 2, 127, 1});
            network.receive(peer.id, play("accept_teleportation").varint(1).take());
        };
        admit(target, victim, "Bob");
        admit(witness, {4, 5}, "Carol");
        tick();
        for (auto who : {&shooter, &target, &witness}) {
            const auto login = frames(*who, {"login"});
            require(login.size() == 1, "the observer has a current player number");
            who->number = protocol::open_packet(login.front())->fields.i32().value();
        }
        network.receive(target.id, play("move_player_pos_rot").f64(.5).f64(0).f64(4.5).f32(180).f32(0).u8(1).take());
        network.receive(witness.id, play("move_player_pos_rot").f64(3.5).f64(0).f64(2.5).f32(0).f32(0).u8(1).take());
        tick({SetPlayerSlot{player, hotbar_first, {items::bow, 1}},
              SetPlayerSlot{player, offhand_slot, {items::arrow, 5}},
              SetPlayerSlot{victim, offhand_slot, shield ? ItemStack{items::shield, 1} : ItemStack{}}});
        require(engine->player(victim)->avatar->position == Vec3{.5, 0, 4.5}, "distinct body along the shot path");
    }
    std::vector<Bytes> frames(Peer& peer, std::initializer_list<std::string_view> names) {
        std::vector<int> kinds;
        for (auto name : names) kinds.push_back(packet(name));
        return selected(peer.id, peer.cursor, kinds);
    }
    void pause(int count) {
        while (count--) {
            sessions.publish(*engine, out);
            out.flush();
        }
    }
    void shoot(bool shield = false) {
        for (auto who : {&shooter, &target, &witness}) frames(*who, {});
        tick({PlayerBow{player, hotbar_first, 20, 0, 0, 4198}});
        release_health = engine->player(victim)->avatar->living.health;
        for (auto who : {&shooter, &target, &witness}) {
            const auto add = frames(*who, {"add_entity"});
            require(add.size() == 1, "a projectile must be visible before a direct hit");
            const auto n = protocol::open_packet(add.front())->fields.varint().value();
            if (who == &shooter) arrow = n;
            else require(n == arrow, "one network identity for this projectile");
        }
        for (int i = 0; i < 4; ++i) {
            if (shield) tick({PlayerShield{victim, offhand_slot}});
            else tick();
            if (std::ranges::any_of(engine->events(), [](const auto& e) { return e.kind == TraceKind::player_hurt; }))
                return;
        }
        require(false, "the shot reaches the target");
    }
};

CIRCUIT_TEST("player arrow damage preserves both source IDs and delivers role-specific feedback around the removal") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ArrowParty h(version);
        h.shoot();
        const auto& records = h.engine->events();
        const auto source = std::ranges::find(records, TraceKind::player_arrow_source, &TraceRecord::kind);
        require(source != records.end() && records.end() - source >= 3 && source[1].kind == TraceKind::player_hurt &&
                source[2].kind == TraceKind::player_impulse, "adjacent projectile, wound and motion");
        const auto angle = std::bit_cast<float>(static_cast<std::uint32_t>(source[1].c >> 32));
        const auto& impulse = source[2];
        const Vec3 push{bits_double(impulse.a), bits_double(impulse.b), bits_double(impulse.c)};
        const auto n = h.target.number;
        const auto motion = h.wire.entity_motion(n, push);
        const auto live = h.engine->player(ArrowParty::victim)->avatar.value();
        server::Wire::PlayerData data{};
        data.health = live.living.health;
        data.arrows = 1;
        require(*data.health < 20 && *data.health > 0, "one nonlethal hit");
        for (auto who : {&h.shooter, &h.target, &h.witness}) {
            const auto result = h.frames(*who, {"damage_event", "hurt_animation", "game_event", "remove_entities",
                                                "set_health", "set_entity_data", "set_entity_motion"});
            std::vector<Bytes> expected{h.wire.damage_event(n, 0, h.shooter.number, h.arrow)};
            if (who == &h.target) expected.push_back(h.wire.hurt_animation(n, angle));
            if (who == &h.shooter) expected.push_back(h.wire.game_event(6, 0));
            expected.push_back(h.wire.remove_entities({h.arrow}));
            if (who == &h.target) expected.push_back(h.wire.set_health(*data.health, live.food, live.saturation));
            else expected.push_back(motion);
            expected.push_back(h.wire.player_data(n, data));
            expected.push_back(motion);
            require(result == expected, "role-specific impact, projectile retirement, health and arrow count");
        }
        h.pause(579);
        for (auto who : {&h.shooter, &h.target, &h.witness})
            require(h.frames(*who, {"set_entity_data", "set_health", "damage_event"}).empty(), "no duplicate held update");
        h.pause(1);
        data.health.reset();
        data.arrows = 0;
        for (auto who : {&h.shooter, &h.target, &h.witness})
            require(h.frames(*who, {"set_entity_data", "set_health"}) == std::vector<Bytes>{h.wire.player_data(n, data)},
                    "the count expires on the player clock, including paused world turns");
    }
}

CIRCUIT_TEST("player arrow guard feedback deflects the shot without announcing a hit or an embedded arrow") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ArrowParty h(version, true);
        h.shoot(true);
        const auto& records = h.engine->events();
        const auto hit = std::ranges::find(records, TraceKind::player_hurt, &TraceRecord::kind);
        require(hit != records.end() && (hit->c & hurt_event::blocked) &&
                h.engine->player(ArrowParty::victim)->avatar->living.health == 20, "a real shield deflection");
        for (auto who : {&h.shooter, &h.target, &h.witness}) {
            const auto result = h.frames(*who, {"damage_event", "hurt_animation", "game_event", "set_health",
                                                "set_entity_data", "entity_event", "sound"});
            const auto self = who == &h.target;
            const bool old = h.bundle.protocol == 769;
            require(result.size() == (self ? 1 : 2), "the shield blocks body damage and the shooter notification");
            if (old) require(result.front() == h.wire.entity_event(h.target.number, 29), "legacy shield event");
            else require(protocol::open_packet(result.front())->id == h.packet("sound"), "new shield sound");
            if (!self) require(protocol::open_packet(result.back())->id == h.packet("sound"), "nearby hit feedback");
        }
    }
}

CIRCUIT_TEST("overlapping player arrow hits do not restart the embedded countdown") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ArrowParty h(version);
        h.shoot();
        const auto first = h.engine->time();
        for (int i = 0; i < 19; ++i) h.tick();
        const auto before = h.engine->player(ArrowParty::victim)->avatar->living.health;
        h.shoot();
        require(h.release_health > before, "regeneration also updates health between release and impact");
        const auto elapsed = h.engine->time() - first;
        require(elapsed > 10 && elapsed < 580, "two separate wounds within the first interval");
        const auto update = [&](int value, bool health) {
            server::Wire::PlayerData data{};
            if (health) data.health = h.engine->player(ArrowParty::victim)->avatar->living.health;
            data.arrows = value;
            std::vector<Bytes> expected;
            if (health) {
                server::Wire::PlayerData regen{};
                regen.health = h.release_health;
                expected.push_back(h.wire.player_data(h.target.number, regen));
            }
            expected.push_back(h.wire.player_data(h.target.number, data));
            for (auto who : {&h.shooter, &h.target, &h.witness})
                require(h.frames(*who, {"set_entity_data"}) == expected,
                        "regeneration and impact stay separate, expiry follows the first deadline");
        };
        update(2, true);
        h.pause(579 - static_cast<int>(elapsed));
        for (auto who : {&h.shooter, &h.target, &h.witness})
            require(h.frames(*who, {"set_entity_data"}).empty(), "a second arrow has not shortened the interval");
        h.pause(1);
        update(1, false);
        h.pause(579);
        for (auto who : {&h.shooter, &h.target, &h.witness})
            require(h.frames(*who, {"set_entity_data"}).empty(), "the remaining arrow has a full interval");
        h.pause(1);
        update(0, false);
    }
}

CIRCUIT_TEST("three arrow wounds leave a shorter second interval without resetting the first") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ArrowParty h(version);
        Tick start{};
        for (int round = 0; round < 3; ++round) {
            if (round) for (int i = 0; i < 18; ++i) h.tick();
            h.tick({PlayerBow{player, hotbar_first, 11, 0, 0, 4198}});
            for (int i = 0; i < 6; ++i) {
                h.tick();
                if (std::ranges::any_of(h.engine->events(), [](const auto& e) {
                        return e.kind == TraceKind::player_hurt;
                    })) break;
            }
            require(std::ranges::any_of(h.engine->events(), [](const auto& e) {
                        return e.kind == TraceKind::player_hurt;
                    }), "each short draw wounds the target");
            if (!round) start = h.engine->time();
        }
        const auto elapsed = static_cast<int>(h.engine->time() - start);
        for (auto who : {&h.shooter, &h.target, &h.witness}) h.frames(*who, {});
        const int waits[]{580 - elapsed, 560, 580};
        for (int i = 0; i < 3; ++i) {
            h.pause(waits[i] - 1);
            for (auto who : {&h.shooter, &h.target, &h.witness})
                require(h.frames(*who, {"set_entity_data"}).empty(), "a full interval elapses before removal");
            h.pause(1);
            server::Wire::PlayerData data{};
            data.arrows = 2 - i;
            const auto packet = h.wire.player_data(h.target.number, data);
            for (auto who : {&h.shooter, &h.target, &h.witness})
                require(h.frames(*who, {"set_entity_data"}) == std::vector<Bytes>{packet},
                        "each removal becomes visible once to all three players");
        }
    }
}

} // namespace
} // namespace circuit::test::avatar

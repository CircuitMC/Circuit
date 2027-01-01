// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/gameplay/player.hpp>

namespace circuit::test::avatar {
namespace {
constexpr PlayerKey other{2, 9};

ItemStack item(std::string_view id) { return {items::by_name(id).value(), 1}; }

net::ConnId join_peer(Host& h, PlayerKey key, const char* name, double x, double z) {
    auto peer = h.network.connect(h.bundle.protocol);
    const auto id = peer->id();
    h.network.admit({peer, {protocol::Uuid{key.hi, key.lo}.text(), name, false, {}}, "en_us", 2, 127, 1});
    h.network.receive(id, h.play("accept_teleportation").varint(1).take());
    h.tick();
    h.network.receive(id, h.play("move_player_pos").f64(x).f64(0).f64(z).u8(1).take());
    h.tick();
    return id;
}

CIRCUIT_TEST("avatar batch keeps sweep deaths and reflected hits when the main target leaves") {
    constexpr PlayerKey third{3, 12};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {}).value());
        auto game = std::make_shared<GameData>();
        game->enchantments_of = [](const auto&, bool) {
            return std::vector<std::pair<std::uint32_t, int>>{{8, 1}};
        };
        auto& helmet = game->enchantment_effects[8];
        helmet.slots = enchantments::slot_bit(equipment::Slot::head);
        auto& reflect = helmet.post_attack.emplace_back();
        reflect.enchanted = enchantments::Party::victim;
        auto& spikes = reflect.effects.emplace_back();
        spikes.kind = enchantments::EntityEffect::Kind::damage;
        spikes.damage_type = "minecraft:thorns";
        spikes.a.a = spikes.b.a = 2;
        data->game = game;
        Host h(version, player_rules, nullptr, 0, false, data, false, 3);
        h.join();
        h.tick({SetDifficulty{2}, SetGameRule{"naturalRegeneration", 0}, SetPlayerSlot{player, 36, item("minecraft:iron_sword")}});
        const auto bob = join_peer(h, other, "Bob", 2.5, 0.5);
        const auto carol = join_peer(h, third, "Carol", 2.5, 1.5);
        h.move(0.5);
        h.tick({SetPlayerSlot{other, 5, item("minecraft:iron_helmet")},
                PlayerHurt{third, 19, static_cast<std::uint8_t>(Harm::magic)}});
        for (int i = 0; i < 24; ++i) h.tick();
        const auto damage = h.packet("damage_event"), motion = h.packet("set_entity_motion");
        const auto killed = h.packet("player_combat_kill");
        std::size_t offset{};
        h.selected(carol, offset, {});
        h.selected({});
        h.input(h.play("interact").varint(2).varint(1).boolean(false).take());
        h.network.leave(bob);
        h.tick();
        require(!h.sessions.find(bob), "primary target left this batch");
        require(h.engine->player(third)->avatar->living.dead, "sweep committed before departure");
        require(h.engine->player(player)->avatar->living.health == 18, "thorns committed before departure");
        const auto number = h.sessions.find(carol)->number;
        const auto belongs = [](const Bytes& frame, int kind, int entity) {
            auto packet = protocol::open_packet(frame).value();
            return packet.id == kind && packet.fields.varint().value() == entity;
        };
        const auto impact = h.selected(carol, offset, {damage, killed, motion});
        require(impact.size() >= 3 && belongs(impact[0], damage, number) && belongs(impact[1], killed, number) &&
                std::ranges::any_of(impact, [&](const auto& frame) { return belongs(frame, motion, number); }),
                "remaining target sees the damage, death screen and knockback");
        const auto hits = h.selected({damage});
        require(hits.size() == 2 && belongs(hits[0], damage, number) &&
                belongs(hits[1], damage, h.sessions.find(h.id)->number),
                "attacker observes the sweep and its own reflected damage");
    }
}

CIRCUIT_TEST("avatar batch corrects a rejected hotbar selection before respawn") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.input(h.play("set_carried_item").i16(2).take());
        h.tick();
        const auto held = h.packet("set_held_slot");
        h.selected({held});
        h.command("kill @s");
        h.input(h.play("set_carried_item").i16(4).take());
        h.tick();
        const auto dead = h.engine->player(player)->avatar.value();
        require(dead.living.dead && dead.held == 2, "selection after death was rejected");
        require(h.sessions.find(h.id)->held == 2 && h.selected({held}) == std::vector<Bytes>{h.wire.set_held_slot(2)},
                "correct the displayed and session slot");
        h.input(h.play("client_command").varint(0).take());
        h.tick();
        h.confirm(2);
        h.tick({SetPlayerSlot{player, 38, item("minecraft:apple")}});
        h.input(h.play("player_action").varint(6).position({0, 0, 0}).i8(0).varint(2).take());
        h.tick();
        require(h.engine->player(player)->slots[offhand_slot] == item("minecraft:apple") && h.selected({held}).empty(),
                "the authoritative slot works after respawn without a second correction");
    }
}

CIRCUIT_TEST("avatar batch restores game mode, abilities and tracking after a rejected mode change") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 0, true);
        h.join();
        h.tick();
        const auto bob = join_peer(h, other, "Bob", 2.5, 0.5);
        h.command("kill @s");
        h.tick();
        require(h.engine->player(player)->avatar->living.dead, "body awaiting respawn");
        const auto abilities = h.packet("player_abilities"), mode = h.packet("game_event");
        const auto info = h.packet("player_info_update");
        std::size_t offset{};
        h.selected(bob, offset, {});
        h.selected({});
        for (const auto name : {"spectator", "creative"}) {
            h.network.receive(bob, h.play("chat_command").string(std::string("gamemode ") + name + " Alice", 32767).take());
            h.tick();
            const auto* actor = h.sessions.find(h.id);
            require(h.engine->player(player)->avatar->game_mode == 0 && actor->profile.game_mode == 0,
                    "a dead player's mode remains authoritative");
            const auto changes = h.selected({abilities, mode});
            require(changes.size() >= 3 && changes[changes.size() - 2] == h.wire.game_event(3, 0) &&
                    changes.back() == h.wire.player_abilities(0, 0.05f, 0.1f), "restore game mode and abilities");
            const auto updates = h.selected(bob, offset, {info, h.packet("add_entity")});
            require(std::ranges::find(updates, h.wire.player_info_game_mode(actor->profile.uuid, 0)) != updates.end(),
                    "observer receives corrected game mode");
            if (std::string_view{name} == "spectator")
                require(std::ranges::any_of(updates, [&](const auto& frame) {
                    return protocol::open_packet(frame)->id == h.packet("add_entity");
                }), "observer tracks the body again");
            require(h.queue.drain().empty(), "presentation never issues another mode request");
        }
        h.input(h.play("client_command").varint(0).take());
        h.tick();
        h.confirm(2);
        h.tick();
        require(!h.engine->player(player)->avatar->living.dead && h.sessions.find(h.id)->profile.game_mode == 0,
                "respawn keeps survival");
    }
}

CIRCUIT_TEST("avatar batch sends a post-attack effect before its instant or milk removal") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool milk : {false, true}) {
            Host h(version, player_rules, nullptr, 0, true);
            h.join();
            h.tick();
            join_peer(h, other, "Bob", 2.5, 0.5);
            if (milk) {
                h.tick({SetPlayerSlot{player, 36, item("minecraft:milk_bucket")}});
                h.input(h.play("use_item").varint(0).varint(2).f32(0).f32(0).take());
                for (int i = 0; i < 31; ++i) h.tick();
            }
            const auto kinds = std::vector{h.packet("update_mob_effect"), h.packet("remove_mob_effect")};
            h.selected(kinds);
            h.input(h.play("interact").varint(2).varint(1).boolean(false).take());
            h.command(milk ? "effect give @s speed" : "effect give @s instant_health");
            h.tick();
            const auto effect = effects::id(milk ? "speed" : "instant_health").value();
            const auto state = h.engine->player(player).value();
            require(state.avatar->living.effects.empty(), "no lasting effect");
            if (milk) require(state.slots[36] == item("minecraft:bucket"), "milk finished in the grant tick");
            require(h.selected(kinds) == std::vector<Bytes>{h.wire.update_mob_effect(1, effect, 0, milk ? 600 : 1, 14),
                                                          h.wire.remove_mob_effect(1, effect)},
                    "add precedes removal");
            h.tick();
            require(h.selected(kinds).empty(), "no delayed ghost effect");
        }
    }
}

CIRCUIT_TEST("avatar presentation sends fresh data before health and only changed attributes after the batch") {
    using attributes::Attribute;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1);
        h.join();
        h.tick();
        auto data = server::Wire::PlayerData{};
        data.health = 20;
        data.skin_parts = 127;
        const auto entry = [&](Attribute type, std::vector<attributes::Modifier> modifiers = {}) {
            return attributes::Instance{type, std::move(modifiers)};
        };
        const std::array first{
            entry(Attribute::block_interaction_range, {attributes::creative_block_range}),
            entry(Attribute::entity_interaction_range, {attributes::creative_entity_range}), entry(Attribute::movement_speed)};
        const auto changed = std::array{entry(Attribute::block_interaction_range), entry(Attribute::entity_interaction_range)};
        const auto types = std::vector{h.packet("set_entity_data"), h.packet("set_health"), h.packet("update_attributes")};
        require(h.selected(types) == std::vector<Bytes>{h.wire.player_data(1, data), h.wire.set_health(20, 20, 5),
                                                       h.wire.update_attributes(1, first)}, "initial presentation");
        h.tick({PlayerMode{player, 0}});
        require(h.selected(types).empty(), "mode attributes wait until the next tick");
        h.tick();
        require(h.selected(types) == std::vector<Bytes>{h.wire.update_attributes(1, changed)}, "reach only");
        h.tick();
        require(h.selected(types).empty(), "no stationary repetition");
    }
}

CIRCUIT_TEST("avatar presentation sends the full effect duration on addition and removes it when the level expires") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        const auto types = std::vector{h.packet("update_mob_effect"), h.packet("remove_mob_effect")};
        const auto speed = effects::id("speed").value();
        const auto boost = effects::id("health_boost").value();
        h.tick({PlayerEffect{player, speed, 2, 3, true}, PlayerEffect{player, boost, 0, -1, false, true}});
        require(h.selected(types) == std::vector<Bytes>{h.wire.update_mob_effect(1, speed, 2, 3, 8),
                                                       h.wire.update_mob_effect(1, boost, 0, -1, 15)}, "initial levels");
        h.tick();
        require(h.selected(types).empty(), "no decrement packet");
        h.tick();
        require(h.selected(types) == std::vector<Bytes>{h.wire.remove_mob_effect(1, speed)}, "expiry");
        h.tick({PlayerEffect{player, boost, 1, 2}});
        require(h.selected(types) == std::vector<Bytes>{h.wire.update_mob_effect(1, boost, 1, 2, 6)}, "temporarily stronger");
        h.tick();
        require(h.selected(types) == std::vector<Bytes>{h.wire.update_mob_effect(1, boost, 0, -1, 7)}, "infinite level restored");
        h.tick({PlayerEffect{player, boost, 0, 0}});
        require(h.selected(types) == std::vector<Bytes>{h.wire.remove_mob_effect(1, boost)}, "clear");
    }
}

CIRCUIT_TEST("avatar presentation resends long levels without duplicating attributes and shows expired lower levels") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        const auto speed = effects::id("speed").value();
        const auto effects = std::vector{h.packet("update_mob_effect"), h.packet("remove_mob_effect")};
        h.tick({PlayerEffect{player, speed, 0, 602}});
        h.selected(effects);
        h.tick();
        require(h.selected(effects) == std::vector<Bytes>{h.wire.update_mob_effect(1, speed, 0, 600, 6)}, "periodic refresh");
        h.tick();
        server::Wire::PlayerData particles{};
        particles.particles.emplace().push_back(effects::particle(speed));
        require(h.selected({h.packet("update_attributes"), h.packet("set_entity_data")}) ==
                    std::vector<Bytes>{h.wire.player_data(1, particles)}, "repeat only the particles on periodic refresh");
        h.tick({PlayerEffect{player, speed, 0, 0}});
        h.tick({PlayerEffect{player, speed, 0, 4}});
        h.tick({PlayerEffect{player, speed, 1, 2}});
        h.tick({PlayerEffect{player, speed, 1, 4}});
        h.tick();
        h.tick();
        h.selected(effects);
        h.tick();
        require(h.selected(effects) == std::vector<Bytes>{h.wire.update_mob_effect(1, speed, 0, 0, 6),
                                                         h.wire.remove_mob_effect(1, speed)}, "expired lower level before removal");
    }
}

CIRCUIT_TEST("avatar presentation keeps the offhand bit when lowering a shield") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick({SetPlayerSlot{player, offhand_slot, item("minecraft:shield")}});
        const auto data = std::vector{h.packet("set_entity_data")};
        h.selected(data);
        h.input(h.play("use_item").varint(1).varint(2).f32(0).f32(0).take());
        h.tick();
        server::Wire::PlayerData state{};
        state.living = 3;
        require(h.selected(data) == std::vector<Bytes>{h.wire.player_data(1, state)}, "raised off hand");
        h.input(h.play("player_action").varint(5).position({0, 0, 0}).i8(0).varint(3).take());
        h.tick();
        state.living = 2;
        require(h.selected(data) == std::vector<Bytes>{h.wire.player_data(1, state)}, "lowered off hand");
    }
}

CIRCUIT_TEST("avatar presentation eating needs a full use, cancels on release and sends the accepted finish once") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick({SetPlayerSlot{player, 36, item("minecraft:golden_apple")}});
        const auto use = [&] { h.input(h.play("use_item").varint(0).varint(2).f32(0).f32(0).take()); };
        const auto events = std::vector{h.packet("entity_event")};
        use();
        h.tick();
        h.input(h.play("player_action").varint(5).position({0, 0, 0}).i8(0).varint(3).take());
        for (int i = 0; i < 35; ++i) h.tick();
        require(!h.engine->player(player)->slots[36].empty() && h.selected(events).empty(), "released");
        use();
        for (int i = 0; i < 31; ++i) h.tick();
        require(!h.engine->player(player)->slots[36].empty() && h.selected(events).empty(), "still eating");
        h.tick();
        h.tick();
        require(h.engine->player(player)->slots[36].empty() && h.engine->player(player)->avatar->living.absorption == 4 &&
                h.selected(events) == std::vector<Bytes>{h.wire.entity_event(1, 9)}, "authoritative consumption");
    }
}

CIRCUIT_TEST("avatar presentation publishes every swing in a batch and suppresses early restarts") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{other.hi, other.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.move(0.5);
        h.tick();
        const auto events = std::vector{h.packet("animate"), h.packet("set_entity_motion")};
        std::size_t offset{};
        h.selected(bob, offset, events);
        const auto swing = [&](int hand) { h.input(h.play("swing").varint(hand).take()); };
        swing(0);
        swing(1);
        h.tick();
        require(h.selected(bob, offset, events) == std::vector<Bytes>{h.wire.animate(1, 0), h.wire.animate(1, 3)},
                "both swings precede the start of the animation");
        for (int i = 0; i < 3; ++i) {
            swing(1);
            h.tick();
        }
        require(h.selected(bob, offset, events).empty(), "swing already in progress");
        swing(0);
        h.input(h.play("move_player_pos").f64(0.5).f64(0.4).f64(0.5).u8(0).take());
        h.tick();
        require(h.selected(bob, offset, events) == std::vector<Bytes>{
                    h.wire.animate(1, 0), h.wire.entity_motion(1, {0, static_cast<double>(0.42f), 0})},
                "swing restarts and an accepted jump has the observed initial velocity");
        require(h.selected({h.packet("set_entity_motion")}).empty(), "jump is predicted by the sender");
        for (int i = 0; i < 4; ++i) h.tick();
        h.tick({PlayerHurt{player, 30, static_cast<std::uint8_t>(Harm::kill)}});
        h.selected(bob, offset, events);
        swing(0);
        h.tick();
        require(h.selected(bob, offset, {h.packet("animate")}) == std::vector<Bytes>{h.wire.animate(1, 0)},
                "late swing remains visible after the attacker dies");
    }
}

CIRCUIT_TEST("player damage uses the synchronized registry without loaded packs for both viewers") {
    // tests/fixtures/registries: magic is 27 and player_attack is 34 on both releases.
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.tick();
        const auto bob = join_peer(h, other, "Bob", 2.5, .5);
        const auto alice_id = h.sessions.find(h.id)->number, bob_id = h.sessions.find(bob)->number;
        const auto events = std::vector{h.packet("damage_event")};
        std::size_t offset{};
        h.selected({});
        h.selected(bob, offset, {});
        h.tick({PlayerHurt{player, 2, static_cast<std::uint8_t>(Harm::magic)}});
        h.tick({PlayerAttack{player, other, 40}});
        const std::vector expected{h.wire.damage_event(alice_id, 27), h.wire.damage_event(bob_id, 34, alice_id, alice_id)};
        require(h.selected(events) == expected && h.selected(bob, offset, events) == expected,
                "the same magic wound and attributed melee hit reach both players");
    }
}

CIRCUIT_TEST("a fatal mace smash keeps its damage type on the death screen and in chat") {
    // The damage type recordings in commands/dtypes give the same key on both releases.
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.tick({SetPlayerSlot{player, 36, {items::mace, 1}}});
        const auto bob = join_peer(h, other, "Bob", 2.5, .5);
        h.tick({PlayerMove{player, {.5, 5.5, .5}, 0, 0, false}});
        const auto alice_id = h.sessions.find(h.id)->number, bob_id = h.sessions.find(bob)->number;
        const auto chat = h.packet("system_chat");
        std::size_t offset{};
        h.selected({});
        h.selected(bob, offset, {});
        h.tick({PlayerMove{player, {.5, .5, .5}, 0, 0, false}, PlayerAttack{player, other, 40}});
        const auto death = h.selected(bob, offset, {h.packet("damage_event"), h.packet("player_combat_kill"), chat});
        const auto smash = [](const Bytes& packet) {
            for (std::string_view text : {"death.attack.mace_smash", "/tell Bob ", "/tell Alice "})
                if (std::ranges::search(packet, std::as_bytes(std::span{text})).empty()) return false;
            return true;
        };
        require(death.size() == 3 && death[0] == h.wire.damage_event(bob_id, 26, alice_id, alice_id) &&
                smash(death[1]) && smash(death[2]) && h.selected({chat}) == std::vector<Bytes>{death[2]},
                "victim and attacker see the smash with both names");
    }
}

CIRCUIT_TEST("a fatal wind charge uses the recorded mob death key") {
    // commands/dtypes2 records death.attack.mob for minecraft:wind_charge.
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.tick({SetGameRule{"naturalRegeneration", 0}, PlayerHurt{player, 19, static_cast<std::uint8_t>(Harm::magic)}});
        for (int i = 0; i < 12; ++i) h.tick();
        require(h.engine->player(player)->avatar->living.health == 1, "one point left after the hurt cooldown");
        h.selected({});
        SummonEntity shot{"minecraft:wind_charge", {2.5, 1, .5}, {-1, 0, 0}};
        shot.projectile.emplace().directional.emplace().acceleration = 0;
        h.tick({shot});
        for (int i = 0; i < 3; ++i) h.tick();
        const auto death = h.selected({h.packet("player_combat_kill"), h.packet("system_chat")});
        constexpr std::string_view key = "death.attack.mob";
        require(death.size() == 2 && std::ranges::all_of(death, [&](const Bytes& packet) {
            return !std::ranges::search(packet, std::as_bytes(std::span{key})).empty();
        }), "death screen and announcement use the wind charge damage type's key");
    }
}

CIRCUIT_TEST("avatar presentation associates swings with hits within and across input batches") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{other.hi, other.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick({SetGameRule{"naturalRegeneration", 0}});
        const auto move = [&](double x) {
            h.network.receive(bob, h.play("move_player_pos").f64(x).f64(0).f64(0.5).u8(1).take());
            h.tick();
        };
        move(2.5);
        for (int i = 0; i < 20; ++i) h.tick();
        const auto hit = [&] { h.input(h.play("interact").varint(2).varint(1).boolean(false).take()); };
        const auto swing = [&](int hand) { h.input(h.play("swing").varint(hand).take()); };
        const auto sound = h.packet("sound");
        const auto events = std::vector{h.packet("damage_event"), h.packet("animate"), h.packet("set_health"), sound};
        std::size_t offset{};
        h.selected(bob, offset, events);
        hit();
        swing(0);
        hit();
        swing(1);
        h.tick();
        const auto first = h.selected(bob, offset, events);
        require(first.size() == 5 && first[0] == h.wire.damage_event(2, 0, 1, 1) &&
                protocol::open_packet(first[1])->id == sound && first[2] == h.wire.animate(1, 0) &&
                protocol::open_packet(first[3])->id == sound && first[4] == h.wire.animate(1, 3),
                "hit and swing before the next hit and swing");
        for (int i = 0; i < 20; ++i) h.tick();
        hit();
        h.tick();
        h.selected(bob, offset, events);
        swing(0);
        h.tick();
        require(h.selected(bob, offset, events) == std::vector<Bytes>{h.wire.animate(1, 0), h.wire.set_health(18, 20, 5)},
                "a swing arriving next tick precedes health");
        move(8.5);
        for (int i = 0; i < 4; ++i) h.tick();
        h.selected({h.packet("container_set_content")});
        hit();
        swing(0);
        h.tick();
        require(h.selected(bob, offset, events) == std::vector<Bytes>{h.wire.animate(1, 0)} &&
                h.selected({h.packet("container_set_content")}).empty(), "out of reach swings without a menu refresh");
    }
}

CIRCUIT_TEST("avatar presentation keeps sneak held across ticks and gives a low ceiling precedence") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        const auto block = registry::find_block(h.bundle.schema.content_release, "magma_block").value();
        const auto magma = BlockState::registered(registry::block(block).default_state);
        const auto events = std::vector{h.packet("set_entity_data"), h.packet("damage_event")};
        h.selected(events);
        const auto sneak = [&](bool held) {
            if (h.bundle.protocol < 770) h.input(h.play("player_command").varint(1).varint(held ? 0 : 1).varint(0).take());
            else h.input(h.play("player_input").u8(held ? 0x20 : 0).take());
        };
        sneak(true);
        h.move(0.5);
        h.tick({place({0, -1, 0}, magma)});
        server::Wire::PlayerData data{};
        data.flags = 2;
        data.pose = 5;
        require(h.selected(events) == std::vector<Bytes>{h.wire.player_data(1, data)}, "sneak without a hit on landing");
        for (int i = 0; i < 21; ++i) h.tick();
        require(h.selected(events).empty() && h.engine->player(player)->avatar->living.health == 20,
                "a stationary player still holds the key");
        sneak(false);
        h.tick();
        data.flags = 0;
        data.pose = 0;
        require(h.selected(events) == std::vector<Bytes>{h.wire.player_data(1, data), h.wire.damage_event(1, 0)} &&
                h.engine->player(player)->avatar->living.health == 19, "releasing sneak takes effect in this tick");
        h.tick({place({0, -1, 0}, blocks::stone())});
        h.selected(events);
        sneak(true);
        h.tick({place({0, 1, 0}, blocks::stone())});
        data.flags = 2;
        data.pose = 5;
        require(h.selected(events) == std::vector<Bytes>{h.wire.player_data(1, data)}, "key before forced pose");
        h.tick();
        data = {};
        data.pose = 3;
        require(h.selected(events) == std::vector<Bytes>{h.wire.player_data(1, data)}, "crawl supersedes crouch");
        h.tick({place({0, 1, 0}, blocks::air())});
        h.tick();
        data = {};
        data.pose = 5;
        require(h.selected(events) == std::vector<Bytes>{h.wire.player_data(1, data)}, "ceiling gone but key still held");
    }
}

CIRCUIT_TEST("a forced crawl under stone shows the same pose to the player and an observer") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.tick();
        const auto bob = join_peer(h, other, "Bob", 4.5, .5);
        // Cover the edge of the standing box first, leaving the eyes clear.
        h.move(.875);
        h.tick({PlayerMode{other, 1}});
        h.tick({place({1, 1, 0}, blocks::stone())});
        std::size_t offset{};
        h.selected({});
        h.selected(bob, offset, {});
        const auto expect = [&](int pose) {
            server::Wire::PlayerData change{};
            change.pose = pose;
            const auto metadata = std::vector{h.packet("set_entity_data")};
            const auto frames = std::vector<Bytes>{h.wire.player_data(h.sessions.find(h.id)->number, change)};
            require(h.selected(metadata) == frames && h.selected(bob, offset, metadata) == frames,
                    "one shared pose change without a sprint or sneak flag");
        };
        h.move(1.5);
        h.tick();
        expect(3);
        require(h.engine->player(player)->avatar->position == Vec3{1.5, 0, .5}, "the crawling body fits");
        h.move(2.5);
        h.tick();
        h.tick();
        expect(0);
    }
}

CIRCUIT_TEST("avatar presentation sends drowning bubbles in protocol 772 even with damage disabled") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host before(version, player_rules);
        before.join();
        before.tick();
        before.tick({place({0, 1, 0}, blocks::water_source())});
        auto saved = before.engine->dump();
        saved.players.at(0).avatar->living.air = -18;
        for (bool enabled : {false, true}) {
            Host h(version, player_rules, &saved);
            h.join();
            h.tick({SetGameRule{"drowningDamage", enabled}});
            const auto events = std::vector{h.packet("entity_event"), h.packet("damage_event")};
            h.selected(events);
            h.tick();
            std::vector<Bytes> expected;
            if (h.bundle.protocol >= 772) expected.push_back(h.wire.entity_event(1, 67));
            if (enabled) expected.push_back(h.wire.damage_event(1, 0));
            require(h.selected(events) == expected && h.engine->player(player)->avatar->living.air == 0,
                    "air depletion precedes any damage");
        }
    }
}

enum class AirUpdate { drown, damage_disabled, direct_hit };

void check_air_update(const char* version, AirUpdate scenario) {
    const bool enabled = scenario != AirUpdate::damage_disabled;
    const bool other_damage = scenario == AirUpdate::direct_hit;
    Host before(version, player_rules);
    before.join();
    before.tick();
    before.tick({place({0, 1, 0}, blocks::water_source())});
    auto saved = before.engine->dump();
    saved.players.at(0).avatar->living.air = -14;

    const auto tables = std::make_shared<server::ServerData>(server::load_server_data(before.bundle, {}).value());
    Host h(version, player_rules, &saved, 0, false, tables);
    h.join();
    h.tick({SetGameRule{"drowningDamage", enabled}});
    const auto bob = join_peer(h, other, "Bob", 4.5, 0.5);
    h.tick();
    if (!other_damage) h.tick();
    const auto air = other_damage ? -18 : -19;
    require(h.engine->player(player)->avatar->living.air == air, "before the observed air update");
    const std::vector events{h.packet("set_entity_data"), h.packet("entity_event"),
                             h.packet("damage_event"), h.packet("set_health")};
    std::size_t offset{};
    h.selected({});
    h.selected(bob, offset, {});
    if (other_damage) h.tick({PlayerHurt{player, 2, static_cast<std::uint8_t>(Harm::magic)}});
    else h.tick();

    // Both clients see the preceding air value before bubbles and drowning
    // damage. A separate direct hit keeps its original delivery order.
    server::Wire::PlayerData data{};
    data.air = air;
    std::vector<Bytes> expected;
    if (other_damage) {
        const auto magic = server::registry_index(tables->registries, "minecraft:damage_type", "minecraft:magic").value();
        expected.push_back(h.wire.damage_event(1, magic));
    }
    expected.push_back(h.wire.player_data(1, data));
    if (!other_damage && h.bundle.protocol >= 772) expected.push_back(h.wire.entity_event(1, 67));
    if (!other_damage && enabled) expected.push_back(h.wire.damage_event(1, 6));
    require(h.selected(bob, offset, events) == expected, "observer sees the air and injury in order");
    if (enabled) expected.push_back(h.wire.set_health(18, 20, 5));
    require(h.selected(events) == expected, "owner sees the same order before health");
    if (other_damage) return;

    h.tick();
    data.air = 0;
    if (enabled) data.health = 18;
    const std::vector<Bytes> reset{h.wire.player_data(1, data)};
    require(h.selected(events) == reset && h.selected(bob, offset, events) == reset,
            "the next update carries the air reset once");
}

CIRCUIT_TEST("avatar air update precedes drowning damage in 769") {
    check_air_update("java-1.21.4", AirUpdate::drown);
}

CIRCUIT_TEST("avatar air update precedes drowning bubbles and damage in 772") {
    check_air_update("java-1.21.8", AirUpdate::drown);
}

CIRCUIT_TEST("avatar air update precedes bubbles even with drowning damage disabled") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) check_air_update(version, AirUpdate::damage_disabled);
}

CIRCUIT_TEST("avatar air update preserves direct hit ordering") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) check_air_update(version, AirUpdate::direct_hit);
}

CIRCUIT_TEST("avatar presentation releases the eaten item before the first poison hit") {
    const auto poison = effects::id("poison").value();
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host before(version, player_rules);
        before.join();
        before.tick();
        auto saved = before.engine->dump();
        auto& hungry = *saved.players.at(0).avatar;
        hungry.food = 10;
        hungry.saturation = 0;
        Host h(version, player_rules, &saved);
        h.join();
        h.tick({SetDifficulty{2}, SetPlayerSlot{player, 36, item("minecraft:spider_eye")}});
        h.input(h.play("use_item").varint(0).varint(2).f32(0).f32(0).take());
        for (int i = 0; i < 31; ++i) h.tick();
        const auto events = std::vector{h.packet("entity_event"), h.packet("set_health"), h.packet("update_mob_effect"),
                                        h.packet("set_entity_data"), h.packet("damage_event")};
        h.selected(events);
        h.tick();
        server::Wire::PlayerData lowered{};
        lowered.living = 0;
        require(h.engine->player(player)->avatar->living.health == 19, "poison already applied to authoritative state");
        require(h.selected(events) == std::vector<Bytes>{
                    h.wire.entity_event(1, 9), h.wire.update_mob_effect(1, poison, 0, 100, 14),
                    h.wire.set_health(20, 12, 3.2f), h.wire.player_data(1, lowered)},
                "food and release first");
        h.tick();
        require(h.selected({h.packet("damage_event"), h.packet("set_health")}) ==
                std::vector<Bytes>{h.wire.damage_event(1, 0), h.wire.set_health(19, 12, 3.2f)},
                "poison impact and health follow release");
    }
}

CIRCUIT_TEST("avatar presentation removes an expiring hunger effect before the starvation hit") {
    const auto hunger = effects::id("hunger").value();
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host before(version, player_rules);
        before.join();
        before.tick();
        auto saved = before.engine->dump();
        auto& hungry = *saved.players.at(0).avatar;
        hungry.food = 0;
        hungry.saturation = 0;
        hungry.food_timer = 78;
        Host h(version, player_rules, &saved);
        h.join();
        h.tick({PlayerEffect{player, hunger, 0, 2}});
        const auto events = std::vector{h.packet("remove_mob_effect"), h.packet("damage_event"), h.packet("set_health")};
        h.selected(events);
        h.tick();
        require(h.selected(events) == std::vector<Bytes>{
                    h.wire.remove_mob_effect(1, hunger), h.wire.damage_event(1, 0), h.wire.set_health(19, 0, 0)},
                "expiry, starvation and health");
    }
}

CIRCUIT_TEST("avatar presentation resolves shared attack numbers, shield delay and axe cooldown") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        std::size_t offset{};
        h.network.admit({peer, {protocol::Uuid{other.hi, other.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick({SetGameRule{"naturalRegeneration", 0}, SetPlayerSlot{player, 36, item("minecraft:iron_axe")},
                SetPlayerSlot{other, 45, item("minecraft:shield")}});
        h.network.receive(bob, h.play("move_player_pos_rot").f64(2.5).f64(0).f64(0.5).f32(90).f32(0).u8(1).take());
        for (int i = 0; i < 24; ++i) h.tick();
        const auto raise = [&] { h.network.receive(bob, h.play("use_item").varint(1).varint(2).f32(0).f32(0).take()); };
        const auto strike = [&](int number) {
            h.input(h.play("interact").varint(number).varint(1).boolean(false).take());
            h.tick();
        };
        const auto events = std::vector{h.packet("cooldown")};
        raise();
        for (int i = 0; i < 4; ++i) h.tick();
        strike(85);
        require(h.engine->player(other)->avatar->living.health == 20, "unknown target ignored");
        strike(2);
        auto victim = h.engine->player(other).value();
        require(victim.avatar->living.health == 20 && victim.slots[45].damage == 10, "blocks on the fifth tick");
        require(h.selected(bob, offset, events) == std::vector<Bytes>{h.wire.cooldown("minecraft:shield", 100)}, "cooldown");
        raise();
        for (int i = 0; i < 25; ++i) h.tick();
        h.input(h.play("interact").varint(2).varint(1).boolean(false).take());
        h.input(h.play("swing").varint(0).take());
        h.tick();
        victim = h.engine->player(other).value();
        require(victim.avatar->living.health == 11 && victim.slots[45].damage == 10 &&
                h.engine->player(player)->slots[36].damage == 2, "cooldown prevents blocking");
        const auto hit = h.selected(bob, offset, {h.packet("damage_event"), h.packet("hurt_animation"), h.packet("set_entity_motion"),
                                                  h.packet("animate"), h.packet("set_health")});
        require(hit.size() == 4 && hit.front() == h.wire.damage_event(2, 0, 1, 1) &&
                hit.back() == h.wire.animate(1, 0), "target sees the attack before the swing");
        h.tick();
        require(h.selected(bob, offset, {h.packet("set_health")}) == std::vector<Bytes>{h.wire.set_health(11, 20, 5)},
                "health follows the attack");
        for (int i = 0; i < 72; ++i) h.tick();
        require(h.selected(bob, offset, events).empty(), "cooldown still active");
        h.tick();
        require(h.selected(bob, offset, events) == std::vector<Bytes>{h.wire.cooldown("minecraft:shield", 0)},
                "shield ready after one hundred ticks");
    }
}

CIRCUIT_TEST("avatar presentation drinks component potions and only teleports for a completed chorus fruit") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        auto potion = item("minecraft:potion");
        potion.components = h.wire.components().with_potion({}, 24, {}).value();
        h.tick({SetGameRule{"naturalRegeneration", 0}, SetPlayerSlot{player, 36, potion},
                PlayerHurt{player, 9, static_cast<std::uint8_t>(Harm::fall)}});
        const auto use = [&] {
            h.input(h.play("use_item").varint(0).varint(5).f32(0).f32(0).take());
            for (int i = 0; i < 33; ++i) h.tick();
        };
        use();
        require(h.engine->player(player)->avatar->living.health == 15 &&
                h.engine->player(player)->slots[36].item == items::by_name("minecraft:glass_bottle").value(),
                "healing and remainder");
        h.tick({SetPlayerSlot{player, 36, item("minecraft:chorus_fruit")}});
        const auto events = std::vector{h.packet("cooldown"), h.packet("player_position")};
        (void)h.selected(events);
        use();
        const auto moved = h.engine->player(player)->avatar->position;
        require(moved != spawn && h.sessions.find(h.id)->position == moved && moved.y == 0, "grounded teleport");
        require(h.selected(events) == std::vector<Bytes>{h.wire.player_position(2, moved, 0, 0),
                                                       h.wire.cooldown("minecraft:chorus_fruit", 20)}, "teleport before cooldown");
        for (int i = 0; i < 19; ++i) h.tick();
        require(h.selected(events).empty(), "cooldown active");
        h.tick();
        require(h.selected(events) == std::vector<Bytes>{h.wire.cooldown("minecraft:chorus_fruit", 0)}, "cooldown ended");
    }
}

void finish_chorus_fruit(Host& h) {
    h.join();
    h.tick({SetPlayerSlot{player, 45, item("minecraft:chorus_fruit")}});
    h.selected({});
    h.input(h.play("use_item").varint(1).varint(5).f32(0).f32(0).take());
    for (int i = 0; i < 32; ++i) h.tick();
    require(h.queue.size() == 1 && h.engine->player(player)->avatar->position == spawn &&
            h.selected({h.packet("player_position"), h.packet("cooldown")}).empty(),
            "finished eating, destination queued for the next tick");
}

CIRCUIT_TEST("chorus fruit keeps its destination across movement, rotation and ground reports") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (std::string_view name : {"move_player_pos", "move_player_rot", "move_player_pos_rot", "move_player_status_only"}) {
            Host h(version, player_rules);
            finish_chorus_fruit(h);
            h.confirm(1);
            auto report = h.play(name);
            if (name == "move_player_pos" || name == "move_player_pos_rot")
                report.f64(spawn.x).f64(spawn.y).f64(spawn.z);
            if (name == "move_player_rot" || name == "move_player_pos_rot") report.f32(90).f32(20);
            h.input(report.u8(1).take());
            h.tick();
            const auto moved = h.engine->player(player)->avatar->position;
            const auto packets = h.selected({h.packet("player_position"), h.packet("entity_event"), h.packet("cooldown")});
            require(moved != spawn && h.sessions.find(h.id)->position == moved &&
                    packets == std::vector<Bytes>{h.wire.player_position(2, moved, 0, 0), h.wire.entity_event(1, 46),
                                                 h.wire.cooldown("minecraft:chorus_fruit", 20)},
                    "old input cannot overwrite the teleport or suppress event 46");
            h.confirm(1);
            h.move(spawn.x);
            h.tick();
            require(h.engine->player(player)->avatar->position == moved, "old confirmation does not unlock movement");
            h.confirm(2);
            h.input(h.play("move_player_pos").f64(moved.x + 1).f64(moved.y).f64(moved.z).u8(1).take());
            h.tick();
            require(h.sessions.find(h.id)->position == Vec3{moved.x + 1, moved.y, moved.z},
                    "confirmed destination accepts subsequent movement");
        }
    }
}

CIRCUIT_TEST("a rejected chorus fruit destination needs no teleport confirmation") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        finish_chorus_fruit(h);
        h.sessions.prepare_tick(*h.engine);
        auto pending = h.queue.drain();
        // Force a real rejection of the queued presence with an invalid hotbar slot.
        contracts::get<PlayerPresence>(pending.front().body).held = 9;
        h.engine->advance(pending);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(std::ranges::any_of(h.engine->events(), [&](const TraceRecord& e) {
                    return e.kind == TraceKind::command_rejected && e.a == pending.front().admission;
                }) && h.selected({h.packet("player_position"), h.packet("entity_event"), h.packet("cooldown")}) ==
                          std::vector<Bytes>{h.wire.cooldown("minecraft:chorus_fruit", 20)},
                "rejected destination reports only cooldown");
        h.move(1.5);
        h.tick();
        require(h.sessions.find(h.id)->position.x == 1.5, "a rejected teleport cannot leave movement locked");
    }
}

CIRCUIT_TEST("chorus fruit settles across a disconnect and same-batch rejoin") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        finish_chorus_fruit(h);
        const auto old = h.id;
        h.network.leave(old);
        h.join();
        h.read = 0;
        h.move(spawn.x);
        h.tick();
        const auto moved = h.engine->player(player)->avatar->position;
        require(!h.sessions.find(old) && moved != spawn && h.sessions.find(h.id)->position == moved &&
                h.selected({h.packet("player_position"), h.packet("cooldown")}) ==
                    std::vector<Bytes>{h.wire.player_position(1, spawn, 0, 0), h.wire.player_position(2, moved, 0, 0)},
                "replacement confirms the settled position, without the prior connection's cooldown");
        h.confirm(2);
        h.input(h.play("move_player_rot").f32(30).f32(15).u8(1).take());
        h.tick();
        require(h.sessions.find(h.id)->yaw == 30 && h.sessions.find(h.id)->position == moved,
                "replacement can turn after confirming");
    }
}

CIRCUIT_TEST("avatar presentation agrees on player and item numbers for late viewers and replacement sessions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        const auto stone = item("minecraft:stone");
        const auto metadata = [&](int number) {
            return h.wire.item_metadata(number, {h.item(stone.item), 1});
        };
        const auto kind = std::vector{h.packet("set_entity_data")};
        (void)h.selected(kind);
        h.tick({SpawnItem{{4.5, 1., 4.5}, {}, stone, 32767}});
        require(h.selected(kind) == std::vector<Bytes>{metadata(2)}, "first item follows first player");
        const auto late = [&] {
            auto peer = h.network.connect(h.bundle.protocol);
            h.network.admit({peer, {protocol::Uuid{other.hi, other.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
            h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
            h.tick();
            return peer->id();
        };
        const auto bob = late();
        require(h.sessions.find(h.id)->number == 1 && h.sessions.find(bob)->number == 3, "distinct shared numbers");
        std::size_t offset{};
        const auto showed = h.selected(bob, offset, kind);
        require(std::ranges::find(showed, metadata(2)) != showed.end(), "same previously spawned item for late viewer");
        h.tick({RemoveEntity{{1}}});
        const auto removed = std::vector{h.packet("remove_entities")};
        const auto frame = h.wire.remove_entities({2});
        require(h.selected(removed) == std::vector<Bytes>{frame} && h.selected(bob, offset, removed) == std::vector<Bytes>{frame},
                "retirement agrees");
        h.network.leave(bob);
        h.tick();
        const auto again = late();
        require(h.sessions.find(again)->number == 4, "new generation does not recycle a retired number");
        h.tick({SpawnItem{{4.5, 1., 4.5}, {}, stone, 32767}});
        const auto latest = h.selected(kind);
        require(std::ranges::find(latest, metadata(5)) != latest.end(), "retired item number remains unused");
    }
}
} // namespace
CIRCUIT_TEST("avatar presentation preserves learned attribute types across re-entry without retaining expired modifiers") {
    using attributes::Attribute;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        const auto haste = effects::id("haste").value();
        h.tick({PlayerEffect{player, haste, 0, 2}});
        h.tick();
        h.tick();
        h.network.leave(h.id);
        h.tick();
        h.join();
        h.read = 0;
        h.tick();
        const std::array expected{attributes::Instance{Attribute::attack_speed, {}},
                                  attributes::Instance{Attribute::block_interaction_range, {}},
                                  attributes::Instance{Attribute::entity_interaction_range, {}},
                                  attributes::Instance{Attribute::movement_speed, {}}};
        require(h.selected({h.packet("update_attributes"), h.packet("set_health")}) ==
                std::vector<Bytes>{h.wire.update_attributes(2, expected), h.wire.set_health(20, 20, 5)},
                "stored attribute without its expired modifier precedes health");
    }
}

CIRCUIT_TEST("avatar presentation reports a lethal environmental impact in both name formats and retires the body") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        const auto events = std::vector{h.packet("damage_event"), h.packet("player_combat_kill"), h.packet("system_chat"),
                                        h.packet("entity_event"), h.packet("set_health")};
        h.selected(events);
        h.tick({PlayerHurt{player, 30, static_cast<std::uint8_t>(Harm::drown)}});
        const auto died = h.selected(events);
        const auto contains = [](const Bytes& packet, std::string_view text) {
            return std::ranges::search(packet, std::as_bytes(std::span{text})).begin() != packet.end();
        };
        require(died.size() == 5 && died[0] == h.wire.damage_event(1, 0) &&
                contains(died[1], "death.attack.drown") && contains(died[2], "death.attack.drown") &&
                contains(died[2], h.bundle.protocol >= 772 ? "hover_event" : "hoverEvent") &&
                contains(died[2], "/tell Alice ") && died[3] == h.wire.entity_event(1, 3) &&
                died[4] == h.wire.set_health(0, 20, 5), "death screen, announcement, status and vitals");
        for (int i = 0; i < 19; ++i) h.tick();
        require(h.selected(events).empty(), "body remains visible");
        h.tick();
        require(h.selected(events) == std::vector<Bytes>{h.wire.entity_event(1, 60)}, "body disappears on tick twenty");
        h.tick();
        require(h.selected(events).empty(), "body only removed once");
    }
}
CIRCUIT_TEST("avatar presentation applies potion and bottle effects in the tick of consumption with loaded game data") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Host h(version, player_rules, nullptr, 0, false, data);
        h.join();
        auto potion = item("minecraft:potion");
        potion.components = h.wire.components().with_potion({}, 24, {}).value();
        h.tick({SetGameRule{"naturalRegeneration", 0}, SetPlayerSlot{player, 36, potion},
                PlayerHurt{player, 9, static_cast<std::uint8_t>(Harm::fall)}});
        const auto events = std::vector{h.packet("entity_event"), h.packet("update_mob_effect"), h.packet("set_health")};
        const auto drink = [&](int sequence) {
            h.input(h.play("use_item").varint(0).varint(sequence).f32(0).f32(0).take());
            for (int i = 0; i < 31; ++i) h.tick();
            h.selected(events);
            h.tick();
        };
        drink(3);
        require(h.selected(events) == std::vector<Bytes>{h.wire.entity_event(1, 9), h.wire.set_health(15, 20, 5)} &&
                h.engine->player(player)->slots[36] == item("minecraft:glass_bottle"), "potion heals without a lingering effect");
        const auto omen = effects::id("bad_omen").value();
        h.tick({SetPlayerSlot{player, 36, item("minecraft:ominous_bottle")}});
        drink(4);
        require(h.selected(events) == std::vector<Bytes>{h.wire.entity_event(1, 9), h.wire.update_mob_effect(1, omen, 0, 120000, 12)},
                "hidden particles keep the icon");
        h.tick();
        require(h.selected(events).empty(), "no queued duplicate effect");
    }
}

CIRCUIT_TEST("avatar presentation publishes impact velocity after the next metadata update even for a lethal hit") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        const auto events = std::vector{h.packet("set_entity_data"), h.packet("set_entity_motion"), h.packet("set_health")};
        h.selected(events);
        h.tick({PlayerHurt{player, 25, static_cast<std::uint8_t>(Harm::magic)}});
        require(h.selected(events) == std::vector<Bytes>{h.wire.set_health(0, 20, 5)}, "death vitals without immediate velocity");
        h.tick();
        server::Wire::PlayerData data{};
        data.health = 0;
        require(h.selected(events) == std::vector<Bytes>{h.wire.player_data(1, data), h.wire.entity_motion(1, {0, -0.0784, 0})},
                "metadata followed by impact velocity");
        h.tick();
        require(h.selected(events).empty(), "single impact velocity");
    }
}

} // namespace circuit::test::avatar

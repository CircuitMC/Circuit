// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("animal use resolves the selected slot after earlier interactions in the same input prefix") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        h.tick({SpawnAnimal{AnimalSpecies::cow, {0.5, 0, 2.5}}, SetPlayerSlot{player, 36, {items::bucket, 1}},
                SetPlayerSlot{player, 37, {items::wheat, 2}}});
        const auto spawns = h.selected({h.packet("add_entity")});
        require(spawns.size() == 1, "one known cow");
        const auto number = protocol::open_packet(spawns.front()).value().fields.varint().value();
        const auto first = h.queue.next_admission();
        h.input(h.play("interact").varint(number).varint(2).f32(0).f32(0.5f).f32(0).varint(0).boolean(false).take());
        h.input(h.play("interact").varint(number).varint(0).varint(0).boolean(false).take());
        h.input(h.play("set_carried_item").i16(1).take());
        h.input(h.play("interact").varint(number).varint(0).varint(0).boolean(false).take());
        h.sessions.process(h.network, h.out, *h.engine);
        const auto commands = h.queue.drain();
        const PlayerUseAnimal generic{player, {1}, 0, true};
        require(commands == std::vector<Command>{{first, generic}, {first + 1, PlayerResume{player, 1}}, {first + 2, generic}},
                "one resolved request per ordinary use, with the slot change between them");
        h.sessions.prepare_tick(*h.engine);
        require(!h.queue.size(), "no deferred duplicate");
        h.engine->advance(commands);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto inv = h.engine->player(player).value();
        require(inv.slots[36] == ItemStack{items::milk_bucket, 1} && inv.slots[37] == ItemStack{items::wheat, 1} &&
                inv.avatar->held == 1 && h.engine->entity(level, {1})->animal().love_cause == player,
                "bucket and wheat applied at their own positions in the command order");
        require(h.selected({h.packet("block_changed_ack")}).empty(), "no block acknowledgement");
    }
}

CIRCUIT_TEST("stationary chicken interaction respects the chosen hand even when both carry food") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        const ItemStack seeds{items::wheat_seeds, 2};
        h.tick({SpawnAnimal{AnimalSpecies::chicken, {0.5, 0, 2.5}, -401, 0, 6800}, SetPlayerSlot{player, 36, seeds},
                SetPlayerSlot{player, offhand_slot, seeds}});
        const auto spawns = h.selected({h.packet("add_entity")});
        require(spawns.size() == 1, "one visible chicken");
        const auto id = protocol::open_packet(spawns.front()).value().fields.varint().value();
        for (int i = 0; i < 2; ++i) h.input(h.play("interact").varint(id).varint(0).varint(1).boolean(false).take());
        h.tick();
        const auto inv = h.engine->player(player).value();
        const auto actor = h.engine->entity(level, {1}).value();
        require(inv.slots[36] == seeds && inv.slots[offhand_slot].empty() && actor.animal().forced_age == 60 &&
                actor.animal().timers.age == -339, "two ordinary uses and one active tick");
    }
}

CIRCUIT_TEST("controlled cow use resolves the current network identity and ignores a retired number") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.tick();
        const SpawnAnimal source{AnimalSpecies::cow, {0.5, 0., 2.5}, 0, 0, {}, true};
        h.tick({source, SetPlayerSlot{player, 36, {items::bucket, 1}}, SetPlayerSlot{player, 37, {items::wheat, 2}}});
        const auto spawned = h.selected({h.packet("add_entity")});
        require(spawned.size() == 1, "one controlled parent");
        const int n = protocol::open_packet(spawned.front()).value().fields.varint().value();
        const auto first = h.queue.next_admission();
        h.input(h.play("interact").varint(n).varint(2).f32(0).f32(0.5f).f32(0).varint(0).boolean(false).take());
        h.input(h.play("interact").varint(n).varint(0).varint(0).boolean(false).take());
        h.input(h.play("set_carried_item").i16(1).take());
        h.input(h.play("interact").varint(n).varint(0).varint(0).boolean(false).take());
        h.sessions.process(h.network, h.out, *h.engine);
        const auto commands = h.queue.drain();
        const PlayerUseAnimal use{player, {1}, 0, true};
        require(commands == std::vector<Command>{{first, use}, {first + 1, PlayerResume{player, 1}}, {first + 2, use}},
                "point-only use does not apply twice or reorder selection");
        h.sessions.prepare_tick(*h.engine);
        require(!h.queue.size(), "no extra deferred use");
        h.engine->advance(commands);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto inventory = h.engine->player(player).value();
        const auto cow = h.engine->entity(level, {1}).value();
        require(inventory.slots[36] == ItemStack{items::milk_bucket, 1} && inventory.slots[37] == ItemStack{items::wheat, 1} &&
                cow.animal().love_cause == player && !cow.animal().timers.no_ai, "apply each use to its real hand");
        require(h.selected({h.packet("block_changed_ack")}).empty(), "no block receipt");
        h.tick({RemoveEntity{{1}}, source});
        const auto again = h.selected({h.packet("add_entity")});
        require(again.size() == 1 && protocol::open_packet(again.front()).value().fields.varint().value() != n,
                "new identity at the old position");
        h.input(h.play("interact").varint(n).varint(0).varint(0).boolean(false).take());
        h.sessions.process(h.network, h.out, *h.engine);
        require(!h.queue.size(), "a stale cow number cannot be used after retirement");
    }
}
} // namespace
} // namespace circuit::test::avatar

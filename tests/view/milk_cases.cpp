// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/contracts/replay.hpp>
#include <stdexcept>

namespace circuit::test::avatar {
namespace {
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr Vec3 near_cow{0.5, 0, 2.5}, edge_cow{0.5, 0, 6.948};
const ItemStack bucket{items::bucket, 1}, milk{items::milk_bucket, 1};

int arrival(Host& h) {
    const auto spawns = h.selected({h.packet("add_entity")});
    require(spawns.size() == 1, "one visible animal");
    auto fields = protocol::open_packet(spawns.front()).value().fields;
    return fields.varint().value();
}

int prepare(Host& h, Vec3 at = near_cow, int count = 1, int age = 0) {
    h.join();
    h.tick();
    h.tick({SetPlayerSlot{player, 36, {items::bucket, static_cast<std::uint8_t>(count)}},
            SpawnAnimal{AnimalSpecies::cow, at, age}});
    return arrival(h);
}

void use(Host& h, int target, bool reported = false, bool point = false, int hand = 0) {
    auto w = h.play("interact");
    w.varint(target).varint(point ? 2 : 0);
    if (point) w.f32(0).f32(0.5f).f32(0);
    h.input(w.varint(hand).boolean(reported).take());
}

void key(Host& h, bool held) {
    if (h.bundle.protocol == 769) h.input(h.play("player_command").varint(1).varint(held ? 0 : 1).varint(0).take());
    h.input(h.play("player_input").u8(held ? 0x20 : 0).take());
}

void prefix(Host& h) {
    h.sessions.process(h.network, h.out, *h.engine, [](auto, const auto&, const auto&) {
        require(false, "animal use reached the fallback");
    });
}

std::vector<Bytes> inventory(Host& h) {
    return h.selected({h.packet("container_set_content"), h.packet("container_set_slot"), h.packet("block_changed_ack")});
}

CIRCUIT_TEST("milk resolves the observed animal once per generic use and emits only the changed slots") {
    for (auto version : releases) {
        Host h(version, player_rules);
        const auto id = prepare(h, near_cow, 3);
        require(id != 1, "the network number differs from the simulation ID");
        use(h, id, false, true);
        prefix(h);
        require(!h.queue.size(), "a pointed action alone never milks");
        use(h, id, false, true);
        use(h, id);
        use(h, id);
        const auto first = h.queue.next_admission();
        prefix(h);
        auto commands = h.queue.drain();
        const PlayerUseAnimal expected{player, {1}, 0, true};
        require(commands == std::vector<Command>{{first, expected}, {first + 1, expected}},
                "point and generic followed by a second generic");
        const TickInput tick{h.engine->time() + 1, commands};
        require(decode_tick_input(encode_tick_input(tick)) == tick, "no network number or point in the history");
        h.sessions.prepare_tick(*h.engine);
        require(!h.queue.size(), "no deferred action");
        h.engine->advance(commands);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto slots = h.engine->player(player)->slots;
        require(slots[36] == bucket && slots[37] == milk && slots[38] == milk && slots[39].empty(), "two uses");
        require(inventory(h) == std::vector<Bytes>{
            h.wire.container_slot(0, 3, 36, {h.item(items::bucket), 1}),
            h.wire.container_slot(0, 4, 37, {h.item(items::milk_bucket), 1}),
            h.wire.container_slot(0, 5, 38, {h.item(items::milk_bucket), 1})}, "ascending slots, no block acknowledgement");
    }
}

CIRCUIT_TEST("milk follows slot selection, offhand and earlier writes in the same prefix") {
    for (auto version : releases) {
        Host h(version, player_rules);
        const auto id = prepare(h);
        h.tick({SetPlayerSlot{player, 37, bucket}, SetPlayerSlot{player, offhand_slot, bucket}});
        h.input(h.play("set_carried_item").i16(1).take());
        use(h, id);
        use(h, id, false, false, 1);
        h.tick();
        const auto slots = h.engine->player(player)->slots;
        require(slots[36] == bucket && slots[37] == milk && slots[offhand_slot] == milk, "current main and off hands");
        inventory(h);
        use(h, id);
        h.tick();
        require(inventory(h).empty(), "an unavailable bucket needs no menu resync");
        h.queue.admit(SetPlayerSlot{player, 37, bucket}).value();
        use(h, id);
        h.tick();
        require(h.engine->player(player)->slots[37] == milk, "newly equipped bucket used before publication");
        h.queue.admit(SetPlayerSlot{player, 37, {items::stone, 1}}).value();
        use(h, id);
        h.tick();
        require(h.engine->player(player)->slots[37].item == items::stone, "an unrelated item is never converted");
    }
}

CIRCUIT_TEST("milk uses the preceding eye posture across press, release and repeated movement reports") {
    for (auto version : releases) for (bool started_low : {false, true}) {
        Host h(version, player_rules);
        const auto id = prepare(h, edge_cow, 3);
        key(h, started_low);
        h.tick();
        use(h, id, !started_low);
        key(h, !started_low);
        h.move(0.5);
        use(h, id, started_low, true);
        use(h, id, !started_low);
        h.tick();
        require(h.engine->player(player)->slots[36].count == (started_low ? 1 : 3) &&
                h.sessions.find(h.id)->sneaking != started_low, "both actions see the same earlier eyes");
        use(h, id, started_low);
        h.tick();
        const auto slots = h.engine->player(player)->slots;
        require(slots[36].count == (started_low ? 1 : 2) && slots[37] == milk, "later prefix uses the new posture");
    }
}

CIRCUIT_TEST("milk posture advances on separate frozen prefixes even without a successful bucket action") {
    for (auto version : releases) for (bool point : {false, true}) {
        Host h(version, player_rules);
        const auto id = prepare(h, edge_cow);
        const auto step = h.engine->time();
        use(h, id, true, point, point ? 0 : 1);
        prefix(h);
        require(h.sessions.find(h.id)->sneaking && h.queue.size() == (point ? 0u : 1u),
                "point and empty offhand can both report a key change");
        use(h, id, false);
        prefix(h);
        require(h.engine->time() == step && h.engine->player(player)->slots[36] == bucket &&
                !h.sessions.find(h.id)->sneaking, "prefixes do not advance the frozen world");
        h.tick();
        require(h.engine->player(player)->slots[36] == milk, "the second use benefits from the lower eye");
    }
}

CIRCUIT_TEST("milk rejects retired identities, immature animals, spectators and other species") {
    for (auto version : releases) {
        Host h(version, player_rules);
        const auto old = prepare(h, near_cow, 1, -40);
        use(h, old);
        h.tick();
        require(h.engine->player(player)->slots[36] == bucket && inventory(h).empty(), "no milk from a calf");
        h.tick({RemoveEntity{{1}}, SpawnAnimal{AnimalSpecies::sheep, near_cow}});
        const auto sheep = arrival(h);
        use(h, INT32_MAX, true);
        use(h, old, true);
        prefix(h);
        require(!h.queue.size() && !h.sessions.find(h.id)->sneaking, "ignored input cannot change posture");
        use(h, sheep);
        prefix(h);
        require(h.queue.size() == 1, "a sheep is a possible feeding target");
        h.tick();
        require(h.engine->player(player)->slots[36] == bucket && inventory(h).empty(), "a sheep cannot be milked");
        h.tick({SpawnAnimal{AnimalSpecies::cow, near_cow}});
        const auto id = arrival(h);
        require(id != sheep && id != old, "retired numbers are not recycled");
        h.tick({PlayerMode{player, 3}});
        use(h, id, true);
        prefix(h);
        require(!h.queue.size() && !h.sessions.find(h.id)->sneaking, "spectators cannot interact");
        h.tick({PlayerMode{player, 0}});
        h.queue.admit(RemoveEntity{{3}}).value();
        use(h, id);
        h.tick();
        require(!h.engine->entity(level, {3}) && h.engine->player(player)->slots[36] == bucket, "earlier removal wins");
    }
}

CIRCUIT_TEST("milk waits for a replacement connection to see the animal and confirm its final position") {
    for (auto version : releases) {
        Host h(version, player_rules);
        const auto previous = prepare(h);
        const auto old = h.id;
        h.move(0.5);
        h.network.leave(old);
        h.join();
        h.read = 0;
        use(h, previous, true);
        h.tick();
        const auto current = arrival(h);
        require(h.id.slot == old.slot && h.id.generation != old.generation && !h.sessions.find(old) &&
                h.sessions.find(h.id)->awaiting_position && !h.sessions.find(h.id)->sneaking,
                "the previous mapping is unavailable at rejoin");
        use(h, current, true);
        prefix(h);
        require(!h.queue.size() && !h.sessions.find(h.id)->sneaking, "an outstanding correction locks interaction");
        h.confirm(2);
        use(h, current);
        h.tick();
        require(h.engine->player(player)->slots[36] == milk, "only the confirmed generation can use the published target");
    }
}

CIRCUIT_TEST("milk cancels the entire temporary pose change on queue exhaustion") {
    for (auto version : releases) for (std::size_t capacity : {2u, 3u}) {
        Host h(version, player_rules);
        const auto id = prepare(h, edge_cow);
        key(h, true);
        h.tick();
        h.queue = CommandQueue(capacity, h.queue.next_admission());
        const auto first = h.queue.admit(SetDayTime{135}).value();
        use(h, id);
        bool refused = false;
        try { prefix(h); }
        catch (const std::overflow_error&) { refused = true; }
        require(refused && h.queue.drain() == std::vector<Command>{{first, SetDayTime{135}}},
                "no key press or use survives a failed group");
    }
}
} // namespace
} // namespace circuit::test::avatar

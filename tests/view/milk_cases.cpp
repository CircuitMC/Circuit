// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../app/world.hpp"
#include "../oracle/oracle_engine.hpp"
#include <algorithm>
#include <circuit/contracts/replay.hpp>
#include <map>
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

// Both official releases, 40 frozen pairs: only a turn that ends between the
// uses separates the outcomes, not the time between them. The eyes of a use
// are the ones the last turn left.
CIRCUIT_TEST("a turn that ends between two uses decides which posture the second one has") {
    for (auto version : releases) for (bool first_low : {false, true}) for (bool boundary : {false, true}) {
        Host h(version, player_rules);
        const auto id = prepare(h, edge_cow, 16);
        key(h, true);
        h.tick();
        use(h, id, first_low);
        h.input(h.play("client_tick_end").take());
        if (boundary) prefix(h);
        use(h, id, true);
        h.tick();
        const auto slots = h.engine->player(player)->slots;
        const bool stood = boundary && !first_low;
        require(slots[36] == ItemStack{items::bucket, static_cast<std::uint8_t>(stood ? 15 : 14)} && slots[37] == milk &&
                (stood ? slots[38].empty() : slots[38] == milk), "one bucket less when the player stood up in between");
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
        // The group does not fit, which ends this connection. Its departure
        // waits for room as well.
        prefix(h);
        h.out.flush();
        require(h.network.delivered(h.id).kicked == "Too many pending actions" && !h.sessions.find(h.id) &&
                h.queue.drain() == std::vector<Command>{{first, SetDayTime{135}}},
                "no key press or use survives a failed group");
    }
}

// Exercise the production handoff. Once the live engine receives its first
// group the session can read only the prior, fully closed snapshot.
struct Frozen {
    Host& h;
    std::unique_ptr<runtime::Engine> closed;
    std::vector<TraceRecord> leading;
    explicit Frozen(Host& host, const runtime::EngineFactory& factory) : h(host) {
        const auto snapshot = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        closed = factory(h.bundle, 7, options, &snapshot);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::state, h.out);
    }
    void take() {
        h.sessions.process(h.network, h.out, *closed);
    }
    void publish() {
        h.sessions.publish(*closed, h.out, [](const TraceRecord&) { require(false, "early trace"); });
        h.out.flush();
        require(h.engine->time() == closed->time(), "service turns leave time frozen");
    }
    void accept(const std::vector<Command>& commands, const runtime::CommandPrefix& group) {
        h.sessions.commit_prefix(commands, group);
        leading.insert(leading.end(), group.events.begin(), group.events.end());
        publish();
    }
    void turn() {
        take();
        auto commands = h.queue.drain();
        accept(commands, h.engine->apply_command_prefix(commands));
    }
    void finish() {
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::state, h.out);
        h.sessions.prepare_tick(*closed);
        h.engine->advance(h.queue.drain());
        std::vector<TraceRecord> seen;
        h.sessions.publish(*h.engine, h.out, [&](const auto& event) { seen.push_back(event); });
        h.out.flush();
        require(h.engine->time() == closed->time() + 1 && seen == h.engine->events() &&
                seen.size() >= leading.size() && std::ranges::equal(leading, std::span{seen}.first(leading.size())),
                "one close publishes all earlier verdicts, slots and tail exactly once");
    }
};

Bytes milk_slot(Host& h, int state, int slot) {
    return h.wire.container_slot(0, state, static_cast<std::int16_t>(slot), {h.item(items::milk_bucket), 1});
}

CIRCUIT_TEST("frozen animal uses publish one sorted slot set per committed group on all engines") {
    for (auto version : releases) for (const auto& factory : {runtime::server_engine_factory(),
            runtime::strict_engine_factory(), oracle::oracle_engine_factory()}) for (bool split : {false, true}) {
        WorldDump initial{};
        initial.entity_namespace = entity::Uuid{161, split ? 27u : 35u};
        initial.next_entity_id = 1;
        Host h(version, player_rules, &initial, 0, false, {}, false, 2, false, factory);
        const auto id = prepare(h, near_cow, 16);
        Frozen phase(h, factory);
        use(h, id);
        if (split) {
            phase.turn();
            require(inventory(h) == std::vector<Bytes>{
                h.wire.container_slot(0, 3, 36, {h.item(items::bucket), 15}), milk_slot(h, 4, 37)},
                "first turn debits one bucket and inserts one milk");
            phase.publish();
            require(inventory(h).empty(), "idle turn never repeats the first group");
        }
        use(h, id);
        phase.turn();
        if (split) {
            require(inventory(h) == std::vector<Bytes>{
                h.wire.container_slot(0, 5, 36, {h.item(items::bucket), 14}), milk_slot(h, 6, 38)},
                "second turn retains the previous milk and does not repeat its slot");
        } else {
            require(inventory(h) == std::vector<Bytes>{
                h.wire.container_slot(0, 3, 36, {h.item(items::bucket), 14}), milk_slot(h, 4, 37), milk_slot(h, 5, 38)},
                "same cutoff sends the last debit once, followed by both insertions");
        }
        require(phase.closed->player(player)->slots[36].count == 16, "the closed baseline remains immutable");
        phase.finish();
        require(inventory(h).empty(), "the complete command journal produces no duplicate correction");
        const auto current = h.engine->player(player)->slots;
        require(current[36].count == 14 && current[37] == milk && current[38] == milk, "two uses exactly once");
        h.tick({SetPlayerSlot{player, 36, bucket}});
        require(inventory(h) == std::vector<Bytes>{h.wire.container_slot(0, split ? 7 : 6, 36, {h.item(items::bucket), 1})},
                "the next tick cannot inherit the overlay");
    }
}

CIRCUIT_TEST("frozen hand changes and rejected uses retain the latest stacks through resync and a tail rewrite") {
    for (auto version : releases) {
        Host h(version, player_rules);
        const auto id = prepare(h);
        h.tick({SetPlayerSlot{player, 37, bucket}, SetPlayerSlot{player, offhand_slot, bucket}});
        inventory(h);
        Frozen phase(h, runtime::server_engine_factory());
        h.input(h.play("set_carried_item").i16(1).take());
        key(h, true);
        h.move(0.5);
        use(h, id, true);
        use(h, id, true, false, 1);
        phase.turn();
        require(inventory(h) == std::vector<Bytes>{milk_slot(h, 5, 37), milk_slot(h, 6, offhand_slot)},
                "the held slot, pose, movement and off hand execute in admission order");
        use(h, id);
        phase.turn();
        require(inventory(h).empty() && std::ranges::any_of(phase.leading, [](const auto& event) {
            return event.kind == TraceKind::command_rejected;
        }), "a rejected action produces no speculative item or reset");
        h.give(36, items::stone);
        phase.take();
        require(!h.queue.size(), "a survival creative action only requests a full resync");
        phase.publish();
        std::vector<server::WireStack> slots(player_slots);
        slots[36] = {h.item(items::bucket), 1};
        slots[37] = slots[offhand_slot] = {h.item(items::milk_bucket), 1};
        require(inventory(h) == std::vector<Bytes>{h.wire.container_content(0, 7, slots, {})},
                "resync uses the closed baseline and every latest committed slot");
        h.queue.admit(SetPlayerSlot{player, 37, bucket}).value();
        phase.finish();
        require(inventory(h) == std::vector<Bytes>{h.wire.container_slot(0, 8, 37, {h.item(items::bucket), 1})},
                "a tail write back to the original slot still reaches the owner");
    }
}

net::ConnId subscribe_bob(Host& h) {
    const auto peer = h.network.connect(h.bundle.protocol);
    h.network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
    h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
    return peer->id();
}

std::vector<Bytes> other_inventory(Host& h, net::ConnId id, std::size_t& read) {
    return h.selected(id, read, {h.packet("container_set_content"), h.packet("container_set_slot"),
                                 h.packet("block_changed_ack")});
}

CIRCUIT_TEST("two frozen players receive their own slot groups even while tracking each other") {
    for (auto version : releases) {
        Host h(version, player_rules);
        const auto cow = prepare(h, near_cow, 2);
        const auto bob = subscribe_bob(h);
        h.tick({SetPlayerSlot{{2, 9}, 36, bucket}});
        inventory(h);
        auto offset = h.network.delivered(bob).frames.size();
        auto equipment = offset;
        Frozen phase(h, runtime::server_engine_factory());
        use(h, cow);
        phase.turn();
        require(inventory(h) == std::vector<Bytes>{
            h.wire.container_slot(0, 3, 36, {h.item(items::bucket), 1}), milk_slot(h, 4, 37)} &&
            other_inventory(h, bob, offset).empty(), "spectators do not subscribe to another player's inventory");
        h.network.receive(bob, h.play("interact").varint(cow).varint(0).varint(0).boolean(false).take());
        use(h, cow);
        phase.turn();
        require(inventory(h) == std::vector<Bytes>{milk_slot(h, 5, 36)} &&
                other_inventory(h, bob, offset) == std::vector<Bytes>{milk_slot(h, 3, 36)},
                "two recipients keep independent item values and state counters");
        require(h.selected(bob, equipment, {h.packet("set_equipment")}).empty(),
                "the observer still sees the last closed avatar");
        phase.finish();
        const std::vector<std::pair<std::uint8_t, server::WireStack>> hand{{0, {h.item(items::milk_bucket), 1}}};
        require(h.selected(bob, equipment, {h.packet("set_equipment")}) == std::vector<Bytes>{
            h.wire.set_equipment(h.sessions.find(h.id)->number, hand)}, "the observer sees the final hand once");
        require(inventory(h).empty() && other_inventory(h, bob, offset).empty(),
                "neither recipient gets another private slot on close");
    }
}

CIRCUIT_TEST("reconnect during an open command phase inherits by identity even after connection slot reuse") {
    for (auto version : releases) {
        Host h(version, player_rules);
        const auto cow = prepare(h);
        Frozen phase(h, runtime::server_engine_factory());
        use(h, cow);
        phase.turn();
        require(inventory(h) == std::vector<Bytes>{milk_slot(h, 3, 36)}, "committed to the original generation");
        const auto old = h.id;
        h.network.leave(old);
        const auto bob = subscribe_bob(h);
        h.join();
        h.read = 0;
        phase.take();
        require(h.queue.size() && bob.slot == old.slot && bob.generation != old.generation && h.id.slot != bob.slot &&
                !h.sessions.find(old), "retirements and tickets stay in the ordinary tail");
        phase.publish();
        std::size_t read{};
        std::vector<server::WireStack> slots(player_slots);
        require(other_inventory(h, bob, read) == std::vector<Bytes>{h.wire.container_content(0, 1, slots, {})},
                "a recycled slot never inherits a retired player's items");
        slots[36] = {h.item(items::milk_bucket), 1};
        require(inventory(h) == std::vector<Bytes>{h.wire.container_content(0, 1, slots, {})},
                "the returning owner starts with the real stack and a fresh state id");
        phase.finish();
        require(inventory(h).empty() && other_inventory(h, bob, read).empty() &&
                h.engine->player(player)->slots[36] == milk,
                "closing the group does not replay slot events into either new generation");
    }
}

CIRCUIT_TEST("frozen inventory rejects a wrong command binding or incomplete receipt before publication") {
    for (auto version : releases) {
        Host h(version, player_rules);
        const auto cow = prepare(h, near_cow, 2);
        Frozen phase(h, runtime::server_engine_factory());
        use(h, cow);
        phase.take();
        const auto commands = h.queue.drain();
        const auto group = h.engine->apply_command_prefix(commands);
        require(commands.size() == 1 && group.slots.size() == 2, "known hand action and two slots");
        const auto refuse = [&](const auto& admitted, const auto& receipt) {
            try { h.sessions.commit_prefix(admitted, receipt); }
            catch (const std::logic_error&) { return; }
            require(false, "invalid receipt accepted");
        };
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::state, h.out);
        refuse(commands, group);
        h.sessions.ticking({20, true, 2}, view::Sessions::TickNotice::steps, h.out);
        refuse(commands, group);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::steps, h.out);
        auto wrong = commands;
        contracts::get<PlayerUseAnimal>(wrong.front().body).player = {2, 9};
        refuse(wrong, group);
        wrong = commands;
        ++wrong.front().admission;
        refuse(wrong, group);
        wrong = commands;
        contracts::get<PlayerUseAnimal>(wrong.front().body).inspect_hand = false;
        refuse(wrong, group);
        wrong.front().body = PlayerFeedAnimal{player, {1}, 0};
        refuse(wrong, group);
        wrong.front().body = PlayerResume{player, 0};
        refuse(wrong, group);
        wrong = commands;
        wrong.front().dimension = DimensionId::the_nether;
        refuse(wrong, group);
        const auto reject = [&](auto corrupt) {
            auto bad = group;
            corrupt(bad);
            refuse(commands, bad);
        };
        reject([](auto& bad) { ++bad.target; });
        reject([](auto& bad) { ++bad.first_root; });
        reject([](auto& bad) { bad.events.clear(); });
        reject([](auto& bad) { bad.events.back().key = bad.events.front().key; });
        reject([](auto& bad) { bad.slots.pop_back(); });
        reject([](auto& bad) { ++bad.slots.back().value.count; });
        reject([](auto& bad) { bad.slots.back().player = {2, 9}; });
        reject([](auto& bad) { std::swap(bad.slots.front(), bad.slots.back()); });
        phase.publish();
        require(inventory(h).empty(), "validation failure never publishes a partial slot set");
        h.sessions.commit_prefix(commands, group);
        phase.leading = group.events;
        h.queue.admit(PlayerUseAnimal{player, {1}, 0, true}).value();
        const auto next = h.queue.drain();
        const auto second = h.engine->apply_command_prefix(next);
        refuse(next, second);
        phase.publish();
        refuse(commands, group);
        require(inventory(h) == std::vector<Bytes>{
            h.wire.container_slot(0, 3, 36, {h.item(items::bucket), 1}), milk_slot(h, 4, 37)},
            "valid receipt publishes only once after rejected handoffs");
        phase.accept(next, second);
        require(inventory(h) == std::vector<Bytes>{milk_slot(h, 5, 36)},
                "the next group requires a publish boundary and retains its own state id");
        phase.finish();
        require(inventory(h).empty(), "duplicate commits never advance a client state id");
    }
}

CIRCUIT_TEST("a first-generation camera retains its closed tick inventory publication") {
    for (auto version : releases) {
        Host h(version, player_rules, nullptr, 0, false, {}, false, 2, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::first_generation);
        const auto id = prepare(h);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::state, h.out);
        use(h, id);
        prefix(h);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.queue.size() == 1 && inventory(h).empty() && h.engine->player(player)->slots[36] == bucket,
                "a frozen inbox by itself cannot change the historical projection");
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::state, h.out);
        h.tick();
        require(inventory(h) == std::vector<Bytes>{milk_slot(h, 3, 36)}, "legacy publication still follows the tick");
    }
}

CIRCUIT_TEST("frozen offhand feeding publishes the empty slot without advancing the animal twice") {
    for (auto version : releases) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        const ItemStack seeds{items::wheat_seeds, 2};
        h.tick({SpawnAnimal{AnimalSpecies::chicken, near_cow, -401, 0, 6800}, SetPlayerSlot{player, 36, seeds},
                SetPlayerSlot{player, offhand_slot, seeds}});
        const auto chicken = arrival(h);
        Frozen phase(h, runtime::server_engine_factory());
        use(h, chicken, false, false, 1);
        phase.turn();
        require(inventory(h) == std::vector<Bytes>{
            h.wire.container_slot(0, 4, offhand_slot, {h.item(items::wheat_seeds), 1})}, "offhand debit");
        use(h, chicken, false, false, 1);
        phase.turn();
        require(inventory(h) == std::vector<Bytes>{h.wire.container_slot(0, 5, offhand_slot, {})},
                "an empty stack supersedes the closed value");
        phase.finish();
        const auto actor = h.engine->entity(level, {1}).value();
        require(inventory(h).empty() && h.engine->player(player)->slots[36] == seeds &&
                h.engine->player(player)->slots[offhand_slot].empty() && actor.animal().forced_age == 60 &&
                actor.animal().timers.age == -339, "the two uses still share one active tick");
    }
}

void cancel_dig(Host& h, net::ConnId id, int sequence) {
    h.network.receive(id, h.play("player_action").varint(1).position({1, -1, 2}).i8(1).varint(sequence).take());
}

CIRCUIT_TEST("frozen slots keep chest and player state numbers separate through menu close") {
    for (auto version : releases) for (bool close_early : {false, true}) {
        Host h(version, player_rules);
        const auto cow = prepare(h);
        h.tick({place({1, 0, 2}, blocks::chest()), SetPlayerSlot{player, offhand_slot, bucket}});
        h.input(h.play("use_item_on").varint(0).position({1, 0, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                    .boolean(false).boolean(false).varint(1).take());
        h.tick();
        require(h.selected({h.packet("open_screen")}).size() == 1, "chest opened before the freeze");
        Frozen phase(h, runtime::server_engine_factory());
        use(h, cow);
        use(h, cow, false, false, 1);
        phase.turn();
        require(inventory(h) == std::vector<Bytes>{
            h.wire.container_slot(1, 2, 54, {h.item(items::milk_bucket), 1})},
            "the chest mirrors the hotbar but hides the off hand");
        phase.publish();
        require(inventory(h).empty(), "no hidden packet or repeated mirror on another service turn");
        if (!close_early) {
            phase.finish();
            require(inventory(h).empty(), "closing the tick with a chest open keeps the off hand hidden");
        }
        h.input(h.play("container_close").varint(1).take());
        if (close_early) {
            phase.take();
            require(h.queue.size() == 1, "menu closure remains a tail command");
            phase.publish();
        } else h.tick();
        require(inventory(h) == std::vector<Bytes>{milk_slot(h, 4, offhand_slot)},
                "the player menu exposes the previously hidden slot once, on its own state number");
        if (close_early) phase.finish();
        else h.tick();
        require(inventory(h).empty() && h.engine->player(player)->slots[offhand_slot] == milk,
                "the committed off hand survives menu and tick closure");
    }
}

CIRCUIT_TEST("frozen item receipts precede cumulative block acknowledgements and a later automatic pickup") {
    for (auto version : releases) {
        Host h(version, player_rules);
        const auto cow = prepare(h);
        const auto bob = subscribe_bob(h);
        h.tick({SpawnItem{spawn, {}, bucket}});
        inventory(h);
        auto read = h.network.delivered(bob).frames.size();
        Frozen phase(h, runtime::server_engine_factory());
        cancel_dig(h, h.id, 41);
        use(h, cow);
        cancel_dig(h, bob, 17);
        cancel_dig(h, h.id, 13);
        cancel_dig(h, bob, 33);
        phase.turn();
        require(inventory(h) == std::vector<Bytes>{milk_slot(h, 3, 36), h.wire.block_changed_ack(41)} &&
                other_inventory(h, bob, read) == std::vector<Bytes>{h.wire.block_changed_ack(33)},
                "each highest sequence follows its recipient's inventory for this turn");
        cancel_dig(h, h.id, 3);
        phase.take();
        require(!h.queue.size(), "cancellation has no simulation command");
        phase.publish();
        require(inventory(h) == std::vector<Bytes>{h.wire.block_changed_ack(3)} &&
                other_inventory(h, bob, read).empty(), "a new publication has an independent sequence cutoff");
        phase.publish();
        require(inventory(h).empty(), "automatic pickup and its display wait for a real tick");
        phase.finish();
        const auto slots = h.engine->player(player)->slots;
        require(slots[36] == milk && slots[37] == bucket &&
                inventory(h) == std::vector<Bytes>{h.wire.container_slot(0, 4, 37, {h.item(items::bucket), 1})} &&
                other_inventory(h, bob, read).empty(), "prepare_tick picks up into the new free slot without repeating an ACK");
    }
}

CIRCUIT_TEST("a spectator leaving the camera cannot inherit a frozen hand or delay active receipts") {
    for (auto version : releases) {
        Host h(version, player_rules, nullptr, 0, true);
        const auto cow = prepare(h);
        const auto bob = subscribe_bob(h);
        h.tick();
        h.command("gamemode spectator Bob");
        h.tick();
        auto read = h.network.delivered(bob).frames.size();
        const auto alice_number = h.sessions.find(h.id)->number;
        const auto bob_number = h.sessions.find(bob)->number;
        h.network.receive(bob, h.play("interact").varint(alice_number).varint(1).boolean(false).take());
        h.tick();
        const auto kinds = std::vector{h.packet("set_camera"), h.packet("container_set_slot"),
                                       h.packet("container_set_content"), h.packet("block_changed_ack")};
        require(h.selected(bob, read, kinds) == std::vector<Bytes>{h.wire.set_camera(alice_number)},
                "the spectator attached to the acting body");
        inventory(h);
        h.network.receive(bob, h.play("accept_teleportation").varint(2).take());
        Frozen phase(h, runtime::server_engine_factory());
        cancel_dig(h, bob, 47);
        use(h, cow);
        phase.turn();
        require(inventory(h) == std::vector<Bytes>{milk_slot(h, 3, 36)} &&
                h.selected(bob, read, kinds) == std::vector<Bytes>{h.wire.block_changed_ack(47)},
                "the camera never redirects private slots or block acknowledgements");
        h.network.receive(bob, h.play("teleport_to_entity").uuid({player.hi, player.lo}).take());
        cancel_dig(h, bob, 5);
        use(h, cow);
        phase.turn();
        require(inventory(h).empty() && h.selected(bob, read, kinds) ==
                std::vector<Bytes>{h.wire.set_camera(bob_number), h.wire.block_changed_ack(5)},
                "the same player leaves the camera with a new cutoff while another use is rejected");
        h.network.receive(bob, h.play("accept_teleportation").varint(3).take());
        phase.take();
        phase.finish();
        require(inventory(h).empty() && h.selected(bob, read, kinds).empty(), "no deferred receipt on advance");
    }
}

CIRCUIT_TEST("replacing a connection discards its pending receipts without losing frozen slots") {
    for (auto version : releases) {
        Host h(version, player_rules);
        const auto cow = prepare(h);
        Frozen phase(h, runtime::server_engine_factory());
        use(h, cow);
        phase.turn();
        require(inventory(h) == std::vector<Bytes>{milk_slot(h, 3, 36)}, "original owner has the slot");
        const auto old = h.id;
        auto old_read = h.read;
        cancel_dig(h, old, 31);
        h.join();
        h.read = 0;
        cancel_dig(h, h.id, 9);
        phase.take();
        phase.publish();
        std::vector<server::WireStack> slots(player_slots);
        slots[36] = {h.item(items::milk_bucket), 1};
        require(!h.sessions.find(old) && h.network.delivered(old).kicked.has_value() &&
                other_inventory(h, old, old_read).empty() &&
                inventory(h) == std::vector<Bytes>{h.wire.container_content(0, 1, slots, {}), h.wire.block_changed_ack(9)},
                "a duplicate login takes the committed inventory but not the previous generation's receipt");
        phase.take();
        phase.finish();
        require(inventory(h).empty() && h.sessions.find(h.id) && h.engine->player(player)->slots[36] == milk,
                "the retired connection's delayed leave cannot retire the new owner");
    }
}

CIRCUIT_TEST("a frozen inventory cannot be overtaken by an advance or closed against an unrelated tick") {
    for (auto version : releases) {
        Host h(version, player_rules);
        const auto cow = prepare(h);
        Frozen phase(h, runtime::server_engine_factory());
        use(h, cow);
        phase.take();
        const auto commands = h.queue.drain();
        const auto group = h.engine->apply_command_prefix(commands);
        h.sessions.commit_prefix(commands, group);
        phase.leading = group.events;
        const auto try_close = [&](const std::vector<Command>& replay) {
            const auto initial = phase.closed->dump();
            runtime::EngineOptions options;
            options.overworld_floor_y = -1;
            auto other = runtime::server_engine_factory()(h.bundle, 7, options, &initial);
            other->advance(replay);
            try { h.sessions.publish(*other, h.out); }
            catch (const std::logic_error&) {
                h.out.flush();
                require(inventory(h).empty(), "a failed handoff cannot publish an inventory");
                return;
            }
            require(false, "the session accepted a premature or unrelated advance");
        };
        try_close(commands);
        phase.publish();
        require(inventory(h) == std::vector<Bytes>{milk_slot(h, 3, 36)}, "the correct cutoff is still usable");
        try_close({});
        phase.finish();
        require(inventory(h).empty(), "a matching close keeps the already published slot");
    }
}

CIRCUIT_TEST("a committed bucket and a later menu barrier share one frozen world and session") {
    using namespace std::chrono_literals;
    using Clock = view::Sessions::Clock;
    for (auto version : releases) {
        auto config = app::parse_config("floor-y=-61\nseed=41\ngame-rule.spawnChunkRadius=0\n");
        config.version = version;
        config.set("entity-namespace", "4509f06e-5825-4c1c-8bb8-11d417e3b95b");
        config.player_rules = true;
        const auto& bundle = config.bundle();
        const auto data = server::load_server_data(bundle, {}).value();
        // A menu click queued in the same or an earlier polling turn must stay before the next use.
        for (bool split : {false, true}) {
            app::World world(config, data, app::World::Open::play);
            view::Sessions::Config options{2, 2, 1, 64, world.next_ticket(), [](const auto&) {
                return Vec3{0.5, -60, 0.5};
            }};
            options.entity_occupied = [&](protocol::Uuid uuid) { return world.entity_occupied(uuid); };
            view::Sessions sessions(bundle, std::move(options), world.commands());
            sessions.restore(world.session_state());
            MemoryNetwork network;
            MemoryOutbox out(network);
            server::Wire wire(bundle.protocol);
            const auto play = [&](std::string_view name) {
                protocol::Writer packet;
                packet.varint(wire.serverbound(protocol::State::play, name));
                return packet;
            };
            const auto kind = [&](std::string_view name) {
                return wire.ids().id(protocol::State::play, protocol::Bound::clientbound, name);
            };
            const auto join = [&](PlayerKey key, const char* name) {
                const auto peer = network.connect(bundle.protocol);
                network.admit({peer, {protocol::Uuid{key.hi, key.lo}.text(), name, false, {}}, "en_us", 2, 127, 1});
                network.receive(peer->id(), play("accept_teleportation").varint(1).take());
                return peer->id();
            };
            const auto alice = join(player, "Alice");
            const auto bob = join({2, 9}, "Bob");
            std::map<net::ConnId, std::size_t> offsets;
            const auto selected = [&](net::ConnId id, bool spawn = false) {
                const auto& frames = network.delivered(id).frames;
                auto& cursor = offsets[id];
                std::vector<Bytes> result;
                while (cursor < frames.size()) {
                    protocol::FrameDecoder decoder;
                    decoder.set_compression(network.threshold());
                    decoder.feed(frames.at(cursor++)).value();
                    auto body = decoder.next().value().value();
                    const auto tag = protocol::open_packet(body)->id;
                    if (spawn ? tag == kind("add_entity") :
                                tag == kind("container_set_content") || tag == kind("container_set_slot") ||
                                tag == kind("set_equipment") || tag == kind("block_changed_ack") ||
                                tag == kind("keep_alive"))
                        result.push_back(std::move(body));
                }
                return result;
            };
            Clock::time_point now{};
            const auto run = [&](bool step) {
                sessions.process(network, out, world.read_engine(), {}, now);
                bool early = false;
                if (step) {
                    sessions.prepare_tick(world.read_engine());
                    world.advance();
                } else if (auto group = world.apply_frozen(sessions.next_ticket())) {
                    sessions.commit_prefix(group->admitted, group->receipt);
                    early = true;
                }
                sessions.publish(world.read_engine(), out);
                out.flush();
                return early;
            };
            run(true);
            selected(alice);
            selected(bob);
            world.commands().admit(SetPlayerSlot{player, 36, {items::bucket, 3}}).value();
            world.commands().admit(SpawnAnimal{AnimalSpecies::cow, {0.5, -60, 2.5}}).value();
            run(true);
            const auto table = protocol::ContentTables::for_protocol(bundle.protocol);
            const auto buckets = table->item_id("minecraft:bucket").value();
            const auto filled = table->item_id("minecraft:milk_bucket").value();
            const auto animals = selected(alice, true);
            require(animals.size() == 1 && selected(bob, true).size() == 1, "two subscribers see the same cow");
            const auto number = protocol::open_packet(animals.front())->fields.varint().value();
            const auto click = play("interact").varint(number).varint(0).varint(0).boolean(false).take();
            sessions.ticking({20, true, 0}, view::Sessions::TickNotice::state, out);
            network.receive(alice, click);
            for (int n : {12, 11}) network.receive(alice, play("player_action").varint(1)
                .position({1, -61, 2}).i8(1).varint(n).take());
            for (int n : {8, -1, 5}) network.receive(bob, play("player_action").varint(1)
                .position({1, -61, 2}).i8(1).varint(n).take());
            require(run(false) && world.has_open_tick() && world.read_engine().time() == 2, "one real committed prefix");
            require(selected(alice) == std::vector<Bytes>{
                        wire.container_slot(0, 3, 36, {buckets, 2}), wire.container_slot(0, 4, 37, {filled, 1}),
                        wire.block_changed_ack(12)} &&
                    selected(bob) == std::vector<Bytes>{
                        wire.block_changed_ack(8), wire.block_changed_ack(-1), wire.block_changed_ack(5)},
                    "each connection keeps its own receipt policy");
            require(world.pending_commands() == 1, "only the use is a world command");
            for (int i = 0; i < 64; ++i) {
                now += 150ms;
                require(!run(false), "no second use from an idle service turn");
            }
            require(selected(alice).empty() && selected(bob).empty() && world.pending_commands() == 1,
                    "a long freeze neither consumes the prefix twice nor leaks equipment");
            now = Clock::time_point{} + 10s;
            require(!run(false) && selected(alice) == std::vector<Bytes>{wire.keep_alive(1)} &&
                    selected(bob) == std::vector<Bytes>{wire.keep_alive(2)}, "keepalives are independent of simulation time");
            network.receive(alice, play("keep_alive").i64(1).take());
            network.receive(bob, play("keep_alive").i64(2).take());
            network.receive(alice, play("container_click").varint(0).varint(4).i16(36).i8(2)
                                           .varint(2).varint(0).u8(0).take());
            if (split)
                require(!run(false) && selected(alice).empty() && selected(bob).empty() &&
                        world.pending_commands() == 2, "the pending menu command has no early publication");
            network.receive(alice, click);
            require(!run(false) && selected(alice).empty() && selected(bob).empty() &&
                    world.pending_commands() == 3 && world.read_engine().player(player)->slots[36].count == 3,
                    "a later animal use cannot cross a pending switch, even in another input cutoff");
            const auto actor = sessions.find(alice)->number;
            sessions.ticking({20, false, 0}, view::Sessions::TickNotice::state, out);
            run(true);
            const auto slots = world.engine().player(player)->slots;
            require(slots[36].empty() && slots[37] == milk && slots[38] == ItemStack{items::bucket, 2} &&
                    world.read_engine().time() == 3 && !world.has_open_tick() && !world.pending_commands(),
                    "the switch precedes the rejected empty-hand use and the tick closes once");
            const std::vector<std::pair<std::uint8_t, server::WireStack>> cleared{{0, {}}};
            require(selected(alice) == std::vector<Bytes>{
                        wire.container_slot(0, 5, 36, {}), wire.container_slot(0, 6, 38, {buckets, 2})} &&
                    selected(bob) == std::vector<Bytes>{wire.set_equipment(actor, cleared)},
                    "the observer receives only the final hand on closure");
            run(true);
            require(selected(alice).empty() && selected(bob).empty() && world.read_engine().time() == 4,
                    "no delayed repeats after normal service resumes");
        }
    }
}

CIRCUIT_TEST("an open chest hides the offhand while the frozen observer sees only an independent receipt") {
    for (auto version : releases) {
        Host h(version, player_rules);
        const auto cow = prepare(h);
        const auto bob = subscribe_bob(h);
        h.tick({place({1, 0, 2}, blocks::chest()), SetPlayerSlot{player, offhand_slot, bucket}});
        h.input(h.play("use_item_on").varint(0).position({1, 0, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                  .boolean(false).boolean(false).varint(1).take());
        h.tick();
        require(h.selected({h.packet("open_screen")}).size() == 1, "the owner has a chest open");
        auto read = h.network.delivered(bob).frames.size();
        const auto see = [&] {
            return h.selected(bob, read, {h.packet("container_set_content"), h.packet("container_set_slot"),
                                          h.packet("set_equipment"), h.packet("block_changed_ack")});
        };
        const auto number = h.sessions.find(h.id)->number;
        Frozen phase(h, runtime::server_engine_factory());
        use(h, cow);
        use(h, cow, false, false, 1);
        cancel_dig(h, bob, 22);
        cancel_dig(h, bob, 19);
        phase.turn();
        const server::WireStack filled{h.item(items::milk_bucket), 1};
        require(inventory(h) == std::vector<Bytes>{h.wire.container_slot(1, 2, 54, filled)} &&
                see() == std::vector<Bytes>{h.wire.block_changed_ack(22)}, "a private mirror and a public hand are separate");
        h.input(h.play("container_close").varint(1).take());
        phase.take();
        phase.publish();
        require(inventory(h) == std::vector<Bytes>{milk_slot(h, 4, offhand_slot)} && see().empty(),
                "the offhand is first disclosed through the owner's regular inventory");
        phase.finish();
        const std::vector<std::pair<std::uint8_t, server::WireStack>> hands{{0, filled}, {1, filled}};
        require(inventory(h).empty() && see() == std::vector<Bytes>{h.wire.set_equipment(number, hands)},
                "only the final changed equipment reaches the other connection");
        h.tick();
        require(inventory(h).empty() && see().empty(), "no repeat on a later update");
    }
}

// Simulate a connection closing between two flushed frames. The outbox
// cannot roll back an already committed group or migrate an old frame.
struct Cutoff final : net::Outbox {
    MemoryNetwork& network;
    MemoryOutbox sink;
    net::ConnId owner;
    int remaining;
    Cutoff(MemoryNetwork& net, net::ConnId id, int limit) : network(net), sink(net), owner(id), remaining(limit) {}
    net::Frame share(std::span<const std::byte> p) override { return sink.share(p); }
    void send(net::ConnId id, std::span<const std::byte> p) override { send(id, share(p)); }
    void send(net::ConnId id, const net::Frame& frame) override {
        if (id == owner && remaining-- == 0) {
            sink.flush();
            network.leave(id);
        }
        sink.send(id, frame);
    }
    void send(std::span<const net::ConnId> ids, const net::Frame& frame) override {
        for (auto id : ids) send(id, frame);
    }
    void kick(net::ConnId id, std::string_view reason) override { sink.kick(id, reason); }
    void flush() override { sink.flush(); }
};

CIRCUIT_TEST("a partial delivery on a frozen connection leaves its committed stacks available to a fresh login") {
    for (auto version : releases) for (int limit : {0, 1}) {
        Host h(version, player_rules);
        const auto cow = prepare(h, near_cow, 3);
        Frozen phase(h, runtime::server_engine_factory());
        use(h, cow);
        phase.turn();
        require(inventory(h) == std::vector<Bytes>{
            h.wire.container_slot(0, 3, 36, {h.item(items::bucket), 2}), milk_slot(h, 4, 37)}, "first group delivered");
        use(h, cow);
        phase.take();
        auto input = h.queue.drain();
        auto receipt = h.engine->apply_command_prefix(input);
        h.sessions.commit_prefix(input, receipt);
        phase.leading.insert(phase.leading.end(), receipt.events.begin(), receipt.events.end());
        const auto old = h.id;
        Cutoff blocked(h.network, old, limit);
        h.sessions.publish(*phase.closed, blocked);
        std::vector<Bytes> partial;
        if (limit) partial.push_back(h.wire.container_slot(0, 5, 36, {h.item(items::bucket), 1}));
        require(blocked.remaining < 0 && inventory(h) == partial, "only flushed frames on the old generation count");
        auto previous = h.read;
        h.join();
        h.read = 0;
        require(h.id.slot == old.slot && h.id.generation != old.generation, "recycle the network slot");
        phase.take();
        blocked.flush();
        phase.publish();
        std::vector<server::WireStack> slots(player_slots);
        slots[36] = {h.item(items::bucket), 1};
        slots[37] = slots[38] = {h.item(items::milk_bucket), 1};
        require(inventory(h) == std::vector<Bytes>{h.wire.container_content(0, 1, slots, {})} &&
                other_inventory(h, old, previous).empty(), "no old frames leak into the replacement inventory");
        phase.finish();
        const auto actual = h.engine->player(player)->slots;
        require(inventory(h).empty() && actual[36] == bucket && actual[37] == milk && actual[38] == milk,
                "the remaining tail preserves both uses without a third delivery");
    }
}
} // namespace
} // namespace circuit::test::avatar

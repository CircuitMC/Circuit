// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/view/spawner.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr BlockPos site{0, 0, 2};
constexpr protocol::WirePosition target{site.x, site.y, site.z};

struct Eggs : Host {
    net::ConnId peer{};
    std::size_t offset{};
    int seq{}, owner{};
    const std::vector<int> kinds{packet("add_entity"), packet("sound"), packet("animate"),
                                  packet("container_set_slot"), packet("container_set_content"),
                                  packet("cooldown"), packet("block_changed_ack")};

    explicit Eggs(const char* version, std::uint8_t mode = 0)
        : Host(version, portal_rules, nullptr, mode, false, {}, false, 2, false, engine_under_test()) {
        join();
        const auto observer = network.connect(bundle.protocol);
        peer = observer->id();
        network.admit({observer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(peer, play("accept_teleportation").varint(1).take());
        tick({SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}});
        selected({});
        const auto players = selected(peer, offset, {packet("add_entity")});
        require(players.size() == 1, "observer tracks the egg user");
        owner = protocol::open_packet(players.front())->fields.varint().value();
    }
    void tick(std::vector<CommandBody> extra = {}) {
        sessions.process(network, out, *engine, {}, view::Sessions::Clock::time_point{});
        for (auto& body : extra) queue.admit(std::move(body)).value();
        sessions.prepare_tick(*engine);
        engine->advance(queue.drain());
        sessions.publish(*engine, out);
        out.flush();
    }
    void drain() {
        selected({});
        selected(peer, offset, {});
    }
    void direct() { input(play("use_item").varint(0).varint(++seq).f32(0).f32(21).take()); }
    void click(bool off = false) {
        input(play("use_item_on").varint(off).position(target).varint(1).f32(.5f).f32(1).f32(.5f)
              .boolean(false).boolean(false).varint(++seq).take());
    }
    void touch(int number, int hand) {
        input(play("interact").varint(number).varint(0).varint(hand).boolean(false).take());
    }
    ItemStack timed() const {
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto type = codec->type_id("use_cooldown").value();
        auto bytes = protocol::Writer{}.f32(1.25f).boolean(true).string("x:spawn").take();
        return {items::cow_spawn_egg, 3, 0, ComponentPatch::make(bundle.protocol, {{type, std::move(bytes)}}, {}, {})};
    }
    void born(const Bytes& add, bool baby, double y) const {
        const auto packet = protocol::open_packet(add).value();
        require(packet.id == this->packet("add_entity"), "entity precedes feedback");
        auto fields = packet.fields;
        (void)fields.varint().value();
        (void)fields.uuid().value();
        (void)fields.varint().value();
        require(fields.f64().value() == .5 && fields.f64().value() == y && fields.f64().value() == 2.5 &&
                fields.i8().value() == 0, "exact placement and level pitch");
        const auto yaw = fields.i8().value(), head = fields.i8().value();
        require(baby ? !yaw && head >= 0 && head <= 4 : head == yaw, "initial body and head angles");
    }
    void heard(const Bytes& frame, int height) const {
        auto s = protocol::open_packet(frame)->fields;
        require(s.varint().value() == (bundle.protocol == 769 ? 368 : 370) && s.varint().value() == 6 &&
                s.i32().value() == 4 && s.i32().value() == height * 8 && s.i32().value() == 20 &&
                s.f32().value() == .4f, "adult ambient sound at the exact birth location");
        const auto pitch = s.f32().value();
        require(pitch >= .8f && pitch <= 1.2f && s.remaining() == 8, "adult pitch and seed");
    }
    std::vector<Bytes> frames() { return selected(kinds); }
    std::vector<Bytes> witness() { return selected(peer, offset, kinds); }
};

CIRCUIT_TEST("spawn egg on a block plays one call for both observers before its slot and acknowledgement") {
    for (auto version : releases) {
        Eggs h(version);
        h.tick({place(site, blocks::stone()), SetPlayerSlot{player, 36, h.timed()}});
        h.drain();
        h.click();
        h.tick();
        const auto self = h.frames(), other = h.witness();
        require(self.size() == 4 && other.size() == 2 && self[0] == other[0] && self[1] == other[1] &&
                protocol::open_packet(self[2])->id == h.packet("container_set_slot") &&
                self[3] == h.wire.block_changed_ack(1), "ordered block spawn, no item use cooldown");
        h.born(self[0], false, 1);
        h.heard(self[1], 1);
        auto rest = h.timed();
        rest.count = 2;
        require(h.engine->player(player)->slots[36] == rest, "remaining eggs retain the component");
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.frames().empty() && h.witness().empty(), "no duplicate appearance or call");
    }
}

CIRCUIT_TEST("spawn egg on a water source calls before cooldown and debits the hand once per accepted use") {
    for (auto version : releases) {
        Eggs h(version);
        h.tick({place(site, blocks::water_source()), SetPlayerSlot{player, 36, h.timed()}});
        h.drain();
        h.direct();
        h.direct();
        h.tick();
        const auto self = h.frames(), other = h.witness();
        require(self.size() == 5 && other.size() == 2 && self[0] == other[0] && self[1] == other[1] &&
                self[2] == h.wire.cooldown("x:spawn", 25) &&
                protocol::open_packet(self[3])->id == h.packet("container_set_content") &&
                self[4] == h.wire.block_changed_ack(2), "fluid use publishes a menu and blocks the next use");
        h.born(self[0], false, 0);
        h.heard(self[1], 0);
        require(h.engine->player(player)->slots[36].count == 2 &&
                h.engine->block(level, site) == blocks::water_source(), "one debit and no fluid change");
        h.click();
        h.tick();
        require(h.frames() == std::vector<Bytes>{h.wire.block_changed_ack(3)} && h.witness().empty() &&
                h.engine->player(player)->slots[36].count == 2, "cooling hand cannot act through a face");
    }
}

CIRCUIT_TEST("spawn egg on a parent sends the child's bundle and matching hand swing to both players") {
    for (auto version : releases) {
        Eggs h(version);
        SpawnAnimal sheep{AnimalSpecies::sheep, {.5, 0, 2.5}};
        sheep.wool_color = 14;
        h.tick({sheep, SetPlayerSlot{player, 36, {items::cow_spawn_egg, 1}},
                SetPlayerSlot{player, 45, {items::sheep_spawn_egg, 3}}});
        const auto parent = h.selected({h.packet("add_entity")});
        require(parent.size() == 1, "one parent");
        const auto number = protocol::open_packet(parent.front())->fields.varint().value();
        h.drain();
        h.touch(number, 0);
        h.tick();
        require(h.frames().empty() && h.witness().empty() && h.engine->player(player)->slots[36].count == 1,
                "a mismatched egg leaves both players alone");
        h.touch(number, 1);
        h.tick();
        const auto self = h.frames(), other = h.witness();
        require(self.size() == 3 && other.size() == 2 && self[0] == other[0] && self[1] == other[1] &&
                self[1] == h.wire.animate(h.owner, 3) && protocol::open_packet(self[2])->id == h.packet("container_set_slot"),
                "the offhand swing is authoritative and replaces an adult call");
        h.born(self[0], true, 0);
        require(h.engine->player(player)->slots[45].count == 2 &&
                h.engine->entity(level, {2})->animal().wool_color == 14, "one same-color lamb");
        h.tick({SetPlayerSlot{player, 36, {items::sheep_spawn_egg, 1}}, PlayerMode{player, 1}});
        h.drain();
        h.touch(number, 0);
        h.tick();
        const auto free = h.frames();
        require(free.size() == 2 && h.witness() == free && free[1] == h.wire.animate(h.owner, 0) &&
                h.engine->player(player)->slots[36].count == 1, "creative main hand also swings");
    }
}

CIRCUIT_TEST("spawn egg sends a real cage profile to both viewers even after an unchanged species selection") {
    for (auto version : releases) {
        Eggs h(version);
        const PassiveSpawner cage{AnimalSpecies::pig, 1273, 256, 720, 5, 7, 12, 3};
        h.tick({SetBlock{site, registry_block("spawner").raw(), {}, true, cage},
                SetPlayerSlot{player, 45, {items::chicken_spawn_egg, 3}}});
        h.drain();
        const std::vector<int> public_changes{h.packet("add_entity"), h.packet("sound"),
                                              h.packet("block_entity_data"), h.packet("block_event")};
        for (int repeat = 0; repeat != 2; ++repeat) {
            h.click(true);
            h.tick();
            auto after = cage;
            after.species = AnimalSpecies::chicken;
            after.delay -= 2 + repeat;
            const std::vector<Bytes> expected{h.wire.block_entity_data(target, 9, view::spawner_data(after))};
            require(h.selected(public_changes) == expected && h.selected(h.peer, h.offset, public_changes) == expected &&
                    h.engine->player(player)->slots[45].count == 2 - repeat, "one tile update with the running timer");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <array>
#include <span>

namespace circuit::test::avatar {
namespace {
using Slots = std::array<ItemStack, player_slots>;

struct Dressing : Host {
    net::ConnId observer{};
    std::size_t offset{};
    int sequence{};
    std::vector<int> replies{packet("sound"), packet("container_set_content"), packet("container_set_slot"),
                             packet("block_changed_ack")};

    Dressing(const char* version, bool creative, std::shared_ptr<const server::ServerData> data = {})
        : Host(version, portal_rules, nullptr, creative, false, data, false, 2, false, engine_under_test()) {
        join();
        const auto peer = network.connect(bundle.protocol);
        observer = peer->id();
        network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(observer, play("accept_teleportation").varint(1).take());
        tick();
    }
    void setup(const Slots& slots) {
        std::vector<CommandBody> commands;
        for (std::uint8_t i = 5; i < player_slots; ++i)
            if (!slots[i].empty()) commands.emplace_back(SetPlayerSlot{player, i, slots[i]});
        tick(std::move(commands));
        require(engine->player(player)->slots == slots, "initial equipment");
        selected({});
        selected(observer, offset, {});
    }
    void use(bool offhand) {
        input(play("use_item").varint(offhand).varint(++sequence).f32(0).f32(0).take());
    }
    server::WireStack convert(const ItemStack& s) const {
        if (s.empty()) return {};
        return {item(s.item), s.count, s.damage, s.components};
    }
    void heard(const Bytes& frame, const ItemStack& worn) const {
        auto expected = wire.equipment_sound(worn, spawn, 0);
        expected.resize(expected.size() - 8);
        require(frame.size() == expected.size() + 8 &&
                std::ranges::equal(expected, std::span{frame}.first(expected.size())), "sound holder, audience and feet");
    }
    int menu(const Bytes& frame, const Slots& slots, int changed = -1) const {
        auto packet = protocol::open_packet(frame).value();
        require(packet.fields.varint() == 0, "personal menu");
        const auto state = packet.fields.varint().value();
        if (changed < 0) {
            std::vector<server::WireStack> all;
            for (const auto& stack : slots) all.push_back(convert(stack));
            require(frame == wire.container_content(0, state, all, {}), "exact intermediate equipment and hands");
        } else {
            require(frame == wire.container_slot(0, state, changed, convert(slots.at(changed))), "one creative copy slot");
        }
        return state;
    }
};

CIRCUIT_TEST("equipment use delivers each accepted exchange in a batch and one final observed outfit") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) for (bool off : {false, true}) {
        Dressing h(version, false);
        Slots slots{};
        const auto hand = off ? offhand_slot : hotbar_first;
        slots[hand] = {items::iron_helmet, 1};
        slots[5] = {items::golden_helmet, 1};
        h.setup(slots);
        for (int i = 0; i < 3; ++i) h.use(off);
        h.tick();
        const auto actor = h.selected(h.replies);
        const auto other = h.selected(h.observer, h.offset, {h.packet("sound"), h.packet("set_equipment")});
        require(actor.size() == 7 && other.size() == 4 && actor.back() == h.wire.block_changed_ack(3),
                "three private menus, three sounds and one acknowledgement");
        int state{};
        for (int i = 0; i < 3; ++i) {
            std::swap(slots[hand], slots[5]);
            const auto& sound = actor.at(2 * i);
            h.heard(sound, slots[5]);
            require(sound == other.at(i), "both listeners hear the same random seed");
            const int now = h.menu(actor.at(2 * i + 1), slots);
            require(!i || now == ((state + 1) & 32767), "one state increment per successful swap");
            state = now;
        }
        const std::array<std::pair<std::uint8_t, server::WireStack>, 2> changes{{
            {static_cast<std::uint8_t>(off), h.convert(slots[hand])}, {5, h.convert(slots[5])}}};
        require(other.back() == h.wire.set_equipment(h.sessions.find(h.id)->number, changes) &&
                h.engine->player(player)->slots == slots, "one net hand and armor update");
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.selected(h.replies).empty() && h.selected(h.observer, h.offset, h.replies).empty(),
                "publishing an unchanged step cannot repeat a swap");
    }
}

ItemStack stackable(int protocol, bool pig_only = false) {
    protocol::Writer value;
    value.varint(4).varint(71).boolean(false).boolean(false).boolean(pig_only);
    if (pig_only) value.varint(2).varint(protocol == 769 ? 94 : 95);
    value.boolean(true).boolean(true).boolean(true);
    if (protocol == 772) value.boolean(false).boolean(false).varint(1298);
    return {items::stone, 3, 0, ComponentPatch::make(protocol, {{28, value.take()}}, {}, {})};
}

CIRCUIT_TEST("equipment use splits wearable stacks and distinguishes creative copies and the newer entity filter") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) for (bool creative : {false, true})
        for (bool pig_only : {false, true}) {
            Dressing h(version, creative);
            Slots slots{};
            slots[hotbar_first] = stackable(h.bundle.protocol, pig_only);
            slots[5] = {items::iron_helmet, 1};
            h.setup(slots);
            h.use(false);
            h.tick();
            const auto actor = h.selected(h.replies);
            const auto other = h.selected(h.observer, h.offset, h.replies);
            require(!actor.empty() && actor.back() == h.wire.block_changed_ack(1), "the use is acknowledged");
            if (pig_only && h.bundle.protocol == 772) {
                require(actor.size() == 1 && other.empty() && h.engine->player(player)->slots == slots,
                        "an excluded player cannot equip or emit feedback");
                continue;
            }
            slots[37] = slots[5];
            slots[5] = slots[36];
            slots[5].count = 1;
            if (!creative) --slots[36].count;
            require(h.engine->player(player)->slots == slots && actor.size() == (creative ? 4U : 3U) &&
                    other == std::vector<Bytes>{actor.front()}, "one copied piece and the previous helmet in the hotbar");
            h.heard(actor.front(), slots[5]);
            if (creative) {
                const auto first = h.menu(actor[1], slots, 5);
                require(h.menu(actor[2], slots, 37) == ((first + 1) & 32767), "copies resend changed slots in order");
            } else h.menu(actor[1], slots);
        }
}

CIRCUIT_TEST("equipment use leaves an overflowing old piece in the world only in survival") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) for (bool creative : {false, true}) {
        Dressing h(version, creative);
        Slots slots{};
        for (int i = 9; i < 45; ++i) slots[i] = {items::dirt, 64};
        slots[offhand_slot] = stackable(h.bundle.protocol);
        slots[5] = {items::iron_helmet, 1};
        h.setup(slots);
        h.use(true);
        h.tick();
        h.replies.push_back(h.packet("add_entity"));
        const auto actor = h.selected(h.replies);
        const auto other = h.selected(h.observer, h.offset, h.replies);
        slots[5] = slots[offhand_slot];
        slots[5].count = 1;
        if (!creative) --slots[offhand_slot].count;
        require(h.engine->player(player)->slots == slots && actor.size() == (creative ? 3U : 4U) &&
                other.size() == (creative ? 1U : 2U) && actor.front() == other.front() &&
                actor.back() == h.wire.block_changed_ack(1), "sound and successful replacement");
        h.heard(actor.front(), slots[5]);
        if (creative) h.menu(actor[1], slots, 5);
        else {
            require(protocol::open_packet(actor[1])->id == h.packet("add_entity") &&
                    protocol::open_packet(other[1])->id == h.packet("add_entity"), "old piece precedes the menu");
            h.menu(actor[2], slots);
        }
    }
}

CIRCUIT_TEST("equipment use resolves a player tag and transmits the stack's inline sound") {
    for (bool member : {false, true}) {
        auto config = std::make_shared<server::ServerData>();
        config->registries = *server::synced_registries(772);
        auto data = std::make_shared<GameData>();
        if (member) data->player_type_tags.insert("test:wearers");
        config->game = data;
        Dressing h("java-1.21.8", false, config);
        const auto body = protocol::Writer{}.varint(4).varint(0).string("example:equip").boolean(false)
            .boolean(false).boolean(false).boolean(true).varint(0).string("test:wearers")
            .boolean(true).boolean(true).boolean(true).boolean(false).boolean(false).varint(1298).take();
        Slots slots{};
        slots[36] = {items::stone, 1, 0, ComponentPatch::make(772, {{28, body}}, {}, {})};
        h.setup(slots);
        h.use(false);
        h.tick();
        const auto actor = h.selected(h.replies);
        const auto witness = h.selected(h.observer, h.offset, h.replies);
        if (!member) {
            require(actor == std::vector<Bytes>{h.wire.block_changed_ack(1)} && witness.empty() &&
                    h.engine->player(player)->slots == slots, "the group excludes this player");
            continue;
        }
        std::swap(slots[5], slots[36]);
        auto expected = h.wire.play_named_sound("example:equip", 7, spawn, 1, 1, 0);
        expected.resize(expected.size() - 8);
        require(actor.size() == 3 && witness == std::vector<Bytes>{actor.front()} &&
                actor.front().size() == expected.size() + 8 &&
                std::ranges::equal(expected, std::span{actor.front()}.first(expected.size())),
                "both recipients hear the inline sound supplied by the stack");
        h.menu(actor[1], slots);
        require(h.engine->player(player)->slots == slots, "only a confirmed use changes the head slot");
    }
}
} // namespace
} // namespace circuit::test::avatar

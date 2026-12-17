// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {
// The controlled clients send just three component types. Protocol 772
// length-prefixes the creative input, but neither version prefixes the output.
struct Stock {
    Host& h;
    ItemStack alpha = named(items::stone, 3, "Alpha", 0, h.bundle.protocol);
    ItemStack beta = named(items::stone, 2, "Beta", 0, h.bundle.protocol);
    ItemStack worn = named(items::iron_pickaxe, 1, "Worn", 7, h.bundle.protocol);

    ItemStack capped(std::uint8_t count) const {
        ComponentPatch::Typed typed{};
        typed.max_stack_size = 3;
        return {items::stone, count, 0, ComponentPatch::make(h.bundle.protocol,
                {{1, {std::byte{3}}}, alpha.components.added().front()}, {}, typed)};
    }

    void encode(protocol::Writer& w, const ItemStack& stack, bool input) const {
        w.varint(stack.count);
        if (stack.empty()) return;
        const bool lengths = input && h.bundle.protocol == 772;
        w.varint(h.item(stack.item)).varint(static_cast<int>(stack.components.added().size()) + (stack.damage > 0)).varint(0);
        if (stack.damage) {
            w.varint(3);
            if (lengths) w.varint(1);
            w.varint(stack.damage);
        }
        for (const auto& component : stack.components.added()) {
            w.varint(component.type);
            if (lengths) w.varint(static_cast<int>(component.value.size()));
            w.raw(component.value);
        }
    }

    void give(int slot, const ItemStack& stack) const {
        auto writer = h.play("set_creative_mode_slot");
        encode(writer.i16(static_cast<std::int16_t>(slot)), stack, true);
        h.input(writer.take());
        h.tick();
        require(h.engine->player(player)->slots[slot] == stack, "creative input keeps its components");
    }

    void check(int id, int state, const std::vector<ItemStack>& slots, const ItemStack& cursor = {}) const {
        const int packet = h.packet("container_set_content");
        protocol::Writer w;
        w.varint(packet).varint(id).varint(state).varint(static_cast<int>(slots.size()));
        for (const auto& slot : slots) encode(w, slot, false);
        encode(w, cursor, false);
        require(h.selected({packet}) == std::vector<Bytes>{w.take()}, "one complete window including state, slots and cursor");
    }

    void click(int id, int slot, bool shift = false) const {
        // Claim a stale state and empty prediction to request the authoritative window.
        h.input(h.play("container_click").varint(id).varint(30000).i16(static_cast<std::int16_t>(slot))
                 .i8(0).varint(shift ? 1 : 0).varint(0).u8(0).take());
        h.tick();
    }
};

CIRCUIT_TEST("component transfer chest corrections keep names, damage, stack limits and cursor") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        Stock stock{h};
        h.join();
        h.tick(); // Join and load the player's columns before placing the chest.
        h.tick({place({1, 0, 2}, blocks::chest())});
        require(h.engine->block(level, {1, 0, 2}) == blocks::chest(), "placed single chest");
        std::vector<ItemStack> slots(63);
        slots[54] = stock.alpha;
        slots[55] = stock.beta;
        slots[56] = stock.alpha;
        slots[56].count = 4;
        slots[57] = {items::stone, 2};
        slots[58] = stock.worn;
        slots[59] = slots[60] = stock.capped(2);
        for (int k = 0; k < 7; ++k) stock.give(36 + k, slots[54 + k]);
        h.command("gamemode survival");
        h.input(h.play("set_carried_item").i16(8).take());
        h.tick();
        h.selected({});
        const auto open = [&](int window) {
            h.input(h.play("use_item_on").varint(0).position({1, 0, 2}).varint(1).f32(.5f).f32(1).f32(.5f)
                     .boolean(false).boolean(false).varint(window).take());
            h.tick();
            stock.check(window, 1, slots);
        };
        open(1);
        int state = 1;
        for (int k = 0; k < 7; ++k) {
            stock.click(1, 54 + k, true);
            switch (k) {
            case 0: slots[0] = stock.alpha; break;
            case 1: slots[1] = stock.beta; break;
            case 2: slots[0].count = 7; break;
            case 3: slots[2] = {items::stone, 2}; break;
            case 4: slots[3] = stock.worn; break;
            case 5: slots[4] = stock.capped(2); break;
            case 6: slots[4] = stock.capped(3); slots[5] = stock.capped(1); break;
            }
            slots[54 + k] = {};
            stock.check(1, ++state, slots);
        }
        ItemStack cursor;
        for (int slot : {5, 0, 0, 5}) {
            stock.click(1, slot);
            std::swap(slots[slot], cursor);
            stock.check(1, ++state, slots, cursor);
        }
        h.input(h.play("container_close").varint(1).take());
        h.tick();
        open(2);
    }
}

CIRCUIT_TEST("component transfer self pickup fills compatible offhand and hotbar before a free slot") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        Stock stock{h};
        h.join();
        h.tick();
        std::vector<ItemStack> slots(46);
        slots[36] = stock.capped(3);
        slots[37] = stock.alpha;
        slots[37].count = 2;
        slots[38] = slots[45] = stock.capped(2);
        slots[39] = stock.beta;
        for (int slot : {36, 37, 38, 39, 45}) stock.give(slot, slots[slot]);
        h.command("gamemode survival");
        h.tick();
        h.selected({});
        stock.click(0, 18);
        stock.check(0, 2, slots);
        h.input(h.play("move_player_rot").f32(180).f32(90).u8(1).take());
        h.tick();
        h.input(h.play("player_action").varint(3).position({0, 0, 0}).i8(0).varint(40).take());
        h.tick();
        require(h.engine->player(player)->slots[36].empty(), "drop the complete selected stack");
        for (int n = 0; n < 60; ++n) h.tick();
        const int take = h.packet("take_item_entity");
        require(h.selected({take}) == std::vector<Bytes>{h.wire.take_item_entity(2, 1, 3)}, "one pickup of the whole drop");
        slots[36] = stock.capped(1);
        slots[38] = slots[45] = stock.capped(3);
        stock.click(0, 18);
        stock.check(0, 6, slots);
    }
}
} // namespace
} // namespace circuit::test::avatar

// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {
// Protocol 772 length-prefixes the creative input. Neither version prefixes the output.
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
        w.varint(h.item(stack.item)).varint(static_cast<int>(stack.components.added().size()) + (stack.damage > 0))
            .varint(static_cast<int>(stack.components.removed().size()));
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
        for (auto type : stack.components.removed()) w.varint(type);
    }

    void predict(protocol::Writer& w, const ItemStack& stack) const {
        if (h.bundle.protocol == 769) return encode(w, stack, false);
        w.boolean(!stack.empty());
        if (stack.empty()) return;
        w.varint(h.item(stack.item)).varint(stack.count)
            .varint(static_cast<int>(stack.components.added().size()) + (stack.damage > 0));
        // Deliberately unverified hashes. Even a zero must cost only this stack.
        if (stack.damage) w.varint(3).i32(0);
        for (const auto& component : stack.components.added()) w.varint(component.type).i32(-1);
        const auto removed = stack.components.removed();
        w.varint(static_cast<int>(removed.size()));
        for (auto it = removed.rbegin(); it != removed.rend(); ++it) w.varint(*it);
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

CIRCUIT_TEST("component transfer compares predictions independently in the inventory and a chest") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int window : {0, 1}) {
        Host h(version, portal_rules, nullptr, 1, true);
        Stock stock{h};
        h.join();
        h.tick();
        const auto& codec = h.wire.components();
        const auto attributes = codec.type_id("attribute_modifiers").value();
        const auto tool = codec.type_id("tool").value();
        const ItemStack stripped{items::iron_pickaxe, 1, 0, ComponentPatch::make(codec.protocol(), {}, {attributes, tool}, {})};
        stock.give(9, stripped);
        stock.give(10, stock.worn);
        h.command("gamemode survival");
        h.tick({place({1, 0, 2}, blocks::chest())});
        if (window) {
            h.input(h.play("use_item_on").varint(0).position({1, 0, 2}).varint(1).f32(.5f).f32(1).f32(.5f)
                        .boolean(false).boolean(false).varint(1).take());
            h.tick();
        }
        const int first = window ? 27 : 9;
        const int dest = window ? 0 : 11;
        const auto updates = std::vector{h.packet("container_set_slot"), h.packet("container_set_content"),
                                         h.packet("set_cursor_item"), h.packet("set_player_inventory")};
        h.selected({});
        int state = 1;
        const auto click = [&](int slot, const ItemStack& there, const ItemStack& carried) {
            auto w = h.play("container_click");
            w.varint(window).varint(state).i16(slot).i8(0).varint(0).varint(1).i16(slot);
            stock.predict(w, there);
            stock.predict(w, carried);
            h.input(w.take());
            h.tick();
            return h.selected(updates);
        };
        const server::WireStack bare{h.item(stripped.item), 1, 0, stripped.components};
        const server::WireStack worn{h.item(stock.worn.item), 1, 7, stock.worn.components};
        require(click(first, {}, stripped).empty() && h.engine->player(player)->cursor == stripped,
                "a carried tool with both removals needs no correction");
        require(click(dest, stripped, {}).empty(), "the same removal set in another order matches in a slot");
        auto missing = stripped;
        missing.components = ComponentPatch::make(codec.protocol(), {}, {tool}, {});
        require(click(dest, {}, missing) == std::vector<Bytes>{h.wire.cursor_item(bare)}, "restore the missing removal");
        require(click(first, missing, {}) == std::vector<Bytes>{h.wire.container_slot(window, 2, first, bare)},
                "correct only the slot and advance the state once");
        ++state;
        const bool hashed = codec.protocol() == 772;
        require(click(first + 1, {}, stock.worn) == (hashed ? std::vector<Bytes>{h.wire.cursor_item(worn)} : std::vector<Bytes>{}),
                "compare legacy wear and name, correct unknown hashes immediately");
        require(click(first, stock.worn, stripped) ==
                    (hashed ? std::vector<Bytes>{h.wire.container_slot(window, 3, first, worn)} : std::vector<Bytes>{}),
                "the following cursor remains readable after added components");
        state += hashed;
        auto wrong = stock.worn;
        ++wrong.damage;
        require(click(first, stripped, wrong) == std::vector<Bytes>{h.wire.cursor_item(worn)}, "correct the wear alone");
        h.tick();
        require(h.selected(updates).empty(), "no later echo");
    }
}

CIRCUIT_TEST("component transfer separates unknown predictions from unreadable click boundaries") {
    const server::Wire wire(772);
    const auto packet = wire.serverbound(protocol::State::play, "container_click");
    const auto read = [&](const protocol::Writer& w) {
        protocol::Reader r(w.bytes());
        const auto result = wire.parse_play(packet, r).value().value();
        return std::get<server::intent::ContainerClick>(result);
    };
    const auto header = [] {
        return protocol::Writer{}.varint(0).varint(1).i16(9).i8(0).varint(0).varint(1).i16(9)
            .boolean(true).varint(1).varint(3);
    };
    for (int type = 0; type < static_cast<int>(wire.components().type_count()); ++type) {
        const auto click = read(header().varint(1).varint(type).i32(1234).varint(0)
                                .boolean(true).varint(1).varint(3).varint(0).varint(1).varint(type));
        require(!click.unknown && !click.changed.at(0).second && click.carried &&
                std::ranges::equal(click.carried->components.removed(), std::array{type}),
                wire.components().type_name(type));
    }
    for (auto id : {-1, 96, 65537, 1}) {
        const auto click = read(header().varint(0).varint(2).varint(1).varint(id).boolean(false));
        require(!click.unknown && !click.changed.at(0).second && click.carried == server::WireStack{},
                "out-of-range or duplicate removals cannot match");
    }
    require(read(header().varint(1).varint(3).i16(0)).unknown && read(header().varint(0).varint(1)).unknown,
            "truncated hash or removal loses the packet boundary");

    // An effective damage above UINT16_MAX cannot be projected. The legacy
    // reader still knows where the next stack begins.
    const server::Wire legacy(769);
    const auto tool = protocol::ContentTables::for_protocol(769)->item_id("iron_pickaxe").value();
    protocol::Writer w;
    w.varint(0).varint(1).i16(9).i8(0).varint(0).varint(1).i16(9)
        .varint(1).varint(tool).varint(2).varint(0).varint(2).varint(70000).varint(3).varint(65536)
        .varint(1).varint(tool).varint(1).varint(0).varint(3).varint(7);
    protocol::Reader r(w.bytes());
    const auto parsed = legacy.parse_play(legacy.serverbound(protocol::State::play, "container_click"), r).value().value();
    const auto& click = std::get<server::intent::ContainerClick>(parsed);
    require(!r.remaining() && !click.unknown && !click.changed.at(0).second && click.carried == server::WireStack{tool, 1, 7},
            "a complete but unrepresentable legacy prediction costs only its slot");
}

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

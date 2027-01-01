// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"

namespace circuit::test::avatar {
namespace {
constexpr BlockPos chest{1, 0, 2};

std::vector<Bytes> inventory_frames(Host& h) {
    return h.selected({h.packet("container_set_slot"), h.packet("container_set_content"), h.packet("container_close"),
                       h.packet("set_player_inventory"), h.packet("set_cursor_item")});
}

void click(Host& h, int window, int state, int slot, int button = 0, int mode = 0) {
    h.input(h.play("container_click").varint(window).varint(state).i16(static_cast<std::int16_t>(slot))
                .i8(static_cast<std::int8_t>(button)).varint(mode).varint(0).u8(0).take());
}

void close_menu(Host& h, int window = 1) {
    h.input(h.play("container_close").varint(window).take());
}

void open_chest(Host& h) {
    h.join();
    h.tick();
    h.give(36, items::stone, 12);
    h.tick({place(chest, blocks::chest()), insert(chest, 8, items::stone, 9), insert(chest, 2, items::redstone, 64)});
    h.command("gamemode survival");
    h.tick();
    h.selected({});
    h.input(h.play("use_item_on").varint(0).position({chest.x, chest.y, chest.z}).varint(1).f32(.5f).f32(1).f32(.5f)
                .boolean(false).boolean(false).varint(1).take());
    h.tick();
    std::vector<server::WireStack> slots(63);
    slots[2] = {h.item(items::redstone), 64};
    slots[8] = {h.item(items::stone), 9};
    slots[54] = {h.item(items::stone), 12};
    require(inventory_frames(h) == std::vector<Bytes>{h.wire.container_content(1, 1, slots, {})}, "stocked chest");
}

void carry(Host& h, int state = 1) {
    click(h, 1, state, 8);
    h.tick();
    require(inventory_frames(h) == std::vector<Bytes>{h.wire.container_slot(1, state + 1, 8, {}),
                                                     h.wire.cursor_item({h.item(items::stone), 9})},
            "take the nine stones onto the cursor");
}

CIRCUIT_TEST("returning to the player menu sends the insertion and slot changes without clearing the cursor twice") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        open_chest(h);
        click(h, 1, 1, 2, 40, 2);
        h.tick();
        require(inventory_frames(h) == std::vector<Bytes>{h.wire.container_slot(1, 2, 2, {})}, "off hand is hidden");
        carry(h, 2);
        close_menu(h, 2);
        h.tick();
        require(inventory_frames(h).empty() && h.engine->player(player)->cursor.count == 9,
                "a stale close leaves the chest and cursor alone");
        close_menu(h);
        h.tick();
        const server::WireStack stone{h.item(items::stone), 21};
        require(inventory_frames(h) == std::vector<Bytes>{h.wire.player_inventory(0, stone),
                                                         h.wire.container_slot(0, 2, 36, stone),
                                                         h.wire.container_slot(0, 3, 45, {h.item(items::redstone), 64})},
                "the return precedes the two menu deltas, with no extra cursor packet");
        require(h.engine->player(player)->cursor.empty() && h.engine->player(player)->slots[36].count == 21,
                "the server returned the stack exactly once");
        h.tick();
        require(inventory_frames(h).empty(), "no deferred correction");
        click(h, 0, 3, 36);
        h.tick();
        require(inventory_frames(h) == std::vector<Bytes>{h.wire.container_slot(0, 4, 36, {}), h.wire.cursor_item(stone)},
                "the next click uses the correct player state and cursor");
        close_menu(h, 0);
        h.tick();
        require(inventory_frames(h) == std::vector<Bytes>{h.wire.player_inventory(0, stone),
                                                         h.wire.container_slot(0, 5, 36, stone), h.wire.cursor_item({})},
                "closing the inventory itself retains its existing correction");
    }
}

CIRCUIT_TEST("a close prediction follows command order and cannot swallow a later cursor correction") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool next_click : {false, true}) {
            Host h(version, player_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
            open_chest(h);
            click(h, 1, 1, 8);
            close_menu(h);
            if (next_click) click(h, 0, 1, 36);
            h.sessions.process(h.network, h.out, *h.engine);
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            require(inventory_frames(h).empty() && h.engine->player(player)->slots[36].count == 12,
                    "no uncommitted return or prediction before advance");
            h.tick();
            const server::WireStack stone{h.item(items::stone), 21};
            std::vector<Bytes> expected{h.wire.player_inventory(0, stone),
                                        h.wire.container_slot(0, 2, 36, next_click ? server::WireStack{} : stone)};
            if (next_click) expected.push_back(h.wire.cursor_item(stone));
            require(inventory_frames(h) == expected, "one return packet, final slot and current cursor only");
            const auto inventory = h.engine->player(player).value();
            require(inventory.cursor.count == (next_click ? 21 : 0) && inventory.slots[36].count == (next_click ? 0 : 21),
                    "same-tick operations conserve all stones");
        }
    }
}

CIRCUIT_TEST("forced chest closure and historical projections retain explicit cursor correction") {
    enum class Control { forced, recorded, legacy };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto control : {Control::forced, Control::recorded, Control::legacy}) {
            const auto camera = control == Control::recorded ? view::ChunkProjection::first_generation
                                                             : view::ChunkProjection::current;
            Host h(version, control == Control::legacy ? identity_rules : player_rules, nullptr, 1, true, {}, false, 2,
                   false, engine_under_test(), std::numeric_limits<std::size_t>::max(), camera);
            open_chest(h);
            carry(h);
            if (control == Control::forced) {
                h.tick({place(chest, blocks::air())});
                require(inventory_frames(h) == std::vector<Bytes>{h.wire.close_screen(1)}, "server removed the window");
            } else close_menu(h);
            h.tick();
            const server::WireStack stone{h.item(items::stone), 21};
            constexpr int state = 2;
            require(inventory_frames(h) == std::vector<Bytes>{h.wire.player_inventory(0, stone),
                                                             h.wire.container_slot(0, state, 36, stone),
                                                             h.wire.cursor_item({})}, "retain the explicit clear");
        }
    }
}

CIRCUIT_TEST("chest close during movement returns the cursor only for the current window") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        open_chest(h);
        carry(h);
        h.move(.6);
        close_menu(h, 2);
        h.tick();
        require(h.engine->player(player)->cursor.count == 9, "stale close ignored");
        h.move(.7);
        close_menu(h);
        h.tick();
        const auto inv = h.engine->player(player);
        require(inv->cursor.empty() && inv->slots[36].count == 21, "return the cursor despite pending movement");
        click(h, 0, 2, 36);
        h.tick();
        require(h.engine->player(player)->cursor.count == 21, "personal inventory accepts the next click");
    }
}

CIRCUIT_TEST("closing the personal inventory during movement returns the grid and cursor once") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.tick({SetPlayerSlot{player, 36, {items::stone, 9}}});
        click(h, 0, 0, 36);
        click(h, 0, 0, 1, 1);
        h.tick();
        h.move(.6);
        close_menu(h, 1);
        h.tick();
        const auto before = h.engine->player(player);
        require(before->slots[1] == ItemStack{items::stone, 1} && before->cursor == ItemStack{items::stone, 8},
                "another window's close leaves both stacks alone");
        inventory_frames(h);
        h.move(.7);
        close_menu(h, 0);
        h.tick();
        const auto after = h.engine->player(player);
        require(after->slots[1].empty() && after->cursor.empty() && after->slots[36] == ItemStack{items::stone, 9},
                "the personal close returns both stacks to the hotbar");
        require(h.selected({h.packet("set_cursor_item")}) == std::vector<Bytes>{h.wire.cursor_item({})},
                "one explicit cursor correction");
        h.tick();
        require(inventory_frames(h).empty(), "no deferred return");
    }
}

CIRCUIT_TEST("a spectator can inspect a crafting table but cannot shift items into its grid") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 3, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.tick({place(chest, registry_block("crafting_table")), SetPlayerSlot{player, 36, {items::oak_log, 2}}});
        inventory_frames(h);
        h.input(h.play("use_item_on").varint(0).position({chest.x, chest.y, chest.z}).varint(1).f32(.5f).f32(1).f32(.5f)
                    .boolean(false).boolean(false).varint(1).take());
        h.tick();
        std::vector<server::WireStack> slots(46);
        slots[37] = {h.item(items::oak_log), 2};
        require(inventory_frames(h) == std::vector<Bytes>{h.wire.container_content(1, 1, slots, {})}, "table and hotbar");
        click(h, 1, 1, 37, 0, 1);
        h.tick();
        require(inventory_frames(h) == std::vector<Bytes>{h.wire.container_content(1, 2, slots, {})}, "unchanged contents");
        const auto inv = h.engine->player(player);
        require(inv->slots[36] == ItemStack{items::oak_log, 2} && inv->cursor.empty() && !inv->viewing &&
                std::ranges::all_of(inv->table, &ItemStack::empty), "the spectator moved nothing");
    }
}

CIRCUIT_TEST("forced chest closure publishes a simultaneous item pickup in the player menu") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        open_chest(h);
        h.tick({SpawnItem{{.5, .2, .5}, {}, {items::stone, 3}}});
        inventory_frames(h);
        h.tick({place(chest, blocks::air())});
        require(h.engine->player(player)->slots[36].count == 15, "the drop joined the hotbar stack");
        require(inventory_frames(h) == std::vector<Bytes>{h.wire.close_screen(1),
                    h.wire.container_slot(0, 2, 36, {h.item(items::stone), 15})}, "publish the pickup after closing");
    }
}

CIRCUIT_TEST("chest close reveals a helmet equipped by a dispenser") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        open_chest(h);
        constexpr BlockPos dispenser{-1, 0, 0};
        h.tick({place(dispenser, blocks::dispenser(Direction::east)), insert(dispenser, 0, items::iron_helmet, 1)});
        h.tick({place({-2, 0, 0}, blocks::redstone_block())});
        for (int i = 0; i < 4; ++i) h.tick();
        require(h.engine->player(player)->slots[5] == ItemStack{items::iron_helmet, 1}, "dispenser equipped the helmet");
        require(inventory_frames(h).empty(), "no armor slot in the chest");
        close_menu(h);
        h.tick();
        require(inventory_frames(h) == std::vector<Bytes>{h.wire.container_slot(0, 2, 5, {h.item(items::iron_helmet), 1})},
                "returning to the player menu reveals the helmet once");
    }
}
} // namespace
} // namespace circuit::test::avatar

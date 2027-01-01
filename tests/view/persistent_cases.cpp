// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
CIRCUIT_TEST("local commands restrict teleport targets, publication and admission across generations") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host off(version, player_rules);
        off.join();
        off.command("tp 39 0 0");
        off.command("gamemode creative");
        off.tick();
        require(off.sessions.find(off.id)->position == spawn && !off.sessions.find(off.id)->profile.game_mode,
                "local commands disabled by default");

        for (auto rules : {identity_rules, player_rules}) {
            Host h(version, rules, nullptr, 0, true);
            h.join();
            h.tick();
            const int position = h.packet("player_position");
            h.selected({});
            for (auto text : {"tp", "tp Alice", "tp 1x 2 3", "tp Bob 0 0 0", "tp 0 nan 0", "tp 2.5 3.0 -40000000",
                              "tp @a 0 0 0", "tp Alice 1 1 1 0 -inf", "gamemode creative Bob", "gamemode creative extra stuff"})
                h.command(text);
            h.tick();
            require(h.sessions.find(h.id)->position == spawn && !h.sessions.find(h.id)->profile.game_mode &&
                    h.selected({position}).empty(), "refuse malformed, nonfinite and other targets");
            h.command("tp 112 0 -8");
            h.move(2.5);
            h.tick();
            const Vec3 far{112.5, 0., -7.5};
            require(h.selected({position}) == std::vector<Bytes>{h.wire.player_position(2, far, 0, 0)}, "teleport and center integers");
            const auto state = h.engine->dump();
            require(state.tickets.size() == 2 && state.tickets[0].center == ChunkPos{7, -1} &&
                    state.tickets[1].center == state.tickets[0].center && state.overworld().presences.at(0).position == far,
                    "tickets and presence move together");
            h.confirm(1);
            h.move(3.5);
            h.tick();
            require(h.sessions.find(h.id)->awaiting_position && h.sessions.find(h.id)->position == far,
                    "old confirmation cannot unlock the camera");
            h.confirm(2);
            h.tick();
            require(!h.sessions.find(h.id)->awaiting_position, "current confirmation");
            h.command("tp Alice 0.5 0 0.5 -90 15");
            h.tick();
            h.tick();
            require(h.selected({position}) == std::vector<Bytes>{h.wire.player_position(3, spawn, -90, 15)},
                    "turn on another column");
            h.confirm(3);
            h.tick();
            require(!h.sessions.find(h.id)->awaiting_position && h.sessions.find(h.id)->position == spawn,
                    "second confirmation");
            if (rules == player_rules) {
                h.move(6.5);
                h.command("tp @s 1.5 0 1.5");
                h.command("gamemode creative");
                h.network.leave(h.id);
                h.join();
                h.tick();
                const auto a = h.engine->player(player)->avatar.value();
                const auto& p = *h.sessions.find(h.id);
                require(a.position == Vec3{1.5, 0., 1.5} && p.position == a.position && p.awaiting_position &&
                        a.game_mode == 1 && p.profile.game_mode == 1, "ordered handoff includes teleport and mode");
            }
        }
    }
}

CIRCUIT_TEST("local commands change modes and drive the own inventory crafting sequence on both protocols") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Host predicted(version, player_rules, nullptr, 1, true, data);
        predicted.join();
        predicted.tick();
        predicted.selected({});
        predicted.give(9, items::oak_log, 3);
        predicted.command("gamemode survival");
        predicted.tick();
        const std::vector<int> updates{predicted.packet("container_set_content"), predicted.packet("container_set_slot"),
                                       predicted.packet("set_cursor_item")};
        const auto log = [&](protocol::Writer& w, int n) {
            if (n == 0) {
                w.u8(0);
                return;
            }
            if (bundle.protocol == 769) w.varint(n).varint(predicted.item(items::oak_log));
            else w.boolean(true).varint(predicted.item(items::oak_log)).varint(n);
            w.varint(0).varint(0);
        };
        const auto place = [&](int state, int slot, int button, int count, int carried) {
            auto w = predicted.play("container_click");
            w.varint(0).varint(state).i16(slot).i8(button).varint(0).varint(1).i16(slot);
            log(w, count);
            log(w, carried);
            predicted.input(w.take());
            predicted.tick();
            return predicted.selected(updates);
        };
        require(place(1, 9, 0, 0, 3).empty(), "accepted creative slot and correct prediction produce no echoes");
        const server::WireStack planks{predicted.item(items::oak_planks), 4};
        require(place(1, 1, 1, 1, 2) == std::vector<Bytes>{predicted.wire.container_slot(0, 2, 0, planks)} &&
                place(2, 1, 0, 3, 0) == std::vector<Bytes>{predicted.wire.container_slot(0, 3, 0, planks)},
                "even an unchanged result advances its state number when the input changes");

        Host h(version, player_rules, nullptr, 0, true, data);
        h.join();
        h.tick();
        h.selected({});
        h.command("gamemode creative");
        h.give(9, items::oak_log, 3);
        h.give(10, items::honey_bottle, 2);
        h.give(11, items::iron_ingot, 2);
        h.command("gamemode survival");
        h.tick();
        const auto packets = h.selected({h.packet("game_event"), h.packet("player_abilities"),
                                         h.packet("container_set_slot"), h.packet("container_set_content")});
        h.give(12, items::diamond, 64);
        h.tick();
        require(h.selected({h.packet("container_set_content")}).size() == 1, "refused survival slot resends inventory");
        const auto inventory = [&] { return h.engine->player(player).value(); };
        require(inventory().slots[12].empty() && inventory().avatar->game_mode == 0, "slot changes follow mode in admission order");
        const auto creative = h.wire.player_abilities(0x0d, 0.05f, 0.1f);
        const auto survival = h.wire.player_abilities(0, 0.05f, 0.1f);
        require(packets == std::vector<Bytes>{creative, h.wire.game_event(3, 1), creative, survival,
                                             h.wire.game_event(3, 0), survival}, "abilities and mode in order");

        const auto click = [&](int slot, int button = 0, int mode = 0) {
            // A stale state still applies the operation but forces a full
            // update of the resulting slots and cursor.
            h.input(h.play("container_click").varint(0).varint(0).i16(slot).i8(button).varint(mode).varint(0).u8(0).take());
            h.tick();
            const auto inv = inventory();
            const auto wire_item = [&](const ItemStack& item) {
                return item.empty() ? server::WireStack{} : server::WireStack{h.item(item.item), item.count, item.damage, item.components};
            };
            std::vector<server::WireStack> slots;
            for (const auto& item : inv.slots) slots.push_back(wire_item(item));
            const auto frames = h.selected({h.packet("container_set_content")});
            require(frames.size() == 1, "stale state resends exactly one inventory");
            auto packet = protocol::open_packet(frames.front()).value();
            require(packet.fields.varint().value() == 0, "own inventory");
            const auto state = packet.fields.varint().value();
            require(state > 0 && frames[0] == h.wire.container_content(0, state, slots, wire_item(inv.cursor)),
                    "full correction contains the authoritative result and cursor");
        };
        click(9);
        click(1, 1);
        require(inventory().slots[0] == ItemStack{items::oak_planks, 4} && inventory().cursor == ItemStack{items::oak_log, 2}, "split log");
        click(1);
        click(0);
        require(inventory().cursor == ItemStack{items::oak_planks, 4} && inventory().slots[1].count == 2, "take result");
        click(20);
        click(0, 0, 1);
        require(inventory().slots[20] == ItemStack{items::oak_planks, 12} && inventory().slots[1].empty() &&
                inventory().slots[0].empty(), "shift craft");
        click(11);
        click(1, 1);
        click(4, 1);
        require(inventory().slots[0] == ItemStack{items::shears, 1}, "diagonal shears");
        click(0, 2, 2);
        require(inventory().slots[38] == ItemStack{items::shears, 1} && inventory().slots[0].empty(), "hotbar swap");
        click(10);
        click(2);
        require(inventory().slots[0] == ItemStack{items::sugar, 3}, "honey");
        click(0, 0, 1);
        require(inventory().slots[2] == ItemStack{items::glass_bottle, 1} && inventory().slots[0].empty(), "remainder");
    }
}

CIRCUIT_TEST("item pickup shows the new slot before removing the collected entity") {
    std::string wrong_order;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1);
        h.join();
        h.tick();
        h.give(36, items::shears);
        h.tick({SpawnItem{{0.5, 0.2, 0.5}, {}, {items::vine, 1}}});
        h.selected({});
        h.tick();
        const auto packets = h.selected({h.packet("take_item_entity"), h.packet("container_set_slot"),
                                         h.packet("remove_entities"), h.packet("container_set_content")});
        const auto take = h.wire.take_item_entity(2, 1, 1);
        const auto slot = h.wire.container_slot(0, 2, 37, {h.item(items::vine), 1});
        const auto remove = h.wire.remove_entities({2});
        require(h.engine->player(player)->slots[37] == ItemStack{items::vine, 1} && !h.engine->entity(level, {1}),
                "one item transferred");
        require(packets.size() == 3 && packets.front() == take && std::ranges::count(packets, slot) == 1 &&
                std::ranges::count(packets, remove) == 1, "one inventory update and one removal for the same pickup");
        if (packets[1] != slot) wrong_order += std::string(" ") + version;
        h.sessions.publish(*h.engine, h.out);
        require(!h.out.pending(), "no repeated removal on a frozen publish");
    }
    require(wrong_order.empty(), "removal preceded the slot update on" + wrong_order);
}

CIRCUIT_TEST("item pickup retains the remainder or rejects a full survival inventory") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        std::vector<CommandBody> setup;
        for (std::uint8_t slot = 9; slot < offhand_slot; ++slot)
            setup.push_back(SetPlayerSlot{player, slot, {items::stone, static_cast<std::uint8_t>(slot == 36 ? 63 : 64)}});
        setup.push_back(SpawnItem{{0.5, 0.2, 0.5}, {}, {items::stone, 3}});
        h.tick(std::move(setup));
        h.selected({});
        const std::vector<int> types{h.packet("take_item_entity"), h.packet("set_entity_data"), h.packet("remove_entities"),
                                     h.packet("container_set_slot"), h.packet("container_set_content")};
        h.tick();
        const auto packets = h.selected(types);
        const auto stone = h.item(items::stone);
        require(packets.size() == 3 && protocol::open_packet(packets[0])->id == h.packet("take_item_entity") &&
                packets[1] == h.wire.item_metadata(2, {stone, 2}) && packets[2] == h.wire.container_slot(0, 38, 36, {stone, 64}),
                "the partial stack remains visible");
        h.tick();
        require(h.selected(types).empty() && h.engine->entity(level, {1})->item().stack.count == 2,
                "rejected pickup sends no second animation or removal");
    }
}

CIRCUIT_TEST("item pickup keeps the existing container and predicted slot correction paths") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool window : {false, true}) {
            Host h(version, player_rules, nullptr, 1);
            h.join();
            h.tick();
            if (window) {
                h.tick({place({1, 0, 2}, blocks::chest())});
                h.input(h.play("use_item_on").varint(0).position({1, 0, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                            .boolean(false).boolean(false).varint(1).take());
            }
            h.tick({SpawnItem{{0.5, 0.2, 0.5}, {}, {items::stone, 1}}});
            require(h.selected({h.packet("open_screen")}).size() == static_cast<unsigned>(window), "expected window");
            if (!window) h.give(36, items::stone, 2);
            h.tick();
            const auto packets = h.selected({h.packet("take_item_entity"), h.packet("remove_entities"),
                                             h.packet("container_set_slot"), h.packet("container_set_content")});
            const auto stone = h.item(items::stone);
            const auto update = window ? h.wire.container_slot(1, 2, 54, {stone, 1}) : h.wire.container_slot(0, 2, 36, {stone, 3});
            require(packets == std::vector<Bytes>{h.wire.take_item_entity(2, 1, 1), h.wire.remove_entities({2}), update},
                    window ? "one chest hotbar update" : "one correction for the predicted creative stack");
        }
    }
}

CIRCUIT_TEST("workstation costs publish the new level after the menu even when total points stay unchanged") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        for (bool anvil : {false, true}) {
            Host h(version, player_rules, nullptr, 0, true, data);
            h.join();
            h.tick();
            const int xp = h.packet("set_experience");
            const auto cost = [&] {
                return anvil ? h.engine->player(player)->anvil_cost : h.engine->player(player)->enchant_costs[2];
            };
            const auto shift = [&](int slot) {
                h.input(h.play("container_click").varint(1).varint(0).i16(slot).i8(0).varint(1).varint(0).u8(0).take());
                h.tick();
            };
            const auto take = [&] {
                if (anvil) shift(2);
                else {
                    h.input(h.play("container_button_click").varint(1).varint(2).take());
                    h.tick();
                }
            };
            const BlockPos at{1, 0, 2};
            const ItemStack tool = anvil ? ItemStack{items::iron_pickaxe, 1, 200} : ItemStack{items::diamond_sword, 1};
            const ItemStack material{anvil ? items::iron_ingot : items::lapis_lazuli, 3};
            h.tick({place({1, -1, 2}, blocks::stone()), place(at, registry_block(anvil ? "anvil" : "enchanting_table")),
                    SetPlayerSlot{player, 36, tool}, SetPlayerSlot{player, 37, material}});
            h.input(h.play("use_item_on").varint(0).position({at.x, at.y, at.z}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                        .boolean(false).boolean(false).varint(1).take());
            h.tick();
            require(h.selected({h.packet("open_screen")}).size() == 1, "workstation opened");
            shift(anvil ? 30 : 29);
            shift(anvil ? 31 : 30);
            require(cost() >= 3, "third offer or three ingots");
            take();
            require(cost() >= 3 && h.selected({xp}).empty(), "refused with no levels");
            h.command("xp set Alice 30 levels");
            h.command("xp add Alice 28 points");
            h.tick();
            require(h.selected({xp}) == std::vector<Bytes>{h.wire.set_experience(0.25f, 30, 28)}, "starting balance");
            take();
            const auto result = h.engine->player(player).value();
            require(result.xp_level == 27 && result.xp_total == 28 && result.xp_progress == 0.25f && cost() == 0,
                    "three levels spent without changing progress or total");
            const auto frames = h.selected({h.packet("container_set_slot"), h.packet("container_set_data"),
                                            h.packet("container_set_content"), xp});
            const auto update = h.wire.set_experience(0.25f, 27, 28);
            require(frames.size() > 1 && frames.back() == update && std::ranges::count(frames, update) == 1,
                    anvil ? "publish anvil debit after the result" : "publish enchanting debit after the offers");
            take();
            h.tick();
            require(h.selected({xp}).empty(), "no debit for an empty result or a spent offer");
        }
    }
}

CIRCUIT_TEST("closing a chest publishes the final off hand once in the player menu") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const BlockPos at{1, 0, 2};
        h.give(9, items::redstone, 30);
        h.give(offhand_slot, items::stone, 5);
        h.tick({place(at, blocks::chest())});
        h.command("gamemode survival");
        h.tick();
        const auto types = std::vector{h.packet("container_set_slot"), h.packet("container_set_content"),
                                       h.packet("container_close"), h.packet("set_player_inventory")};
        h.selected({});
        const server::WireStack dust{h.item(items::redstone), 30};
        const server::WireStack stones{h.item(items::stone), 5};
        int window = 0, state = 0;
        const auto open = [&] {
            h.input(h.play("use_item_on").varint(0).position({at.x, at.y, at.z}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                        .boolean(false).boolean(false).varint(++window).take());
            h.tick();
            require(h.selected({h.packet("open_screen")}).size() == 1, "chest opened");
            state = 1;
        };
        const auto swap = [&](int index, const server::WireStack& expected) {
            h.input(h.play("container_click").varint(window).varint(state).i16(index).i8(40).varint(2)
                        .varint(0).u8(0).take());
            h.tick();
            require(h.selected(types) == std::vector<Bytes>{h.wire.container_slot(window, ++state, index, expected)},
                    "only the mirrored slot is visible through the chest");
        };
        const auto close = [&](std::vector<Bytes> expected) {
            h.input(h.play("container_close").varint(window).take());
            h.tick();
            require(h.selected(types) == expected, "one net off-hand change in player menu order");
            h.tick();
            require(h.selected(types).empty(), "off-hand change was acknowledged");
        };

        open();
        swap(27, stones);
        close({h.wire.container_slot(0, 2, offhand_slot, dust)});
        open();
        swap(27, dust);
        swap(27, stones);
        close({});
        open();
        swap(0, dust);
        close({h.wire.container_slot(0, 3, offhand_slot, {})});
        open();
        swap(0, {});
        h.tick({place(at, blocks::air())});
        require(h.selected(types) == std::vector<Bytes>{h.wire.close_screen(window)}, "server closes the removed chest");
        h.tick();
        require(h.selected(types) == std::vector<Bytes>{h.wire.container_slot(0, 4, offhand_slot, dust)},
                "the off hand appears on return to the player menu");
        h.tick();
        require(h.selected(types).empty() && h.engine->player(player)->slots[offhand_slot].count == 30,
                "no duplicate correction or second swap");
    }
}

CIRCUIT_TEST("taking a lectern book clears the page then returns its components to the player") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        const std::array<std::string, 3> pages{"one", "two", "three"};
        const ItemStack book{items::writable_book, 1, 0, codec->with_book_pages({}, pages, data->components).value()};
        const BlockPos at{1, 0, 2};
        for (const auto page : {0, 2}) {
            Host h(version, player_rules, nullptr, 0, false, data);
            h.join();
            h.tick();
            h.input(h.play("set_carried_item").i16(4).take());
            h.tick({place(at, blocks::lectern(Direction::north)), SetPlayerSlot{player, 36, {items::stone, 1}},
                    SetPlayerSlot{player, 37, {items::stone, 1}}, SetPlayerSlot{player, 38, {items::stone, 1}},
                    SetPlayerSlot{player, 39, {items::stone, 1}}, SetPlayerSlot{player, 40, book}});
            const std::vector types{h.packet("container_set_slot"), h.packet("container_set_data"),
                                    h.packet("container_close"), h.packet("container_set_content")};
            h.selected({});
            const auto use = [&](int sequence) {
                h.input(h.play("use_item_on").varint(0).position({at.x, at.y, at.z}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                            .boolean(false).boolean(false).varint(sequence).take());
                h.tick();
            };
            use(1);
            require(h.engine->player(player)->slots[40].empty(), "the book was placed");
            const auto sent = h.selected({h.packet("container_set_slot")});
            require(sent.size() == 1, "one change to the hand");
            auto reader = protocol::open_packet(sent[0])->fields;
            require(reader.varint() == 0, "player window");
            const int state = reader.varint().value();
            require(reader.i16() == 40, "changed hotbar slot");
            use(2);
            require(h.selected({h.packet("open_screen")}).size() == 1, "a book opens its lectern");
            const auto button = [&](int n) {
                h.input(h.play("container_button_click").varint(1).varint(n).take());
                h.tick();
            };
            if (page) {
                button(100 + page);
                require(h.selected(types) == std::vector<Bytes>{h.wire.container_data(1, 0, page)}, "page changed");
            }
            button(3);
            std::vector<Bytes> cleared{h.wire.container_slot(1, 2, 0, {})};
            if (page) cleared.push_back(h.wire.container_data(1, 0, 0));
            require(h.selected(types) == cleared && h.engine->player(player)->slots[40] == book,
                    "the lectern empties before its menu closes");
            h.tick();
            require(h.selected(types) == std::vector<Bytes>{h.wire.close_screen(1)}, "server closes the empty lectern");
            h.tick();
            const server::WireStack stack{h.item(book.item), 1, 0, book.components};
            require(h.selected(types) == std::vector<Bytes>{h.wire.container_slot(0, (state + 1) & 32767, 40, stack)},
                    "the book returns exactly once with all pages");
            h.tick();
            require(h.selected(types).empty(), "no repeat after menu zero was updated");
        }
    }
}

CIRCUIT_TEST("persistent view snapshots the complete transient stack at birth and return") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host first(version, identity_rules);
        const auto named_stone = named(items::stone, 3, "Temp", 0, first.bundle.protocol);
        const SpawnItem item{{4.5, 2., 4.5}, {}, named_stone};
        const auto uuid = entity::birth_identity(ns, {1}, [](auto) { return false; })->uuid;
        const auto check = [&](Host& host, EntityId id) {
            const auto appeared = host.engine->appearance(level, id);
            require(appeared.has_value(), id.value == 1 ? "transient appearance" : "return appearance");
            require(appeared->uuid == uuid, id.value == 1 ? "born UUID" : "returned UUID");
            require(appeared->item().stack == named_stone, id.value == 1 ? "born stack" : "returned stack");
            require(!host.engine->entity(level, id), id.value == 1 ? "transient removed" : "merge on return");
            const auto packets = host.selected({host.packet("add_entity"), host.packet("set_entity_data"), host.packet("remove_entities")});
            const auto* tables = protocol::ContentTables::for_protocol(host.bundle.protocol);
            require(packets.size() >= 3 &&
                    packets[0] == host.wire.spawn_entity(2, {uuid.high, uuid.low}, tables->entity_type("minecraft:item").value(),
                                                          appeared->position, 0, 0, 0, 0, appeared->velocity) &&
                    packets[1] == host.wire.item_metadata(2, {tables->item_id("minecraft:stone").value(), 3, 0, named_stone.components}) &&
                    packets[2] == host.wire.remove_entities({2}), "ordered spawn metadata and removal");
        };
        first.join();
        first.tick();
        first.tick({item, RemoveEntity{{1}}});
        check(first, {1});

        Host saved(version, identity_rules);
        // The returning column is suspended. A larger stack next door
        // crosses a block boundary on its second tick and absorbs the
        // returned item before the latter has taken its own first tick.
        saved.tick({ticket(1, {}, 1), ticket(10, {3, 0}, 0)});
        saved.tick({SpawnItem{{15.9, 1., 0.5}, {}, named_stone}});
        saved.tick({RemoveTicket{1}});
        auto larger = named_stone;
        larger.count = 5;
        saved.tick({ticket(2, {}, 1), SpawnItem{{16.1, 1.08, 0.5}, {}, larger}});
        const auto state = saved.engine->dump();
        const auto& entities = state.overworld().entities;
        require(entities.size() == 2 && entities[0].returns == state.time + 1 && entities[1].tick_count == 1,
                "pending return beside an active stack");
        Host returning(version, identity_rules, &state);
        returning.join();
        returning.tick();
        check(returning, {3});
        require(returning.engine->entity(level, {2})->item().stack.count == 8, "merged into the active neighbour");
    }
}

CIRCUIT_TEST("bucket use pairs across one inbox cutoff only for the same uninterrupted hand") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {identity_rules, player_rules}) {
        Host h(version, rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.give(36, items::water_bucket);
        h.give(45, items::water_bucket);
        h.tick();
        h.command("gamemode survival");
        h.tick();
        int sequence{};
        const auto click = [&] {
            h.input(h.play("use_item_on").varint(0).position({0, -1, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                         .boolean(false).boolean(false).varint(++sequence).take());
            h.tick();
        };
        const auto use = [&](int hand, float pitch = 0) {
            h.input(h.play("use_item").varint(hand).varint(++sequence).f32(0).f32(pitch).take());
            h.tick();
        };
        click();
        h.tick();
        use(0);
        require(h.engine->block(level, {0, 0, 2}) == blocks::air(), "an old hit cannot pour water");
        click();
        use(1);
        require(h.engine->block(level, {0, 0, 2}) == blocks::air(), "the other hand cannot reuse the hit");
        click();
        h.input(h.play("set_carried_item").i16(1).take());
        h.input(h.play("set_carried_item").i16(0).take());
        use(0);
        require(h.engine->block(level, {0, 0, 2}) == blocks::air(), "intervening selection cancels the hit");
        click();
        h.move(0.5);
        use(0);
        require(h.engine->block(level, {0, 0, 2}) == blocks::air(), "turning away cancels the hit");
        click();
        h.input(h.play("move_player_pos").f64(0.5).f64(0).f64(0.5).u8(1).take());
        use(0, rules == player_rules ? 39 : 0);
        const auto inv = h.engine->player(player);
        require(h.engine->block(level, {0, 0, 2})->is(BlockType::water) &&
                inv->slots[36].item == items::bucket && inv->slots[45].item == items::water_bucket,
                "a paired use still pours when it arrives in the following tick");
    }
}

CIRCUIT_TEST("persistent view waits for the movement verdict before reach checks and confirms corrections by number") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1);
        h.join();
        h.tick();
        auto initial = h.selected({h.packet("player_position"), h.packet("set_health")});
        require(initial.size() == 2 && initial[0] == h.wire.player_position(1, spawn, 0, 0) &&
                initial[1] == h.wire.set_health(20, 20, 5), "initial status and position");
        h.move(8.5);
        const auto stone = protocol::ContentTables::for_protocol(h.bundle.protocol)->item_id("minecraft:stone").value();
        h.input(h.play("set_creative_mode_slot").i16(36).varint(1).varint(stone).varint(0).varint(0).take());
        h.input(h.play("use_item_on").varint(0).position({8, -1, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                     .boolean(false).boolean(false).varint(7).take());
        h.tick();
        const Vec3 accepted{8.5, 0., 0.5};
        require(h.sessions.find(h.id)->position == accepted && h.engine->player(player)->avatar->position == accepted &&
                h.engine->block(level, {8, 0, 2}) == blocks::air(), "unconfirmed origin cannot place in this batch");
        h.move(4.5);
        h.move(8.5);
        h.input(h.play("use_item_on").varint(0).position({8, -1, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                     .boolean(false).boolean(false).varint(8).take());
        h.tick();
        require(h.engine->block(level, {8, 0, 2}) == blocks::air(), "a second move cannot clear the admission barrier");
        h.move(20.5);
        h.tick();
        const auto correction = h.selected({h.packet("player_position")});
        require(correction == std::vector<Bytes>{h.wire.player_position(2, accepted, 90, 0)} &&
                h.sessions.find(h.id)->awaiting_position, "rejected move returns the committed position");
        h.confirm(1);
        h.move(9.5);
        h.tick();
        require(h.engine->player(player)->avatar->position == accepted, "old confirmation is stale");
        h.confirm(2);
        h.move(16.5);
        h.input(h.play("set_carried_item").i16(2).take());
        h.tick();
        h.tick();
        const auto avatar = h.engine->player(player)->avatar.value();
        require(avatar.position == Vec3{16.5, 0., 0.5} && avatar.held == 2 && avatar.game_mode == 1,
                "held-slot presence uses the committed destination");
        h.network.leave(h.id);
        h.tick();
        const auto saved = h.engine->dump();
        require(saved.overworld().presences.empty() && saved.tickets.empty(), "disconnected after save");
        Host again(version, player_rules, &saved);
        again.join();
        again.tick();
        const auto* p = again.sessions.find(again.id);
        require(p && p->profile.game_mode == 1 && p->held == 2 && p->position == avatar.position && p->yaw == 90,
                "login keeps saved mode, held slot, position and rotation");
        again.selected({again.packet("player_position")});
        again.tick({place({17, 0, 0}, blocks::stone())});
        again.move(17.5);
        again.tick();
        require(again.selected({again.packet("player_position")}) ==
                std::vector<Bytes>{again.wire.player_position(2, avatar.position, 90, 0)},
                "collision returns the saved camera to the player");
    }
}

CIRCUIT_TEST("persistent view keeps death through reconnect, allows spectators and rejects other dimensions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto refused = [&](const WorldDump& saved) {
            Host again(version, player_rules, &saved);
            const auto before = again.engine->player(player);
            again.join();
            again.sessions.process(again.network, again.out, *again.engine);
            again.out.flush();
            require(again.network.delivered(again.id).kicked && !again.sessions.size() && !again.queue.size() &&
                    again.sessions.next_ticket() == 1000 && again.engine->player(player) == before, "refuse without changes");
        };
        Host dead(version, player_rules);
        dead.join();
        dead.tick();
        require(dead.engine->player(player)->avatar->game_mode == 0, "survival default");
        dead.tick({PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}});
        require(dead.sessions.size() == 1 && !dead.network.delivered(dead.id).kicked &&
                dead.selected({dead.packet("player_combat_kill")}).size() == 1 &&
                dead.engine->dump().overworld().presences.empty(), "display death without an active body");
        dead.network.leave(dead.id);
        dead.tick();
        const auto saved = dead.engine->dump();
        require(dead.engine->player(player)->avatar->living.dead && saved.tickets.empty(), "death retained without tickets");
        Host again(version, player_rules, &saved);
        again.join();
        again.tick();
        require(again.selected({again.packet("player_combat_kill")}).size() == 1 &&
                again.engine->player(player)->avatar->living.dead, "death screen survives reconnect");
        again.input(again.play("client_command").varint(0).take());
        again.input(again.play("client_command").varint(0).take());
        again.tick();
        const auto reborn = again.engine->player(player)->avatar.value();
        require(again.selected({again.packet("respawn")}).size() == 1 && reborn.position == spawn &&
                reborn.living.health == 20 && !reborn.living.dead && again.sessions.find(again.id)->awaiting_position,
                "exactly one new body needs position acceptance");
        again.confirm(2);
        again.move(1.5);
        again.tick();
        require(again.engine->player(player)->avatar->position.x == 1.5, "new life accepts movement");
        for (bool spectator : {false, true}) {
            Host unsupported(version, player_rules);
            const auto dimension = spectator ? level : DimensionId::the_nether;
            unsupported.queue.admit(PlayerPresence{player, spawn, spectator}, dimension).value();
            unsupported.queue.admit(PlayerPresence{player, {}, false, false}, dimension).value();
            unsupported.tick();
            require(unsupported.engine->player(player)->avatar->dimension == dimension, "save a disconnected player");
            const auto state = unsupported.engine->dump();
            if (!spectator) refused(state);
            else {
                Host watching(version, player_rules, &state);
                watching.join();
                watching.tick();
                require(watching.sessions.size() == 1 && watching.sessions.find(watching.id)->profile.game_mode == 3 &&
                        watching.engine->dump().overworld().presences.at(0).spectator, "spectator returns as spectator");
            }
        }
    }
}

CIRCUIT_TEST("persistent view publishes the lit lamp before all four acknowledgements for a single creative batch") {
    for (auto camera : {view::ChunkProjection::first_generation, view::ChunkProjection::current})
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const bool recorded = camera == view::ChunkProjection::first_generation;
        Host h(version, player_rules, nullptr, 1, false, {}, false, 2, false,
               runtime::server_engine_factory(), std::numeric_limits<std::size_t>::max(), camera);
        h.join();
        h.tick();
        const std::vector<int> kinds{h.packet("block_update"), h.packet("block_changed_ack")};
        h.selected(kinds);
        const auto& tables = *protocol::ContentTables::for_protocol(h.bundle.protocol);
        const auto give = [&](int held, std::string_view name) {
            h.input(h.play("set_creative_mode_slot").i16(36 + held).varint(1).varint(tables.item_id(name).value())
                        .varint(0).varint(0).take());
            h.input(h.play("set_carried_item").i16(held).take());
        };
        const auto use = [&](int x, int y, int sequence) {
            h.input(h.play("use_item_on").varint(0).position({x, y, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                        .boolean(false).boolean(false).varint(sequence).take());
        };
        give(0, "minecraft:stone");
        h.tick();
        use(1, -1, 1);
        give(1, "minecraft:redstone_lamp");
        use(3, -1, 2);
        give(2, "minecraft:lever");
        use(2, -1, 3);
        use(2, 0, 4);
        h.tick();
        const auto packets = h.selected(kinds);
        const auto& mapping = *evidence::ContentMapping::for_game_version(h.bundle.schema.content_release);
        const server::BlockPalette palette(tables, mapping);
        const auto lever = blocks::lever(true, Direction::south, blocks::LeverFace::floor);
        require(h.engine->block(level, {2, 0, 2}) == lever && h.engine->block(level, {3, 0, 2}) == blocks::lamp(true),
                "lever and lamp powered");
        const std::vector<Bytes> updates{
            h.wire.block_update({1, 0, 2}, palette.wire(blocks::stone())),
            h.wire.block_update({2, 0, 2}, palette.wire(lever)),
            h.wire.block_update({3, 0, 2}, palette.wire(blocks::lamp(true)))};
        const auto unlit = blocks::lever(false, Direction::south, blocks::LeverFace::floor);
        const std::vector<Bytes> replies{
            h.wire.block_update({1, -1, 2}, palette.wire(blocks::stone())), updates[0],
            h.wire.block_update({3, -1, 2}, palette.wire(blocks::stone())),
            h.wire.block_update({3, 0, 2}, palette.wire(blocks::lamp(false))),
            h.wire.block_update({2, -1, 2}, palette.wire(blocks::stone())),
            h.wire.block_update({2, 0, 2}, palette.wire(unlit)), updates[1],
            h.wire.block_update({2, 1, 2}, palette.wire(blocks::air()))};
        require(packets.size() == (recorded ? 15u : 12u) && std::ranges::equal(std::span(packets).first(8), replies),
                "each click sees the committed state before later commands power the lamp");
        require(std::ranges::is_permutation(std::span(packets).subspan(8, 3), updates),
                "only final states in shared updates, including lit lamp");
        if (recorded) {
            for (int i = 0; i < 4; ++i)
                require(packets[11 + i] == h.wire.block_changed_ack(1 + i), "acknowledgements in click order");
        } else require(packets[11] == h.wire.block_changed_ack(4), "all four actions acknowledged after the lamp");
    }
}

CIRCUIT_TEST("persistent view keeps the last movement verdict and selected slot across a same-batch departure") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool accepted : {true, false}) for (bool reconnect : {false, true}) {
            Host h(version, player_rules, nullptr, 1);
            h.join();
            h.tick();
            const auto old = h.id;
            h.move(accepted ? 8.5 : 20.5);
            h.input(h.play("set_carried_item").i16(2).take());
            h.network.leave(old);
            if (reconnect) {
                h.join();
                require(h.id.slot == old.slot && h.id.generation > old.generation, "same slot, new generation");
                h.move(3.5); // The provisional confirmation must not permit movement.
            }
            h.tick();
            const auto avatar = h.engine->player(player)->avatar.value();
            const Vec3 expected = accepted ? Vec3{8.5, 0., 0.5} : spawn;
            const auto yaw = accepted ? 90.0f : 0.0f;
            require(avatar.position == expected && avatar.held == 2 && avatar.yaw == yaw,
                    "departure keeps the simulation verdict and later slot");
            const auto state = h.engine->dump();
            if (!reconnect) {
                require(state.overworld().presences.empty() && state.tickets.empty(), "no residual presence or tickets");
                Host later(version, player_rules, &state);
                later.join();
                later.tick();
                const auto* p = later.sessions.find(later.id);
                require(p && p->position == expected && p->held == 2 && p->yaw == yaw, "subsequent login restores final state");
                continue;
            }
            const auto* p = h.sessions.find(h.id);
            require(p && !h.sessions.find(old) && p->position == expected && p->held == 2 && p->yaw == yaw &&
                    p->awaiting_position && state.overworld().presences.size() == 1 && state.tickets.size() == 2,
                    "replacement sees only the resolved avatar");
            const auto packets = h.selected({h.packet("player_position"), h.packet("set_held_slot")});
            require(packets == std::vector<Bytes>{h.wire.set_held_slot(2), h.wire.player_position(1, spawn, 0, 0),
                                                  h.wire.player_position(2, expected, yaw, 0)}, "authoritative second teleport");
            const int at = static_cast<int>(expected.x);
            const auto stone = protocol::ContentTables::for_protocol(h.bundle.protocol)->item_id("minecraft:stone").value();
            h.input(h.play("set_creative_mode_slot").i16(38).varint(1).varint(stone).varint(0).varint(0).take());
            const auto place = [&](int sequence) {
                h.input(h.play("use_item_on").varint(0).position({at, -1, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                             .boolean(false).boolean(false).varint(sequence).take());
            };
            h.confirm(1);
            place(11);
            h.tick();
            require(h.engine->block(level, {at, 0, 2}) == blocks::air(), "late first confirmation cannot enable placement");
            h.confirm(2);
            place(12);
            h.tick();
            require(h.engine->block(level, {at, 0, 2}) == blocks::stone(), "placement after the position correction");
        }
    }
}

CIRCUIT_TEST("persistent view preserves interleaved peer admissions when a login replaces a moving player") {
    constexpr PlayerKey bob{2, 6};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{bob.hi, bob.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        const auto old = h.id;
        h.move(8.5);
        h.network.receive(peer->id(), h.play("set_carried_item").i16(2).take());
        h.join(); // A duplicate UUID before the previous socket has left.
        h.network.receive(peer->id(), h.play("set_carried_item").i16(4).take());
        h.input(h.play("set_carried_item").i16(5).take());
        h.sessions.process(h.network, h.out, *h.engine);
        h.sessions.prepare_tick(*h.engine);
        const auto commands = h.queue.drain();
        std::vector<PlayerResume> order;
        for (const auto& command : commands)
            if (const auto* slot = contracts::get_if<PlayerResume>(&command.body)) order.push_back(*slot);
        require(contracts::holds_alternative<PlayerMove>(commands.at(0).body) &&
                order == std::vector<PlayerResume>{{bob, 2}, {player, 0}, {bob, 4}, {player, 5}},
                "restore and slot commands retain global order");
        h.engine->advance(commands);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto a = h.engine->player(player)->avatar.value();
        require(h.network.delivered(old).kicked && a.position == Vec3{8.5, 0, 0.5} && a.yaw == 90 &&
                a.held == 5 && h.engine->player(bob)->avatar->held == 4, "only the replaced generation leaves");
    }
}

namespace {
struct OfflineEntry {
    const server::PlayerListEntry& profile;
    bool hat{true};
};

// Encode the two observed wire layouts independently of the production codec.
Bytes initial_list(const Host& h, std::initializer_list<OfflineEntry> entries) {
    protocol::Writer writer;
    writer.varint(h.bundle.protocol == 769 ? 0x40 : 0x3f).u8(0xff).varint(static_cast<int>(entries.size()));
    for (const auto& [profile, hat] : entries) {
        writer.uuid(profile.uuid).string(profile.name, 16).varint(0).boolean(false);
        writer.varint(profile.game_mode).boolean(true).varint(0).boolean(false).varint(0).boolean(hat);
    }
    return writer.take();
}

Bytes hat_update(const Host& h, protocol::Uuid id, bool visible) {
    return protocol::Writer{}.varint(h.bundle.protocol == 769 ? 0x40 : 0x3f)
        .u8(0x80).varint(1).uuid(id).boolean(visible).take();
}

Bytes appearance(const Host& h, std::uint8_t skin, bool consent) {
    return h.play("client_information").string("en_us").i8(2).varint(0).boolean(true)
        .u8(skin).varint(1).boolean(false).boolean(consent).varint(0).take();
}
} // namespace

CIRCUIT_TEST("login projects existing profiles and the returning camera with the periodic clock at a frozen tick") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool original : {false, true}) {
            // The second peer has a saved body outside the world spawn column.
            constexpr Vec3 away{-17.5, 0, 32.5};
            WorldDump state{};
            state.next_entity_id = 1;
            state.entity_namespace = ns;
            state.time = 19;
            state.day_time = 6127;
            auto& saved = state.players.emplace_back();
            saved.player = player;
            auto& avatar = saved.avatar.emplace();
            avatar.position = away;
            avatar.yaw = -91;
            avatar.pitch = 22;
            avatar.game_mode = 1;
            saved.slots[hotbar_first] = {items::stone, 3};
            Host h(version, player_rules, &state, 1);
            view::Sessions::Config config{2, 2, 1, 64, 1000, start, 1};
            if (original) config.chunk_projection = view::ChunkProjection::first_generation;
            view::Sessions sessions(h.bundle, config, h.queue);
            sessions.restore(state);
            const server::PlayerListEntry bob{{2, 6}, "Bob", {}, 1}, alice{{player.hi, player.lo}, "Alice", {}, 1};
            const auto admit = [&](const server::PlayerListEntry& profile) {
                auto peer = h.network.connect(h.bundle.protocol);
                h.network.admit({peer, {profile.uuid.text(), profile.name, false, {}}, "en_us", 2, 127, 1});
                return peer->id();
            };
            const auto run = [&] { sessions.process(h.network, h.out, *h.engine); };
            const auto other = admit(bob);
            h.id = admit(alice);
            run();
            require(h.network.delivered(h.id).frames.size() == 1 && h.out.pending(),
                    "only the second login crosses the identity flush before initial packets");
            h.out.flush();
            const auto selected = std::vector{h.packet("player_position"), h.packet("set_time"),
                                              h.packet("set_default_spawn_position"), h.packet("game_event"),
                                              h.packet("player_info_update"), h.packet("set_chunk_cache_center"),
                                              h.packet("container_set_content")};
            const auto shared = h.wire.spawn_position({0, 0, 0}, 0);
            const auto clock = h.wire.set_time(19, 6127, true);
            const auto waiting = h.wire.game_event(13, 0);
            const auto empty = initial_list(h, {});
            const auto roster = original ? h.wire.player_info_add({bob}) : initial_list(h, {{bob}});
            const auto newcomer = original ? h.wire.player_info_add({alice}) : initial_list(h, {{alice}});
            const auto first = h.wire.player_position(1, spawn, 0, 0);
            const auto second = h.wire.player_position(1, away, -91, 22);
            const auto center = h.wire.chunk_center(0, 0);
            const auto shifted = h.wire.chunk_center(-2, 2);
            std::vector<server::WireStack> slots(player_slots);
            const auto blank = h.wire.container_content(0, 1, slots, {});
            slots[hotbar_first] = {h.item(items::stone), 3};
            const auto filled = h.wire.container_content(0, 1, slots, {});
            std::size_t read = 0;
            // At tick 19 the periodic clock update also follows both headers.
            const auto old = original ?
                std::vector<Bytes>{shared, clock, roster, blank, waiting, center, first, newcomer, clock} :
                std::vector<Bytes>{first, empty, roster, clock, shared, waiting, center, blank, newcomer, clock};
            const auto joined = original ?
                std::vector<Bytes>{shared, clock, h.wire.player_info_add({bob, alice}), filled, waiting, shifted, second, clock} :
                std::vector<Bytes>{second, roster, newcomer, clock, shared, waiting, shifted, filled, clock};
            require(h.selected(other, read, selected) == old, "established peer gets only the newcomer");
            require(h.selected(selected) == joined, "world spawn, restored view, inventory and profiles");
            h.confirm(2);
            h.move(0.5);
            run();
            require(sessions.find(h.id)->awaiting_position && sessions.find(h.id)->position == away,
                    "a later number cannot acknowledge the initial position");
            h.confirm(1);
            run();
            h.out.flush();
            require(!sessions.find(h.id)->awaiting_position && sessions.find(other)->awaiting_position &&
                    h.selected(selected).empty() && h.selected(other, read, selected).empty(),
                    "only the intended peer is unlocked and a paused loop does not resend the header");
        }
    }
}

CIRCUIT_TEST("play lists follow admission order across slot reuse without sampling hidden status") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool hidden : {false, true}) {
            Host h(version, player_rules);
            view::Sessions::Config config{3, 2, 1, 64, 1000, start, 1};
            config.hide_online_players = hidden;
            view::Sessions sessions(h.bundle, config, h.queue);
            sessions.restore(h.engine->dump());
            const server::PlayerListEntry alice{{1, 5}, "Alice", {}, 1}, bob{{2, 6}, "Bob", {}, 1},
                                          cara{{3, 7}, "Cara", {}, 1}, dan{{4, 8}, "Dan", {}, 1};
            const auto admit = [&](const auto& peer, const server::PlayerListEntry& profile) {
                h.network.admit({peer, {profile.uuid.text(), profile.name, false, {}}, "en_us", 2, 127, 1, true});
            };
            const auto tick = [&] {
                sessions.process(h.network, h.out, *h.engine);
                sessions.prepare_tick(*h.engine);
                h.engine->advance(h.queue.drain());
                sessions.publish(*h.engine, h.out);
                h.out.flush();
            };
            std::mt19937 random{8791};
            const auto status = [&] {
                const auto before = random;
                const auto listing = sessions.refresh_listing(random);
                require(listing && listing->online == 3, "every replacement invalidates the cached population");
                if (hidden)
                    require(listing->sample.empty() && random == before, "no status profiles or random draws");
                else
                    require(listing->sample.size() == 3 && random != before, "ordinary listing selects a sample");
            };
            const auto types = std::vector{h.packet("player_info_update"), h.packet("player_info_remove")};
            const auto a = h.network.connect(h.bundle.protocol);
            const auto b = h.network.connect(h.bundle.protocol);
            const auto c = h.network.connect(h.bundle.protocol);
            admit(b, bob);
            admit(a, alice);
            admit(c, cara);
            tick();
            status();
            std::size_t read = 0;
            require(h.selected(c->id(), read, types) ==
                        std::vector<Bytes>{initial_list(h, {{bob}, {alice}}), initial_list(h, {{cara}})},
                    "play admission can differ from connection order");
            const auto old_ticket = sessions.find(b->id())->ticket;
            h.network.leave(b->id());
            const auto returning = h.network.connect(h.bundle.protocol);
            require(returning->id().slot == b->id().slot && returning->id() != b->id(), "new connection generation");
            admit(returning, bob);
            tick();
            status();
            require(sessions.find(returning->id())->ticket > old_ticket && !sessions.find(b->id()),
                    "the returning profile occupies only its new position");
            require(h.selected(c->id(), read, types) ==
                        std::vector<Bytes>{h.wire.player_info_remove({bob.uuid}), initial_list(h, {{bob}})},
                    "a continuing peer receives the removal and exactly one re-addition");
            std::size_t rejoined = 0;
            require(h.selected(returning->id(), rejoined, types) ==
                        std::vector<Bytes>{initial_list(h, {{alice}, {cara}}), initial_list(h, {{bob}})},
                    "the returning player is absent from its previous roster");
            h.network.leave(a->id());
            const auto last = h.network.connect(h.bundle.protocol);
            admit(last, dan);
            tick();
            status();
            std::size_t latest = 0;
            require(h.selected(last->id(), latest, types) ==
                        std::vector<Bytes>{initial_list(h, {{cara}, {bob}}), initial_list(h, {{dan}})},
                    "a late join sees remaining peers in their most recent order of admission");
        }
    }
}

CIRCUIT_TEST("offline profiles keep the hat independent of listing consent and game mode") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 0, true, {}, false, 3);
        const server::PlayerListEntry alice{{1, 5}, "Alice", {}}, bob{{2, 6}, "Bob", {}}, cara{{3, 7}, "Cara", {}};
        const auto join = [&](const auto& entry, std::uint8_t skin, bool consent) {
            auto peer = h.network.connect(h.bundle.protocol);
            h.network.admit({peer, {entry.uuid.text(), entry.name, false, {}}, "en_us", 2, skin, 1, consent});
            h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
            return peer->id();
        };
        const auto types = std::vector{h.packet("player_info_update"), h.packet("player_info_remove")};
        h.id = join(alice, 0, false);
        const auto other = join(bob, 63, true);
        h.tick();
        std::size_t read = 0;
        require(h.selected(types) == std::vector<Bytes>{initial_list(h, {}), initial_list(h, {{alice, false}}),
                                                       initial_list(h, {{bob, false}})} &&
                h.selected(other, read, types) == std::vector<Bytes>{initial_list(h, {{alice, false}}),
                                                                     initial_list(h, {{bob, false}})},
                "both offline players are listed even with the outer head layer and sampling disabled");
        h.input(appearance(h, 64, false));
        h.input(appearance(h, 127, false));
        h.input(appearance(h, 127, true));
        h.network.receive(other, appearance(h, 0, true));
        h.tick();
        const auto shown = std::vector<Bytes>{hat_update(h, alice.uuid, true)};
        require(h.selected(types) == shown && h.selected(other, read, types) == shown &&
                h.sessions.find(h.id)->allow_server_listings && h.sessions.find(h.id)->skin_parts == 127,
                "one hat transition reaches self and peer, other layers and consent are independent");

        h.command("gamemode spectator Bob");
        h.tick();
        auto spectator = bob;
        spectator.game_mode = 3;
        const auto changed = std::vector<Bytes>{h.wire.player_info_game_mode(bob.uuid, 3)};
        require(h.selected(types) == changed && h.selected(other, read, types) == changed,
                "a mode change keeps its own action");
        const auto last = join(cara, 64, false);
        h.tick();
        std::size_t last_read = 0;
        require(h.selected(last, last_read, types) ==
                    std::vector<Bytes>{initial_list(h, {{alice}, {spectator, false}}), initial_list(h, {{cara}})},
                "a newcomer receives the latest mode and layer state");
        h.selected(types);
        h.selected(other, read, types);
        h.network.receive(last, appearance(h, 63, false));
        h.tick();
        const auto hidden = std::vector<Bytes>{hat_update(h, cara.uuid, false)};
        require(h.selected(types) == hidden && h.selected(other, read, types) == hidden &&
                h.selected(last, last_read, types) == hidden, "hide the layer for every recipient including spectators");
    }
}

CIRCUIT_TEST("live offline tab lists follow client settings without persistent avatars") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, identity_rules);
        view::Sessions::Config config{2, 2, 1, 64, 1000, start};
        config.data = std::make_shared<server::ServerData>(server::load_server_data(h.bundle, {}).value());
        config.motd = "";
        view::Sessions sessions(h.bundle, config, h.queue);
        sessions.restore(h.engine->dump());
        const server::PlayerListEntry alice{{1, 5}, "Alice", {}}, bob{{2, 6}, "Bob", {}};
        const auto connect = [&](const auto& profile, std::uint8_t skin) {
            auto peer = h.network.connect(h.bundle.protocol);
            h.network.admit({peer, {profile.uuid.text(), profile.name, false, {}}, "fr_fr", 2, skin, 1});
            return peer->id();
        };
        const auto process = [&] {
            sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
        };
        h.id = connect(alice, 63);
        const auto other = connect(bob, 127);
        process();
        const auto types = std::vector{h.packet("player_info_update")};
        std::size_t read{};
        require(h.selected(types) == std::vector<Bytes>{initial_list(h, {}), initial_list(h, {{alice, false}}),
                                                       initial_list(h, {{bob}})} &&
                h.selected(other, read, types) == std::vector<Bytes>{initial_list(h, {{alice, false}}), initial_list(h, {{bob}})},
                "the snapshot and the self entry carry each player's actual hat");
        h.input(appearance(h, 64, false));
        h.input(appearance(h, 127, true));
        process();
        const auto shown = std::vector<Bytes>{hat_update(h, alice.uuid, true)};
        require(h.selected(types) == shown && h.selected(other, read, types) == shown &&
                sessions.find(h.id)->locale == "en_us" && sessions.find(other)->locale == "fr_fr",
                "one hat change for both players and the current locale for each connection");
    }
}

CIRCUIT_TEST("offline profile actions preserve verified and property-bearing identities") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool verified : {false, true}) {
            Host h(version, player_rules);
            h.join();
            h.tick();
            h.selected({});
            const server::PlayerListEntry alice{{1, 5}, "Alice", {}};
            server::PlayerListEntry bob{{2, 6}, "Bob", {}};
            auto peer = h.network.connect(h.bundle.protocol);
            net::JoinRequest request{peer, {bob.uuid.text(), bob.name, verified, {}}, "en_us", 2, 127, 1};
            if (!verified) {
                bob.properties.push_back({"textures", "texture", "signature"});
                request.identity.properties.push_back({"textures", "texture", "signature"});
            }
            h.network.admit(std::move(request));
            h.tick();
            const auto types = std::vector{h.packet("player_info_update")};
            const auto basic = h.wire.player_info_add({bob});
            std::size_t read = 0;
            require(h.selected(types) == std::vector<Bytes>{basic} &&
                    h.selected(peer->id(), read, types) == std::vector<Bytes>{h.wire.player_info_add({alice}), basic},
                    "keep the basic profile fields and any signature");
            h.input(appearance(h, 0, false));
            h.network.receive(peer->id(), appearance(h, 0, false));
            h.tick();
            require(h.selected(types) == std::vector<Bytes>{hat_update(h, alice.uuid, false)} &&
                    h.selected(peer->id(), read, types).empty(), "do not synthesize online profile actions");
            h.network.leave(h.id);
            h.join();
            h.read = 0;
            h.tick();
            require(h.selected(types) == std::vector<Bytes>{basic, initial_list(h, {{alice}})} &&
                    h.selected(peer->id(), read, types) == std::vector<Bytes>{h.wire.player_info_add({alice})},
                    "a mixed snapshot and the verified recipient keep the basic action set on rejoin");
        }
    }
}

CIRCUIT_TEST("play menus publish the joining inventory and book before health, and advance separate table states") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Host h(version, player_rules, nullptr, 1, true, data);
        h.join();
        h.tick();
        std::vector<int> order;
        for (const auto* name : {"login", "player_abilities", "set_held_slot", "update_recipes", "entity_event",
                                 "commands", "recipe_book_settings", "recipe_book_add", "player_position",
                                 "player_info_update", "player_info_update", "set_time", "set_default_spawn_position",
                                 "game_event", "set_chunk_cache_center", "container_set_content", "recipe_book_add",
                                 "set_health", "set_experience", "chunk_batch_start"})
            order.push_back(h.packet(name));
        const auto welcome = h.selected(order);
        std::vector<int> seen;
        for (const auto& packet : welcome) seen.push_back(protocol::open_packet(packet)->id);
        require(seen == order, "first unlock and inventory precede health, experience follows it");
        require(welcome[9] == initial_list(h, {}) &&
                welcome[10] == initial_list(h, {{h.sessions.find(h.id)->profile}}),
                "empty existing roster precedes the joining profile");
        require(welcome[15] == h.wire.container_content(0, 1, std::vector<server::WireStack>(player_slots), {}),
                "initial own state starts at one");

        h.give(9, items::oak_log, 3);
        h.tick({place({1, 0, 2}, registry_block("crafting_table"))});
        require(!h.selected({h.packet("recipe_book_add")}).empty(), "inventory criterion unlock");
        h.tick();
        require(h.selected({h.packet("set_experience")}).size() == 1, "completed advancements update experience once");
        h.command("recipe take @s oak_planks");
        h.tick();
        auto reply = protocol::nbt::Tag::compound();
        reply.set("translate", protocol::nbt::Tag::string("commands.recipe.take.success.single"));
        auto args = protocol::nbt::Tag::list(protocol::nbt::TagType::string);
        args.push(protocol::nbt::Tag::string("1"));
        args.push(protocol::nbt::Tag::string("Alice"));
        reply.set("with", std::move(args));
        const auto taken = h.selected({h.packet("recipe_book_remove"), h.packet("system_chat")});
        require(taken.size() == 2 && protocol::open_packet(taken[0])->id == h.packet("recipe_book_remove") &&
                taken[1] == h.wire.system_chat(reply), "report a named recipe only after removal");
        h.command("recipe take @s oak_planks");
        h.tick();
        auto failed = protocol::nbt::Tag::compound();
        failed.set("translate", protocol::nbt::Tag::string("commands.recipe.take.failed"));
        require(h.selected({h.packet("recipe_book_remove"), h.packet("system_chat")}) ==
                    std::vector<Bytes>{h.wire.system_chat(failed)}, "no recipe changed");
        h.command("recipe give @p minecraft:oak_planks");
        h.tick();
        require(!h.selected({h.packet("recipe_book_add")}).empty(), "restore the recipe");
        const auto open = [&](int sequence) {
            h.input(h.play("use_item_on").varint(0).position({1, 0, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                        .boolean(false).boolean(false).varint(sequence).take());
            h.tick();
            return h.selected({h.packet("open_screen"), h.packet("container_set_content")});
        };
        const auto frames = open(1);
        auto title = protocol::nbt::Tag::compound();
        title.set("translate", protocol::nbt::Tag::string("container.crafting"));
        std::vector<server::WireStack> slots(table_slots + 36);
        slots[table_slots] = {h.item(items::oak_log), 3};
        require(frames == std::vector<Bytes>{h.wire.open_screen(1, 12, title), h.wire.container_content(1, 1, slots, {})},
                "table result, nine inputs, inventory and hotbar");
        const auto click = [&](int window, int state, int slot) {
            h.input(h.play("container_click").varint(window).varint(state).i16(slot).i8(0).varint(0).varint(0).u8(0).take());
            h.tick();
            return h.selected({h.packet("container_set_content"), h.packet("container_set_slot"), h.packet("set_cursor_item")});
        };
        require(click(0, 1, 9).empty(), "a click for another window is ignored");
        const auto logs = slots[table_slots];
        slots[table_slots] = {};
        require(click(1, 0, table_slots) == std::vector<Bytes>{h.wire.container_content(1, 2, slots, logs)},
                "stale state resends the table with the cursor");
        require(click(1, 2, 1) == std::vector<Bytes>{
                    h.wire.container_slot(1, 3, 0, {h.item(items::oak_planks), 4}), h.wire.container_slot(1, 4, 1, logs)},
                "wrong predictions correct just the changed slots, result first");
        h.input(h.play("container_close").varint(1).take());
        h.tick();
        const auto inventory = h.engine->player(player).value();
        require(h.selected({h.packet("set_player_inventory")}).size() == 1, "return the table input before the own-window delta");
        require(inventory.table[0].empty() && inventory.table[1].empty() && inventory.cursor.empty(),
                "closing returns the unconsumed grid");
        const auto again = open(2);
        require(again.size() == 2 && again.front() == h.wire.open_screen(2, 12, title), "new window number on reopen");
        require(click(1, 4, 0).empty(), "old window cannot reach the new table");
        h.tick({place({1, 0, 2}, blocks::air())});
        require(h.selected({h.packet("container_close")}) == std::vector<Bytes>{h.wire.close_screen(2)},
                "breaking the table closes its menu");
    }
}

CIRCUIT_TEST("play menus isolate named command targets and track clock changes across one prefix") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.selected({});
        auto bob = h.network.connect(h.bundle.protocol);
        const PlayerKey other{8, 9};
        h.network.admit({bob, {protocol::Uuid{other.hi, other.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        require(h.selected({h.packet("system_chat")}).size() == 1, "existing players see the join message");
        h.command("gamemode spectator Bob");
        h.command("tp Bob 3.5 0 -1.5");
        h.command("gamemode survival @p");
        h.command("gamerule doDaylightCycle false");
        h.command("time set noon");
        h.command("time add 2s");
        h.command("weather rain 5s");
        const auto tick = h.engine->time();
        h.tick();
        require(h.sessions.find(h.id)->position == spawn && h.sessions.find(h.id)->profile.game_mode == 0,
                "nearest player is the sender");
        const auto remote = h.engine->player(other)->avatar.value();
        require(remote.game_mode == 3 && remote.position == Vec3{3.5, 0., -1.5} && h.sessions.find(bob->id())->awaiting_position,
                "named player receives the position and spectator mode");
        require(h.selected({h.packet("set_time")}) == std::vector<Bytes>{h.wire.set_time(tick, 6000, false),
                                                                         h.wire.set_time(tick, 6040, false)},
                "clock updates reflect earlier commands in the same prefix");
        const auto actual = h.engine->globals();
        require(actual.day_time == 6040 && !actual.daylight_cycle && actual.weather.raining, "rules own the clock and weather");
        h.network.leave(bob->id());
        h.tick();
        require(h.selected({h.packet("system_chat")}).size() == 1, "departure message");
    }
}

CIRCUIT_TEST("retiring a body drops the old grid and cursor without updating a vanished menu") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.give(9, items::stone, 4);
        h.give(10, items::stone);
        h.tick();
        h.command("gamemode survival");
        h.tick();
        h.tick({ContainerClick{player, {}, 9, 0, 0, false, {}, {}},
                ContainerClick{player, {}, 1, 1, 0, false, {}, {}}});
        const auto menus = std::vector{h.packet("container_set_content"), h.packet("container_set_slot"),
                                       h.packet("set_cursor_item")};
        require(h.engine->player(player)->slots[1].count == 1 && h.engine->player(player)->cursor.count == 3 &&
                !h.selected(menus).empty(), "live inventory updates include the grid and cursor");
        h.tick({PlayerHurt{player, 30, static_cast<std::uint8_t>(Harm::drown)}});
        const auto death = h.selected(menus);
        require(death.size() == 1 && protocol::open_packet(death[0])->id == h.packet("container_set_slot") &&
                h.engine->player(player)->slots[10].empty(), "the initial death still clears ordinary slots");
        for (int tick = 0; tick < 20; ++tick) h.tick();
        require(h.engine->player(player)->cursor.count == 3, "the menu remains until body removal");
        h.tick();
        require(h.engine->player(player)->slots[1].empty() && h.engine->player(player)->cursor.empty() &&
                h.selected(menus).empty(), "the discarded grid and cursor do not reach a closed menu");
        h.input(h.play("client_command").varint(0).take());
        h.tick();
        const auto fresh = h.selected(menus);
        require(fresh.size() == 1 && protocol::open_packet(fresh[0])->id == h.packet("container_set_content"),
                "respawn sends one fresh menu with its empty cursor");
    }
}

CIRCUIT_TEST("spectator digging corrects only the start and acknowledges later inputs") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.command("gamemode spectator");
        h.tick();
        const std::vector<int> kinds{h.packet("block_update"), h.packet("block_changed_ack")};
        h.selected(kinds);
        const auto dig = [&](int status, int sequence) {
            h.input(h.play("player_action").varint(status).position({0, -1, 0}).i8(1).varint(sequence).take());
            h.tick();
            return h.selected(kinds);
        };
        const auto before = h.engine->block(level, {0, -1, 0});
        const auto start = dig(0, 1);
        require(start.size() == 2 && protocol::open_packet(start.front())->id == kinds.front() &&
                start.back() == h.wire.block_changed_ack(1), "initial prediction corrected");
        require(dig(2, 2) == std::vector<Bytes>{h.wire.block_changed_ack(2)} &&
                dig(1, 3) == std::vector<Bytes>{h.wire.block_changed_ack(3)} &&
                h.engine->block(level, {0, -1, 0}) == before, "stop and abort cannot break or duplicate a correction");
    }
}

CIRCUIT_TEST("play actions defer early survival break finishes and respect cancellation") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, identity_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const BlockPos at{0, 0, 2};
        const auto web = registry_block("cobweb");
        h.give(36, items::shears);
        h.tick({place(at, web)});
        h.command("gamemode survival");
        h.tick();
        const auto dig = [&](int status) {
            h.input(h.play("player_action").varint(status).position({0, 0, 2}).i8(1).varint(1).take());
        };
        dig(0);
        dig(2);
        h.tick();
        require(h.engine->block(level, at) == web, "same-tick finish is too early");
        dig(1);
        for (int i = 0; i < 16; ++i) h.tick();
        require(h.engine->block(level, at) == web, "cancel drops a delayed request");
        dig(0);
        dig(2);
        for (int i = 0; i < 16; ++i) h.tick();
        require(h.engine->block(level, at) == blocks::air() && h.engine->player(player)->slots[36].damage == 1,
                "the delayed finish breaks the block once and wears the tool");
    }
}

CIRCUIT_TEST("explorer charts bind an item marker, translation and color in both protocols") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& codec = *protocol::ComponentCodec::for_protocol(b.protocol);
        protocol::Writer name;
        protocol::nbt::write_network(name, protocol::nbt::Tag::string("Flag"));
        // Ceiling maps at the origin on both targets. The two tones
        // appear in different proportions at each power-of-two stride.
        constexpr int stone[]{6223, 1512, 354, 76, 15};
        constexpr int dirt[]{6218, 1513, 343, 81, 18};
        for (int scale = 0; scale <= 4; ++scale) {
            const auto r = 64 >> scale;
            int stones{}, soil{};
            for (int z = -r; z < r; ++z) for (int x = -r; x < r; ++x) {
                const auto square = x*x + z*z;
                if (square >= r*r || (square > (r-2)*(r-2) && ((x+z)&1) == 0)) continue;
                const auto color = gameplay::ceiling_pixel(x*(1<<scale), z*(1<<scale));
                stones += color == 45;
                soil += color == 41;
            }
            require(stones == stone[scale] && soil == dirt[scale], "Nether map colors and stride");
        }
        require(gameplay::ceiling_pixel(-9,-10) == 45 && gameplay::ceiling_pixel(-11,24) == 41 &&
                gameplay::ceiling_pixel(34,51) == 45, "signed ceiling coordinates");
        for (const auto& [time, direction] : std::array<std::pair<int,int>, 8>{{
                 {9,0}, {10,3}, {29,13}, {229,1}, {6000,3}, {12010,15}, {238500,14}, {1300400,12}}})
            require(gameplay::ceiling_heading(time) == direction, "Nether map direction");
        const gameplay::MapMarker flags[]{{24, 1, 5, 8, Blob(name.take())}, {15, 3, 5, 8}};
        const auto frame = server::Wire(b.protocol).map_item_data(0, 0, false, std::span(flags), {});
        protocol::Reader input(frame);
        require(input.varint().has_value() && input.varint() == 0 && input.u8() == 0 && input.boolean() == false &&
                input.boolean() == true && input.varint() == 2 && input.varint() == 24 && input.u8() == 1 &&
                input.u8() == 5 && input.u8() == 8 && input.boolean() == true, "red banner on map");
        const auto label = protocol::nbt::read_network(input);
        require(label && label->text() == "Flag" && input.varint() == 15 && input.u8() == 3 &&
                input.u8() == 5 && input.u8() == 8 && input.boolean() == false && input.u8() == 0 &&
                !input.remaining(), "network text followed by unlabeled lime pin");
        const auto item = codec.explorer_map(71, 12741452, "filled_map.trial_chambers", {-29, 0, 51},
                                             "minecraft:trial_chambers", {});
        require(item && codec.varint_of(*item, "map_id") == 71 && item->added().size() == 4, "complete chart");
        const auto pins = codec.map_points(*item);
        require(pins.size() == 1 && pins[0].key == "+" && pins[0].type == "minecraft:trial_chambers" &&
                pins[0].x == -29 && pins[0].z == 51 && pins[0].rotation == 180, "one target");
        const auto type = gameplay::decoration_type(pins.front().type);
        gameplay::MapData map;
        require(type == 34 && gameplay::positioned_marker(map, *type, -29, 51, 180) ==
                gameplay::MapMarker{34, -57, 102, 8}, "asymmetric half pixel rounding");
        require(!gameplay::positioned_marker(map, *type, 66, 51, 180) &&
                !gameplay::decoration_type("test:mansion"), "no distant or foreign structure markers");
        map.scale = 2;
        map.x_center = map.z_center = 192;
        require(!gameplay::player_marker_on(map, 6000, .5, 0), "too far for ordinary tracking");
        map.unlimited_tracking = true;
        require(gameplay::player_marker_on(map, 6000, .5, 0) == gameplay::MapMarker{7, 127, -95, 0},
                "explorer maps retain a far-away edge marker");
        map.tracking_position = false;
        require(!gameplay::player_marker_on(map, 192, 192, 0), "tracking disabled");
    }
}

CIRCUIT_TEST("play actions keep the map snapshot when a player moves a filled map to the cursor and back") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Host h(version, player_rules, nullptr, 1, false, data);
        h.join();
        h.tick();
        h.give(36, items::map);
        h.tick();
        h.input(h.play("use_item").varint(0).varint(1).f32(0).f32(0).take());
        h.tick();
        const auto updates = h.packet("map_item_data");
        require(h.selected({updates}).size() == 1 && h.engine->map(0), "send the full new map");
        const auto inv = h.engine->player(player).value();
        int slot = 9;
        while (slot < offhand_slot && inv.slots[slot].item != items::filled_map) ++slot;
        require(slot < offhand_slot, "the new map is in the inventory");
        const auto click = [&] {
            h.input(h.play("container_click").varint(0).varint(0).i16(slot).i8(0).varint(0).varint(0).u8(0).take());
            h.tick();
        };
        click();
        require(h.engine->player(player)->cursor.item == items::filled_map, "move the map to the cursor");
        click();
        require(h.engine->player(player)->slots[slot].item == items::filled_map && h.selected({updates}).empty(),
                "returning an unchanged map needs no packet");
    }
}
} // namespace circuit::test::avatar

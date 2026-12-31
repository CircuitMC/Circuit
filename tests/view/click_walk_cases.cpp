// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <map>
#include <random>

namespace circuit::test::avatar {
namespace {
constexpr BlockPos station{1, 0, 2};
constexpr BlockPos partner{2, 0, 2};

// Flint and feathers stack to 64 and cannot make a result together. Keep
// the walk independent of recipe selection. Try a suitable item separately
// in menus with restricted inputs.
struct Menu {
    std::string_view name;
    int first; // first slot of the main inventory
    BlockState block{};
    int input{};
    std::uint16_t sample{items::flint};

    bool own() const { return name == "inventory"; }
    bool grid(int i) const { return i > 0 && (own() ? i <= 4 : name == "crafting_table" && i <= 9); }
    bool storage() const {
        return name == "ender_chest" || block.is(BlockType::chest) || block.is(BlockType::barrel) ||
               block.is(BlockType::shulker_box) || block.is(BlockType::hopper) || block.is(BlockType::dispenser) ||
               block.is(BlockType::crafter);
    }
};

struct Image {
    std::vector<ItemStack> slots;
    ItemStack cursor{};
    bool operator==(const Image&) const = default;
};

struct Walk {
    Host& h;
    Menu menu;
    std::mt19937 rng;
    int window = !menu.own(), state = 1, step{};
    int first = menu.first, hotbar = first + 27, end = hotbar + 9;
    Image client{std::vector<ItemStack>(end + (menu.own() || menu.name == "crafter"))};
    ItemStack hidden{}; // off hand in an external window
    std::map<std::uint16_t, int> stock{};
    std::string where{};
    const int slot_packet = h.packet("container_set_slot"), cursor_packet = h.packet("set_cursor_item");
    const std::vector<int> packets{slot_packet, cursor_packet, h.packet("container_set_content"),
                                   h.packet("container_close"), h.packet("set_player_inventory")};

    ItemStack& offhand() { return window ? hidden : client.slots[45]; }
    int pick(int n) {
        require(n > 0, "empty choice of slots");
        return static_cast<int>(rng() % n);
    }

    void open() {
        h.join();
        h.tick();
        h.selected({});
        const auto give = [&](int slot, std::uint16_t kind, std::uint8_t n) {
            h.give(9 + slot, kind, n);
            client.slots[first + slot] = {kind, n};
            stock[kind] += n;
        };
        give(0, items::flint, 16);
        give(1, items::feather, 21);
        give(2, items::flint, 63);
        give(3, items::feather, 40);
        give(4, items::flint, 64);
        give(5, items::feather, 64);
        give(26, menu.sample, 1);
        give(28, items::flint, 11);
        give(29, items::feather, 8);
        h.tick();
        require(h.selected(packets).empty(), "accepted creative slots need no echoes");
        if (!window) return;
        if (menu.name == "merchant" || menu.name == "horse") {
            if (menu.name == "merchant") {
                SpawnResident seller;
                seller.no_ai = true;
                seller.position = {.5, 0., 2.5};
                seller.profile.data.job = Profession::farmer;
                seller.profile.offers.push_back({{items::emerald, 2}, {}, {items::bread, 3}, 0, 1, 4, 0, 0, .05f, true});
                h.tick({seller});
            } else {
                SpawnGroundMob horse{.species = GroundSpecies::horse, .position = {.5, 0., 2.5}, .health = 53.f, .no_ai = true};
                auto& gear = horse.equipment.emplace(EquipmentProfile::initial(horse.species));
                std::get<MountData>(gear.data).tame = true;
                h.tick({horse});
            }
            const auto births = h.selected({h.packet("add_entity")});
            require(births.size() == 1, "one visible menu owner");
            const auto id = protocol::open_packet(births.front())->fields.varint().value();
            h.input(h.play("interact").varint(id).varint(0).varint(0).boolean(false).take());
            if (menu.name == "horse") {
                h.tick();
                h.confirm(2);
                h.input(h.play("player_command").varint(1).varint(h.bundle.protocol == 769 ? 7 : 5).varint(0).take());
            }
        } else {
            std::vector<CommandBody> setup{place({1, -1, 2}, blocks::stone()), place(station, menu.block)};
            if (first == 54) setup.push_back(place(partner, blocks::chest(Direction::north, blocks::ChestType::right)));
            h.tick(std::move(setup));
            h.input(h.play("use_item_on").varint(0).position({1, 0, 2}).varint(1).f32(.5f).f32(1).f32(.5f)
                        .boolean(false).boolean(false).varint(1).take());
        }
        h.tick();
        std::vector<server::WireStack> slots;
        for (const auto& s : client.slots) slots.push_back(s.empty() ? server::WireStack{} : server::WireStack{h.item(s.item), s.count});
        require(h.selected(packets) == std::vector<Bytes>{h.wire.container_content(window, state, slots, {})},
                "initial menu, complete player mirror and empty cursor");
    }

    // Read the actual owners, including the slots that the current window hides.
    // No simulation value is used to construct the next prediction.
    void check() {
        const auto inv = h.engine->player(player).value();
        require(inv.cursor == client.cursor && inv.slots[45] == offhand(), "cursor and off hand");
        for (int i = 0; i < 45; ++i) {
            const auto expected = i >= 9 ? client.slots[first + i - 9] : window ? ItemStack{} : client.slots[i];
            require(inv.slots[i] == expected, std::format("player slot {}", i));
        }
        const auto leading = [&](const auto& slots, int offset = 0) {
            require(slots.size() + offset <= static_cast<std::size_t>(first) &&
                    std::ranges::equal(slots, std::span(client.slots).subspan(offset, slots.size())), "menu inputs and results");
        };
        const auto name = menu.name;
        if (name == "crafting_table") leading(inv.table);
        else if (name == "smithing_table") leading(inv.smith);
        else if (name == "anvil") leading(inv.anvil);
        else if (name == "grindstone") leading(inv.grind);
        else if (name == "enchanting_table") leading(inv.enchant);
        else if (name == "stonecutter") leading(inv.cutter);
        else if (name == "cartography_table") leading(inv.cartography);
        else if (name == "loom") leading(inv.loom);
        else if (name == "beacon") leading(inv.beacon);
        else if (name == "ender_chest") leading(inv.ender);
        else if (name == "merchant") {
            require(inv.merchant.read().open(), "trade still open");
            leading(inv.merchant.read().payment);
        } else if (name == "horse") {
            const auto horse = h.engine->entity(level, inv.avatar->vehicle).value();
            const auto& gear = horse.mob().equipped().profile;
            leading(std::array{gear.at(GearSlot::saddle), gear.at(GearSlot::body)});
        } else if (window) {
            const auto box = h.engine->block_entity(level, station).value().value();
            require(int(box.slots.size()) == std::min(27, first), "container size");
            // A double chest numbers the right half first. We opened the left.
            if (first == 54) leading(h.engine->block_entity(level, partner).value().value().slots);
            leading(box.slots, first == 54 ? 27 : 0);
        }

        auto left = stock;
        const auto count = [&](const ItemStack& stack) {
            if (!stack.empty()) left[stack.item] -= stack.count;
        };
        for (const auto& slot : client.slots) count(slot);
        count(client.cursor);
        count(hidden);
        require(h.engine->visit_loaded_entities(level, [&](const Entity& e) {
            if (e.kind == EntityKind::item) count(e.item().stack);
        }), "inspect drops");
        for (const auto& [item, n] : left) require(!n, std::format("{} lost {} items", items::info(item)->name, n));
    }

    // Apply only what the client received. Every unsolicited, duplicate or
    // delayed repair fails here, apart from the recorded crafting result updates.
    void receive(Image shown, int results) {
        const auto stack = [&](protocol::Reader& r) -> ItemStack {
            const auto count = r.varint().value();
            if (!count) return {};
            const auto* ids = protocol::ContentTables::for_protocol(h.bundle.protocol);
            const auto item = items::by_name(ids->item_name(r.varint().value()).value()).value();
            require(count > 0 && count <= 64 && r.varint() == 0 && r.varint() == 0, "plain stack");
            return {item, static_cast<std::uint8_t>(count)};
        };
        for (const auto& bytes : h.selected(packets)) {
            auto p = protocol::open_packet(bytes).value();
            auto& r = p.fields;
            if (p.id == cursor_packet) {
                const auto value = stack(r);
                require(shown.cursor != value && client.cursor == value, "needless or wrong cursor packet");
                shown.cursor = value;
            } else {
                require(p.id == slot_packet, "unexpected full inventory, close or direct player update");
                require(r.varint() == window && r.varint() == ++state, "slot window and state");
                const int i = r.i16().value();
                const auto value = stack(r);
                const auto& expected = client.slots.at(i);
                require(expected == value, std::format("slot {} expected {} of {}, received {} of {}",
                                                       i, expected.count, expected.item, value.count, value.item));
                if (!i && results) --results;
                else require(shown.slots.at(i) != value, std::format("needless slot packet for {}", i));
                shown.slots.at(i) = value;
            }
            require(!r.remaining(), "slot packet boundary");
        }
        require(!results, std::format("missing {} crafting result updates", results));
        require(shown.cursor == client.cursor, "missing cursor correction");
        require(shown == client, "missing slot correction");
        check();
    }

    void predict(protocol::Writer& w, const ItemStack& stack) {
        if (h.bundle.protocol == 772) {
            w.boolean(!stack.empty());
            if (!stack.empty()) w.varint(h.item(stack.item)).varint(stack.count);
        } else {
            w.varint(stack.count);
            if (!stack.empty()) w.varint(h.item(stack.item));
        }
        if (!stack.empty()) w.varint(0).varint(0);
    }

    // The gesture changes the local image first. Sometimes report a wrong
    // value or omit a change altogether.
    void send(const Image& before, int slot, int button, int mode) {
        where = std::format("step {} slot {} button {} mode {}", ++step, slot, button, mode);
        auto shown = client;
        const auto spoil = [&](ItemStack& s) {
            if (s.empty()) s = {items::dirt, 3};
            else if (s.count > 1 && pick(2)) --s.count;
            else s = {};
        };
        if (step % 4 == 0) {
            const int i = slot >= 0 && !menu.grid(slot) && slot != 0 ? slot : first + pick(36);
            if (step % 8 == 0 && shown.slots[i] != before.slots[i]) shown.slots[i] = before.slots[i];
            else spoil(shown.slots[i]);
        }
        if (step % 7 == 0) spoil(shown.cursor);
        auto w = h.play("container_click");
        std::vector<int> changed;
        int results = 0;
        for (int i = 0; i < int(client.slots.size()); ++i) {
            if (shown.slots[i] != before.slots[i]) changed.push_back(i);
            if (menu.grid(i) && client.slots[i] != before.slots[i]) {
                ++results;
                if (client.slots[i].empty() && (mode == 0 || mode == 4 || mode == 6)) ++results;
            }
        }
        w.varint(window).varint(state).i16(slot).i8(button).varint(mode).varint(static_cast<int>(changed.size()));
        for (int i : changed) predict(w.i16(i), shown.slots[i]);
        predict(w, shown.cursor);
        h.input(w.take());
        h.tick();
        receive(std::move(shown), results);
    }

    // Limits for the two ordinary items used by the random part of the walk.
    int limit(int i) const {
        if (i >= first || menu.storage() || menu.grid(i)) return 64;
        if (i < 2 && (menu.name == "anvil" || menu.name == "merchant")) return 64;
        if (!i && (menu.block.is(BlockType::furnace) || menu.name == "stonecutter")) return 64;
        return !i && menu.name == "enchanting_table" ? 1 : 0;
    }

    static void move(ItemStack& from, ItemStack& to, int count, int capacity = 64) {
        if (from.empty() || (!to.empty() && from.item != to.item)) return;
        const int n = std::min({int(from.count), count, capacity - to.count});
        if (n <= 0) return;
        to = {from.item, static_cast<std::uint8_t>(to.count + n)};
        from.count -= n;
        if (!from.count) from = {};
    }

    void pickup(int i, int button = 0) {
        const auto before = client;
        auto& cursor = client.cursor;
        auto& s = client.slots[i];
        if (cursor.empty()) move(s, cursor, button ? (s.count + 1) / 2 : s.count);
        else if (s.empty() || s.item == cursor.item) move(cursor, s, button ? 1 : cursor.count, limit(i));
        else if (cursor.count <= limit(i)) std::swap(cursor, s);
        send(before, i, button, 0);
    }

    void swap_key(int i, int key) {
        const auto before = client;
        auto& s = client.slots[i];
        auto& hand = key == 40 ? offhand() : client.slots[hotbar + key];
        if (hand.empty() || hand.count <= limit(i)) std::swap(s, hand);
        else if (limit(i) == 1) {
            // A stack in the hand and a single-item input. The displaced
            // item merges into a hand first, then the hotbar and main bag.
            auto displaced = std::exchange(s, ItemStack{});
            move(hand, s, 1);
            if (!client.slots[hotbar].empty()) move(displaced, client.slots[hotbar], 1);
            if (!offhand().empty()) move(displaced, offhand(), 1);
            for (bool empty : {false, true})
                for (int k = 0; k < 36; ++k) {
                    auto& target = client.slots[first + (27 + k) % 36];
                    if (empty == target.empty()) move(displaced, target, 1);
                }
            require(displaced.empty(), "room for the displaced item");
        }
        send(before, i, key, 2);
    }

    void shift(int i) {
        const auto before = client;
        auto& s = client.slots[i];
        const auto fill = [&](int low, int high, bool backwards = false) {
            for (bool empty : {false, true})
                for (int k = 0; k < high - low && !s.empty(); ++k) {
                    const int j = backwards ? high - k - 1 : low + k;
                    auto& target = client.slots[j];
                    if (empty == target.empty()) move(s, target, s.count, limit(j));
                }
        };
        if (i < first || i >= end) fill(first, end, menu.storage() || menu.name == "enchanting_table");
        else if (menu.storage()) fill(0, first);
        else if (menu.name == "enchanting_table") fill(0, 1);
        else {
            if (menu.name == "crafting_table") fill(1, first);
            if (menu.name == "anvil")
                for (int j : {0, 1}) move(s, client.slots[j], s.count);
            if (i < hotbar) fill(hotbar, end);
            else fill(first, hotbar);
        }
        send(before, i, pick(2), 1);
    }

    void collect(int i, int button) {
        const auto before = client;
        auto& cursor = client.cursor;
        if (client.slots[i].empty() && !cursor.empty()) {
            const int size = int(client.slots.size());
            for (bool full : {false, true})
                for (int k = 0; k < size; ++k) {
                    auto& s = client.slots[button ? size - k - 1 : k];
                    if ((s.count == 64) == full && s.item == cursor.item) move(s, cursor, s.count);
                }
        }
        send(before, i, button, 6);
    }

    void drag(int button, const std::vector<int>& path) {
        auto& cursor = client.cursor;
        send(client, -999, button, 5);
        std::vector<int> targets;
        for (int i : path) {
            send(client, i, button + 1, 5);
            const auto& s = client.slots[i];
            if (limit(i) && (s.empty() || s.item == cursor.item) && targets.size() < cursor.count &&
                std::ranges::find(targets, i) == targets.end()) targets.push_back(i);
        }
        const auto before = client;
        if (!targets.empty()) {
            const int each = button == 0 ? cursor.count / int(targets.size()) : 1;
            for (int i : targets) {
                if (button == 8) {
                    auto& s = client.slots[i];
                    stock[cursor.item] += 64 - s.count;
                    s = {cursor.item, 64};
                } else move(cursor, client.slots[i], each, limit(i));
            }
            if (button == 8) {
                stock[cursor.item] -= cursor.count;
                cursor = {};
            }
        }
        send(before, -999, button + 2, 5);
    }

    void drop(int slot, int button) {
        const auto before = client;
        ItemStack thrown;
        const bool outside = slot == -999;
        auto& from = outside ? client.cursor : client.slots[slot];
        move(from, thrown, (outside == bool(button)) ? 1 : 64);
        send(before, slot, button, outside ? 0 : 4);
    }

    void run() {
        open();
        check();
        // Creative clone followed by a middle drag over two empty slots.
        auto before = client;
        client.cursor = {items::flint, 64};
        stock[items::flint] += 64;
        send(before, first, 2, 3);
        drag(8, {first + 7, first + 8});
        h.command("gamemode survival");
        h.tick();
        require(h.engine->player(player)->avatar->game_mode == 0 && h.selected(packets).empty(), "survival walk");

        // Exercise each menu's actual input, including equipment and payment.
        // Return the single sample to its reserved slot before mixing stacks.
        const int reserved = first + 26;
        const bool direct = menu.sample != items::flint && menu.name != "merchant";
        if (!direct) pickup(reserved);
        before = client;
        std::swap(direct ? client.slots[reserved] : client.cursor, client.slots[menu.input]);
        send(before, direct ? reserved : menu.input, 0, direct ? 1 : 0);
        pickup(menu.input, 1);
        pickup(reserved);

        // A nonempty walk through every mode even if a random target is empty.
        pickup(first);
        drag(0, {first + 9, first + 10, first + 10, first + 11});
        pickup(first + 12, 1);
        pickup(first + 9);
        collect(first + 9, 0);
        drag(4, {first + 13, first + 14});
        pickup(first);
        swap_key(first + 1, pick(9));
        swap_key(first + 2, 40);
        shift(first + 3);

        const auto random_slot = [&] {
            int i;
            do i = pick(3) ? first + pick(36 + menu.own()) : pick(first);
            while (i == reserved);
            return i;
        };
        for (int k = 0; k < 96; ++k) {
            int i = random_slot();
            if (client.cursor.empty() && pick(2))
                for (int n = 0; n < 8 && client.slots[i].empty(); ++n) i = random_slot();
            switch (pick(9)) {
            case 0: shift(i); break;
            case 1: swap_key(i, pick(9)); break;
            case 2: swap_key(i, 40); break;
            case 3: collect(i, pick(2)); break;
            case 4:
                if (!client.cursor.empty()) {
                    drag(4 * pick(2), {i, random_slot(), random_slot(), random_slot()});
                    break;
                }
                [[fallthrough]];
            default: pickup(i, pick(2)); break;
            }
        }
        // Finish the throws inside their pickup delay so that every item is
        // still either held, stored or on the ground at the final check.
        if (!client.cursor.empty()) drop(-999, 0);
        const auto occupied = [&] {
            std::vector<int> choices;
            for (int i = 0; i < end; ++i)
                if (i != reserved && !client.slots[i].empty()) choices.push_back(i);
            return choices.at(pick(int(choices.size())));
        };
        drop(occupied(), 0);
        drop(occupied(), 1);
        pickup(occupied(), 1);
        drop(-999, 1);
        drop(-999, 0);
        h.tick();
        require(h.selected(packets).empty(), "no deferred corrections");
        check();
    }
};

CIRCUIT_TEST("client windows keeps the cursor during drag and debits each throw once") {
    // The four observations in compatibility/cases/observation/player/windows_*.
    // Synchronize at the end of each turn, including every intermediate drag click.
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        Walk w{h, {"chest", 27, blocks::chest()}, std::mt19937{14}};
        w.open();
        h.command("gamemode survival");
        h.tick({insert(station, 4, items::stone, 16), insert(station, 8, items::stone, 21),
                insert(station, 9, items::redstone, 63)});
        const auto before = w.client;
        auto& slots = w.client.slots;
        slots[4] = {items::stone, 16};
        slots[8] = {items::stone, 21};
        slots[9] = {items::redstone, 63};
        w.stock[items::stone] = 37;
        w.stock[items::redstone] = 63;
        w.receive(before, 0);
        w.pickup(4);
        w.drag(0, {5, 6});
        w.pickup(8, 1);
        w.drop(-999, 0);
        require(slots[8].count == 10 && w.client.cursor.empty(), "threw the larger half");
        w.drop(8, 0);
        w.drop(9, 1);
        require(slots[8].count == 9 && slots[9].empty(), "threw one stone and all the dust");
    }
}

CIRCUIT_TEST("random click walks reconcile client slots, cursor, off hand and throws in each menu") {
    using namespace blocks;
    constexpr auto north = Direction::north;
    const Menu menus[]{
        {"inventory", 9, {}, 1},
        {"chest", 27, chest()},
        {"double chest", 54, chest(north, ChestType::left), 53},
        {"barrel", 27, barrel(north)},
        {"ender_chest", 27, ender_chest(north)},
        {"shulker_box", 27, shulker_box(Direction::up)},
        {"hopper", 5, hopper()},
        {"dispenser", 9, dispenser(north)},
        {"dropper", 9, dispenser(north, true)},
        {"furnace", 3, furnace(FurnaceKind::furnace, north), 0, items::cobblestone},
        {"smoker", 3, furnace(FurnaceKind::smoker, north), 0, items::beef},
        {"blast_furnace", 3, furnace(FurnaceKind::blast_furnace, north), 0, items::raw_iron},
        {"crafting_table", 10, registry_block("crafting_table"), 1},
        {"crafter", 9, crafter(north)},
        {"anvil", 3, registry_block("anvil")},
        {"enchanting_table", 2, registry_block("enchanting_table"), 1, items::lapis_lazuli},
        {"smithing_table", 4, registry_block("smithing_table"), 2, items::netherite_ingot},
        {"grindstone", 3, registry_block("grindstone"), 0, items::iron_pickaxe},
        {"stonecutter", 2, registry_block("stonecutter"), 0, items::stone},
        {"loom", 4, registry_block("loom"), 1, items::red_dye},
        {"cartography_table", 3, registry_block("cartography_table"), 1, items::paper},
        {"beacon", 1, beacon(), 0, items::emerald},
        {"brewing", 5, brewing_stand(), 3, items::nether_wart},
        {"merchant", 3, {}, 0, items::emerald},
        {"horse", 2, {}, 0, items::saddle},
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        unsigned seed = 753;
        for (auto menu : menus) {
            Host h(game, portal_rules, nullptr, 1, true, data, false, 2, false, engine_under_test());
            Walk walk{h, menu, std::mt19937{++seed}};
            try {
                walk.run();
            } catch (const std::exception& error) {
                note_fault(std::format("{} {} seed {} {}: {}", game, menu.name, seed, walk.where, error.what()), "click walk");
            }
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

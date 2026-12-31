// SPDX-License-Identifier: AGPL-3.0-only
#include "advancement_trial.hpp"
#include "../oracle/oracle_engine.hpp"
#include <circuit/contracts/replay.hpp>

// Item commands on a player with an open menu, a stack on the cursor or a
// filled crafting grid, as tools/probe's menus/item_commands recorded them on
// both official servers: no menu stops them, /clear also takes what the
// cursor and the player's own grid hold, and what lies in the menu stays.
namespace circuit::test::avatar {
namespace {
constexpr BlockPos below{3, 0, 2};
constexpr std::uint8_t cursor = player_slots;

struct Bench {
    std::unique_ptr<Host> h;
    int clicks{};

    Bench(const char* version, bool open, bool grid) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto data = server::load_server_data(bundle, {{}, {}});
        require(data.has_value(), data ? "" : data.error());
        h = full_host(version, std::make_shared<const server::ServerData>(std::move(*data)));
        h->join();
        for (int i = 0; i < 3; ++i) h->tick();
        std::vector<CommandBody> start{SetGameRule{"doMobSpawning", 0}, place(below, blocks::barrel(Direction::north)),
                                       SetPlayerSlot{player, 36, {items::dirt, 5}}, SetPlayerSlot{player, 37, {items::stone, 3}},
                                       SetPlayerSlot{player, 13, {items::dirt, 7}}, SetPlayerSlot{player, 45, {items::dirt, 1}}};
        if (grid) start.push_back(SetPlayerSlot{player, 2, {items::dirt, 3}});
        h->tick(std::move(start));
        if (open) {
            h->input(h->play("use_item_on").varint(0).position({below.x, below.y, below.z}).varint(1).f32(.5f).f32(1).f32(.5f)
                         .boolean(false).boolean(false).varint(++clicks).take());
            h->tick();
            h->tick();
            require(h->engine->block_entity(level, below).value()->viewers.size() == 1, "the barrel is open");
            h->tick({InsertItem{below, 4, {items::dirt, 9}, true}});
        }
        h->tick({SetPlayerSlot{player, cursor, {items::dirt, 2}}});
    }
    // Runs a command on the engine and on the oracle and gives the inventory.
    PlayerInventory run(std::string_view line) {
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        const auto before = h->engine->dump();
        const auto reference = oracle::oracle_engine_factory()(h->bundle, 7, options, &before);
        h->command(line);
        h->sessions.process(h->network, h->out, *h->engine);
        h->sessions.prepare_tick(*h->engine);
        const auto commands = h->queue.drain();
        require(!commands.empty(), "nothing refuses " + std::string(line));
        const TickInput input{h->engine->time(), commands};
        require(decode_tick_input(encode_tick_input(input)) == input, "the log holds every write");
        h->engine->advance(commands);
        reference->advance(commands);
        require(h->engine->dump() == reference->dump(), "the oracle agrees");
        h->sessions.publish(*h->engine, h->out);
        h->out.flush();
        return *h->engine->player(player);
    }
};

int dirt(const ItemStack& stack) { return stack.item == items::dirt ? stack.count : 0; }

CIRCUIT_TEST("/clear takes from the inventory, the cursor and the grid, whatever menu is open") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"})
        for (const bool open : {false, true}) {
            const auto left = [&](std::string_view line, bool grid = false) {
                Bench b(version, open, grid);
                const auto inv = b.run(line);
                if (open) require(dirt(b.h->engine->block_entity(level, below).value()->slots[4]) == 9, "the menu keeps its items");
                return std::array{dirt(inv.slots[36]), dirt(inv.slots[13]), dirt(inv.slots[45]), dirt(inv.cursor), dirt(inv.slots[2]), int{inv.slots[37].count}};
            };
            require(left("clear Alice dirt") == std::array{0, 0, 0, 0, 0, 3}, "all dirt, also from the cursor");
            require(left("clear Alice dirt 6") == std::array{0, 6, 1, 2, 0, 3}, "the hotbar first");
            require(left("clear Alice dirt 14") == std::array{0, 0, 0, 1, 0, 3}, "the cursor after the off hand");
            require(left("clear Alice") == std::array{0, 0, 0, 0, 0, 0}, "everything");
            if (open) continue; // opening a menu empties the grid
            require(left("clear Alice dirt 14", true) == std::array{0, 0, 0, 2, 2, 3}, "the grid after the off hand");
            require(left("clear Alice dirt 17", true) == std::array{0, 0, 0, 1, 0, 3}, "the cursor last");
        }
}

CIRCUIT_TEST("/give and /item write to a player who has a menu open or carries a stack") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"})
        for (const bool open : {false, true}) {
            const auto given = Bench(version, open, false).run("give Alice apple 2");
            require(given.cursor.count == 2 && std::ranges::count(given.slots, ItemStack{items::apple, 2}) == 1, "a gift arrives");
            const auto set = Bench(version, open, false).run("item replace entity Alice hotbar.3 with stick 4");
            require(set.slots[39] == ItemStack{items::stick, 4} && set.cursor.count == 2, "a replaced slot");
            const auto copied = Bench(version, open, false).run("item replace entity Alice hotbar.4 from entity Alice hotbar.1");
            require(copied.slots[40] == ItemStack{items::stone, 3}, "a copied slot");
        }
}
} // namespace
} // namespace circuit::test::avatar

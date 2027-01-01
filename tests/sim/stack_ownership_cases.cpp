// SPDX-License-Identifier: AGPL-3.0-only
// Stacks that change their owner in unusual places. The official servers'
// results are those of tools/probe items/stack_ownership.
#include "saved_fixture.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <map>

namespace {
using namespace circuit::test;
using namespace circuit::test::saved;

constexpr Vec3 distant{10000.5, 70, 8.5};
constexpr Vec3 eyes{distant.x, distant.y + 1.32, distant.z};

// How many of each item lie in the overworld's columns, and the experience.
struct Ground {
    std::map<std::uint16_t, int> items;
    std::int64_t experience{};
    explicit Ground(const WorldDump& state) {
        for (const auto& e : state.level(DimensionId::overworld).entities) {
            if (e.kind == EntityKind::item) items[e.item().stack.item] += e.item().stack.count;
            if (e.kind == EntityKind::experience_orb) experience += std::int64_t{e.orb().experience} * e.orb().orbs;
        }
    }
};

CIRCUIT_TEST("a death right after a distant teleport drops everything in the column that nobody loaded") {
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        h.step({near, PlayerMode{user, 0}});
        h.step({SetPlayerSlot{user, 36, {items::dirt, 5}}, SetPlayerSlot{user, 9, {items::stone, 64}},
                SetPlayerSlot{user, 5, {items::iron_helmet, 1}}, ChangeExperience{user, 5, true, true}});
        auto state = h.step({PlayerTransport{user, PlayerTransport::Mode::teleport, distant},
                             PlayerDeath{user, eyes}, LoseExperience{user, distant, true}});
        require(!h.refused(), "accepted");
        const auto fallen = Ground(state);
        require(fallen.items == std::map<std::uint16_t, int>{{items::dirt, 5}, {items::stone, 64}, {items::iron_helmet, 1}},
                "every stack fell once");
        require(fallen.experience == 35, "with the experience of five levels");
        require(std::ranges::all_of(state.players.at(0).slots, &ItemStack::empty), "and left the player");
        h.save(state);
        // The column unloads again, and keeps them for the next visitor.
        for (int i = 0; i < 4; ++i) state = h.saved_step();
        state = h.step({ticket(9, chunk_of(block_of(distant)), 1)});
        for (int i = 0; i < 2; ++i) state = h.saved_step();
        require(Ground(state).items == fallen.items && Ground(state).experience == 35, "still there");
    }
}

CIRCUIT_TEST("a departure right after a distant teleport drops the carried stack and the grid there") {
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        h.step({near, PlayerMode{user, 0}});
        std::vector<CommandBody> full;
        for (std::uint8_t slot = 9; slot <= 44; ++slot) full.emplace_back(SetPlayerSlot{user, slot, {items::stone, 64}});
        full.emplace_back(SetPlayerSlot{user, 36, {items::diamond, 5}});
        h.step(std::move(full));
        h.step({ContainerClick{user, std::nullopt, 36, 0, 0, false, {}, {}}});
        h.step({SetPlayerSlot{user, 36, {items::stone, 64}}, SetPlayerSlot{user, 1, {items::emerald, 3}}});
        const auto state = h.step({PlayerTransport{user, PlayerTransport::Mode::teleport, distant},
                                   CloseContainer{user, eyes, {0, .2, 0}, true}});
        require(!h.refused(), "accepted");
        require(Ground(state).items == std::map<std::uint16_t, int>{{items::diamond, 5}, {items::emerald, 3}}, "both stacks fell once");
        const auto& inv = state.players.at(0);
        require(inv.cursor.empty() && inv.slots[1].empty() &&
                std::ranges::count(inv.slots, ItemStack{items::stone, 64}) == 36, "the rest stays");
        h.save(state);
    }
}

// The one drop that /give shows for a tick cannot be picked up by players,
// but a hopper minecart takes it: both official servers double one item.
CIRCUIT_TEST("a hopper minecart collects one item of what give shows, a hopper none") {
    for (auto game : games) for (const std::uint16_t count : {std::uint16_t{1}, std::uint16_t{128}}) for (const bool cart : {true, false}) {
        Host h(game, DimensionId::overworld);
        const Vec3 feet{8.5, cart ? 64. : 63.6875, 8.5};
        SummonEntity hopper{"minecraft:hopper_minecart", {8.5, 64.0625, 8.5}, {}};
        hopper.cart.emplace().slots.resize(5);
        if (cart) h.step({place({8, 63, 8}, h.part("stone")), place({8, 64, 8}, h.part("rail")), hopper});
        else h.step({place({8, 63, 8}, h.part("hopper"))});
        h.step({PlayerPresence{user, feet}, PlayerMode{user, 0}});
        h.step();
        h.step({PlayerGive{user, {items::diamond, 1}, count, 12983}});
        require(!h.refused(), "accepted");
        // The appearance is visible first; the cart takes it in its turn.
        WorldDump state;
        for (int i = 0; i < 4; ++i) state = h.saved_step();
        int held = 0, collected = 0;
        for (const auto& s : state.players.at(0).slots) held += s.count;
        for (const auto& e : state.level(DimensionId::overworld).entities)
            if (e.kind == EntityKind::minecart && e.minecart().load)
                for (const auto& s : e.minecart().load->slots) collected += s.count;
        for (const auto& [pos, be] : state.level(DimensionId::overworld).block_entities)
            for (const auto& s : be.slots) collected += s.count;
        require(held == count && collected == (cart ? 1 : 0) && Ground(state).items.empty(),
                std::format("{} given above a {}: {} held, {} collected", count, cart ? "cart" : "hopper", held, collected));
    }
}

constexpr BlockPos table{8, 64, 4};
const ItemStack planks{items::oak_planks, 4};

void prepare_grids(Host& h) {
    auto data = std::make_shared<GameData>();
    data->crafting = {{recipes::Recipe::Kind::shapeless, "minecraft:oak_planks", 0, 0,
                       {recipes::Ingredient{{items::oak_log}}}, planks}};
    h.options.data = data;
    h.open(h.strict->dump());
    h.step({near, PlayerMode{user, 0}, place(table, h.part("crafting_table"))});
    const auto state = h.saved_step({SetPlayerSlot{user, 1, {items::oak_log, 1}}, SetPlayerSlot{user, 36, {items::oak_log, 1}},
                                     ContainerClick{user, table, 37, 0, 0, false, {}, {}}, ContainerClick{user, table, 1, 0, 0, false, {}, {}}});
    const auto& inv = state.players.at(0);
    require(inv.slots[0] == planks && inv.table[0] == planks, "one log and one preview in each grid");
}

CIRCUIT_TEST("recipe placement rejects a selected slot outside the hotbar before returning the grid") {
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        prepare_grids(h);
        const auto before = h.strict->player(user).value();
        const auto state = h.step({PlaceRecipe{user, table, 0, 0, false, 35},
                                   PlaceRecipe{user, table, 0, 0, false, 45},
                                   PlaceRecipe{user, std::nullopt, 0, 0, true, 255}});
        const auto& inv = state.players.at(0);
        require(h.refused() == 3 && inv.table == before.table && inv.slots == before.slots &&
                inv.table_recipe == before.table_recipe, "no ingredient moved and no recipe selected");
    }
}

CIRCUIT_TEST("only a changed crafting grid follows the current crafting rule") {
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        prepare_grids(h);
        const ContainerClick lift{user, table, 1, 0, 0, false, {}, {}};
        auto state = h.saved_step({SetGameRule{"doLimitedCrafting", 1}, lift, lift});
        const auto& inv = state.players.at(0);
        require(inv.slots[0] == planks && inv.table[0].empty() && inv.table[1].item == items::oak_log,
                "only the table log was lifted and put back");
        state = h.saved_step({SetGameRule{"doLimitedCrafting", 0}, ContainerClick{user, std::nullopt, 0, 0, 1, false, {}, {}}});
        const auto& after = state.players.at(0);
        require(after.slots[44] == planks && after.slots[0].empty() && after.slots[1].empty() && after.table[0].empty(),
                "taking the own result leaves the table alone");
    }
}

CIRCUIT_TEST("a saved preview cannot supply items without the data packs") {
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        prepare_grids(h);
        h.options.data.reset();
        h.open(h.strict->dump());
        auto state = h.saved_step({ContainerClick{user, table, 0, 0, 1, false, {}, {}}});
        require(state.players.at(0).table[0].empty() && state.players.at(0).table[1].item == items::oak_log,
                "shift-click cannot repeat the saved result");
        state = h.saved_step({CloseContainer{user, {8.5, 65, 2.5}, {}, false, table}});
        const auto& inv = state.players.at(0);
        require(inv.slots[0].empty() && inv.slots[1].empty() && std::ranges::all_of(inv.table, &ItemStack::empty) &&
                inv.slots[36] == ItemStack{items::oak_log, 2} && std::ranges::count_if(inv.slots, &ItemStack::empty) == player_slots - 1 &&
                inv.cursor.empty() && Ground(state).items.empty(), "only the two logs return");
    }
}

CIRCUIT_TEST("a restored loom without patterns cannot keep handing out its saved banner") {
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        auto data = std::make_shared<GameData>();
        data->loom_patterns = {"minecraft:stripe_bottom"};
        data->with_banner_layer = [](const ComponentPatch& base, std::string_view, std::uint32_t) { return base; };
        h.options.data = data;
        h.open(h.strict->dump());
        h.step({near, PlayerMode{user, 0}, place(table, h.part("loom"))});
        const ItemStack banner{items::white_banner, 1}, dye{items::red_dye, 1};
        const auto ready = h.saved_step({SetPlayerSlot{user, 9, banner}, SetPlayerSlot{user, 10, dye},
                                         ContainerClick{user, table, 4, 0, 1, false, {}, {}},
                                         ContainerClick{user, table, 5, 0, 1, false, {}, {}}});
        require(ready.players.at(0).loom[3] == banner, "one pattern offered");
        h.options.data.reset();
        for (std::int16_t slot : {3, 1}) {
            h.open(ready);
            const auto state = h.saved_step({ContainerClick{user, table, slot, 0, 1, false, {}, {}}});
            const auto& inv = state.players.at(0);
            require(inv.loom[0] == banner && inv.loom[3].empty() && inv.loom_pattern == -1 &&
                    std::ranges::all_of(inv.slots, [&](const ItemStack& s) { return s.empty() || s == dye; }) &&
                    (slot == 3 ? inv.loom[1] == dye : inv.loom[1].empty() && inv.slots[9] == dye),
                    "trying the result or removing the dye clears the preview without consuming either input");
        }
    }
}

CIRCUIT_TEST("two users of one crafting table keep separate grids through death and removal") {
    constexpr PlayerKey other{42, 59};
    constexpr Vec3 at{8.5, 65, 2.5};
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        prepare_grids(h);
        h.saved_step({PlayerPresence{other, {9.5, 64, 2.5}}, PlayerMode{other, 0},
                      SetPlayerSlot{other, 36, {items::oak_log, 2}}, ContainerClick{other, table, 37, 0, 1, false, at, {}},
                      SetPlayerSlot{user, 36, {items::emerald, 3}}, ContainerClick{user, table, 37, 0, 0, false, at, {}}});
        // The dead player's cursor and inputs wait for the body to go
        // (client/ench_curses_table). The other window can still craft.
        auto state = h.saved_step({PlayerDeath{user, at}, ContainerClick{other, table, 0, 0, 0, false, at, {}}});
        const auto first = h.strict->player(user).value();
        const auto second = h.strict->player(other).value();
        require(Ground(state).items.empty() && first.cursor == ItemStack{items::emerald, 3} &&
                first.table[0] == planks && first.table[1] == ItemStack{items::oak_log, 1} &&
                second.cursor == planks && second.table[0] == planks && second.table[1] == ItemStack{items::oak_log, 1},
                "only the second window used a log");
        state = h.saved_step({place(table, blocks::air()), CloseContainer{user, at, {}, true, table},
                              CloseContainer{other, at, {}, false, table}});
        const auto after = h.strict->player(other).value();
        require(after.cursor.empty() && std::ranges::all_of(after.table, &ItemStack::empty) &&
                after.slots[36] == ItemStack{items::oak_log, 1} && after.slots[37] == planks &&
                Ground(state).items == std::map<std::uint16_t, int>{{items::emerald, 3}, {items::oak_log, 2}},
                "only real inputs and cursor stacks returned or fell");
    }
}

ComponentPatch limited(const VersionBundle& bundle, std::uint8_t limit) {
    ComponentPatch::Typed typed;
    typed.max_stack_size = limit;
    std::vector<ComponentPatch::Added> added{{1, {std::byte{limit}}}};
    return ComponentPatch::make(bundle.protocol, std::move(added), {}, typed);
}

CIRCUIT_TEST("restore checks ender chest, cartography and beacon stacks including the map preview") {
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        auto state = h.step({near, PlayerMode{user, 0}});
        auto& inv = state.players.at(0);
        const auto check = [&](ItemStack& slot) {
            const auto saved = slot;
            slot.count = 100;
            for (auto make : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
                bool rejected = false;
                try { (void)make(h.bundle, 23, h.options, &state); }
                catch (const std::invalid_argument&) { rejected = true; }
                require(rejected, "a stack above the absolute limit cannot enter through restore");
            }
            slot = saved;
        };
        inv.ender.back() = {items::stone, 64};
        inv.cartography[0] = {items::filled_map, 1, 0, limited(h.bundle, 1)};
        inv.cartography[1] = {items::map, 1};
        inv.cartography[2] = inv.cartography[0];
        inv.cartography[2].count = 2; // A copy can exceed the map's own stack limit.
        h.save(state);
        check(inv.ender.back());
        for (auto& slot : inv.cartography) check(slot);
        inv.cartography = {};
        inv.beacon[0] = {items::iron_ingot, 1};
        h.save(state);
        check(inv.beacon[0]);
    }
}

CIRCUIT_TEST("copies of a map keep the whole count above the limit the map carries") {
    for (auto game : games) for (const int limit : {1, 2}) {
        Host h(game, DimensionId::overworld);
        auto data = std::make_shared<GameData>();
        data->special = {{recipes::Special::Kind::map_cloning, "minecraft:map_cloning"}};
        h.options.data = data;
        h.open(h.strict->dump());
        const ItemStack map{items::filled_map, 1, 0, limited(h.bundle, static_cast<std::uint8_t>(limit))};
        auto copies = map;
        copies.count = static_cast<std::uint8_t>(limit + 1);
        const auto lay = [&] {
            h.step({near, PlayerMode{user, 0}});
            std::vector<CommandBody> grid{SetPlayerSlot{user, 1, map}};
            for (int k = 0; k < limit; ++k) grid.emplace_back(SetPlayerSlot{user, static_cast<std::uint8_t>(2 + k), {items::map, 1}});
            const auto state = h.saved_step(std::move(grid));
            require(state.players.at(0).slots[0] == copies, "the result");
        };
        const auto click = [&](int slot, int button, int mode) {
            return h.saved_step({ContainerClick{user, std::nullopt, static_cast<std::int16_t>(slot), static_cast<std::uint8_t>(button),
                                                static_cast<std::uint8_t>(mode), false, {8.5, 65, 2.5}, {}}});
        };
        // A number key moves them whole, and every state from here on loads.
        lay();
        auto state = click(0, 4, 2);
        require(state.players.at(0).slots[40] == copies, "more than the limit in one slot");
        // Lifted, laid down up to the limit, and thrown as one drop.
        state = click(40, 0, 0);
        require(state.players.at(0).cursor == copies, "on the cursor");
        state = click(42, 0, 0);
        auto rest = map, laid = map;
        laid.count = static_cast<std::uint8_t>(limit);
        require(state.players.at(0).slots[42] == laid && state.players.at(0).cursor == rest, "the slot takes up to the limit");
        state = click(-999, 0, 0);
        require(Ground(state).items == std::map<std::uint16_t, int>{{items::filled_map, 1}}, "the rest falls");
        h.step({SetPlayerSlot{user, 40, {}}, SetPlayerSlot{user, 42, {}}});
        // A shift-click places up to the limit and drops the rest.
        lay();
        state = click(0, 0, 1);
        require(state.players.at(0).slots[44] == laid && Ground(state).items == std::map<std::uint16_t, int>{{items::filled_map, 2}},
                "one slot takes up to the limit");
    }
}
} // namespace

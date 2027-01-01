// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/tool_use.hpp>
#include <circuit/gameplay/equip_use.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto surface = DimensionId::overworld;
constexpr PlayerKey owner{33, 77};
constexpr BlockPos target{15, 64, 2};
constexpr auto top = target.relative(Direction::up);

struct Workshop {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Workshop(std::string_view release, std::string_view rules = portal_rules)
        : bundle(**BundleRegistry::select_for_replay(release, rules)) {
        WorldDump state;
        state.entity_namespace = circuit::entity::Uuid{41, 67};
        state.next_entity_id = 1;
        open(state);
        step({ticket(7, {}, 2), SetGameRule{"randomTickSpeed", 0}});
        step({place({14, 63, 2}, blocks::stone()), place({15, 63, 2}, blocks::stone()),
              PlayerPresence{owner, {14.5, 64, 2.5}}, PlayerMode{owner, 0}});
    }

    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
        require(strict->dump() == oracle->dump(), "tool state after recovery");
    }
    WorldDump step(std::vector<CommandBody> commands) {
        const auto actions = admit(std::move(commands));
        strict->advance(actions);
        oracle->advance(actions);
        const auto result = strict->dump();
        const auto other = oracle->dump();
        require(result == other && digest(result) == digest(other), "same tool result and digest");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "same ordered tool use and persistence");
        return result;
    }
    BlockState state(std::string_view name, std::vector<registry::Property> props = {}) const {
        const auto block = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(props.empty() ? registry::block(block).default_state : registry::state_of(block, props).value());
    }
    BlockState at(BlockPos pos = target) const { return strict->block(surface, pos).value(); }
    PlayerUse click(std::uint8_t hand = 36, Direction face = Direction::up) const {
        return {owner, hand, target, face, Direction::south, Direction::south, false, true, 3, 3};
    }
    void expect(ToolUse action, std::uint8_t slot = 36, bool broken = false) const {
        const auto events = of_kind(strict->events(), TraceKind::tool_use);
        require(events.size() == 1 && events.front().pos == target && events.front().a == owner.hi &&
                events.front().b == owner.lo && tool_use_data(events.front()) == ToolUseEvent{action, slot, broken},
                "one tool event with actor, target and hand");
    }
    void none() const { require(of_kind(strict->events(), TraceKind::tool_use).empty(), "no tool event"); }
};

// The two progress/statistics probes distinguish an item used on a
// block from the same tool interacting with an animal.
CIRCUIT_TEST("hand tool statistics count successful changes and the final spark") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        Workshop w(release);
        const auto change = [&](std::string_view block, ItemStack tool) {
            const auto now = w.step({place(target, w.state(block)), SetPlayerSlot{owner, 36, tool}, w.click(), w.click()});
            const auto& inv = now.players.at(0);
            require(inv.statistics.get(StatisticKind::used, items::info(tool.item)->name) == 1, block);
        };
        change("oak_log", {items::iron_axe, 1});
        change("dirt", {items::iron_hoe, 1});
        change("grass_block", {items::iron_shovel, 1});
        change("copper_block", {items::honeycomb, 2});
        change("pumpkin", {items::shears, 1});
        const auto light = [&](std::uint16_t damage) {
            return w.step({place(target, blocks::stone()), place(top, blocks::air()),
                           SetPlayerSlot{owner, 36, {items::flint_and_steel, 1, damage}}, w.click(), w.click()});
        };
        auto state = light(0);
        require(state.players.at(0).statistics.get(StatisticKind::used, "minecraft:flint_and_steel") == 1 &&
                state.players.at(0).slots[36].damage == 1, "the occupied cell costs nothing");
        state = light(63);
        const auto& inv = state.players.at(0);
        require(inv.slots[36].empty() && inv.statistics.get(StatisticKind::used, "minecraft:flint_and_steel") == 2 &&
                inv.statistics.get(StatisticKind::broken, "minecraft:flint_and_steel") == 1, "last use and break");
    }
}

CIRCUIT_TEST("shearing a sheep counts only the broken shears") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) for (bool last : {false, true}) {
        Workshop w(release);
        w.step({SetPlayerSlot{owner, 36, {items::shears, 1, static_cast<std::uint16_t>(last ? 237 : 0)}},
                SpawnAnimal{AnimalSpecies::sheep, {14.5, 64, 4.5}}});
        const auto state = w.step({PlayerUseAnimal{owner, {1}, 0, true}});
        const auto& inv = state.players.at(0);
        require(of_kind(w.strict->trace(), TraceKind::sheep_sheared).size() == 1 &&
                inv.slots[36].empty() == last && inv.statistics.get(StatisticKind::used, "minecraft:shears") == 0 &&
                inv.statistics.get(StatisticKind::broken, "minecraft:shears") == last, "a cut and its wear");
    }
}

CIRCUIT_TEST("hand tools strip every axis of logs wood stems hyphae and bamboo and leave adjacent crowns intact") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        Workshop w(release);
        const auto leaves = w.state("oak_leaves");
        w.step({place({16, 64, 2}, leaves)});
        int count = 0;
        for (auto species : {"oak", "spruce", "birch", "jungle", "acacia", "dark_oak", "mangrove", "cherry", "pale_oak",
                             "crimson", "warped", "bamboo"}) {
            const std::string name = species;
            const bool nether = name == "crimson" || name == "warped";
            for (bool bark : {false, true}) {
                if (name == "bamboo" && bark) continue;
                const auto material = name + (name == "bamboo" ? "_block" : nether ? (bark ? "_hyphae" : "_stem")
                                                                                    : (bark ? "_wood" : "_log"));
                for (auto axis : {"x", "y", "z"}) {
                    const auto log = w.state(material, {{"axis", axis}});
                    const auto bare = w.state("stripped_" + material, {{"axis", axis}});
                    auto use = w.click(36, Direction::down);
                    const auto now = w.step({place(target, log), SetPlayerSlot{owner, 36, {items::diamond_axe, 1}}, use, use});
                    require(w.at() == bare && now.players.at(0).slots[36].damage == 1, "strip once and preserve axis");
                    w.expect(ToolUse::strip);
                    ++count;
                }
            }
        }
        require(count == 69 && registry::block_of(w.at({16,64,2}).registry_state()) ==
                registry::block_of(leaves.registry_state()), "69 state transitions and a cross-border crown");
    }
}

CIRCUIT_TEST("hand tools transform copper one operation at a time and retain both door halves across a restart") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        Workshop w(release);
        auto use = w.click();
        use.sneaking = true;
        const auto slab = [&](std::string_view name) {
            return w.state(name, {{"type","top"},{"waterlogged","true"}});
        };
        const auto copper = slab("oxidized_cut_copper_slab");
        auto now = w.step({place(target, copper), SetPlayerSlot{owner, 36, {items::honeycomb, 2}}, use, use});
        require(w.at() == slab("waxed_oxidized_cut_copper_slab") && now.players.at(0).slots[36].count == 1,
                "wax preserves slab state and spends exactly one");
        w.expect(ToolUse::wax_on);
        w.step({SetPlayerSlot{owner, 36, {items::iron_axe, 1}}, use});
        w.expect(ToolUse::wax_off);
        require(w.at() == copper, "remove wax before touching oxidation");
        w.open(w.strict->dump());
        w.step({PlayerPresence{owner, {14.5, 64, 2.5}}, use});
        w.expect(ToolUse::scrape);
        require(w.at() == slab("weathered_cut_copper_slab"), "one oxidation step");
        now = w.step({use, use, use});
        require(w.at() == slab("cut_copper_slab") && now.players.at(0).slots[36].damage == 4,
                "a fully cleaned block cannot wear an axe");
        using K = blocks::DoorKind;
        const auto door = [](K type, bool upper) { return blocks::door(type, Direction::north, upper, true); };
        auto upper = use;
        upper.pos = top;
        w.step({place(target, door(K::weathered_copper, false)), place(top, door(K::weathered_copper, true)), upper});
        require(w.at() == door(K::exposed_copper, false) && w.at(top) == door(K::exposed_copper, true), "top drives both halves");
        w.step({SetPlayerSlot{owner, 36, {items::honeycomb, 1}}, use});
        require(w.at() == door(K::waxed_exposed_copper, false) && w.at(top) == door(K::waxed_exposed_copper, true),
                "bottom drives both halves");
        w.expect(ToolUse::wax_on);
    }
}

CIRCUIT_TEST("hand tools distinguish the bottom face overhead blocks rooted dirt paths and moisture") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        Workshop w(release);
        const auto hoe = SetPlayerSlot{owner, 36, {items::wooden_hoe, 1}};
        const auto shovel = SetPlayerSlot{owner, 36, {items::wooden_shovel, 1}};
        const auto bottom = w.click(36, Direction::down);
        const auto side = w.click(36, Direction::east);
        const auto path = w.state("dirt_path");
        for (auto name : {"dirt","grass_block","coarse_dirt","rooted_dirt","podzol","mycelium"}) {
            const auto source = w.state(name);
            w.step({place(target, source), shovel, bottom, place(top, blocks::stone()), side});
            require(w.at() == source, "bottom face and cover prevent flattening");
            w.none();
            const auto now = w.step({place(top, blocks::air()), side, side});
            require(w.at() == path && now.players.at(0).slots[36].damage == 1, "flatten once");
            w.expect(ToolUse::flatten);
        }
        for (auto name : {"dirt", "grass_block", "dirt_path", "coarse_dirt"}) {
            const auto source = w.state(name);
            w.step({place(target, source), hoe, bottom, place(top, blocks::stone()), side});
            w.none();
            w.step({place(top, blocks::air()), side});
            const auto to = std::string_view(name) == "coarse_dirt" ? w.state("dirt") : w.state("farmland", {{"moisture","0"}});
            require(w.at() == to, "hoe converts the selected soil");
            w.expect(ToolUse::till);
        }
        const auto now = w.step({place(target, w.state("rooted_dirt")), place(top, blocks::stone()), hoe, bottom});
        require(w.at() == w.state("dirt") && now.players.at(0).slots[36].damage == 1, "rooted dirt works under cover");
        w.expect(ToolUse::till);
        const auto& drops = now.overworld().entities;
        require(drops.size() == 1 && drops.front().item().stack == ItemStack{items::hanging_roots, 1}, "one root item");
        w.step({SetGameRule{"doTileDrops", 0}, place(target, w.state("rooted_dirt")), side});
        require(w.at() == w.state("dirt") && of_kind(w.strict->events(), TraceKind::entity_spawned).empty(), "respect tile drops");
    }
}

CIRCUIT_TEST("hand tools keep the actual slot custom durability and a single successful break event") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        Workshop w(release);
        const auto wood = w.state("oak_log");
        const auto bare = w.state("stripped_oak_log");
        const auto give = SetPlayerSlot{owner, 36, {items::iron_axe, 1}};
        auto use = w.click();
        use.reach = 2;
        w.step({place(target, wood), give, use});
        require(w.at() == wood, "reach to a neighbour is not reach to the target");
        w.none();
        use.reach = 3;
        w.step({SetPlayerSlot{owner, offhand_slot, {items::shield, 1}}, use});
        require(w.at() == wood, "shield in the other hand");
        w.none();
        use.sneaking = true;
        w.step({use});
        require(w.at() == bare, "sneaking bypasses the shield");
        w.expect(ToolUse::strip);
        auto off = w.click(offhand_slot);
        off.wear_stream = 0;
        const auto protocol = w.bundle.schema.component_schema;
        auto axe = named(items::iron_axe, 1, "edge", 0, protocol);
        auto now = w.step({place(target, wood), SetPlayerSlot{owner, offhand_slot, axe}, off});
        ++axe.damage;
        require(now.players.at(0).slots[offhand_slot] == axe, "custom name survives wear");
        w.expect(ToolUse::strip, offhand_slot);
        axe.components = ComponentPatch::make(protocol, {{2, {std::byte{2}}}}, {}, {{}, 2});
        now = w.step({place(target, wood), SetPlayerSlot{owner, offhand_slot, axe}, off, off});
        require(now.players.at(0).slots[offhand_slot].empty() && w.at() == bare, "break at the stack limit");
        w.expect(ToolUse::strip, offhand_slot, true);
        std::vector<std::byte> value;
        if (protocol == 769) value.push_back(std::byte{1});
        axe.components = ComponentPatch::make(protocol, {{4, value}}, {}, {});
        now = w.step({place(target, wood), SetPlayerSlot{owner, offhand_slot, axe}, off});
        require(now.players.at(0).slots[offhand_slot] == axe, "unbreakable component");
        w.expect(ToolUse::strip, offhand_slot);
    }
}

CIRCUIT_TEST("hand tools extinguish campfires retain properties and enforce game mode and version gates") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        Workshop w(release);
        for (auto name : {"campfire", "soul_campfire"}) {
            const auto fire = [&](bool lit) {
                return w.state(name, {{"facing","east"}, {"lit",lit ? "true" : "false"},
                                      {"signal_fire","false"}, {"waterlogged","false"}});
            };
            const auto tool = SetPlayerSlot{owner, 36, {items::stone_shovel, 1}};
            w.step({place(target, fire(true)), tool, w.click(36, Direction::down)});
            require(w.at() == fire(true), "no dousing through the underside");
            w.none();
            auto now = w.step({w.click(), w.click()});
            require(w.at() == fire(false) && now.players.at(0).slots[36].damage == 1, "douse a lit fire once");
            w.expect(ToolUse::extinguish);
        }
        const auto wood = w.state("oak_log");
        const auto axe = SetPlayerSlot{owner, 36, {items::iron_axe, 1}};
        auto use = w.click();
        auto now = w.step({place(target, wood), axe, PlayerMode{owner, 2, true}, use});
        require(w.at() == wood && now.players.at(0).slots[36].damage == 0, "adventure needs permission");
        w.none();
        use.survival = false;
        now = w.step({PlayerMode{owner, 1}, use});
        require(w.at() == w.state("stripped_oak_log") && now.players.at(0).slots[36].damage == 0, "creative use");
        w.expect(ToolUse::strip);
        w.step({PlayerMode{owner, 3}, place(target, wood), use});
        require(w.at() == wood, "spectator");
        w.none();
        Workshop old(release, player_rules);
        old.step({place(target, wood), axe, old.click()});
        require(old.at() == wood, "unchanged previous replay rules");
        old.none();
    }
}

namespace equip_use_test {

ItemStack custom(int protocol, unsigned where = 4, int count = 3, bool swap = true) {
    // Equippable patch for a stack of stone, without an entity restriction.
    const auto b = [](unsigned n) { return static_cast<std::byte>(n); };
    std::vector<std::byte> bytes{b(where), b(72), b(0), b(0), b(0), b(1), b(swap), b(1)};
    if (protocol == 772) bytes.insert(bytes.end(), {b(0), b(0), b(0x92), b(10)});
    return {items::by_name("minecraft:stone").value(), static_cast<std::uint8_t>(count), 0,
            ComponentPatch::make(protocol, {{28, std::move(bytes)}}, {}, {})};
}

PlayerUseItem click(std::uint8_t from, bool creative = false) {
    return {owner, from, {14.5, 65.62, 2.5}, 0, 0, creative ? 5.0 : 4.5, !creative, {}, true};
}

CIRCUIT_TEST("equip by use distinguishes worn and swappable items, binding, identical stacks and both live hands") {
    using namespace equipment;
    const ItemStack iron{items::iron_helmet, 1}, damaged{items::iron_helmet, 1, 12};
    for (int protocol : {769, 772}) {
        require(on_use(iron) == Slot::head && on_use({items::by_name("minecraft:elytra").value(), 1}) == Slot::chest,
                "armor and elytra have use actions");
        for (const auto name : {"carved_pumpkin", "zombie_head", "iron_horse_armor", "wolf_armor", "saddle"})
            require(!on_use({items::by_name(std::string("minecraft:") + name).value(), 1}), "no player swap on use");
        auto removed = iron;
        removed.components = ComponentPatch::make(protocol, {}, {28}, {});
        require(!on_use(removed) && !on_use(custom(protocol, 6)) && !on_use(custom(protocol, 4, 1, false)),
                "removed, body-only and menu-only components");
        std::array<ItemStack, player_slots> slots{};
        slots[41] = iron;
        slots[5] = damaged;
        require(swap_on_use(slots, 41, true, nullptr, 5) == Slot::head && slots[5] == iron && slots[41] == damaged,
                "different damage is not the same piece");
        slots[5] = iron;
        slots[41] = iron;
        const auto before = slots;
        require(!swap_on_use(slots, 41, true, nullptr, 5) && !swap_on_use(slots, 41, true, nullptr, 4) &&
                slots == before, "equal and stale uses do not write");
        GameData rules;
        rules.enchantment_effects[2].prevent_armor_change = true;
        rules.enchantments_of = [](const ComponentPatch& patch, bool) {
            std::vector<std::pair<std::uint32_t, std::int32_t>> out;
            if (!patch.empty()) out.emplace_back(2, 1);
            return out;
        };
        const auto bound = custom(protocol, 4, 1, false);
        slots[5] = bound;
        require(!swap_on_use(slots, 41, true, &rules, 5) && slots[5] == bound, "worn binding blocks survival");
        require(swap_on_use(slots, 41, false, &rules, 5) == Slot::head && slots[41] == bound && slots[5] == iron,
                "creative receives the old piece even if bound and not swappable itself");
        slots[45] = custom(protocol, 0, 1);
        require(swap_on_use(slots, 45, true, nullptr, 5) == Slot::mainhand && slots[41] == custom(protocol, 0, 1) &&
                slots[45] == bound, "offhand targets the selected main hand");
        require(!swap_on_use(slots, 41, true, nullptr, 5), "cannot target the same hand");
    }
}

CIRCUIT_TEST("equip by use preserves change order, repeated swaps, game mode, adventure and recovery") {
    const ItemStack helmet{items::iron_helmet, 1}, gold{items::by_name("minecraft:golden_helmet").value(), 1};
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        Workshop w(release);
        w.step({SetPlayerSlot{owner, 36, helmet}, SetPlayerSlot{owner, 5, gold}});
        auto state = w.step({click(36), click(36), click(36)});
        require(state.players.at(0).slots[5] == helmet && state.players.at(0).slots[36] == gold, "three exchanges");
        const auto events = of_kind(w.strict->events(), TraceKind::player_slot_changed);
        require(events.size() == 6, "three complete changes");
        for (std::size_t i = 0; i < events.size(); ++i)
            require((events[i].c >> 48) == (i % 2 == 0 ? 36 : 5), "held before worn");
        w.open(state);
        state = w.step({PlayerMode{owner, 2, true}, SetPlayerSlot{owner, 45, gold}, click(45)});
        require(state.players.at(0).slots[5] == gold && state.players.at(0).slots[45] == helmet,
                "offhand in adventure after restore");
        state = w.step({SetPlayerSlot{owner, 5, {}}, PlayerMode{owner, 1}, click(45), click(36, true)});
        require(state.players.at(0).slots[5] == gold && state.players.at(0).slots[36] == gold &&
                state.players.at(0).slots[45] == helmet, "reject stale survival, copy the creative piece");
        state = w.step({PlayerMode{owner, 3}, click(45)});
        require(state.players.at(0).slots[5] == gold && state.players.at(0).slots[45] == helmet, "spectator");
    }
}

CIRCUIT_TEST("equip by use splits a stack and returns the previous item to its pickup destination") {
    using namespace equipment;
    const ItemStack pearl{items::by_name("minecraft:ender_pearl").value(), 3};
    for (int protocol : {769, 772}) for (bool survival : {true, false}) {
        std::array<ItemStack, player_slots> slots{};
        slots[45] = custom(protocol);
        slots[36] = slots[41] = slots[5] = pearl;
        require(swap_on_use(slots, 45, survival, nullptr, 5) == Slot::head &&
                slots[45] == custom(protocol, 4, survival ? 2 : 3) && slots[5] == custom(protocol, 4, 1) &&
                slots[36] == pearl && slots[41].count == 6, "merge into selected compatible stack first");
        slots[45] = custom(protocol);
        const auto before = slots;
        require(!swap_on_use(slots, 45, survival, nullptr, 5) && slots == before, "ignore count for identity");
        slots[5] = {items::iron_helmet, 1};
        require(swap_on_use(slots, 45, survival, nullptr, 5) == Slot::head && slots[37].item == items::iron_helmet,
                "use lowest free hotbar slot before storage");
        slots[5] = {items::iron_helmet, 1};
        for (int i = 36; i <= 44; ++i) slots[i] = pearl;
        slots[45] = custom(protocol);
        require(swap_on_use(slots, 45, survival, nullptr, 5) == Slot::head && slots[9].item == items::iron_helmet,
                "first inventory slot after hotbar");
    }
}

CIRCUIT_TEST("equip by use drops only the unplaced survival remainder and preserves a full inventory") {
    for (const auto release : {std::string_view{"java-1.21.4"}, std::string_view{"java-1.21.8"}})
        for (bool creative : {false, true}) {
            const int protocol = release == "java-1.21.4" ? 769 : 772;
            Workshop w(release);
            const ItemStack helmet{items::iron_helmet, 1, 7}, full{items::by_name("minecraft:stone").value(), 64};
            std::vector<CommandBody> initial{SetPlayerSlot{owner, 5, helmet}, SetPlayerSlot{owner, 45, custom(protocol)}};
            if (creative) initial.push_back(PlayerMode{owner, 1});
            for (std::uint8_t i = 9; i < 45; ++i) initial.push_back(SetPlayerSlot{owner, i, full});
            const auto start = w.step(std::move(initial));
            auto prediction = start.players.at(0).slots;
            if (!creative) require(!equipment::swap_on_use(prediction, 45, true, nullptr, 0) &&
                                   prediction == start.players.at(0).slots, "an unhandled drop leaves the inventory intact");
            const auto state = w.step({click(45, creative)});
            const auto& slots = state.players.at(0).slots;
            require(slots[5] == custom(protocol, 4, 1) && slots[45] == custom(protocol, 4, creative ? 3 : 2),
                    "equip a single piece, consume only outside creative");
            for (int i = 9; i < 45; ++i) require(slots[i] == full, "no overwritten stack");
            const auto& entities = state.overworld().entities;
            require(entities.size() == (creative ? 0u : 1u), "only survival drops the old piece");
            if (!creative) {
                const auto& drop = entities.front();
                require(drop.kind == EntityKind::item && drop.item().stack == helmet &&
                        (drop.item().pickup_delay == 40 || drop.item().pickup_delay == 39) &&
                        drop.velocity.z > 0 && drop.position.y > 65 && drop.position.y < 66, "recoverable forward throw");
            }
            w.open(state);
        }
}

} // namespace equip_use_test
} // namespace

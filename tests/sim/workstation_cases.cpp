// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/workstation.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <format>
#include <optional>

namespace circuit::test {
namespace {
constexpr BlockPos bench{3, 2, 1};
constexpr PlayerKey maker{5, 11};

ContainerClick shift_result(std::int16_t slot, bool creative = false) {
    return {maker, bench, slot, 0, 1, creative, {}, {}};
}

struct Workshop {
    const VersionBundle& bundle;
    std::unique_ptr<runtime::Engine> strict, reference;
    Admissions admissions;
    std::vector<WorkstationEvent> cues;

    Workshop(const char* version, std::string_view rules) : bundle(**BundleRegistry::select_for_replay(version, rules)) {
        auto data = std::make_shared<GameData>();
        const recipes::Ingredient plank{{items::oak_planks}};
        data->crafting.push_back({recipes::Recipe::Kind::shaped, "minecraft:stick", 1, 2, {plank, plank}, {items::stick, 4}});
        data->stonecutting.push_back({"test:slabs", {{items::stone}}, {items::stone_slab, 2}});
        data->repair_materials[items::iron_pickaxe] = {items::iron_ingot};
        data->repair_cost_of = [](const ComponentPatch&) { return 0; };
        data->enchantments_of = [](const ComponentPatch&, bool) {
            return std::vector<std::pair<std::uint32_t, std::int32_t>>{};
        };
        data->with_enchantments = [](const ComponentPatch& patch, bool, const auto&, bool, std::int32_t) { return patch; };
        data->with_custom_name = [](const ComponentPatch& patch, const auto&) { return patch; };
        WorldDump seed;
        seed.next_entity_id = 1;
        seed.entity_namespace = entity::Uuid{3, 55};
        runtime::EngineOptions options;
        options.data = std::move(data);
        strict = runtime::strict_engine_factory()(bundle, 79, options, &seed);
        reference = oracle::oracle_engine_factory()(bundle, 79, options, &seed);
        step({ticket(8, {}, 0)});
        step({place({3, 1, 1}, blocks::stone())});
    }

    void step(std::vector<CommandBody> input) {
        const auto actions = admissions(std::move(input));
        strict->advance(actions);
        reference->advance(actions);
        require(strict->dump() == reference->dump() && strict->trace() == reference->trace() &&
                strict->events() == reference->events() && strict->changes() == reference->changes() &&
                strict->persistence() == reference->persistence(), "same workshop, inventory, trace and changes");
        cues.clear();
        for (const auto& e : strict->events()) {
            if (e.kind != TraceKind::workstation_use) continue;
            require(e.pos == bench && e.dimension == DimensionId::overworld &&
                    PlayerKey{e.a, e.b} == maker && workstation_data(e).has_value(), "station, player and payload");
            cues.push_back(*workstation_data(e));
        }
    }
    PlayerInventory state() const { return strict->player(maker).value(); }
};

CIRCUIT_TEST("throwing a crafting result credits one craft and drops the whole stack") {
    using enum StatisticKind;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Workshop w(version, portal_rules);
        const auto click = [](std::int16_t slot, std::uint8_t button, std::uint8_t mode) {
            return ContainerClick{maker, bench, slot, button, mode, false, {3.5, 3, 2.5}, {}};
        };
        w.step({place(bench, registry_block("crafting_table")), SetPlayerSlot{maker, 36, {items::oak_planks, 2}},
                click(37, 0, 0), click(2, 1, 0), click(5, 1, 0)});
        require(w.state().table[0] == ItemStack{items::stick, 4}, "four sticks ready");
        w.step({click(0, 0, 4)});
        const auto inv = w.state();
        require(inv.cursor.empty() && std::ranges::all_of(inv.table, &ItemStack::empty) &&
                count_items(w.strict->dump(), items::stick) == 4, "one recipe consumed and four sticks on the ground");
        require(inv.statistics.get(crafted, "minecraft:stick") == 1 && inv.statistics.get(dropped, "minecraft:stick") == 4 &&
                inv.statistics.get(custom, "minecraft:drop") == 1, "recorded crafting and drop counters");
    }
}

CIRCUIT_TEST("workstation feedback follows a take and excludes rejected inventory moves and legacy commands") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {portal_rules, player_rules}) {
            Workshop w(version, rules);
            w.step({place(bench, registry_block("stonecutter")), SetPlayerSlot{maker, 9, {items::stone, 3}},
                    shift_result(1), shift_result(2), ContainerButton{maker, bench, 0}});
            require(w.cues.empty() && w.state().cutter[1] == ItemStack{items::stone_slab, 2}, "selection is silent");
            std::vector<CommandBody> fill;
            for (std::uint8_t i = 9; i <= 44; ++i) fill.push_back(SetPlayerSlot{maker, i, {items::dirt, 64}});
            fill.push_back(shift_result(1));
            w.step(std::move(fill));
            require(w.cues.empty() && w.state().cutter[0].count == 3, "no room leaves every input in place");
            w.step({SetPlayerSlot{maker, 44, {}}, shift_result(1), shift_result(1)});
            require(w.state().slots[44] == ItemStack{items::stone_slab, 6} && w.state().cutter[0].empty(),
                    "one click makes all three, the next has no result");
            if (rules == portal_rules)
                require(w.cues == std::vector{WorkstationEvent{WorkstationUse::cut}}, "one cutter cue");
            else
                require(w.cues.empty(), "prior replay rules do not acquire menu cues");
        }
    }
}

CIRCUIT_TEST("workstation anvil feedback distinguishes a refused repair, a creative repair and final wear") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Workshop w(version, portal_rules);
        const auto load = [&] {
            w.step({SetPlayerSlot{maker, 9, {items::iron_pickaxe, 1, 1}}, SetPlayerSlot{maker, 10, {items::iron_ingot, 1}},
                    shift_result(3), shift_result(4)});
            require(w.cues.empty() && w.state().anvil_cost == 1, "repair preview");
        };
        w.step({place(bench, registry_block("damaged_anvil"))});
        load();
        w.step({shift_result(2)});
        require(w.cues.empty() && !w.state().anvil[2].empty(), "no levels");
        w.step({shift_result(2, true)});
        require(w.cues == std::vector{WorkstationEvent{WorkstationUse::forge}} &&
                w.state().anvil[2].empty() && w.state().xp_level == 0, "creative use cannot wear the anvil");
        w.step({ChangeExperience{maker, 100, true, true}});
        bool broken = false;
        for (int i = 0; i < 64 && !broken; ++i) {
            load();
            w.step({SetPlayerSlot{maker, 44, {}}, shift_result(2)});
            broken = w.strict->block(DimensionId::overworld, bench) == blocks::air();
            const auto expected = broken ? WorkstationUse::break_anvil : WorkstationUse::forge;
            require(w.cues == std::vector{WorkstationEvent{expected}} && w.state().xp_level == 99 - i,
                    "one level and exactly one wear-dependent cue");
        }
        require(broken, "seeded final repair breaks the damaged anvil");
    }
}

CIRCUIT_TEST("two viewers take one stack and close both halves of a broken trapped chest") {
    constexpr PlayerKey other{5, 12};
    const auto beside = bench.relative(Direction::east);
    const auto open = [](PlayerKey who, BlockPos pos) {
        return PlayerUse{who, 36, pos, Direction::south, Direction::north, Direction::north, false, true, 3, 3};
    };
    constexpr Vec3 eyes{3.5, 3, 3.5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Workshop w(version, portal_rules);
        const auto viewers = [&](BlockPos pos) {
            return w.strict->block_entity(DimensionId::overworld, pos).value().value().viewers;
        };
        w.step({place(bench, blocks::chest(Direction::south, blocks::ChestType::right, true)),
                place(beside, blocks::chest(Direction::south, blocks::ChestType::left, true)),
                insert(bench, 0, items::diamond, 9), PlayerPresence{maker, {3.5, 2, 3.5}}, PlayerMode{maker, 0},
                PlayerPresence{other, {4.5, 2, 3.5}}, PlayerMode{other, 0}});
        w.step({open(maker, bench), open(other, beside)});
        for (int i = 0; i < 5; ++i) w.step({});
        require(viewers(bench).size() == 2 && viewers(beside).size() == 2, "both players survived the recheck on both halves");
        w.step({ContainerClick{maker, bench, 0, 0, 0, false, eyes, {}}, ContainerClick{other, beside, 0, 0, 1, false, eyes, {}}});
        require(w.state().cursor == ItemStack{items::diamond, 9} &&
                std::ranges::all_of(w.strict->player(other)->slots, &ItemStack::empty), "only the first click took the stack");
        std::vector<CommandBody> full;
        for (std::uint8_t i = 9; i <= 44; ++i) full.emplace_back(SetPlayerSlot{maker, i, {items::dirt, 64}});
        w.step(std::move(full));
        w.step({place(bench, blocks::air()), CloseContainer{maker, eyes, {}, false, bench}});
        require(viewers(beside) == std::vector<PlayerKey>{other}, "the closed window no longer powers the surviving half");
        w.step({CloseContainer{other, eyes, {}, false, beside}});
        require(viewers(beside).empty() && w.state().cursor.empty() && count_items(w.strict->dump(), items::diamond) == 9,
                "no viewer left and the full inventory dropped the stack once");
    }
}

CIRCUIT_TEST("end a drag only over slots of the open menu") {
    const auto click = [](std::optional<BlockPos> menu, std::int16_t slot, std::uint8_t mode = 0, std::uint8_t button = 0) {
        return ContainerClick{maker, menu, slot, button, mode, false, {}, {}};
    };
    constexpr std::optional<BlockPos> own;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Workshop w(version, portal_rules);
        const auto carry = [&] {
            w.step({SetPlayerSlot{maker, 44, {items::stone, 12}}, click(own, 44)});
            require(w.state().cursor == ItemStack{items::stone, 12}, "twelve carried");
        };
        const auto untouched = [&](std::string_view why) {
            const auto now = w.state();
            require(now.cursor == ItemStack{items::stone, 12} && now.drag_stage == 0 && now.drag_slots.empty(),
                    std::format("{}: {} carried, stage {}, {} slots", why, now.cursor.count, now.drag_stage, now.drag_slots.size()));
            for (const auto& s : now.slots) require(s.empty(), why);
            if (const auto be = w.strict->block_entity(DimensionId::overworld, bench); be && *be)
                for (const auto& s : (*be)->slots) require(s.empty(), why);
        };
        w.step({place(bench, blocks::hopper())});
        // The hopper's window ends before the last slots of the own one.
        carry();
        w.step({click(own, -999, 5, 0), click(own, 43, 5, 1), click(own, 44, 5, 1), click(own, 45, 5, 1)});
        require(w.state().drag_slots.size() == 3, "three slots collected");
        w.step({click(bench, -999, 5, 2)});
        untouched("no slot of another menu takes a share");
        // One slot alone is a click on it, and is refused in the same way.
        w.step({click(own, -999, 5, 0), click(own, 45, 5, 1), click(bench, -999, 5, 2)});
        untouched("nor a single one");

        // Opening a menu forgets the drag even where the numbers fit both.
        w.step({PlayerPresence{maker, {3.5, 2, 3.5}}, PlayerMode{maker, 0}});
        w.step({click(own, -999, 5, 0), click(own, 9, 5, 1), click(own, 10, 5, 1)});
        PlayerUse use{maker, 36, bench, Direction::south, Direction::north, Direction::north, false, true, 3, 3};
        w.step({use});
        untouched("opened");
        w.step({click(bench, -999, 5, 2)});
        untouched("ended after the opening");

        // The menu may shrink under a drag.
        const auto beside = bench.relative(Direction::east);
        w.step({place(bench, blocks::air())});
        w.step({place(bench, blocks::chest(Direction::south, blocks::ChestType::right)),
                place(beside, blocks::chest(Direction::south, blocks::ChestType::left))});
        w.step({click(bench, -999, 5, 0), click(bench, 85, 5, 1), click(bench, 86, 5, 1), click(bench, 87, 5, 1)});
        require(w.state().drag_slots.size() == 3, "three slots of the large chest's window");
        w.step({place(beside, blocks::air()), click(bench, -999, 5, 2)});
        untouched("the window lost a half");

        // A drag that stays in its menu still works.
        w.step({click(own, -999, 5, 0), click(own, 40, 5, 1), click(own, 41, 5, 1), click(own, 42, 5, 1), click(own, -999, 5, 2)});
        require(w.state().cursor.empty() && w.state().slots[40].count == 4 && w.state().slots[41].count == 4 &&
                w.state().slots[42].count == 4, "four each");
    }
}
} // namespace
} // namespace circuit::test

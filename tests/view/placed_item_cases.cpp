// SPDX-License-Identifier: AGPL-3.0-only
#include "../anvil/column_fixture.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/wire.hpp"
#include "../../src/view/data_command.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test {
namespace {
constexpr PlayerKey builder{23, 83};
constexpr BlockPos floor_cell{2, 1, 3}, target{2, 2, 3};
constexpr PlayerUse put{builder, hotbar_first, floor_cell, Direction::up, Direction::north, Direction::north, false, true, 3, 3};

struct PlacementTrial {
    std::unique_ptr<runtime::Engine> strict, oracle;
    Admissions admit;

    explicit PlacementTrial(const VersionBundle& bundle, const runtime::EngineOptions& options = {}, std::uint64_t order = 0) {
        WorldDump initial;
        initial.entity_namespace = entity::Uuid{41, 67};
        initial.next_entity_id = 1;
        initial.level(DimensionId::overworld).next_block_entity_order = order;
        strict = runtime::strict_engine_factory()(bundle, 41, options, &initial);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &initial);
        step({ticket(1, {}, 0)});
        step({place(floor_cell, blocks::stone()), place({1, 1, 3}, blocks::stone()),
              PlayerPresence{builder, {1.5, 2, 3.5}}, PlayerMode{builder, 0}});
    }

    void step(std::vector<CommandBody> input) {
        const auto batch = admit(std::move(input));
        strict->advance(batch);
        oracle->advance(batch);
        require(strict->dump() == oracle->dump() && strict->trace() == oracle->trace() &&
                strict->changes() == oracle->changes() && strict->events() == oracle->events() &&
                strict->persistence() == oracle->persistence(), "placed item parity");
    }
};

// Export just the placed block, without players or ticketed neighbors.
std::filesystem::path save_block(const column_fixture::Directory& dir, const VersionBundle& bundle, const WorldDump& state,
                                 const BlockEntity& box) {
    WorldDump world;
    world.entity_namespace = state.entity_namespace;
    world.next_entity_id = 1;
    auto& level = world.level(DimensionId::overworld);
    level.chunks.push_back({.pos = {0, 0}});
    level.blocks.emplace_back(target, state_at(state, target).raw());
    level.next_block_entity_order = box.order + 1;
    level.block_entities.emplace_back(target, box);
    const auto path = dir.root / "saved";
    const auto saved = server::anvil::export_world(world, bundle, path, {.expected_entity_namespace = world.entity_namespace});
    require(saved.has_value(), saved ? "" : saved.error());
    return path;
}

CIRCUIT_TEST("placed items merge the offhand lodestone result into the selected hotbar stack first") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        PlacementTrial trial(bundle);
        trial.step({place(floor_cell, registry_block("lodestone")), SetPlayerSlot{builder, hotbar_first, {items::compass, 1}}, put});
        const auto tracked = trial.strict->dump().players.front().slots[hotbar_first];
        require(!tracked.components.empty(), "one linked compass");
        auto use = put;
        use.slot = offhand_slot;
        trial.step({PlayerResume{builder, 1}, SetPlayerSlot{builder, hotbar_first + 1, tracked},
                    SetPlayerSlot{builder, offhand_slot, {items::compass, 2}}, use});
        const auto slots = trial.strict->dump().players.front().slots;
        require(slots[hotbar_first] == tracked && slots[hotbar_first + 1].same_kind(tracked) &&
                slots[hotbar_first + 1].count == 2 && slots[offhand_slot] == ItemStack{items::compass, 1},
                "selected slot 37 has priority over slot 36");
    }
}

CIRCUIT_TEST("placed items let a lodestone replace an explicit tracker removal with a valid tracker") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto type = codec->type_id("lodestone_tracker").value();
        const auto removed = ComponentPatch::make(bundle.protocol, {}, {type}, {});
        require(codec->check(removed, {}).has_value(), "valid input with an explicit removal");
        PlacementTrial trial(bundle);
        trial.step({place(floor_cell, registry_block("lodestone")),
                    SetPlayerSlot{builder, hotbar_first, {items::compass, 1, 0, removed}}, put});
        const auto compass = trial.strict->dump().players.front().slots[hotbar_first];
        require(compass.components.added().size() == 1 && compass.components.added().front().type == type &&
                compass.components.removed().empty() && codec->check(compass.components, {}).has_value(),
                "the output compass can be sent and read back");
    }
}

CIRCUIT_TEST("placed items let a spawn egg configure an empty player-placed spawner") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        for (auto creative : {false, true}) {
            PlacementTrial trial(bundle);
            auto use = put;
            use.survival = !creative;
            if (creative) trial.step({PlayerMode{builder, 1}});
            trial.step({SetPlayerSlot{builder, hotbar_first, {items::spawner, 1}}, use});
            const auto before = trial.strict->dump();
            const auto* cage = block_entity_at(before, target);
            require(cage && !cage->spawner, "placed with no mob");
            use.pos = target;
            const ItemStack egg{items::pig_spawn_egg, 1};
            trial.step({SetPlayerSlot{builder, hotbar_first, egg}, use});
            const auto after = trial.strict->dump();
            const auto* configured = block_entity_at(after, target);
            require(configured && configured->order == cage->order && configured->spawner &&
                    configured->spawner->species == AnimalSpecies::pig && configured->valid_spawner() &&
                    after.players.front().slots[hotbar_first] == (creative ? egg : ItemStack{}) &&
                    of_kind(trial.strict->trace(), TraceKind::spawner_reset).size() == 1,
                    "configure the existing record, spending one egg in survival");
        }
    }
}

CIRCUIT_TEST("placed items keep names on lecterns, ender chests, comparators, daylight detectors and shelves") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        runtime::EngineOptions options;
        options.data = server::load_server_data(bundle, {jar, {}}).value().game;
        for (const auto kind : {items::lectern, items::ender_chest, items::comparator, items::daylight_detector, items::chiseled_bookshelf}) {
            PlacementTrial trial(bundle, options);
            auto stack = named(kind, 1, "Hoard", 0, bundle.protocol);
            if (kind == items::lectern || kind == items::ender_chest) {
                const std::vector<ItemStack> slots{{kind == items::lectern ? items::writable_book : items::diamond, 1}};
                stack.components = options.data->with_container(stack.components, slots).value();
            }
            trial.step({SetPlayerSlot{builder, hotbar_first, stack}, put});
            const auto state = trial.strict->dump();
            const auto* box = block_entity_at(state, target);
            require(box && box->components == stack.components && std::ranges::all_of(box->slots, &ItemStack::empty),
                    "item components survive without filling a slot");
            column_fixture::Directory dir;
            const auto path = save_block(dir, bundle, state, *box);
            const auto column = column_fixture::read(path);
            const auto& row = column.find("block_entities")->items().at(0);
            require(!row.find("CustomName") && row.find("components") && row.find("components")->find("minecraft:custom_name"),
                    "the recorded name stays in components");
        }
    }
}

CIRCUIT_TEST("placed items keep a jukebox container separate from its record through Anvil") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        runtime::EngineOptions options;
        options.data = data.game;
        PlacementTrial trial(bundle, options);
        const std::vector<ItemStack> contents{{items::music_disc_13, 1}};
        const auto patch = data.game->with_container({}, contents).value();
        trial.step({SetPlayerSlot{builder, hotbar_first, {items::jukebox, 1, 0, patch}}, put});
        const auto state = trial.strict->dump();
        const auto* box = block_entity_at(state, target);
        require(box && box->jukebox_ticks && box->slots.front().empty() && box->components == patch,
                "the container is an item component, not a playable record");
        const server::Wire wire(bundle.protocol, data.components);
        const auto seen = view::block_data_source(*box, state_at(state, target), target, *protocol::ContentTables::for_protocol(bundle.protocol), wire);
        require(seen && !seen->find("RecordItem") && seen->find("components") &&
                seen->find("components")->find("minecraft:container"), "inspect the unplayed disc");

        column_fixture::Directory dir;
        const auto path = save_block(dir, bundle, state, *box);
        const auto loaded = server::anvil::import_world(path, bundle, {.entity_namespace = state.entity_namespace, .read_flat_biome = true});
        require(loaded && loaded->state.overworld().block_entities.at(0).second == *box, "typed jukebox and component round trip");
    }
}

CIRCUIT_TEST("placed items keep campfire components and refuse food that cannot fit") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        runtime::EngineOptions options;
        options.data = server::load_server_data(bundle, {jar, {}}).value().game;
        for (const auto kind : {items::campfire, items::soul_campfire}) {
            PlacementTrial trial(bundle, options);
            auto use = put;
            use.slot = offhand_slot;
            const auto name = named(kind, 1, "Hoard", 0, bundle.protocol).components;
            std::vector<ItemStack> slots(5);
            slots[3] = {items::beef, 1};
            const auto give = [&] {
                const ItemStack stack{kind, 1, 0, options.data->with_container(name, slots).value()};
                trial.step({SetPlayerSlot{builder, offhand_slot, stack}});
                return stack;
            };
            for (auto extra : {ItemStack{items::stone, 1}, ItemStack{}}) {
                slots[4] = extra;
                if (extra.empty()) slots[0] = {items::stone, 65};
                const auto stack = give();
                trial.step({use});
                const auto state = trial.strict->dump();
                require(state_at(state, target).is_air() && !block_entity_at(state, target) &&
                        state.players.front().slots[offhand_slot] == stack &&
                        of_kind(trial.strict->trace(), TraceKind::command_rejected).size() == 1,
                        "a fifth position or an invalid stack leaves the entire item in hand");
            }
            slots.resize(4);
            slots[0] = {};
            give();
            trial.step({place(target, blocks::water_source()), use});
            const auto state = trial.strict->dump();
            const auto* be = block_entity_at(state, target);
            require(be && be->campfire && be->slots == slots && be->components == name &&
                    state.players.front().slots[offhand_slot].empty(), "one copy of the food on the unlit fire");
            const storage::Checkpoint saved{std::string(bundle.id), std::string(portal_rules), 41, state, {}};
            require(storage::decode_checkpoint(storage::encode_checkpoint(saved)).value() == saved, "named campfire survives a checkpoint");
            trial.step({PlayerBreak{builder, target, true}});
            const auto broken = trial.strict->dump();
            require(state_at(broken, target) == blocks::water_source() && count_items(broken, items::beef) == 1,
                    "one uncooked item and the source water remain");
        }
    }
}

CIRCUIT_TEST("placed items reserve enough block entity orders for the entire placement") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        for (const auto name : {"chest", "enchanting_table", "red_bed"}) {
            const auto order = std::string_view(name) == "red_bed" ? UINT64_MAX - 1 : UINT64_MAX;
            PlacementTrial trial(bundle, {}, order);
            const ItemStack item{items::by_name(std::string("minecraft:") + name).value(), 1};
            trial.step({SetPlayerSlot{builder, hotbar_first, item}, put});
            const auto refused = of_kind(trial.strict->trace(), TraceKind::command_rejected);
            const auto state = trial.strict->dump();
            require(refused.size() == 1 && refused[0].b == std::to_underlying(ErrorCode::counter_overflow) &&
                    state_at(state, target).is_air() && state.overworld().block_entities.empty() &&
                    state.overworld().next_block_entity_order == order && state.players.front().slots[hotbar_first] == item,
                    "no partial placement or counter wrap");
        }
    }
}

CIRCUIT_TEST("placed items require room in both directions when a bed turns at a column edge") {
    constexpr BlockPos edge{2, 2, -32};
    constexpr auto level = DimensionId::overworld;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        runtime::EngineOptions options;
        options.data = server::load_server_data(bundle, {jar, {}}).value().game;
        PlacementTrial trial(bundle, options);
        const auto type = protocol::ComponentCodec::for_protocol(bundle.protocol)->type_id("block_state").value();
        const auto facing = protocol::Writer{}.varint(1).string("facing").string("east").take();
        const ItemStack bed{items::by_name("minecraft:red_bed").value(), 1, 0,
                            ComponentPatch::make(bundle.protocol, {{type, facing}}, {}, {})};
        auto use = put;
        use.pos = edge.relative(Direction::down);
        trial.step({place(use.pos, blocks::stone()), SetPlayerSlot{builder, hotbar_first, bed}});
        require(trial.strict->block(level, edge).has_value() && !trial.strict->block(level, edge.relative(Direction::north)),
                "the player's direction crosses into an unloaded column");
        trial.step({use});
        const auto state = trial.strict->dump();
        const auto refused = of_kind(trial.strict->trace(), TraceKind::command_rejected);
        require(refused.size() == 1 && refused[0].b == std::to_underlying(ErrorCode::unloaded_chunk) &&
                state.players.front().slots[hotbar_first] == bed && state_at(state, edge).is_air() &&
                state_at(state, edge.relative(Direction::east)).is_air(), "neither half placed, bed still in hand");
    }
}

CIRCUIT_TEST("placed items stay protected from a stale strike across command prefixes") {
    constexpr PlayerKey miner{24, 84};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        PlacementTrial split(bundle), whole(bundle);
        for (auto* trial : {&split, &whole})
            trial->step({place({3, 1, 3}, blocks::stone()), PlayerPresence{miner, {3.5, 2, 3.5}}, PlayerMode{miner, 0},
                         SetPlayerSlot{builder, hotbar_first, {items::obsidian, 1}}});
        const PlayerBreak strike{miner, target, true};
        const auto prefix = split.admit({put});
        (void)split.strict->apply_command_prefix(prefix);
        (void)split.oracle->apply_command_prefix(prefix);
        split.step({strike});
        whole.step({put, strike});
        require(state_at(split.strict->dump(), target) == blocks::obsidian() &&
                split.strict->dump() == whole.strict->dump() && split.strict->trace() == whole.strict->trace() &&
                split.strict->changes() == whole.strict->changes(), "the replay of the whole tick keeps the same block");
        split.step({strike});
        require(state_at(split.strict->dump(), target).is_air(), "the next tick starts a fresh mining decision");
    }
}

CIRCUIT_TEST("placed items only report a creative break for halves that exist") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        PlacementTrial trial(bundle);
        trial.step({PlayerMode{builder, 1}});
        const auto top = blocks::door(blocks::DoorKind::oak, Direction::north, true);
        const auto foot = registry_block("red_bed", {{"part", "foot"}, {"facing", "north"}});
        const auto flower = registry_block("sunflower", {{"half", "upper"}});
        for (auto half : {top, foot, flower}) {
            trial.step({place(target, half), PlayerBreak{builder, target, false}});
            const auto effects = of_kind(trial.strict->trace(), TraceKind::level_event);
            require(effects.size() == 1 && effects[0].pos == target && effects[0].a == 2001 &&
                    effects[0].b == half.raw() && effects[0].c == 4, "no break of stone or air at the missing half");
            require(state_at(trial.strict->dump(), floor_cell) == blocks::stone(), "the floor remains");
        }
    }
}
} // namespace
} // namespace circuit::test

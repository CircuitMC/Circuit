// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/server/anvil.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <cstdlib>
#include <filesystem>
#include <limits>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace storage = circuit::storage;
namespace fs = std::filesystem;

constexpr circuit::entity::Uuid world_id{3, 19};
constexpr BlockPos pos{-3, -17, 40};
struct Temp {
    fs::path root;
    Temp() {
        auto name = (fs::temp_directory_path() / "circuit-target-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "make world directory");
        root = name;
    }
    ~Temp() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

WorldDump queued(BlockState current) {
    WorldDump state;
    state.time = 45;
    state.next_entity_id = 1;
    state.entity_namespace = world_id;
    auto& l = state.level(DimensionId::overworld);
    l.chunks.push_back({.pos = chunk_of(pos), .saved_at = state.time});
    if (!current.is(BlockType::air)) l.blocks.emplace_back(pos, current.raw());
    for (auto name : {"birch_leaves", "oak_leaves", "sand", "pointed_dripstone", "cauldron", "open_eyeblossom"}) {
        const auto i = l.next_suborder++;
        const auto key = registry_tick_target(registry_block(name));
        l.ticks.push_back({TickList::block, {pos, BlockType::other, 44 + i, static_cast<std::int8_t>(i % 3 - 1), i, key}});
    }
    l.ticks.push_back({TickList::fluid, {pos, BlockType::water, 49, -1, l.next_suborder++, fluid_ticks::water}});
    canonicalize(state);
    return state;
}

CIRCUIT_TEST("named jobs survive a removed or replaced block and other jobs in the same cell") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto& previous = **BundleRegistry::select_for_replay(id, player_rules);
        const auto oak = registry_block("oak_leaves", {{"distance", "1"}});
        for (const auto current : {oak, blocks::air(), blocks::stone(), registry_block("dirt")}) {
            Temp temp;
            const auto state = queued(current);
            const auto path = temp.root / "input";
            const auto saved = anvil::export_world(state, bundle, path, {.expected_entity_namespace = world_id});
            require(saved && saved->scheduled_ticks == 7, saved ? "all seven independent names" : saved.error());
            require(!anvil::import_world(path, bundle), "historical conversion cannot silently substitute a stale leaf");
            const anvil::ImportOptions exact{.entity_namespace = world_id, .read_tick_targets = true};
            require(!anvil::import_world(path, previous, exact) &&
                        !anvil::import_world(path, bundle, {.unsupported = anvil::Unsupported::substitute, .read_tick_targets = true}),
                    "a release match alone does not enable the new identity rules");
            const auto read = anvil::import_world(path, bundle, exact);
            require(read && read->report.unsupported.empty() && read->report.scheduled_ticks == 7,
                    read ? "lossless named import" : read.error());
            const auto& l = read->state.overworld();
            require(l.ticks == state.overworld().ticks && l.next_suborder == 7 && l.blocks == state.overworld().blocks,
                    "each block and fluid job retains its name, due time, order and priority in a cold column");
            require(!matches_tick_target(l.ticks.front().tick, current) &&
                        matches_tick_target(l.ticks[1].tick, current) == (current == oak), "matching uses the original name");
            storage::Checkpoint checkpoint{id, std::string(portal_rules), 0, read->state, {}};
            const auto bytes = storage::encode_checkpoint(checkpoint);
            require(checkpoint.state.default_game_mode == 1 && bytes.at(11) == std::byte{123} &&
                    bytes.at(15) == std::byte{89} && bytes.at(19) == std::byte{66} && storage::decode_checkpoint(bytes) == checkpoint,
                    "persist detached targets inside the imported GameType header");
            checkpoint.state.default_game_mode.reset();
            const auto legacy = storage::encode_checkpoint(checkpoint);
            require(legacy.at(11) == std::byte{123} && legacy.at(15) == std::byte{66} && storage::decode_checkpoint(legacy) == checkpoint,
                    "persist detached targets without a mode override");
            const auto copy = temp.root / "second";
            require(anvil::export_world(read->state, bundle, copy, {.expected_entity_namespace = world_id}).has_value(),
                    "export the imported queue again");
            const auto reopened = anvil::import_world(copy, bundle, exact);
            require(reopened && reopened->state == read->state, "same state on a second round trip");
        }
    }
}

CIRCUIT_TEST("named Anvil jobs reject ambiguous or unrepresentable exports without a partial world") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto& previous = **BundleRegistry::select_for_replay(id, player_rules);
        const auto state = queued(registry_block("oak_leaves"));
        Temp temp;
        const auto path = temp.root / "rejected";
        require(!anvil::export_world(state, previous, path, {.expected_entity_namespace = world_id}) &&
                    !anvil::export_world(state, bundle, path), "old rules or missing namespace");
        const auto reject = [&](auto change, std::string_view reason) {
            auto bad = state;
            change(bad.level(DimensionId::overworld));
            const auto result = anvil::export_world(bad, bundle, path, {.expected_entity_namespace = world_id});
            require(!result && result.error().contains(reason) && fs::is_empty(temp.root), reason);
        };
        reject([](auto& l) { l.chunks.clear(); }, "scheduled target without its column");
        reject([](auto& l) { l.ticks[0].tick.registry_target = 0; }, "original registry name");
        reject([](auto& l) { l.ticks[1].tick.registry_target = l.ticks[0].tick.registry_target; }, "duplicate scheduled leaf");
        reject([](auto& l) { l.ticks[0].tick.registry_target = registry_tick_target(registry_block("dirt")); }, "invalid precise");
        reject([](auto& l) { l.ticks[0].tick.pos.y = 320; }, "invalid precise");
        reject([](auto& l) { l.ticks[0].tick.block = BlockType::stone; }, "invalid precise");
        reject([](auto& l) { l.ticks.back().tick.registry_target = l.ticks[0].tick.registry_target; }, "invalid precise");
        reject([](auto& l) { l.ticks[2].tick.due = std::numeric_limits<Tick>::max(); }, "registry tick delay overflow");
    }
}

CIRCUIT_TEST("Anvil checks unkeyed block and fluid delays against the frozen column clock") {
    constexpr Tick limit = std::numeric_limits<std::int32_t>::max();
    constexpr Tick saved = limit + 2;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        for (auto list : {TickList::block, TickList::fluid}) {
            const auto block = list == TickList::block ? blocks::repeater(Direction::east) : blocks::water_source();
            WorldDump state;
            state.time = saved + 10;
            auto& level = state.level(DimensionId::overworld);
            level.chunks.push_back({.pos = chunk_of(pos), .saved_at = saved});
            level.blocks.emplace_back(pos, block.raw());
            level.ticks.push_back({list, {pos, block.type(), 0, 0, level.next_suborder++}});
            for (Tick due : {Tick{0}, Tick{1}, saved + limit, saved + limit + 1}) {
                Temp temp;
                const auto path = temp.root / "pending";
                level.ticks.front().tick.due = due;
                const auto result = anvil::export_world(state, bundle, path);
                if (due == 0 || due > saved + limit) {
                    require(!result && result.error().contains("tick delay overflow") && fs::is_empty(temp.root),
                            "no wrap or partial world beyond either signed limit");
                    continue;
                }
                require(result && result->scheduled_ticks == 1, result ? "one pending tick" : result.error());
                const auto read = anvil::import_world(path, bundle);
                require(read && read->state.overworld().ticks.size() == 1 &&
                        read->state.overworld().ticks.front().tick.due == due + 10, "signed limit survives ten paused turns");
            }
        }
    }
}

CIRCUIT_TEST("Anvil refuses duplicate unkeyed block ticks but keeps different blocks in one cell") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        Temp temp;
        const auto path = temp.root / "pending";
        WorldDump state;
        auto& level = state.level(DimensionId::overworld);
        level.chunks.push_back({.pos = chunk_of(pos)});
        level.blocks.emplace_back(pos, blocks::repeater(Direction::east).raw());
        for (Tick due : {Tick{4}, Tick{5}})
            level.ticks.push_back({TickList::block, {pos, BlockType::repeater, due, 0, level.next_suborder++}});
        const auto bad = anvil::export_world(state, bundle, path);
        require(!bad && bad.error().contains("duplicate scheduled block tick") && fs::is_empty(temp.root),
                "a second due time cannot disambiguate identical block targets");
        level.ticks.back().tick.block = BlockType::redstone_torch;
        const auto saved = anvil::export_world(state, bundle, path);
        require(saved && saved->scheduled_ticks == 2, saved ? "two distinct targets" : saved.error());
        const auto read = anvil::import_world(path, bundle);
        require(read && read->state.overworld().ticks == level.ticks, "both targets survive import");
    }
}

CIRCUIT_TEST("Anvil refuses to drop a hopper or an unkeyed tick without a terrain column") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        Temp temp;
        WorldDump state;
        auto& level = state.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {}});
        const auto reject = [&](std::string_view reason) {
            const auto result = anvil::export_world(state, bundle, temp.root / "missing");
            require(!result && result.error().contains(reason) && fs::is_empty(temp.root), reason);
        };
        level.ticks.push_back({TickList::block, {pos, BlockType::repeater, 4, 0, level.next_suborder++}});
        reject("scheduled target without its column");
        level.ticks.clear();
        level.block_entities.emplace_back(pos, BlockEntity{BlockType::hopper, level.next_block_entity_order++,
                                                         std::vector<ItemStack>(5)});
        reject("block entity without its column");
    }
}

CIRCUIT_TEST("Anvil preserves mixed fluid tick names and enqueue order through a cold save") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        Temp temp;
        auto original = queued(blocks::obsidian());
        auto& level = original.level(DimensionId::overworld);
        level.ticks.clear();
        level.next_suborder = 0;
        for (auto key : {fluid_ticks::lava, fluid_ticks::flowing_water, fluid_ticks::flowing_lava, fluid_ticks::water}) {
            const auto type = fluid_ticks::is_water(key) ? BlockType::water : BlockType::other;
            const auto serial = level.next_suborder++;
            level.ticks.push_back({TickList::fluid, {pos, type, 67 - serial * 6, -1, serial, key}});
        }
        canonicalize(original);
        const auto path = temp.root / "fluids";
        const auto output = anvil::export_world(original, bundle, path, {.expected_entity_namespace = world_id});
        require(output && output->scheduled_ticks == 4, output ? "four jobs" : output.error());
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = world_id, .read_tick_targets = true});
        require(read && read->state.overworld().ticks == original.overworld().ticks,
                read ? "preserve identities and serials even when due order is reversed" : read.error());
        const auto reject = [&](auto alter) {
            auto duplicate = original;
            alter(duplicate.level(DimensionId::overworld).ticks);
            require(!anvil::export_world(duplicate, bundle, temp.root / "invalid", {.expected_entity_namespace = world_id}),
                    "no silent truncation or coalescing");
        };
        reject([](auto& jobs) { jobs[0].tick.due = std::numeric_limits<Tick>::max(); });
        reject([](auto& jobs) { jobs[0].tick.registry_target = fluid_ticks::flowing_water; });
    }
}
} // namespace

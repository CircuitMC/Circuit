// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/server/anvil.hpp>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>
#include <vector>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace fs = std::filesystem;

struct TemporaryWorld {
    fs::path directory;

    TemporaryWorld() {
        auto pattern = (fs::temp_directory_path() / "circuit-bubble-XXXXXX").string();
        require(::mkdtemp(pattern.data()) != nullptr, "create the Anvil test directory");
        directory = pattern;
    }
    ~TemporaryWorld() {
        std::error_code error;
        fs::remove_all(directory, error);
    }
};

// The Anvil adapter handles DataVersion 4440. Both rule bundles can resume
// the same columns and their pending checks after the adapter reads them.
void check_pending_columns(const char* id) {
    const auto& format = **BundleRegistry::select_for_simulation("java-1.21.8");
    const auto& rules = **BundleRegistry::select_for_simulation(id);
    const auto sand = registry_block("soul_sand"), magma = registry_block("magma_block");
    const auto up = registry_block("bubble_column", {{"drag", "false"}});
    const auto down = registry_block("bubble_column", {{"drag", "true"}});
    const auto water = blocks::water_source(), stone = blocks::obsidian();
    const auto engine = make_engine(rules, 5);
    Admissions admit;
    engine->advance(admit({ticket(1, {}, 1)}));
    std::vector<CommandBody> pipes;
    for (int x : {2, 6, 10}) {
        pipes.push_back(place({x, 0, 2}, x == 2 ? sand : stone));
        for (int y = 1; y <= 3; ++y) {
            for (const auto side : {Direction::north, Direction::south, Direction::east, Direction::west})
                pipes.push_back(place(BlockPos{x, y, 2}.relative(side), stone));
            pipes.push_back(place({x, y, 2}, x == 2 ? up : water));
        }
    }
    engine->advance(admit(std::move(pipes)));
    while (engine->time() < 24) engine->advance({});
    engine->advance(admit({place({2, 0, 2}, stone), place({6, 0, 2}, sand), place({10, 0, 2}, magma)}));
    const auto state = engine->dump();
    const auto pending = [](const WorldDump& world, BlockPos pos, Tick due) {
        return std::ranges::count_if(world.overworld().ticks, [&](const auto& entry) {
            return entry.list == TickList::block && entry.tick.pos == pos && entry.tick.block == BlockType::other && entry.tick.due == due;
        }) == 1;
    };
    const auto check_snapshot = [&](const WorldDump& world) {
        require(pending(world, {2, 1, 2}, 29) && pending(world, {6, 0, 2}, 44) && pending(world, {10, 0, 2}, 44),
                "one column and two base checks at their original due times");
        require(state_at(world, {2, 3, 2}) == up && state_at(world, {6, 3, 2}) == water && state_at(world, {10, 3, 2}) == water,
                "the columns are still waiting");
    };
    check_snapshot(state);

    TemporaryWorld temp;
    const auto path = temp.directory / "world";
    const auto written = anvil::export_world(state, format, path, {.level_name = "bubbles", .seed = 5});
    require(written && written->scheduled_ticks == state.overworld().ticks.size(), written ? "saved tick count" : written.error());
    const auto read = anvil::import_world(path, format);
    require(read && read->report.unsupported.empty(), read ? "unsupported content" : read.error());
    require(read->report.scheduled_ticks == written->scheduled_ticks, "all scheduled ticks read back");
    check_snapshot(read->state);

    const auto resumed = restore_engine(rules, 5, read->state);
    Admissions again;
    resumed->advance(again({ticket(1, {}, 1)}));
    const auto loaded = resumed->dump();
    require(pending(loaded, {2, 1, 2}, 30) && pending(loaded, {6, 0, 2}, 45) && pending(loaded, {10, 0, 2}, 45),
            "the first load keeps four and nineteen ticks of delay");
    while (resumed->time() < 29) resumed->advance({});
    require(state_at(resumed->dump(), {2, 3, 2}) == up, "support check still pending");
    resumed->advance({});
    require(state_at(resumed->dump(), {2, 3, 2}) == water, "the unsupported column clears on its due tick");
    while (resumed->time() < 44) resumed->advance({});
    const auto before = resumed->dump();
    require(state_at(before, {6, 3, 2}) == water && state_at(before, {10, 3, 2}) == water, "both bases still pending");
    resumed->advance({});
    const auto after = resumed->dump();
    for (int y = 1; y <= 3; ++y)
        for (int x : {2, 6, 10}) {
            const auto got = state_at(after, {x, y, 2});
            const auto expected = x == 2 ? water : x == 6 ? up : down;
            require(got == expected, std::format("at tick {} ({}, {}, 2) expected {}, got {}, {} checks left, loaded at {}",
                                                 after.time, x, y, expected.raw(), got.raw(), after.overworld().ticks.size(), read->state.time));
        }
}
CIRCUIT_TEST("pending bubble checks through Anvil 4440 with 1.21.4 rules") { check_pending_columns("java-1.21.4"); }
CIRCUIT_TEST("pending bubble checks through Anvil 4440 with 1.21.8 rules") { check_pending_columns("java-1.21.8"); }

// A saved column waits with its remaining delay even while the world
// clock advances elsewhere. A normal water source exercises fluid ticks.
CIRCUIT_TEST("Anvil retains the remaining fluid delay of an unloaded column") {
    const auto& bundle = **BundleRegistry::select_for_simulation("java-1.21.8");
    auto live = make_engine(bundle, 0);
    Admissions admit;
    live->advance(admit({ticket(1, {}, 1)}));
    const BlockPos source{2, 1, 2}, outlet{3, 1, 2};
    const auto wall = blocks::stone();
    live->advance(admit({place({1, 1, 2}, wall), place({4, 1, 2}, wall),
                         place({2, 0, 2}, wall), place({2, 1, 1}, wall), place({2, 1, 3}, wall),
                         place({3, 0, 2}, wall), place({3, 1, 1}, wall), place({3, 1, 3}, wall)}));
    while (live->time() < 30) live->advance({});
    live->advance(admit({place(source, blocks::water_source())}));
    live->advance(admit({RemoveTicket{1}}));
    while (live->time() < 130) live->advance({});
    const auto paused = live->dump();
    const auto& level = paused.overworld();
    const auto chunk = std::ranges::find(level.chunks, ChunkPos{}, &LevelDump::Chunk::pos);
    require(chunk != level.chunks.end() && chunk->level == ChunkLevel::unloaded && chunk->saved_at == 33, "column paused");
    require(level.ticks.size() == 1 && level.ticks.front().list == TickList::fluid &&
            level.ticks.front().tick.pos == source && level.ticks.front().tick.due == 35, "two ticks left at unload");

    TemporaryWorld temp;
    const auto path = temp.directory / "world";
    const auto exported = anvil::export_world(paused, bundle, path);
    require(exported && exported->scheduled_ticks == 1, exported ? "one saved fluid tick" : exported.error());
    const auto imported = anvil::import_world(path, bundle);
    require(imported && imported->report.scheduled_ticks == 1, imported ? "one restored fluid tick" : imported.error());
    const auto& restored = imported->state.overworld();
    require(restored.ticks.front().tick.due == 132, "the two ticks were still pending at export");
    auto resumed = restore_engine(bundle, 0, imported->state);
    Admissions again;
    for (int t = 131; t <= 134; ++t) {
        const auto input = t == 131 ? again({ticket(2, {}, 1)}) : std::vector<Command>{};
        live->advance(input);
        resumed->advance(input);
        const auto expected = t < 133 ? blocks::air() : blocks::water_flowing(1);
        require(state_at(live->dump(), outlet) == expected && state_at(resumed->dump(), outlet) == expected,
                std::format("the original and restored channel flow at tick 133, sample {}", t));
    }
}
} // namespace

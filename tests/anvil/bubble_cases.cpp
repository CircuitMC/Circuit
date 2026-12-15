// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/server/anvil.hpp>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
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

// Anvil keys block updates by registry name as well as position. The
// internal tick type alone cannot distinguish these three blocks.
struct NamedCheck {
    const char* name;
    int delay;
    int priority;
};

constexpr NamedCheck old_sand{"minecraft:soul_sand", 3, -2}, current_magma{"minecraft:magma_block", 12, 2};
constexpr BlockPos base{2, 0, 2};

// Write one uncompressed chunk. Building the tick list directly preserves
// the distinct targets and their order, which the simulation cannot emit.
void write_checks(const fs::path& dir, const VersionBundle& bundle, const char* current, std::initializer_list<NamedCheck> checks) {
    using circuit::protocol::nbt::Tag;
    using circuit::protocol::nbt::TagType;
    auto root = Tag::compound();
    root.set("DataVersion", Tag::int_(bundle.data_version));
    root.set("Status", Tag::string("minecraft:full"));
    root.set("xPos", Tag::int_(0));
    root.set("zPos", Tag::int_(0));
    auto palette = Tag::list(TagType::compound);
    for (const auto* name : {"minecraft:air", current, "minecraft:water"}) {
        auto entry = Tag::compound();
        entry.set("Name", Tag::string(name));
        if (std::string_view(name) == "minecraft:water") {
            auto properties = Tag::compound();
            properties.set("level", Tag::string("0"));
            entry.set("Properties", std::move(properties));
        }
        palette.push(std::move(entry));
    }
    std::vector<std::int64_t> words(256);
    words[2] = 1 << 8;  // (2, 0, 2) is the current block
    words[18] = 2 << 8; // (2, 1, 2) is a water source
    auto states = Tag::compound();
    states.set("palette", std::move(palette));
    states.set("data", Tag::long_array(std::move(words)));
    auto section = Tag::compound();
    section.set("Y", Tag::byte(0));
    section.set("block_states", std::move(states));
    auto sections = Tag::list(TagType::compound);
    sections.push(std::move(section));
    root.set("sections", std::move(sections));
    auto ticks = Tag::list(TagType::compound);
    for (const auto& check : checks) {
        auto t = Tag::compound();
        t.set("i", Tag::string(check.name));
        t.set("t", Tag::int_(check.delay));
        t.set("p", Tag::int_(check.priority));
        t.set("x", Tag::int_(base.x));
        t.set("y", Tag::int_(base.y));
        t.set("z", Tag::int_(base.z));
        ticks.push(std::move(t));
    }
    root.set("block_ticks", std::move(ticks));
    circuit::protocol::Writer body, region;
    circuit::protocol::nbt::write_named(body, "", root);
    require(body.size() + 5 <= 4096, "one sector for the chunk");
    region.i32(0x201).raw(std::vector<std::byte>(8192 - 4));
    region.i32(static_cast<std::int32_t>(1 + body.size())).u8(3).raw(body.bytes());
    auto bytes = region.take();
    bytes.resize(3 * 4096);
    std::ofstream file(dir / "region" / "r.0.0.mca", std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    file.close();
    require(file.good(), "write the tick targets");
}

void check_named_ticks(const char* id) {
    const auto& bundle = **BundleRegistry::select_for_simulation(id);
    TemporaryWorld temp;
    const auto path = temp.directory / "input";
    WorldDump seed;
    seed.time = 25;
    require(anvil::export_world(seed, bundle, path).has_value(), "write level metadata");
    const auto check_due = [](const anvil::ImportResult& result, NamedCheck expected) {
        const auto& ticks = result.state.overworld().ticks;
        require(result.report.scheduled_ticks == 1 && ticks.size() == 1, "one pending check");
        const auto& entry = ticks.front();
        require(entry.list == TickList::block && entry.tick.pos == base && entry.tick.block == BlockType::other &&
                entry.tick.due == result.state.time + static_cast<Tick>(expected.delay) && entry.tick.priority == expected.priority,
                std::format("expected {} after {} ticks, got delay {}", expected.name, expected.delay, entry.tick.due - result.state.time));
    };
    const auto reject_stale = [&](const char* name) {
        const auto result = anvil::import_world(path, bundle);
        require(!result && result.error().contains(name), std::format("reject the unrepresentable tick of {}", name));
        const auto replaced = anvil::import_world(path, bundle, {.unsupported = anvil::Unsupported::substitute});
        require(replaced.has_value(), replaced ? "substitute" : replaced.error());
        const auto& kinds = replaced->report.unsupported;
        require(kinds.size() == 1 && kinds.begin()->first.contains(name) && kinds.begin()->second == 1, "report the stale target");
        return *replaced;
    };
    for (bool stale_first : {true, false}) {
        write_checks(path, bundle, current_magma.name, {stale_first ? old_sand : current_magma, stale_first ? current_magma : old_sand});
        const auto result = reject_stale(old_sand.name);
        check_due(result, current_magma);
        const auto saved = temp.directory / (stale_first ? "old-first" : "current-first");
        const auto written = anvil::export_world(result.state, bundle, saved);
        require(written && written->scheduled_ticks == 1, "export the surviving magma tick");
        const auto read = anvil::import_world(saved, bundle);
        require(read && read->report.unsupported.empty(), "strict read after substitution");
        check_due(*read, current_magma);
        auto engine = restore_engine(bundle, 0, read->state);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 1)}));
        while (engine->time() < 37) engine->advance({});
        require(state_at(engine->dump(), {2, 1, 2}) == blocks::water_source(), "no early bubble from the sand tick");
        engine->advance({});
        require(state_at(engine->dump(), {2, 1, 2}) == registry_block("bubble_column", {{"drag", "true"}}),
                "the magma tick creates a dragging column after twelve ticks");
    }
    write_checks(path, bundle, current_magma.name, {old_sand});
    require(reject_stale(old_sand.name).report.scheduled_ticks == 0, "a lone wrong target cannot tick the current block");
    write_checks(path, bundle, current_magma.name, {current_magma, {current_magma.name, 5, -1}});
    check_due(anvil::import_world(path, bundle).value(), current_magma);
    write_checks(path, bundle, "minecraft:obsidian", {old_sand});
    check_due(anvil::import_world(path, bundle).value(), old_sand);
    write_checks(path, bundle, "minecraft:obsidian", {old_sand, current_magma});
    check_due(reject_stale(current_magma.name), old_sand);
}

CIRCUIT_TEST("Anvil keeps the matching scheduled block name on 1.21.4") { check_named_ticks("java-1.21.4"); }
CIRCUIT_TEST("Anvil keeps the matching scheduled block name on 1.21.8") { check_named_ticks("java-1.21.8"); }
} // namespace

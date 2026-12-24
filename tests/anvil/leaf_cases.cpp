// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/protocol/nbt.hpp>
#include <circuit/server/anvil.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace fs = std::filesystem;

struct World {
    fs::path root;
    World() {
        auto name = (fs::temp_directory_path() / "circuit-leaves-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "make world directory");
        root = name;
    }
    ~World() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

BlockState leaf(std::string_view name, int distance) {
    return registry_block(name, {{"distance", std::to_string(distance)}, {"persistent", "true"}, {"waterlogged", "false"}});
}

constexpr BlockPos west{-1, -60, 3}, east{0, -60, 11}, distant{144, -60, 3};

WorldDump frozen() {
    WorldDump state;
    state.time = 100;
    auto& l = state.level(DimensionId::overworld);
    for (const auto pos : {west, east, distant}) l.chunks.push_back({.pos = chunk_of(pos), .saved_at = 50});
    const auto trunk = registry_block("oak_log", {{"axis", "y"}});
    l.blocks = {{west, leaf("oak_leaves", 5).raw()}, {{0, -60, 3}, trunk.raw()},
                {east, leaf("birch_leaves", 6).raw()}, {{-1, -60, 11}, trunk.raw()},
                {distant, leaf("cherry_leaves", 2).raw()}};
    l.ticks = {{TickList::block, {west, BlockType::other, 54, 1, 0}},
               {TickList::block, {east, BlockType::other, 54, -1, 1}},
               {TickList::block, {distant, BlockType::other, 49, 0, 2}}};
    l.next_suborder = 3;
    canonicalize(state);
    return state;
}

WorldDump round_trip(const VersionBundle& bundle, const WorldDump& state, std::size_t pending) {
    World temp;
    const auto path = temp.root / "saved";
    const auto written = anvil::export_world(state, bundle, path);
    require(written && written->scheduled_ticks == pending, written ? "all checks written" : written.error());
    const auto read = anvil::import_world(path, bundle);
    require(read && read->report.unsupported.empty() && read->report.scheduled_ticks == pending,
            read ? "all checks restored" : read.error());
    require(read->state.overworld().blocks == state.overworld().blocks, "preserve properties at every target");
    return read->state;
}

void cross_border(const VersionBundle& bundle) {
    const auto seed = round_trip(bundle, frozen(), 3);
    const auto& queue = seed.overworld().ticks;
    require(queue.size() == 3 && queue[0].tick.pos == distant && queue[0].tick.due == 99 &&
                queue[1].tick.pos == east && queue[1].tick.due == 104 && queue[1].tick.priority == -1 &&
                queue[2].tick.pos == west && queue[2].tick.due == 104 && queue[2].tick.priority == 1,
            "a signed overdue delay and two ordered delays from the frozen clock");
    for (const auto left_first : {true, false}) {
        const auto engine = restore_engine(bundle, 0, seed);
        Admissions admit;
        const auto a = chunk_of(left_first ? west : east), b = chunk_of(left_first ? east : west);
        engine->advance(admit({AddTicket{1, a, 0, TicketType::player_loading, 33}}));
        engine->advance(admit({AddTicket{2, b, 0, TicketType::player_loading, 33}}));
        const auto loaded = engine->dump();
        require(loaded.overworld().ticks.size() == 3 && loaded.overworld().ticks[1].tick.due == 105 &&
                    loaded.overworld().ticks[2].tick.due == 106,
                "loading one border at a time shifts each delay exactly once");
        while (engine->time() < 105) engine->advance({});
        const auto idle = engine->dump();
        require(idle.overworld().blocks == seed.overworld().blocks && idle.overworld().ticks == loaded.overworld().ticks,
                "loading without simulation does not dispatch even the first due check");
        engine->advance(admit({ticket(3, {}, 1)}));
        require(engine->dump().overworld().ticks == loaded.overworld().ticks, "promotion follows this tick's scheduled phase");
        engine->advance({});
        const auto updated = engine->dump();
        require(state_at(updated, west) == leaf("oak_leaves", 1) && state_at(updated, east) == leaf("birch_leaves", 1),
                "both species read their supporting log across the border");
        require(updated.overworld().ticks.size() == 1 && updated.overworld().ticks[0].tick.pos == distant &&
                    state_at(updated, distant) == leaf("cherry_leaves", 2), "remote owner remains frozen");
        const auto saved = round_trip(bundle, updated, 1);
        const auto reload = restore_engine(bundle, 0, saved);
        Admissions again;
        reload->advance(again({ticket(1, chunk_of(distant), 0)}));
        reload->advance({});
        require(state_at(reload->dump(), distant) == leaf("cherry_leaves", 2), "overdue check waits through first load");
        reload->advance({});
        require(state_at(reload->dump(), distant) == leaf("cherry_leaves", 7) && reload->dump().overworld().ticks.empty(),
                "the saved check runs once the owner can simulate");
    }
}

CIRCUIT_TEST("Anvil leaf checks keep frozen delays and cross both sides of a border") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) cross_border(**BundleRegistry::select_for_simulation(id));
}

struct Entry {
    const char* id;
    int delay;
    int priority{};
};

// Deliberately use named tasks the native queue cannot create, including
// different species and an obsolete target at a single cell.
void write_checks(const fs::path& path, const VersionBundle& bundle, std::string_view current,
                  std::initializer_list<Entry> entries) {
    using circuit::protocol::nbt::Tag;
    using circuit::protocol::nbt::TagType;
    auto root = Tag::compound();
    root.set("DataVersion", Tag::int_(bundle.data_version));
    root.set("Status", Tag::string("minecraft:full"));
    root.set("xPos", Tag::int_(0));
    root.set("zPos", Tag::int_(0));
    auto palette = Tag::list(TagType::compound);
    auto block = Tag::compound();
    block.set("Name", Tag::string(std::string(current)));
    if (current.ends_with("_leaves")) {
        auto properties = Tag::compound();
        properties.set("distance", Tag::string("3"));
        properties.set("persistent", Tag::string("false"));
        properties.set("waterlogged", Tag::string("true"));
        block.set("Properties", std::move(properties));
    }
    auto states = Tag::compound();
    if (current != "minecraft:air") {
        auto air = Tag::compound();
        air.set("Name", Tag::string("minecraft:air"));
        palette.push(std::move(air));
        std::vector<std::int64_t> words(256);
        words.front() = 1; // Only (0, 0, 0) selects the second state.
        states.set("data", Tag::long_array(std::move(words)));
    }
    palette.push(std::move(block));
    states.set("palette", std::move(palette));
    auto section = Tag::compound();
    section.set("Y", Tag::byte(0));
    section.set("block_states", std::move(states));
    auto sections = Tag::list(TagType::compound);
    sections.push(std::move(section));
    root.set("sections", std::move(sections));
    auto tasks = Tag::list(TagType::compound);
    for (const auto& e : entries) {
        auto t = Tag::compound();
        t.set("i", Tag::string(e.id));
        for (auto axis : {"x", "y", "z"}) t.set(axis, Tag::int_(0));
        t.set("t", Tag::int_(e.delay));
        t.set("p", Tag::int_(e.priority));
        tasks.push(std::move(t));
    }
    root.set("block_ticks", std::move(tasks));
    circuit::protocol::Writer body, region;
    circuit::protocol::nbt::write_named(body, "", root);
    require(body.size() + 5 <= 4096, "one sector");
    region.i32(0x201).raw(std::vector<std::byte>(8192 - 4));
    region.i32(static_cast<std::int32_t>(1 + body.size())).u8(3).raw(body.bytes());
    auto raw = region.take();
    raw.resize(3 * 4096);
    std::ofstream file(path / "region" / "r.0.0.mca", std::ios::binary);
    file.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
    file.close();
    require(file.good(), "write named leaf checks");
}

CIRCUIT_TEST("Anvil leaf admission checks names before reserving the registry slot") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        World temp;
        const auto path = temp.root / "input";
        WorldDump state;
        state.time = 80;
        require(anvil::export_world(state, bundle, path).has_value(), "write world metadata");
        constexpr Entry oak{"minecraft:oak_leaves", 12, -2}, birch{"minecraft:birch_leaves", 1},
                        sand{"minecraft:sand", 6, 2};
        const auto reject = [&](std::string_view reason, std::size_t survivors) {
            const auto strict = anvil::import_world(path, bundle);
            require(!strict && strict.error().contains(reason), reason);
            auto partial = anvil::import_world(path, bundle, {.unsupported = anvil::Unsupported::substitute});
            require(partial && partial->report.unsupported.size() == 1 && partial->report.unsupported.at(std::string(reason)) == 1 &&
                        partial->report.scheduled_ticks == survivors, "every omitted target reported");
            return std::move(partial->state);
        };
        for (const auto first : {true, false}) {
            write_checks(path, bundle, oak.id, {first ? birch : oak, first ? oak : birch});
            const auto restored = round_trip(bundle, reject("stale scheduled tick of minecraft:birch_leaves", 1), 1);
            const auto& job = restored.overworld().ticks.front().tick;
            require(job.due == 92 && job.priority == -2, "only the matching oak check survives");
        }
        for (auto absent : {"minecraft:air", "minecraft:obsidian", "minecraft:dirt", "minecraft:birch_leaves"}) {
            write_checks(path, bundle, absent, {oak});
            reject("stale scheduled tick of minecraft:oak_leaves", 0);
        }
        write_checks(path, bundle, sand.id, {oak, sand});
        const auto other = reject("stale scheduled tick of minecraft:oak_leaves", 1);
        require(other.overworld().ticks.front().tick.due == 86, "a wrong leaf cannot steal a falling block's slot");
        write_checks(path, bundle, oak.id, {oak, {oak.id, 1}});
        reject("duplicate scheduled tick of minecraft:oak_leaves", 1);
        for (const auto& invalid : {Entry{oak.id, -81}, Entry{oak.id, 1, 128}}) {
            write_checks(path, bundle, oak.id, {invalid});
            for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                const auto bad = anvil::import_world(path, bundle, {.unsupported = policy});
                if (policy == anvil::Unsupported::reject)
                    require(!bad && bad.error().contains("scheduled leaf delay or priority"), "reject lossy timing");
                else require(bad && bad->report.scheduled_ticks == 0 && bad->report.unsupported.at("scheduled tick") == 1,
                             "name the lossy timing");
            }
        }
    }
}

CIRCUIT_TEST("Anvil leaf export rejects a second job or a delay outside the signed int range") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const auto reject = [&](const WorldDump& state, std::string_view reason) {
            World temp;
            const auto path = temp.root / "invalid";
            const auto result = anvil::export_world(state, bundle, path);
            require(!result && result.error().contains(reason) && !fs::exists(path) && !fs::exists(path.string() + ".partial"),
                    "refused before publishing a partial export");
        };
        auto state = frozen();
        auto& level = state.level(DimensionId::overworld);
        level.ticks.push_back({TickList::block, {west, BlockType::other, 55, 1, level.next_suborder++}});
        reject(state, "duplicate scheduled leaf tick");
        level.ticks.pop_back();
        auto& due = level.ticks.front().tick.due;
        due = 50 + static_cast<Tick>(std::numeric_limits<std::int32_t>::max());
        round_trip(bundle, state, 3);
        ++due;
        reject(state, "scheduled leaf delay");

        state.time = static_cast<Tick>(std::numeric_limits<std::int32_t>::max()) + 2;
        level.chunks.back().saved_at = state.time;
        due = 1;
        const auto oldest = round_trip(bundle, state, 3);
        require(oldest.overworld().ticks.front().tick.due == 1, "retain the most negative representable delay");
        --due;
        reject(state, "scheduled leaf delay");
    }
}
} // namespace

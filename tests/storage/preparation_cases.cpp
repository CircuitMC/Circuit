// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/storage/world_directory.hpp>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#ifdef __linux__
#include <sys/resource.h>
#endif

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
using storage::Checkpoint;
using storage::WorldDirectory;
constexpr auto ow = DimensionId::overworld;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
const Path root = "/prepare";

Checkpoint start(const char* id, int base = 55) {
    const auto& bundle = **BundleRegistry::select_for_simulation(id);
    const auto rules = base == 53 ? bundle.rules->id : base == 54 ? identity_rules : player_rules;
    Checkpoint c{id, std::string(rules), 41, {}, {}};
    c.state.next_entity_id = 1;
    if (base != 53) c.state.entity_namespace = circuit::entity::Uuid{13, 47};
    return c;
}

WorldDirectory open_world(storage::Filesystem& fs, const Checkpoint& c, const Path& at = root) {
    return WorldDirectory(fs, at, c.bundle_id, c.rules_id, c.state.entity_namespace);
}

void add(Checkpoint& c, int x, std::uint32_t generation = 1) {
    c.state.level(ow).chunks.push_back({{x, 0}, generation, ChunkLevel::unloaded, 34, 34});
}

void append(WorldDirectory& dir, Checkpoint& c, std::initializer_list<int> dirty) {
    dir.append({++c.state.time, {}}, true).value();
    std::vector<ChunkKey> keys;
    for (auto x : dirty) keys.push_back({ow, {x, 0}});
    dir.mark_dirty(c.state.time, keys);
}

auto column_writes(const MemoryFilesystem& fs) {
    return std::ranges::count_if(fs.writes(), [](const auto& name) { return name.starts_with("col-"); });
}

void compare(const MemoryFilesystem& a, const MemoryFilesystem& b) {
    const auto files = a.list(root).value();
    require(files == b.list(root).value(), "no unreferenced files after publication");
    for (const auto& file : files)
        require(a.read_file(root / file).value() == b.read_file(root / file).value(), "same bytes for " + file);
}

CIRCUIT_TEST("column preparation never chooses a generation or consumes the live change feed") {
    for (const auto* id : releases) for (int base : {53, 54, 55}) for (bool observe : {false, true}) {
        auto initial = start(id, base);
        add(initial, 0);
        add(initial, 1);
        const auto run = [&](MemoryFilesystem& fs, bool prepare) {
            auto dir = open_world(fs, initial);
            require(!dir.prepare_columns(initial), "not active yet");
            dir.checkpoint_columns(initial).value();
            auto c = initial;
            c.state.level(ow).chunks[0].generation = 2;
            add(c, 2);
            add(c, 3);
            append(dir, c, {0, 2, 3});
            if (prepare) {
                const auto before = fs.read_file(root / "manifest").value();
                const auto count = column_writes(fs);
                require(!dir.prepare_columns(initial), "the hint must be current when submitted");
                auto other = c;
                other.rules_id = "other";
                require(!dir.prepare_columns(other), "wrong rules");
                other = c;
                other.state.entity_namespace = circuit::entity::Uuid{4, 9};
                require(!dir.prepare_columns(other), "wrong namespace");
                c.extras["candidate"] = {std::byte{7}};
                dir.prepare_columns(c).value();
                require(!dir.prepare_columns(c) && dir.logging() && dir.last_tick() == 1, "one pending hint");
                require(column_writes(fs) == count + 3 && fs.read_file(root / "manifest").value() == before,
                        "only changed payloads staged");
                for (bool visible : {false, true}) {
                    auto disk = fs.crashed(nullptr, visible);
                    const auto saved = open_world(disk, c).recover().value().value();
                    require(saved.notes.empty() && saved.checkpoint == initial && saved.inputs == std::vector<TickInput>{{1, {}}},
                            "even visible early files are outside the history");
                }
            }
            // Keep the first change, change a previously clean column, replace
            // one staged version and remove another. Then lose tracking on one run.
            c.extras.clear();
            c.extras["final"] = {std::byte{5}};
            auto& chunks = c.state.level(ow).chunks;
            chunks[1].generation = 2;
            chunks[2].generation = 3;
            chunks.pop_back();
            if (observe) append(dir, c, {1, 2, 3});
            else dir.append({++c.state.time, {}}, true).value();
            const auto writes = column_writes(fs);
            std::string warning = "stale";
            dir.checkpoint_columns(c, &warning).value();
            require(warning.empty() && column_writes(fs) == writes + (prepare ? 2 : 3), "reuse requires identical bytes");
            auto disk = fs.crashed();
            const auto saved = open_world(disk, c).recover().value().value();
            require(saved.notes.empty() && saved.checkpoint == c && saved.inputs.empty(), "latest state wins");
        };
        MemoryFilesystem with, without;
        run(with, true);
        run(without, false);
        compare(with, without);
    }
}

CIRCUIT_TEST("column preparation reports errors and the actual save verifies every candidate again") {
    for (auto id : releases) {
        auto c = start(id);
        MemoryFilesystem fs;
        auto dir = open_world(fs, c);
        dir.checkpoint_columns(c).value();
        add(c, 0);
        append(dir, c, {0});
        fs.fail_once(fs.operations(), "preparation failed");
        dir.prepare_columns(c).value();
        require(dir.logging(), "preparation failures leave the log active");
        std::string warning;
        dir.checkpoint_columns(c, &warning).value();
        require(warning == "preparation failed", "the full save retried and reported the failed hint");
        add(c, 1);
        append(dir, c, {1});
        const auto manifest = fs.read_file(root / "manifest").value();
        dir.prepare_columns(c).value();
        const auto file = root / Path(fs.writes().back()).replace_extension();
        require(file.filename().string().starts_with("col-"), "staged a column");
        auto* bytes = fs.bytes(file);
        require(bytes && !bytes->empty(), "staged entry");
        bytes->front() ^= std::byte{1};
        const auto damaged = *bytes;
        require(!dir.checkpoint_columns(c, &warning) && warning.empty(), "a successful hint cannot vouch for later bytes");
        dir.prepare_columns(c).value();
        require(!dir.checkpoint_columns(c, &warning) && warning.contains("conflicting column"), "both writes reject a conflict");
        require(fs.read_file(file).value() == damaged && fs.read_file(root / "manifest").value() == manifest,
                "retain the conflict and the prior manifest");
        fs.remove(file).value();
        dir.checkpoint_columns(c, &warning).value();
        require(warning.empty(), "retry consumes no stale error");
        auto recovered = fs.crashed();
        require(open_world(recovered, c).recover().value().value().checkpoint == c, "retry saved the requested bytes");
    }
}

CIRCUIT_TEST("column preparation cannot repair a damaged slot or hide an unfinished input") {
    auto initial = start("java-1.21.8");
    MemoryFilesystem fs;
    auto dir = open_world(fs, initial);
    dir.checkpoint_columns(initial).value();
    auto c = initial;
    add(c, 0);
    append(dir, c, {0});
    dir.prepare_columns(c).value();
    const auto file = Path(fs.writes().back()).replace_extension();
    dir.checkpoint_columns(c).value();
    auto* bytes = fs.bytes(root / file);
    require(bytes && !bytes->empty(), "staged column exists");
    bytes->front() ^= std::byte{1};
    const auto damaged = *bytes;
    dir.prepare_columns(c).value();
    const auto fallback = dir.recover().value().value();
    require(fallback.checkpoint == initial && !fallback.notes.empty() && fallback.inputs == std::vector<TickInput>{{1, {}}},
            "fallback keeps the full input history");
    require(!dir.prepare_columns(c) && fs.read_file(root / file).value() == damaged, "no preparation before replay");
    dir.checkpoint_columns(c).value();
    require(fs.read_file(root / ("damaged-" + file.string())).value() == damaged, "normal repair archives damaged content");

    add(c, 1);
    append(dir, c, {1});
    dir.prepare_columns(c).value();
    fs.fail_once(fs.operations(), "short append");
    require(!dir.append({3, {}}, true) && !dir.logging() && !dir.prepare_columns(c), "logging stopped after a failed append");
    const auto recovery = dir.recover().value().value();
    require(!recovery.notes.empty() && recovery.inputs == std::vector<TickInput>{{2, {}}} &&
            recovery.checkpoint.state.time == 1, "recovery discards only the failed tail");
    dir.checkpoint_columns(c).value();
    auto disk = fs.crashed();
    require(open_world(disk, c).recover().value().value().checkpoint == c, "retry after recovery");
}

CIRCUIT_TEST("column preparation interruption leaves only the last generation and its synced input") {
    auto initial = start("java-1.21.4");
    bool finished{};
    for (std::size_t step = 0; step < 48 && !finished; ++step) {
        MemoryFilesystem fs;
        auto dir = open_world(fs, initial);
        dir.checkpoint_columns(initial).value();
        auto c = initial;
        add(c, 0);
        add(c, 1);
        append(dir, c, {0, 1});
        fs.crash_at(fs.operations() + step);
        dir.prepare_columns(c).value();
        std::string warning;
        finished = dir.checkpoint_columns(c, &warning).has_value();
        for (bool visible : {false, true}) {
            auto disk = fs.crashed(nullptr, visible);
            const auto saved = open_world(disk, c).recover().value().value();
            if (saved.checkpoint == initial)
                require(!finished && saved.inputs == std::vector<TickInput>{{1, {}}}, "replay after interrupted publication");
            else
                require(saved.checkpoint == c && saved.inputs.empty(), "complete generation with both columns");
        }
    }
    require(finished, "visited the complete publication sequence");
}

struct DiskWorld {
    storage::PosixFilesystem fs;
    Path path;
    DiskWorld() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-prepare-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "temporary world");
        path = name;
    }
    ~DiskWorld() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

CIRCUIT_TEST("column preparation on POSIX joins before recovery, save and releasing the lock") {
    for (int finish : {0, 1, 2}) {
        DiskWorld disk;
        auto initial = start("java-1.21.8");
        auto c = initial;
        for (int x = 0; x < 35; ++x) add(c, x);
        std::vector<TickInput> inputs;
        {
            auto dir = open_world(disk.fs, c, disk.path);
            dir.checkpoint_columns(initial).value();
            dir.prepare_columns(c).value();
            require(!dir.prepare_columns(c), "the second hint is rejected without waiting");
            for (int i = 0; i < 8; ++i) {
                inputs.push_back({++c.state.time, {}});
                dir.append(inputs.back(), i == 7).value();
                dir.mark_dirty(c.state.time, {});
            }
            if (finish == 1) {
                const auto saved = dir.recover().value().value();
                require(saved.checkpoint == initial && saved.inputs == inputs, "recovery joins without publication");
            }
            if (finish == 2) {
                c.state.level(ow).chunks.back().generation = 2;
                std::string warning;
                dir.checkpoint_columns(c, &warning).value();
                require(warning.empty(), "POSIX preparation completed");
            }
        }
        auto reopened = open_world(disk.fs, c, disk.path);
        const auto saved = reopened.recover().value().value();
        if (finish == 2) require(saved.checkpoint == c && saved.inputs.empty(), "latest generation");
        else require(saved.checkpoint == initial && saved.inputs == inputs, "only WAL inputs before publication");
        reopened.checkpoint_columns(c).value();
        const auto files = disk.fs.list(disk.path).value();
        for (const auto& file : files)
            require(!file.ends_with(".tmp"), "no unfinished worker can race a subsequent owner");
    }
}

#ifdef __linux__
CIRCUIT_TEST("column preparation yields to the WAL under a low descriptor limit") {
    DiskWorld disk;
    auto c = start("java-1.21.8");
    auto dir = open_world(disk.fs, c, disk.path);
    dir.checkpoint_columns(c).value();
    add(c, 0);
    rlimit prior{};
    require(::getrlimit(RLIMIT_NOFILE, &prior) == 0, "read descriptor limit");
    auto low = prior;
    low.rlim_cur = std::min<rlim_t>(prior.rlim_cur, 47);
    require(::setrlimit(RLIMIT_NOFILE, &low) == 0, "set soft descriptor limit");
    struct Restore {
        rlimit original;
        ~Restore() { (void)::setrlimit(RLIMIT_NOFILE, &original); }
    } restore{prior};
    dir.prepare_columns(c).value();
    append(dir, c, {0});
    std::string warning;
    dir.checkpoint_columns(c, &warning).value();
    require(warning.contains("descriptor") && dir.logging(), "actual save and WAL still succeed");
    const auto saved = dir.recover().value().value();
    require(saved.notes.empty() && saved.checkpoint == c, "durable current generation");
}
#endif

} // namespace

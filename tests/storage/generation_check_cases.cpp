// SPDX-License-Identifier: AGPL-3.0-only
// A saved generation replaces the fallback only once it was read back.
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <latch>
#include <new>
#include <system_error>
#include <thread>

namespace {
using namespace circuit::test;
using namespace std::chrono_literals;
namespace storage = circuit::storage;
namespace runtime = circuit::runtime;
using storage::Checkpoint;
using storage::GenerationCheck;
using storage::WorldDirectory;
constexpr auto versions = std::array{"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid ns{17, 23};

struct Temp {
    std::filesystem::path path;
    Temp() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-checks-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create a temporary world");
        path = name;
    }
    ~Temp() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

// A world of a few columns in which every tick places one block.
struct History {
    const char* id;
    const VersionBundle& bundle;
    storage::Filesystem& fs;
    Path root;
    std::unique_ptr<runtime::Engine> engine;
    WorldDirectory dir;
    std::uint64_t admission{};

    History(const char* version, storage::Filesystem& files, Path at)
        : id(version), bundle(**BundleRegistry::select_for_replay(version, player_rules)), fs(files), root(std::move(at)),
          dir(files, root, version, std::string(player_rules), ns) {
        Checkpoint first{id, std::string(player_rules), 7, {}, {}};
        first.state.entity_namespace = ns;
        first.state.next_entity_id = 1;
        engine = runtime::server_engine_factory()(bundle, 7, {}, &first.state);
    }
    Checkpoint now() const { return {id, std::string(player_rules), 7, engine->dump(), {}}; }
    void save() {
        const auto done = dir.checkpoint_columns(now());
        require(done.has_value(), done ? "" : done.error());
    }
    void tick() {
        std::vector<Command> commands;
        const auto t = static_cast<std::int32_t>(engine->time()) + 1;
        if (t == 1) commands.push_back({++admission, AddTicket{1, {}, 0, TicketType::forced}, DimensionId::overworld});
        else commands.push_back({++admission, place({t % 16, 5 + t / 16, 3}, blocks::stone()), DimensionId::overworld});
        dir.append({static_cast<std::uint64_t>(t), commands}, true).value();
        engine->advance(commands);
        dir.mark_dirty(engine->time(), engine->persistence().columns);
    }
    void ticks(int n) { while (n-- > 0) tick(); }
    // What a start makes of a copy of the files: the state after the log.
    circuit::gameplay::WorldDump reopen(std::string_view refused, std::string* base = nullptr) const {
        if (const auto* memory = dynamic_cast<const MemoryFilesystem*>(&fs)) {
            auto disk = memory->crashed();
            return reopen(disk, root, refused, base);
        }
        const auto copy = Path(root.string() + "-copy");
        std::filesystem::remove_all(copy);
        std::filesystem::create_directory(copy);
        // The helper may be removing files that no manifest names any more.
        const auto names = fs.list(root).value();
        for (const auto& name : names) {
            std::error_code gone;
            if (name != "session.lock") std::filesystem::copy_file(root / name, copy / name, gone);
            require(!gone || !fs.exists(root / name), "copy " + name);
        }
        storage::PosixFilesystem files;
        return reopen(files, copy, refused, base);
    }
    circuit::gameplay::WorldDump reopen(storage::Filesystem& files, const Path& at, std::string_view refused, std::string* base) const {
        WorldDirectory reader(files, at, id, std::string(player_rules), ns);
        auto r = reader.recover({}, 1, {}, refused);
        require(r.has_value() && r->has_value(), r ? "no world" : r.error());
        if (base) *base = reader.trusted_generation();
        auto replay = runtime::server_engine_factory()(bundle, 7, {}, &(**r).checkpoint.state);
        for (const auto& input : (**r).inputs) replay->advance(input.commands);
        return replay->dump();
    }
};

GenerationCheck refusing() {
    return {{}, {}, [](Checkpoint) -> storage::Status { return std::unexpected("two of a kind"); }};
}
GenerationCheck accepting() {
    return {{}, {}, [](Checkpoint) -> storage::Status { return {}; }};
}

CIRCUIT_TEST("any number of refused saves in a row leaves the last proven generation and its whole log") {
    for (auto version : versions) {
        MemoryFilesystem fs;
        History h(version, fs, "/checked");
        bool good = true;
        h.dir.check_generations([&] { return good ? accepting() : refusing(); });
        h.save();
        h.ticks(5);
        h.save();
        const auto proven = h.dir.trusted_generation();
        require(proven.starts_with("gen-00000000000000000005"), "the second save was read back: " + proven);
        std::string fallback;
        while (const auto r = h.dir.next_report()) {
            require(r->trusted && !r->refused && r->reason.empty(), "good reports");
            fallback = r->fallback;
        }
        require(fallback.starts_with("gen-00000000000000000000"), "the save before it: " + fallback);
        good = false;
        for (int i = 0; i < 4; ++i) {
            h.ticks(3);
            h.save();
            const auto r = h.dir.next_report();
            require(r && !r->trusted && r->refused && r->reason == "two of a kind" && r->fallback == fallback &&
                    r->tick == h.engine->time() && !h.dir.next_report(), "each refusal is reported once");
            require(h.dir.trusted_generation() == proven && fs.exists(h.root / proven), "the fallback stays");
            require(fs.exists(h.root / storage::unreadable_name(r->name)), "a start can tell why");
            // After a crash, from the refused state and from the proven one.
            require(h.reopen({}) == h.engine->dump(), "the refused file still decodes");
            std::string base;
            require(h.reopen("refused by the start", &base) == h.engine->dump() && base == fallback, "the log since the fallback is complete");
        }
        h.ticks(2);
        good = true;
        h.save();
        require(h.dir.trusted_generation().starts_with("gen-00000000000000000019") && h.dir.next_report()->trusted, "a good save again");
        std::string base;
        require(h.reopen("refused by the start", &base) == h.engine->dump() && base == proven, "the last proven one took over");
        h.ticks(1);
        h.save();
        const auto names = fs.list(h.root).value();
        require(std::ranges::count_if(names, [](const auto& n) { return n.starts_with("gen-"); }) == 2 &&
                std::ranges::count_if(names, [](const auto& n) { return n.starts_with("wal-"); }) == 2 &&
                std::ranges::none_of(names, [](const auto& n) { return n.starts_with("unreadable-"); }), "the bridge of refused saves is gone");
        require(h.reopen("refused by the start") == h.engine->dump(), "and the world still opens");
    }
}

CIRCUIT_TEST("a check that cannot finish proves nothing and refuses nothing") {
    MemoryFilesystem fs;
    History h(versions[1], fs, "/checked");
    h.dir.check_generations(accepting);
    h.save();
    (void)h.dir.next_report();
    const auto proven = h.dir.trusted_generation();
    h.ticks(2);
    h.dir.check_generations([]() -> GenerationCheck { throw std::bad_alloc(); });
    h.save();
    auto r = h.dir.next_report();
    require(r && !r->trusted && !r->refused && r->fallback == proven && !fs.exists(h.root / storage::unreadable_name(r->name)), "no memory");
    h.ticks(2);
    h.dir.check_generations([]() -> GenerationCheck { throw std::system_error(std::make_error_code(std::errc::io_error)); });
    h.save();
    r = h.dir.next_report();
    require(r && !r->trusted && !r->refused && h.dir.trusted_generation() == proven, "no file");
    require(h.reopen({}) == h.engine->dump() && h.reopen("no") == h.engine->dump(), "both ways open");
}

CIRCUIT_TEST("a save, its log and the next saves go on while a check runs") {
    Temp temp;
    storage::PosixFilesystem fs;
    History h(versions[1], fs, temp.path / "world");
    h.save(); // without a check, trusted as written
    const auto first = h.dir.trusted_generation();
    std::latch begun(1), release(1);
    std::atomic<int> checks{};
    std::atomic<std::thread::id> worker{};
    h.dir.check_generations([&] {
        ++checks;
        return GenerationCheck{{}, {}, [&](Checkpoint c) -> storage::Status {
            worker = std::this_thread::get_id();
            if (c.state.time == 4) {
                begun.count_down();
                release.wait();
            }
            return {};
        }};
    });
    h.ticks(4);
    h.save();
    begun.wait();
    require(worker.load() != std::this_thread::get_id(), "on its own thread");
    for (int i = 0; i < 3; ++i) {
        h.ticks(2);
        h.save(); // none of these waits
        require(checks == 1 && h.dir.trusted_generation() == first && fs.exists(h.root / first) && !h.dir.next_report(), "one check at a time");
    }
    require(h.reopen("no") == h.engine->dump(), "the first generation and all of its log");
    release.count_down();
    h.dir.finish_check();
    const auto r = h.dir.next_report(), later = h.dir.next_report();
    require(r && r->trusted && r->tick == 4 && fs.exists(h.root / r->name), "kept until its verdict");
    require(checks == 2 && later && later->trusted && later->tick == 10 && h.dir.trusted_generation() == later->name,
            "then the last of the saves meanwhile, and no other");
    std::string base;
    require(h.reopen("no", &base) == h.engine->dump() && base == r->name, "now the first checked one is the fallback");
    h.ticks(1);
    h.save();
    require(h.reopen("no", &base) == h.engine->dump() && base == r->name, "a save alone retires nothing");
    h.dir.finish_check();
    require(h.reopen("no", &base) == h.engine->dump() && base == later->name, "its proof does");
}

CIRCUIT_TEST("a directory that closes during a check waits for it and proves nothing") {
    Temp temp;
    storage::PosixFilesystem fs;
    const auto root = temp.path / "world";
    circuit::gameplay::WorldDump last;
    std::string first;
    {
        History h(versions[0], fs, root);
        h.save();
        first = h.dir.trusted_generation();
        std::atomic<bool> begun{};
        h.dir.check_generations([&] {
            return GenerationCheck{{}, {}, [&](Checkpoint) -> storage::Status {
                begun = true;
                std::this_thread::sleep_for(200ms);
                return std::unexpected("too late to matter");
            }};
        });
        h.ticks(4);
        h.save();
        while (!begun) std::this_thread::yield();
        last = h.engine->dump();
    }
    History again(versions[0], fs, root);
    std::string base;
    require(again.reopen({}) == last && again.reopen("no", &base) == last && base == first, "both generations open");
    for (const auto& entry : std::filesystem::directory_iterator(root))
        require(!entry.path().filename().string().starts_with("unreadable-"), "an interrupted check writes no verdict");
}

CIRCUIT_TEST("a check finds a damaged file and the next save writes it again") {
    for (const std::string kind : {"col-", "gen-"}) {
        Temp temp;
        storage::PosixFilesystem fs;
        History h(versions[1], fs, temp.path / "world");
        h.save();
        bool damage = false;
        const auto files = [&](std::string_view prefix) {
            std::set<std::string> names;
            for (const auto& entry : std::filesystem::directory_iterator(h.root))
                if (const auto name = entry.path().filename().string(); name.starts_with(prefix)) names.insert(name);
            return names;
        };
        std::set<std::string> before;
        h.dir.check_generations([&] {
            if (damage) {
                for (const auto& name : files(kind)) {
                    if (before.contains(name)) continue;
                    std::fstream file(h.root / name, std::ios::in | std::ios::out | std::ios::binary);
                    file.seekp(40);
                    file.put('\x7f').put('\x01');
                }
            }
            return accepting();
        });
        h.ticks(3);
        h.save();
        h.dir.finish_check();
        require(h.dir.next_report()->trusted, "a good one");
        before = files(kind);
        damage = true;
        h.ticks(3);
        h.save();
        h.dir.finish_check();
        auto r = h.dir.next_report();
        require(r && !r->trusted && r->refused && !r->reason.empty(), kind + ": found");
        std::string base;
        require(h.reopen({}, &base) == h.engine->dump() && base == r->fallback, kind + ": a start falls back by itself");
        damage = false;
        // Without any change in the world.
        h.save();
        h.dir.finish_check();
        r = h.dir.next_report();
        require(r && r->trusted, kind + ": repaired: " + (r ? r->reason : "no report"));
        require(h.reopen({}, &base) == h.engine->dump() && base == r->name, kind + ": and used");
    }
}

// Stops in the middle of one removal, like a busy disk.
struct SlowRemovals final : storage::PosixFilesystem {
    const std::thread::id owner = std::this_thread::get_id();
    std::atomic<bool> hold{}, removing{};
    std::atomic<int> by_owner{}, overlaps{};
    std::latch begun{1}, release{1};
    storage::Status remove(const Path& file) override {
        by_owner += std::this_thread::get_id() == owner;
        removing = true;
        if (hold.exchange(false)) {
            begun.count_down();
            release.wait();
        }
        auto ok = PosixFilesystem::remove(file);
        removing = false;
        return ok;
    }
    storage::Status write_file(const Path& file, std::span<const std::byte> data) override {
        overlaps += std::this_thread::get_id() == owner && removing;
        return PosixFilesystem::write_file(file, data);
    }
};

CIRCUIT_TEST("the thread that ticks never waits for the removal of old files, but a save comes after it") {
    Temp temp;
    SlowRemovals fs;
    History h(versions[1], fs, temp.path / "world");
    h.dir.check_generations(accepting);
    for (int i = 0; i < 3; ++i) {
        h.save();
        h.dir.finish_check();
        h.ticks(2);
    }
    const auto generations = [&] {
        const auto names = fs.list(h.root).value();
        return std::ranges::count_if(names, [](const auto& n) { return n.starts_with("gen-"); });
    };
    require(generations() == 2, "a finished check has removed the older ones");
    fs.hold = true;
    h.save();
    while (!fs.begun.try_wait()) {
        (void)h.dir.next_report();
        std::this_thread::yield();
    }
    for (int i = 0; i < 5; ++i) {
        h.tick(); // hangs here if it waits
        (void)h.dir.next_report();
    }
    require(h.reopen({}) == h.engine->dump(), "the world is complete meanwhile");
    {
        std::jthread later([&] {
            std::this_thread::sleep_for(50ms);
            fs.release.count_down();
        });
        h.save();
    }
    h.dir.finish_check();
    require(!fs.by_owner && !fs.overlaps && generations() == 2, "only the helper removes, and not beside a save");
    require(h.reopen({}) == h.engine->dump() && h.reopen("no") == h.engine->dump(), "both generations are whole");
}

CIRCUIT_TEST("a stop interrupts a check that would take long") {
    Temp temp;
    storage::PosixFilesystem fs;
    History h(versions[0], fs, temp.path / "world");
    h.save();
    const auto proven = h.dir.trusted_generation();
    std::atomic<int> checks{}, interrupted{};
    std::atomic<bool> begun{};
    h.dir.check_generations([&] {
        if (checks++) return accepting();
        auto stop = std::make_shared<const std::atomic<bool>*>();
        return GenerationCheck{{}, {}, [&, stop](Checkpoint) -> storage::Status {
            begun = true;
            while (!**stop) std::this_thread::sleep_for(1ms); // an endless one
            ++interrupted;
            throw std::runtime_error("interrupted");
        }, [stop](const std::atomic<bool>& flag) { *stop = &flag; }};
    });
    h.ticks(2);
    h.save();
    // On a busy host the helper may start long after the save.
    while (!begun) std::this_thread::sleep_for(1ms);
    require(!h.dir.settle_fallback(20ms), "not proven in time");
    require(h.dir.trusted_generation() == proven && fs.exists(h.root / proven), "the older one stays");
    require(h.reopen({}) == h.engine->dump() && h.reopen("no") == h.engine->dump(), "both open");
    h.save();
    h.dir.finish_check();
    require(interrupted == 1 && h.dir.trusted_generation() != proven, "the next one is checked as usual");
    const auto names = fs.list(h.root).value();
    for (const auto& name : names) require(!name.starts_with("unreadable-"), "it says nothing about the file");
}

CIRCUIT_TEST("the construction of an engine ends when its owner gives it up") {
    for (auto version : versions) {
        MemoryFilesystem fs;
        History h(version, fs, "/unused");
        h.engine->advance({{1, AddTicket{1, {}, 0, TicketType::forced}, DimensionId::overworld}});
        const auto state = h.engine->dump();
        std::atomic<bool> stop = false;
        runtime::EngineOptions options;
        options.interrupt = &stop;
        require(runtime::server_engine_factory()(h.bundle, 7, options, &state)->dump() == state, "not interrupted");
        stop = true;
        bool ended = false;
        try { (void)runtime::server_engine_factory()(h.bundle, 7, options, &state); } catch (const runtime::Interrupted&) { ended = true; }
        require(ended, "interrupted");
    }
}

CIRCUIT_TEST("a save repairs a damaged column that its running check has not reported yet") {
    Temp temp;
    storage::PosixFilesystem fs;
    History h(versions[1], fs, temp.path / "world");
    std::latch begun(1), release(1);
    std::atomic<bool> hold = false;
    h.dir.check_generations([&] {
        if (hold.exchange(false)) {
            begun.count_down();
            release.wait();
        }
        return accepting();
    });
    h.save();
    h.dir.finish_check();
    h.ticks(3);
    hold = true;
    h.save();
    begun.wait();
    std::string column;
    for (const auto& entry : std::filesystem::directory_iterator(h.root))
        if (const auto name = entry.path().filename().string(); name.starts_with("col-")) column = name;
    for (int i = 0; i < 2; ++i) { // the second time beside the first archive
        std::ofstream(h.root / column, std::ios::binary | std::ios::trunc) << "damaged";
        // No tick since the last save: every column is compared.
        const auto done = h.dir.checkpoint_columns(h.now());
        if (!done) release.count_down();
        require(done.has_value(), done ? "" : done.error());
    }
    release.count_down();
    require(fs.exists(h.root / ("damaged-" + column)), "kept for diagnosis");
    h.dir.finish_check();
    std::string base;
    require(h.reopen({}, &base) == h.engine->dump() && base == h.dir.trusted_generation(), "the newest save opens by itself");
}

// The damaged file is shared by every save since the change. Without a new
// proof none of them may retire the older one, which has its own copy.
CIRCUIT_TEST("saves that share a damaged column keep the fallback that has its own copy") {
    for (const bool gone : {false, true}) for (const bool noticed : {false, true}) {
        Temp temp;
        storage::PosixFilesystem fs;
        History h(versions[0], fs, temp.path / "world");
        const auto columns = [&] {
            std::set<std::string> names;
            for (const auto& entry : std::filesystem::directory_iterator(h.root))
                if (const auto name = entry.path().filename().string(); name.starts_with("col-")) names.insert(name);
            return names;
        };
        h.dir.check_generations(accepting);
        h.save();
        h.dir.finish_check();
        h.ticks(3);
        h.save();
        h.dir.finish_check();
        const auto old = columns();
        h.ticks(2);
        h.save();
        h.dir.finish_check();
        while (const auto r = h.dir.next_report()) require(r->trusted, "both are good");
        for (const auto& name : columns()) {
            if (old.contains(name)) continue;
            if (gone) std::filesystem::remove(h.root / name);
            else std::ofstream(h.root / name, std::ios::binary | std::ios::trunc) << "damaged";
        }
        // Time passes, but no column changes. Even a restart before the
        // verdict finds the world.
        h.dir.append({h.engine->time() + 1, {}}, true).value();
        h.engine->advance({});
        h.dir.mark_dirty(h.engine->time(), h.engine->persistence().columns);
        h.save();
        require(h.reopen({}) == h.engine->dump(), "the older copy and the log");
        if (noticed) {
            h.dir.finish_check();
            const auto r = h.dir.next_report();
            require(r && r->refused && !r->trusted, "the reused file is read");
            require(h.reopen({}) == h.engine->dump(), "still there");
        }
        for (int i = 0; i < 2; ++i) {
            h.save();
            h.dir.finish_check();
        }
        std::string base;
        std::string newest;
        const auto names = fs.list(h.root).value();
        for (const auto& name : names) if (name.starts_with("gen-")) newest = std::max(newest, name);
        require(h.dir.trusted_generation() == newest, "the newest save is good again");
        require(h.reopen({}, &base) == h.engine->dump() && base == h.dir.trusted_generation(), "and opens by itself");
        require(h.reopen("no") == h.engine->dump(), "as does its fallback");
    }
}
} // namespace

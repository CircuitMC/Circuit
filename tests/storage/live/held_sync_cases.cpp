// SPDX-License-Identifier: AGPL-3.0-only
#include "../../../app/world.hpp"
#include "../../support/check.hpp"
#include "../../support/scenario.hpp"
#include <atomic>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <future>
#include <string_view>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
std::atomic<bool> hold_generations{};
std::atomic<bool> fail_generation{}, fail_log{};
std::atomic<int> held{};
} // namespace

// Holds the publisher at the file that names a generation. The simulation
// never syncs one while it plays. Only this test program replaces the call.
extern "C" int fsync(int fd) {
    if (hold_generations || fail_generation) {
        char path[4096];
        const auto n = ::readlink(("/proc/self/fd/" + std::to_string(fd)).c_str(), path, sizeof path);
        if (n > 0 && std::string_view(path, static_cast<std::size_t>(n)).contains("/gen-")) {
            if (fail_generation.exchange(false)) {
                errno = EIO;
                return -1;
            }
            ++held;
            while (hold_generations) ::usleep(1000);
        }
    }
    return static_cast<int>(::syscall(SYS_fsync, fd));
}

extern "C" int fdatasync(int fd) {
    if (fail_log.exchange(false)) {
        errno = EIO;
        return -1;
    }
    return static_cast<int>(::syscall(SYS_fdatasync, fd));
}

namespace {
using namespace circuit;
using namespace circuit::test;
using namespace std::chrono_literals;
using app::World;
namespace fs = std::filesystem;

struct Directory {
    fs::path path;
    Directory() {
        auto name = (fs::temp_directory_path() / "circuit-held-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create a temporary directory");
        path = name;
    }
    ~Directory() {
        hold_generations = false;
        fail_generation = fail_log = false;
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    app::Config config(const char* version) const {
        auto c = app::parse_config("floor-y=0\nseed=41\ngame-rule.spawnChunkRadius=0\nplayer-rules=v15\n"
                                   "entity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\n");
        c.version = version;
        c.world = path / "world";
        return c;
    }
    app::Config with_pack(const char* version) const {
        auto c = config(version);
        fs::create_directories(path / "base");
        std::ofstream(path / "base/pack.mcmeta")
            << R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"x"}})";
        c.packs.packs = {path / "base"};
        return c;
    }
};

// Starts a save that cannot end.
void hold(World& w) {
    held = 0;
    hold_generations = true;
    w.request_save(w.next_ticket(), {true, true, true});
    while (!held) std::this_thread::sleep_for(1ms);
    require(!w.poll_save(), "the save runs");
}

CIRCUIT_TEST("the first command group of a world waits in the queue for a running save") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Directory directory;
        auto c = directory.config(version);
        c.offline = c.allow_local_commands = true;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        constexpr PlayerKey alex{4, 2};
        World w(c, data, World::Open::play);
        w.commands().admit(ticket(1000, {}, 0)).value();
        w.commands().admit(PlayerPresence{alex, {5.5, 1., 5.5}}).value();
        w.advance();
        hold(w);
        w.commands().admit(PlayerPresence{alex, {9.5, 1., 9.5}}).value();
        auto group = std::async(std::launch::async, [&] { return w.apply_teleports(1100).has_value(); });
        const bool prompt = group.wait_for(10s) == std::future_status::ready;
        hold_generations = false;
        require(prompt && !group.get(), "the simulation does not wait for the save");
        require(w.pending_commands() == 1 && !w.has_open_tick(), "the group keeps its place");
        w.advance();
        require(w.engine().player(alex)->avatar->position == Vec3{9.5, 1., 9.5}, "the next tick runs it");
        w.finish_check();
        w.commands().admit(PlayerPresence{alex, {5.5, 1., 5.5}}).value();
        require(w.apply_teleports(1100).has_value() && w.has_open_tick(), "and after the save a group is applied at once");
    }
}

// The files of a world whose process is killed now.
struct Killed {
    Directory at;
    explicit Killed(const app::Config& live) {
        // The cleanup may take a file away that the copy is about to read.
        for (int again = 50;; --again) try {
            fs::remove_all(at.path / "world");
            fs::copy(live.world, at.path / "world", fs::copy_options::recursive);
            // Files of one moment belong to one manifest.
            const auto manifest = [](const fs::path& world) {
                std::ifstream in(world / "manifest");
                return std::string(std::istreambuf_iterator<char>(in), {});
            };
            if (!again || manifest(at.path / "world") == manifest(live.world)) return;
        } catch (const fs::filesystem_error& e) {
            if (!again || e.code() != std::errc::no_such_file_or_directory) throw;
        }
    }
};

CIRCUIT_TEST("a first command group after an exploration leaves the columns to a save beside the ticks") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Directory directory;
        auto disk = directory.config(version);
        disk.offline = disk.allow_local_commands = true;
        auto memory = disk;
        memory.world.clear();
        const auto data = server::load_server_data(disk.bundle(), {}).value();
        constexpr PlayerKey alex{4, 2};
        World live(disk, data, World::Open::play), reference(memory, data, World::Open::play);
        const auto both = [&](const CommandBody& body) {
            for (auto* w : {&live, &reference}) w->commands().admit(body).value();
        };
        const auto killed = [&](World& expected, const char* when) {
            const Killed image(disk);
            auto c = disk;
            c.world = image.at.path / "world";
            World again(c, data, World::Open::existing);
            require(again.engine().dump() == expected.engine().dump(), std::string("killed ") + when);
        };
        both(ticket(1000, {}, 4));
        both(PlayerPresence{alex, {5.5, 1., 5.5}});
        for (auto* w : {&live, &reference}) w->advance();
        killed(reference, "before the save");

        // The save cannot end, and nobody waits for it.
        held = 0;
        hold_generations = true;
        both(PlayerPresence{alex, {9.5, 1., 9.5}});
        auto group = std::async(std::launch::async, [&] { return live.apply_teleports(1100).has_value(); });
        const bool prompt = group.wait_for(10s) == std::future_status::ready;
        if (!prompt) hold_generations = false;
        require(!group.get() && prompt && live.pending_commands() == 1 && !live.has_open_tick(), "the group keeps its place");
        while (!held) std::this_thread::sleep_for(1ms);
        killed(reference, "while the save runs");
        for (auto* w : {&live, &reference}) w->advance();
        require(live.engine().player(alex)->avatar->position == Vec3{9.5, 1., 9.5}, "the next tick runs it");
        killed(reference, "after a tick beside the save");
        hold_generations = false;
        live.finish_check();
        while (!live.poll_save()) std::this_thread::sleep_for(1ms);
        killed(reference, "between the save and the switch");

        const auto manifest = [&] {
            std::ifstream in(disk.world / "manifest");
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        const auto switched = manifest();
        require(switched.contains("wal19 "), "the save has changed the log format");

        // The reference closes this tick, as a recovery does.
        both(PlayerPresence{alex, {5.5, 1., 5.5}});
        require(live.apply_teleports(1100).has_value() && live.has_open_tick(), "the next group is applied at once");
        require(manifest() == switched, "and writes no checkpoint");
        reference.advance();
        killed(reference, "right after the switch");
        live.advance();
        killed(reference, "after the first tick of the new log");
        require(live.engine().dump() == reference.engine().dump(), "the world of one that never saved");
    }
}

CIRCUIT_TEST("a failed save before the first command group ends the server and holds no group back") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Directory directory;
        auto c = directory.config(version);
        c.offline = c.allow_local_commands = true;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        constexpr PlayerKey alex{4, 2};
        World w(c, data, World::Open::play);
        w.commands().admit(ticket(1000, {}, 4)).value();
        w.commands().admit(PlayerPresence{alex, {5.5, 1., 5.5}}).value();
        w.advance();
        const auto before = w.engine().dump();
        fail_generation = true;
        w.commands().admit(PlayerPresence{alex, {9.5, 1., 9.5}}).value();
        require(!w.apply_teleports(1100), "saved first");
        // The same end as that of a failed autosave.
        std::string reason;
        for (const auto end = std::chrono::steady_clock::now() + 60s; reason.empty() && std::chrono::steady_clock::now() < end;
             std::this_thread::sleep_for(1ms)) try {
            require(!w.apply_teleports(1100), "no group on a failed save");
        } catch (const std::runtime_error& e) { reason = e.what(); }
        require(reason.contains("world save at tick"), "the error reaches the server: " + reason);
        const Killed image(c);
        c.world = image.at.path / "world";
        World again(c, data, World::Open::existing);
        require(again.engine().dump() == before, "every finished tick is kept");
    }
}

CIRCUIT_TEST("a reload of the data packs waits for a save of the old data") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Directory directory;
        const auto c = directory.with_pack(version);
        World w(c, World::Open::play);
        w.advance();
        // Only a stack that changed has to wait: the same data meets any save.
        fs::create_directories(directory.path / "base/data/t/function");
        std::ofstream(directory.path / "base/data/t/function/new.mcfunction") << "say new\n";
        hold(w);
        std::atomic<bool> prepared{};
        auto done = std::async(std::launch::async, [&] {
            return w.reload({"file/base"}, w.next_ticket(), [&](auto) -> storage::Status {
                prepared = true;
                return {};
            });
        });
        std::this_thread::sleep_for(2s);
        const bool early = prepared;
        hold_generations = false;
        done.get().value();
        require(!early && prepared, "the old generation is finished first");
        require(w.checked() && w.checked()->trusted, "and both met their own data");
        for (const auto& file : fs::directory_iterator(c.world))
            require(!file.path().filename().string().starts_with("unreadable-"), "no generation was refused");
        w.advance();
    }
}

CIRCUIT_TEST("an unchanged pack reload cannot acknowledge a failed save or background log sync") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) for (bool log : {false, true}) {
        const Directory directory;
        auto c = directory.with_pack(version);
        c.sync = 2; // the first tick starts a sync without waiting for it
        World w(c, World::Open::play);
        auto reading = w.prepare_reload({"file/base"});
        fail_log = log;
        w.advance();
        if (!log) {
            fail_generation = true;
            w.request_save(w.next_ticket(), {true, true, true});
        }
        auto apply = reading.get();
        bool prepared = false;
        std::string failure;
        try {
            (void)apply(w.next_ticket(), [&](auto) -> storage::Status {
                prepared = true;
                return {};
            });
        } catch (const std::runtime_error& e) {
            failure = e.what();
        }
        require(!prepared && failure.contains(log ? "fdatasync" : "world save at tick 1 failed"),
                "storage failure must escape before client preparation: " + failure);
    }
}
} // namespace

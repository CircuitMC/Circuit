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

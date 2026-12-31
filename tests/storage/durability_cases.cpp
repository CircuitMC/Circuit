// SPDX-License-Identifier: AGPL-3.0-only
// What storage may assume about a log after power loss, a failed sync or a
// failed save, and what it must refuse.
#include "../support/check.hpp"
#include "memory_fs.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/storage/world_directory.hpp>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <format>
#include <iostream>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>

namespace {
// Observes and fails the real syncs of PosixFilesystem in this program.
struct SyncProbe {
    std::mutex mutex;
    std::atomic<bool> active{false};
    std::set<std::string> synced;
    std::string fail_suffix;
};
SyncProbe& sync_probe() {
    static SyncProbe probe;
    return probe;
}
int observed_sync(int fd, long call) {
    auto& probe = sync_probe();
    if (probe.active.load()) {
        char path[4096];
        const auto n = ::readlink(std::format("/proc/self/fd/{}", fd).c_str(), path, sizeof path);
        const std::string name(path, n > 0 ? static_cast<std::size_t>(n) : 0);
        std::lock_guard lock(probe.mutex);
        if (!probe.fail_suffix.empty() && name.ends_with(probe.fail_suffix)) {
            probe.fail_suffix.clear();
            errno = EIO;
            return -1;
        }
        probe.synced.insert(name);
    }
    return static_cast<int>(::syscall(call, fd));
}
} // namespace

extern "C" int fsync(int fd) { return observed_sync(fd, SYS_fsync); }
extern "C" int fdatasync(int fd) { return observed_sync(fd, SYS_fdatasync); }

namespace {
using namespace circuit::contracts;
using circuit::test::MemoryFilesystem;
using circuit::test::require;
namespace storage = circuit::storage;
using storage::Path;
using storage::WorldDirectory;
using Bytes = std::vector<std::byte>;
using Inputs = std::vector<TickInput>;

constexpr auto versions = std::array{"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid space{61, 59};
constexpr std::uint64_t interval = 8;
const std::string rules(player_rules);
const Path root("/durable");

storage::Checkpoint snapshot(std::string id, std::uint64_t tick) {
    circuit::gameplay::WorldDump dump;
    dump.time = tick;
    dump.entity_namespace = space;
    dump.next_entity_id = 1;
    return {std::move(id), rules, 7, std::move(dump), {}};
}

WorldDirectory open_world(storage::Filesystem& fs, const std::string& id, const Path& path = root) {
    return {fs, path, id, rules, space, storage::WalMode::prefixes};
}

// About `commands` times 18 bytes.
TickInput input(std::uint64_t tick, std::uint64_t commands = 20) {
    TickInput in{tick, {}};
    for (std::uint64_t i = 0; i < commands; ++i)
        in.commands.push_back({tick * 100 + i, SetDayTime{static_cast<std::int64_t>(0x0101010101010101 * (tick % 100 + 1) + i)}});
    return in;
}

struct Log {
    MemoryFilesystem disk;
    std::string id;
    Path file;
    std::vector<std::size_t> ends; // offset after each tick, from tick 0
    [[nodiscard]] std::uint64_t ticks() const { return ends.size() - 1; }
};

// Whole ticks 1 to `ticks`, synced at multiples of `interval`. A framed log
// starts with an activation whose prefix is part of tick 1.
Log make_log(const std::string& id, bool framed, std::uint64_t ticks) {
    Log log{{}, id, root / storage::segment_name(0, framed ? 2 : 1), {}};
    auto w = open_world(log.disk, id);
    w.checkpoint_columns(snapshot(id, 0)).value();
    auto opening = input(1);
    if (framed) {
        const TickInput first{1, {opening.commands.front()}};
        opening.commands.erase(opening.commands.begin());
        w.checkpoint_with_prefix(snapshot(id, 0), first).value();
    }
    const auto size = [&] { return log.disk.read_file(log.file).value().size(); };
    log.ends.push_back(size());
    for (std::uint64_t t = 1; t <= ticks; ++t) {
        w.append(t == 1 ? opening : input(t), t % interval == 0 || (framed && t == 1)).value();
        log.ends.push_back(size());
    }
    return log;
}

bool history(const storage::Recovery& r, std::uint64_t ticks) {
    if (r.checkpoint.state.time + r.inputs.size() != ticks) return false;
    for (const auto& in : r.inputs)
        if (in != input(in.tick)) return false;
    return true;
}

void refused(MemoryFilesystem& fs, const std::string& id, std::uint64_t hint, std::string_view what) {
    std::map<std::string, Bytes> before, after;
    for (const auto names = fs.list(root).value(); const auto& n : names) before[n] = fs.read_file(root / n).value();
    {
        auto w = open_world(fs, id);
        const auto r = w.recover({}, hint);
        require(!r, std::format("{}: recovered without part of the synced history", what));
        require(r.error().contains("damaged record") || r.error().contains("invalid frame"), std::format("{}: {}", what, r.error()));
        require(!w.logging() && !w.checkpoint_columns(snapshot(id, 0)), "a refused world cannot be overwritten");
    }
    for (const auto names = fs.list(root).value(); const auto& n : names) after[n] = fs.read_file(root / n).value();
    require(before == after, std::format("{}: a refusal changes no file", what));
}

CIRCUIT_TEST("a zero-filled log tail after power loss does not stop recovery") {
    for (const auto* id : versions) {
        for (const bool framed : {false, true}) {
            const auto log = make_log(id, framed, 9);
            for (const std::size_t zeros : {1, 3, 4, 7, 8, 11, 12, 13, 19, 20, 52, 511, 512, 513, 4096}) {
                auto disk = log.disk.crashed(nullptr);
                // The last tick was never synced: its data is gone with the crash.
                require(disk.read_file(log.file)->size() == log.ends[8], "synced through tick 8");
                disk.append(log.file, Bytes(zeros), true).value();
                auto w = open_world(disk, id);
                const auto r = w.recover({}, interval);
                require(r.has_value(), std::format("{} zeros, framed {}: {}", zeros, framed, r ? "" : r.error()));
                require(history(**r, 8) && !(*r)->notes.empty(), "the synced history and a note on the tail");
                w.checkpoint_columns(snapshot(id, 8)).value();
                w.append(input(9), true).value();
                // The torn segment still serves the fallback.
                disk.write_file(root / std::format("gen-{:020}-{:010}.bin", 8, framed ? 3 : 2), {}).value();
                const auto fallback = w.recover({}, interval);
                require(fallback && history(**fallback, 9), fallback ? "fallback history" : fallback.error());
            }
        }
    }
}

CIRCUIT_TEST("unsynced log sectors can reach the disk in any order without losing the synced history") {
    for (const auto* id : versions) {
        for (const bool framed : {false, true}) {
            // Tick 16 was written but the power failed during its sync.
            const auto log = make_log(id, framed, 16);
            const auto full = log.disk.read_file(log.file).value();
            const auto synced = log.ends[8];
            constexpr auto sector = MemoryFilesystem::sector;
            const auto first = synced / sector, count = (full.size() - 1) / sector - first + 1;
            require(count >= 5 && count < 12, std::format("{} unsynced sectors", count));
            std::size_t images = 0;
            for (std::size_t written = 0; written < std::size_t{1} << count; ++written) {
                auto bytes = full;
                for (std::size_t i = 0; i < count; ++i) {
                    if (written >> i & 1) continue;
                    const auto from = std::max(synced, (first + i) * sector), to = std::min(full.size(), (first + i + 1) * sector);
                    std::fill(bytes.begin() + static_cast<std::ptrdiff_t>(from), bytes.begin() + static_cast<std::ptrdiff_t>(to), std::byte{});
                }
                std::uint64_t intact = 8;
                while (intact < 16 && std::equal(full.begin() + static_cast<std::ptrdiff_t>(log.ends[intact]),
                                                 full.begin() + static_cast<std::ptrdiff_t>(log.ends[intact + 1]),
                                                 bytes.begin() + static_cast<std::ptrdiff_t>(log.ends[intact]))) ++intact;
                for (const std::uint64_t hint : {std::uint64_t{0}, interval}) {
                    auto disk = log.disk.crashed();
                    disk.write_file(log.file, bytes).value();
                    auto w = open_world(disk, id);
                    const auto r = w.recover({}, hint);
                    require(r.has_value(), std::format("framed {}, sectors {:b}: {}", framed, written, r ? "" : r.error()));
                    require(history(**r, intact), std::format("framed {}, sectors {:b}: every intact tick up to {}", framed, written, intact));
                    require((*r)->notes.empty() == (intact == 16), "a loss is reported");
                    ++images;
                }
            }
            std::cout << std::format("  {} images recovered\n", images);
        }
    }
}

CIRCUIT_TEST("log recovery reports intact ticks behind a lost sector and refuses to cross the sync bound") {
    for (const auto id : versions) for (const bool framed : {false, true}) {
        // Off a multiple of 20. Tick 27 may be in the log before the
        // simulation can run it. Even starting tick 28 requires tick 8.
        const auto log = make_log(id, framed, 28);
        auto bytes = log.disk.read_file(log.file).value();
        constexpr auto sector = MemoryFilesystem::sector;
        const auto start = log.ends[7];
        const auto end = (start / sector + 1) * sector;
        std::fill(bytes.begin() + start, bytes.begin() + end, std::byte{});
        const auto image = [&](std::size_t size) {
            auto disk = log.disk.crashed();
            disk.write_file(log.file, std::span(bytes).first(size)).value();
            return disk;
        };
        for (const auto last : {26, 27}) {
            auto disk = image(log.ends[last]);
            auto reader = open_world(disk, id);
            const auto r = reader.recover({}, 20);
            require(r && *r && history(**r, 7), r ? "only the intact prefix" : r.error());
            const auto& notes = (**r).notes;
            require(notes.size() == 1 && notes.front().contains(log.file.filename().string()) &&
                    notes.front().contains("after tick 7") && notes.front().contains(std::format("up to tick {}", last)),
                    "the note identifies the log and the discarded ticks");
        }
        for (const auto size : {log.ends[27] + 1, log.ends[28]}) {
            auto disk = image(size);
            refused(disk, id, 20, "tick 28 started");
        }
        // A bad checksum in tick 7 cannot be explained by the hole in
        // tick 8, even if there is no good record between them.
        bytes[log.ends[6] + (framed ? 8 : 4)] ^= std::byte{1};
        auto disk = image(log.ends[16]);
        refused(disk, id, 20, "unrelated sector");
    }
}

CIRCUIT_TEST("a missing command prefix still proves a barrier when its tail is missing too") {
    for (const auto id : versions) {
        MemoryFilesystem disk;
        const auto file = root / storage::segment_name(0, 2);
        std::size_t from;
        {
            auto w = open_world(disk, id);
            w.checkpoint_columns(snapshot(id, 0)).value();
            w.checkpoint_with_prefix(snapshot(id, 0), input(1)).value();
            w.append({1, {}}, true).value();
            from = disk.read_file(file)->size();
            w.append_prefix(input(2)).value();
            w.append({2, {}}, true).value();
            w.append(input(3), true).value();
        }
        auto& bytes = *disk.bytes(file);
        const auto end = (from / MemoryFilesystem::sector + 1) * MemoryFilesystem::sector;
        std::fill(bytes.begin() + from, bytes.begin() + end, std::byte{});
        refused(disk, id, 20, "the ordinal of tick 3 proves a prefix was synced");
    }
}

CIRCUIT_TEST("damage to synced log history is refused instead of ending the world there") {
    for (const auto* id : versions) {
        for (const bool framed : {false, true}) {
            const auto log = make_log(id, framed, 20);
            const auto damaged = [&](std::uint64_t tick, std::size_t offset, std::byte mask) {
                auto disk = log.disk.crashed();
                auto bytes = log.disk.read_file(log.file).value();
                bytes.at(log.ends[tick - 1] + offset) ^= mask;
                disk.write_file(log.file, bytes).value();
                return disk;
            };
            // The length, checksum, tick and content of any earlier record.
            for (const std::uint64_t tick : {2, 5, 8, 12, 16, 19}) {
                for (const std::size_t offset : {0, 2, 3, 5, 9, 60, 200}) {
                    for (const std::uint64_t hint : {std::uint64_t{0}, interval}) {
                        auto disk = damaged(tick, offset, std::byte{0x40});
                        refused(disk, id, hint, std::format("framed {}, tick {}, byte {}", framed, tick, offset));
                    }
                }
            }
            // A lost sector within the synced part looks like a torn write.
            // A record more than the interval behind it tells the difference.
            for (const std::uint64_t tick : {3, 8, 11}) {
                auto disk = log.disk.crashed();
                auto bytes = log.disk.read_file(log.file).value();
                constexpr auto sector = MemoryFilesystem::sector;
                const auto from = (log.ends[tick - 1] / sector + 1) * sector;
                std::fill_n(bytes.begin() + static_cast<std::ptrdiff_t>(from), sector, std::byte{});
                disk.write_file(log.file, bytes).value();
                refused(disk, id, interval, std::format("framed {}, lost sector near tick {}", framed, tick));
            }
        }
        // Nothing follows the last record of an ordinary log, and it was
        // never synced here. It ends the history, with a note.
        const auto log = make_log(id, false, 20);
        auto disk = log.disk.crashed();
        auto bytes = log.disk.read_file(log.file).value();
        bytes[log.ends[19] + 30] ^= std::byte{1};
        disk.write_file(log.file, bytes).value();
        const auto r = open_world(disk, id).recover({}, interval);
        require(r && history(**r, 19) && (*r)->notes.size() == 1, "a damaged last record can be a torn write");
    }
}

CIRCUIT_TEST("a failed log sync is not followed by confirmed records in the same segment") {
    for (const auto* id : versions) {
        for (const bool framed : {false, true}) {
            auto log = make_log(id, framed, 8);
            auto disk = log.disk.crashed();
            auto w = open_world(disk, id);
            require(w.recover({}, interval).has_value(), "recover");
            w.checkpoint_columns(snapshot(id, 8)).value();
            for (std::uint64_t t = 9; t <= 11; ++t) w.append(input(t), false).value();
            // The save syncs the log first. The kernel drops the data.
            disk.fail_sync_once(disk.operations());
            require(!w.checkpoint_columns(snapshot(id, 11)), "the save reports the error");
            std::uint64_t confirmed = 8;
            for (std::uint64_t t = 12; t <= 14; ++t)
                if (w.append(input(t), true)) confirmed = t;
            {
                auto image = disk.crashed();
                const auto r = open_world(image, id).recover();
                require(r.has_value(), r ? "" : r.error());
                require((*r)->checkpoint.state.time + (*r)->inputs.size() >= confirmed,
                        std::format("tick {} was confirmed durable, but power loss leaves tick {}", confirmed,
                                    (*r)->checkpoint.state.time + (*r)->inputs.size()));
            }
            // The state in memory is still good. Save it to continue.
            if (framed) require(history(*w.recover({}, interval).value(), 11), "prefix logs recover first");
            require(w.last_tick() == 11, "no record was accepted after the error");
            w.checkpoint_columns(snapshot(id, 11)).value();
            w.append(input(12), true).value();
            auto image = disk.crashed();
            const auto r = open_world(image, id).recover({}, interval);
            require(r && (*r)->checkpoint.state.time == 11 && history(**r, 12), "a new generation holds everything");
        }
    }
}

CIRCUIT_TEST("fallback ignores a complete record whose append failed before the next checkpoint") {
    for (const auto* id : versions) {
        MemoryFilesystem disk;
        auto w = open_world(disk, id);
        w.checkpoint_columns(snapshot(id, 0)).value();
        w.append(input(1), true).value();
        disk.fail_sync_once(disk.operations());
        require(!w.append(input(2), true) && !w.logging(), "tick 2 was written but not synced");
        w.checkpoint_columns(snapshot(id, 1)).value();
        const TickInput other{2, {{900, SetDayTime{9}}}};
        w.append(other, true).value();
        disk.write_file(root / std::format("gen-{:020}-{:010}.bin", 1, 2), {}).value();
        const auto r = w.recover({}, interval);
        require(r.has_value(), r ? "" : r.error());
        require((*r)->inputs == Inputs{input(1), other}, "the published history, not the failed record");
    }
}

CIRCUIT_TEST("a rejected or failed save leaves the previous generation and its log recoverable") {
    for (const auto* id : versions) {
        for (const bool framed : {false, true}) {
            const auto log = make_log(id, framed, 8);
            auto disk = log.disk.crashed();
            {
                auto w = open_world(disk, id);
                require(w.recover({}, interval).has_value(), "recover");
                w.checkpoint_columns(snapshot(id, 8)).value();
                for (std::uint64_t t = 9; t <= 11; ++t) w.append(input(t), true).value();
                auto invalid = snapshot(id, 11);
                invalid.state.level(DimensionId::overworld).chunks.push_back({});
                invalid.state.level(DimensionId::overworld).chunks.back().inhabited_time = -1;
                const auto names = disk.list(root).value();
                const auto manifest = disk.read_file(root / "manifest").value();
                bool rejected = false;
                try {
                    rejected = !w.checkpoint_columns(std::move(invalid));
                } catch (const std::invalid_argument&) {
                    rejected = true;
                }
                require(rejected, "the encoder refuses this state");
                require(disk.read_file(root / "manifest").value() == manifest, "the manifest names the previous generation");
                for (const auto& n : names) require(disk.exists(root / n), "no file of the previous generation is removed");
                auto image = disk.crashed();
                const auto r = open_world(image, id).recover({}, interval);
                require(r && history(**r, 11) && (*r)->notes.empty(), "every synced tick survives the rejected save");
                // The owner is not poisoned either.
                w.append(input(12), true).value();
                w.checkpoint_columns(snapshot(id, 12)).value();
            }
            // Fail or crash at each file operation of a save.
            for (std::size_t step = 0, done = 0; !done; ++step) {
                require(step < 64, "a save ends");
                for (const bool crash : {false, true}) {
                    auto copy = disk.crashed();
                    auto w = open_world(copy, id);
                    require(w.recover({}, interval).has_value(), "recover");
                    w.checkpoint_columns(snapshot(id, 12)).value();
                    for (std::uint64_t t = 13; t <= 15; ++t) w.append(input(t), true).value();
                    if (crash) copy.crash_at(copy.operations() + step);
                    else copy.fail_once(copy.operations() + step, "I/O error");
                    if (w.checkpoint_columns(snapshot(id, 15)) && crash) done = 1;
                    for (const bool visible : {false, true}) {
                        auto image = copy.crashed(nullptr, visible);
                        const auto r = open_world(image, id).recover({}, interval);
                        require(r.has_value(), std::format("step {}: {}", step, r ? "" : r.error()));
                        require(history(**r, 15), std::format("step {}: all ticks", step));
                    }
                }
            }
        }
    }
}

// Runs a hook before the next directory listing.
class HookedFilesystem final : public storage::Filesystem {
public:
    explicit HookedFilesystem(MemoryFilesystem& fs) : fs_(fs) {}
    mutable std::function<void()> before_list;
    storage::Status create_directories(const Path& p) override { return fs_.create_directories(p); }
    storage::Status write_file(const Path& p, std::span<const std::byte> d) override { return fs_.write_file(p, d); }
    storage::Status append(const Path& p, std::span<const std::byte> d, bool s) override { return fs_.append(p, d, s); }
    storage::Status rename(const Path& a, const Path& b) override { return fs_.rename(a, b); }
    storage::Status sync_directory(const Path& p) override { return fs_.sync_directory(p); }
    storage::Status remove(const Path& p) override { return fs_.remove(p); }
    std::expected<Bytes, std::string> read_file(const Path& p) const override { return fs_.read_file(p); }
    std::expected<std::vector<std::string>, std::string> list(const Path& p) const override {
        if (auto hook = std::exchange(before_list, nullptr)) hook();
        return fs_.list(p);
    }
    bool exists(const Path& p) const override { return fs_.exists(p); }
    std::expected<std::unique_ptr<storage::FileLock>, std::string> lock(const Path& p) override { return fs_.lock(p); }

private:
    MemoryFilesystem& fs_;
};

CIRCUIT_TEST("cleaning up after a background checkpoint keeps the segment of the next one") {
    MemoryFilesystem disk;
    HookedFilesystem fs(disk);
    const std::string id = versions[1];
    WorldDirectory dir(fs, root, id, rules, space);
    dir.checkpoint(snapshot(id, 0)).value();
    dir.append(input(1), true).value();
    const auto pending = dir.begin_checkpoint(1).value();
    dir.append(input(2), true).value();
    std::thread owner;
    std::mutex mutex;
    std::condition_variable changed;
    bool logged = false;
    fs.before_list = [&] {
        owner = std::thread([&] {
            dir.begin_checkpoint(2).value();
            dir.append(input(3), true).value();
            std::lock_guard lock(mutex);
            logged = true;
            changed.notify_one();
        });
        // The owner either overtakes the cleanup or waits for it to end.
        std::unique_lock lock(mutex);
        changed.wait_for(lock, std::chrono::milliseconds(300), [&] { return logged; });
    };
    const auto finished = dir.finish_checkpoint(pending, storage::encode_checkpoint(snapshot(id, 1)));
    require(owner.joinable(), "the cleanup listed the directory");
    owner.join();
    require(finished.has_value(), "the checkpoint finished");
    auto image = disk.crashed(nullptr, true);
    const auto r = WorldDirectory(image, root, id, rules, space).recover();
    require(r.has_value(), r ? "" : r.error());
    require(history(**r, 3), "the tick logged after the next checkpoint began");
}

CIRCUIT_TEST("an input set aside is kept durably before the history ends in front of it") {
    for (const auto* id : versions) {
        for (const bool framed : {false, true}) {
            const auto log = make_log(id, framed, 8);
            for (std::size_t step = 0, done = 0; !done; ++step) {
                require(step < 64, "setting aside ends");
                auto disk = log.disk.crashed();
                auto w = open_world(disk, id);
                require(!w.set_aside(snapshot(id, 7), input(8), 7, "fault"), "recover first");
                require(history(*w.recover({}, interval).value(), 8), "all ticks");
                require(!w.set_aside(snapshot(id, 6), input(7), 6, "fault") && !w.set_aside(snapshot(id, 7), input(8), 9, "fault"),
                        "only the last input");
                disk.crash_at(disk.operations() + step);
                if (w.set_aside(snapshot(id, 7), input(8), 7, "fault") && w.checkpoint_columns(snapshot(id, 7))) done = 1;
                for (const bool visible : {false, true}) {
                    auto image = disk.crashed(nullptr, visible);
                    auto next = open_world(image, id);
                    const auto r = next.recover({}, interval);
                    require(r.has_value(), r ? "" : r.error());
                    const auto reached = (*r)->checkpoint.state.time + (*r)->inputs.size();
                    require(history(**r, reached) && (reached == 8 || reached == 7), "either end of the history");
                    require(!done || reached == 7, "published");
                    const auto kept = root / std::format("rejected-{:020}-{:010}", 8, framed ? 2 : 1);
                    if (reached == 8) continue;
                    // The kept files are a world: the state and its one input.
                    const auto state = image.read_file(kept.string() + ".bin"), one = image.read_file(kept.string() + ".log");
                    require(state && one && image.read_file(kept.string() + ".txt"), "nothing is withdrawn before it is kept");
                    MemoryFilesystem copy;
                    const auto ckpt = storage::checkpoint_name(7, 1), wal = storage::segment_name(7, 1);
                    copy.write_file(root / ckpt, *state).value();
                    copy.write_file(root / wal, *one).value();
                    const auto manifest = std::format("circuit-world 1\nbundle {}\nrules {}\ncheckpoint {} {}\nwal {}\n", id, rules, ckpt,
                                                      storage::sha256_hex(*state), wal);
                    copy.write_file(root / "manifest", std::as_bytes(std::span(manifest))).value();
                    const auto again = open_world(copy, id).recover();
                    require(again && (*again)->checkpoint == snapshot(id, 7) && (*again)->inputs == Inputs{input(8)}, "a complete case");
                }
            }
        }
    }
}

struct TemporaryDirectory {
    Path path;
    TemporaryDirectory() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-durable-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "temporary directory");
        path = name;
    }
    ~TemporaryDirectory() {
        sync_probe().active = false;
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

CIRCUIT_TEST("POSIX syncs the entries of a new world directory and stops at a failed log sync") {
    const std::string id = versions[1];
    TemporaryDirectory temporary;
    const auto base = std::filesystem::canonical(temporary.path);
    const auto world = base / "saves" / "main";
    auto& probe = sync_probe();
    probe.synced.clear();
    probe.active = true;
    storage::PosixFilesystem fs;
    auto w = open_world(fs, id, world);
    w.checkpoint_columns(snapshot(id, 0)).value();
    for (const auto& parent : {base, base / "saves", world})
        require(probe.synced.contains(parent.string()), "synced " + parent.string());
    // A crash before that sync leaves a directory that exists already.
    probe.synced.clear();
    fs.create_directories(world).value();
    require(probe.synced.contains((base / "saves").string()), "synced the parent again");

    w.append(input(1), true).value();
    w.append(input(2), false).value();
    probe.fail_suffix = storage::segment_name(0, 1);
    require(!w.checkpoint_columns(snapshot(id, 2)), "the save reports EIO");
    require(!w.append(input(3), true), "the next sync would succeed without tick 2");
    w.checkpoint_columns(snapshot(id, 2)).value();
    w.append(input(3), true).value();
    require(w.recover().value().value().inputs == Inputs{input(3)}, "the new generation continues");
}
} // namespace

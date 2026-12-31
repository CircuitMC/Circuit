// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/storage/live_writer.hpp>
#include <chrono>
#include <future>
#include <random>
#include <memory>
#include <mutex>
#include <set>
#include <semaphore>
#include <thread>

namespace {
using namespace circuit::test;
using namespace std::chrono_literals;
namespace storage = circuit::storage;
using storage::Checkpoint;
using storage::LiveWriter;
using storage::WorldDirectory;
constexpr auto versions = std::array{"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid space{61, 59};
const Path root("/writer");
const std::string rules(player_rules);

Checkpoint state(const char* id, Tick tick) {
    Checkpoint c{id, rules, 7, {}, {}};
    c.state.time = tick;
    c.state.entity_namespace = space;
    c.state.next_entity_id = 1;
    // A column that every save writes anew.
    c.state.level(DimensionId::overworld).chunks.push_back({{}, static_cast<std::uint32_t>(tick + 1), ChunkLevel::unloaded, 34, 34});
    return c;
}

TickInput input(Tick tick) { return {tick, {{tick * 10, SetDayTime{static_cast<std::int64_t>(tick)}}}}; }

WorldDirectory open_world(storage::Filesystem& disk, const char* id) {
    return {disk, root, id, rules, space, storage::WalMode::prefixes};
}

// The last tick that a start finds. No gap and nothing twice on the way.
Tick reopened(MemoryFilesystem image, const char* id, std::uint64_t interval, std::string_view refused = {}) {
    auto reader = open_world(image, id);
    const auto r = reader.recover({}, interval, {}, refused);
    require(r && *r, r ? "a world" : r.error());
    const auto base = (**r).checkpoint.state.time;
    require((**r).checkpoint == state(id, base), "the state of its tick");
    Tick next = base;
    for (const auto& in : (**r).inputs) require(in == input(++next), std::format("tick {} once and in order", next));
    require(next == reader.last_tick(), "no hole");
    return next;
}

// Stops the publisher in front of one of its operations.
struct Steps : MemoryFilesystem {
    std::thread::id owner = std::this_thread::get_id();
    std::binary_semaphore entered{0}, release{0};
    std::size_t at{SIZE_MAX}, seen{};
    std::string stopped;

    void pass(std::string_view what, const Path& p) {
        if (std::this_thread::get_id() == owner || seen++ != at) return;
        stopped = std::format("{} {}", what, p.filename().string());
        entered.release();
        if (!release.try_acquire_for(60s)) throw std::runtime_error("nobody resumed the publisher");
    }
    Status write_file(const Path& p, std::span<const std::byte> data) override {
        pass("write", p);
        return MemoryFilesystem::write_file(p, data);
    }
    Status append(const Path& p, std::span<const std::byte> data, bool sync) override {
        pass(sync ? "sync" : "append", p);
        return MemoryFilesystem::append(p, data, sync);
    }
    Status rename(const Path& from, const Path& to) override {
        pass("rename", to);
        return MemoryFilesystem::rename(from, to);
    }
    Status sync_directory(const Path& p) override {
        pass("directory", p);
        return MemoryFilesystem::sync_directory(p);
    }
    Status remove(const Path& p) override {
        pass("remove", p);
        return MemoryFilesystem::remove(p);
    }
};

// Like the server: generations are proven, so the fallback is an older one
// with the log segments since, and ticks go on around each step.
CIRCUIT_TEST("a crash in front of any step of a live save finds every tick that was confirmed") {
    for (const auto id : versions) for (const bool framed : {false, true}) {
        std::set<std::string> kinds;
        for (std::size_t step = 0;; ++step) {
            require(step < 64, "bounded publication");
            Steps disk;
            auto dir = open_world(disk, id);
            dir.check_generations([] { return storage::GenerationCheck{.accept = [](Checkpoint) { return Status{}; }}; });
            dir.checkpoint_columns(state(id, 0)).value();
            LiveWriter writer(dir);
            Tick now = 0;
            if (framed) {
                writer.activate([id] { return state(id, 0); }, input(1), {}).status.value();
                writer.append({++now, {}}, true).value();
            }
            const auto tick = [&](bool sync) { writer.append(input(++now), sync).value(); };
            const auto finish = [&] {
                writer.poll(60s).value().status.value();
                while (const auto report = dir.next_report()) require(report->trusted, report->reason);
            };
            // Older generations, so that this save also cleans up.
            for (int i = 0; i < 3; ++i) {
                tick(true);
                // The test disk can only serve one thread at a time.
                // Hold the publisher before its first file operation.
                disk.seen = disk.at = 0;
                writer.start([id, now] { return state(id, now); }).value();
                require(disk.entered.try_acquire_for(60s), "the older generation is ready to write");
                tick(false);
                disk.release.release();
                finish();
                tick(false);
            }
            const auto cut = now;
            disk.seen = 0;
            disk.at = step;
            writer.start([id, cut] { return state(id, cut); }).value();
            bool paused = false;
            for (int i = 0; i < 6000 && !paused && !writer.poll(0ms); ++i) {
                if (disk.entered.try_acquire_for(10ms)) paused = true;
            }
            if (!paused) {
                require(kinds.contains("rename manifest") && kinds.contains("directory writer"), "the steps of a publication");
                break;
            }
            kinds.insert(disk.stopped);
            const auto check = [&](Tick durable) {
                std::mt19937_64 rng(step);
                for (const std::string_view refused : {"", "refused"}) {
                    const auto where = std::format("before {} at tick {}", disk.stopped, now);
                    require(reopened(disk.process_crash(), id, 2, refused) == now, "process " + where);
                    for (const bool visible : {false, true})
                        require(reopened(disk.crashed(nullptr, visible), id, 2, refused) >= durable, "machine " + where);
                    for (const bool ordered : {false, true})
                        require(reopened(disk.power_loss(rng, ordered, true), id, 2, refused) >= durable, "power " + where);
                }
            };
            check(cut - 2);
            tick(false);
            check(cut - 2);
            // While the publisher itself syncs a log, a tick that needs one waits.
            const bool open = framed && !disk.stopped.starts_with("sync");
            if (!disk.stopped.starts_with("sync")) {
                tick(true);
                check(now);
                tick(false);
                check(now - 1);
            }
            if (open) {
                // Its closing tail follows after the publication.
                writer.append(input(now + 1), true, true).value();
                ++now;
                check(now);
            }
            disk.release.release();
            finish();
            if (open) writer.append({now, {}}, true).value();
            else tick(true);
            check(now);
            tick(false);
            check(now - 1);
            writer.start([id, now] { return state(id, now); }).value();
            finish();
            check(now);
        }
    }
}

CIRCUIT_TEST("a manifest never names a log that failed before it was written") {
    for (const auto id : versions) {
        std::size_t failures = 0;
        for (std::size_t step = 0; step < 32; ++step) {
            Steps disk;
            auto dir = open_world(disk, id);
            dir.checkpoint_columns(state(id, 0)).value();
            LiveWriter writer(dir);
            writer.append(input(1), true).value();
            disk.seen = 0;
            disk.at = step;
            writer.start([id] { return state(id, 1); }).value();
            if (!disk.entered.try_acquire_for(2s)) break;
            const auto successor = root / storage::segment_name(1, 2);
            const bool early = disk.exists(root / "manifest.tmp") || disk.stopped == "rename manifest" ||
                               !disk.exists(successor) || disk.stopped.starts_with("sync") || disk.stopped.starts_with("append") ||
                               disk.stopped.starts_with("write manifest") || disk.stopped.starts_with("remove");
            if (!early && disk.stopped == "directory writer" && !failures) {
                // Both logs get the tick. Only the new one loses it, and the
                // ticks before it, which the old one keeps.
                writer.append(input(2), false).value();
                disk.fail_sync_once(disk.operations() + 1);
                require(!writer.append(input(3), true), "the sync of the new log fails");
                disk.release.release();
                require(!writer.poll(60s).value().status, "and the save with it");
                require(reopened(disk.crashed(nullptr, true), id, 1) == 3, "the old log still counts");
                ++failures;
                continue;
            }
            disk.release.release();
            writer.poll(60s).value().status.value();
        }
        require(failures == 1, "met the step before the manifest");
    }
}

CIRCUIT_TEST("a helper sync failure during the manifest write keeps the old log authoritative") {
    struct Paused : MemoryFilesystem {
        bool pause{};
        std::binary_semaphore writing{0}, release{0};
        Status write_file(const Path& file, std::span<const std::byte> bytes) override {
            if (pause && file.filename() == "manifest.tmp") {
                writing.release();
                if (!release.try_acquire_for(60s)) throw std::runtime_error("the publisher did not resume");
            }
            return MemoryFilesystem::write_file(file, bytes);
        }
    } disk;
    const auto id = versions[1];
    auto dir = open_world(disk, id);
    dir.checkpoint_columns(state(id, 0)).value();
    LiveWriter writer(dir, 2);
    writer.append(input(1), true).value();
    const auto before = disk.read_file(root / "manifest").value();
    disk.pause = true;
    writer.start([id] { return state(id, 1); }).value();
    require(disk.writing.try_acquire_for(60s), "writing the temporary manifest");
    // Two appends, then the helper syncs first the old and then the new log.
    disk.fail_sync_once(disk.operations() + 3);
    writer.append(input(2), false).value();
    const auto synced = writer.settle_log();
    disk.release.release();
    require(!synced && synced.error().contains("sync error"), "the helper reports the failed successor");
    require(!writer.poll(60s).value().status && !dir.logging(), "the publication stops");
    require(disk.read_file(root / "manifest").value() == before && reopened(disk.crashed(), id, 2) == 2,
            "no rename after a known failure");
}

CIRCUIT_TEST("a save and an early write let go of the snapshot before they need the disk") {
    const auto id = versions[1];
    Steps disk;
    auto dir = open_world(disk, id);
    dir.checkpoint_columns(state(id, 0)).value();
    LiveWriter writer(dir);
    writer.append(input(1), true).value();
    const auto snapshot = [id](Tick tick, std::weak_ptr<int>& held) {
        auto blocks = std::make_shared<int>(1);
        held = blocks;
        return [id, tick, blocks = std::move(blocks)] { return state(id, tick); };
    };
    std::weak_ptr<int> hint, save;
    writer.prepare(snapshot(1, hint)).value();
    require(hint.expired(), "the early write does not keep it until the next save");
    writer.append(input(2), true).value();
    disk.seen = 0;
    disk.at = 0;
    writer.start(snapshot(2, save)).value();
    require(disk.entered.try_acquire_for(60s) && save.expired(), "nor does the publisher while it writes");
    disk.release.release();
    writer.poll(60s).value().status.value();
}

// Real threads and syncs that take a while. A sync only covers what was
// written when it began.
struct SlowDisk : MemoryFilesystem {
    mutable std::recursive_mutex mutex;
    std::mt19937_64 rng{11};
    std::atomic<bool> hold{}, fail{};
    std::atomic<int> syncs{}, waiting{};
    int most_ms = 12;

    Status append(const Path& p, std::span<const std::byte> data, bool sync) override {
        std::unique_lock lock(mutex);
        if (auto ok = MemoryFilesystem::append(p, data, false); !ok || !sync) return ok;
        const auto size = read_file(p).value().size();
        const auto pause = std::chrono::milliseconds(rng() % static_cast<unsigned>(most_ms + 1));
        lock.unlock();
        ++syncs;
        ++waiting;
        std::this_thread::sleep_for(pause);
        while (hold) std::this_thread::sleep_for(1ms);
        --waiting;
        if (fail) return std::unexpected("simulated sync error");
        lock.lock();
        settle(p, size);
        return {};
    }
    Status write_file(const Path& p, std::span<const std::byte> data) override {
        std::lock_guard lock(mutex);
        return MemoryFilesystem::write_file(p, data);
    }
    Status rename(const Path& from, const Path& to) override {
        std::lock_guard lock(mutex);
        return MemoryFilesystem::rename(from, to);
    }
    Status sync_directory(const Path& p) override {
        std::lock_guard lock(mutex);
        return MemoryFilesystem::sync_directory(p);
    }
    Status remove(const Path& p) override {
        std::lock_guard lock(mutex);
        return MemoryFilesystem::remove(p);
    }
    std::expected<std::vector<std::byte>, std::string> read_file(const Path& p) const override {
        std::lock_guard lock(mutex);
        return MemoryFilesystem::read_file(p);
    }
    std::expected<std::vector<std::string>, std::string> list(const Path& p) const override {
        std::lock_guard lock(mutex);
        return MemoryFilesystem::list(p);
    }
    bool exists(const Path& p) const override {
        std::lock_guard lock(mutex);
        return MemoryFilesystem::exists(p);
    }
    MemoryFilesystem image(bool visible = false) const {
        std::lock_guard lock(mutex);
        return crashed(nullptr, visible);
    }
    MemoryFilesystem torn(bool ordered) {
        std::lock_guard lock(mutex);
        return power_loss(rng, ordered, true);
    }
    MemoryFilesystem killed() const {
        std::lock_guard lock(mutex);
        return process_crash();
    }
};

CIRCUIT_TEST("syncs beside the ticks never leave more finished ticks at risk than the interval allows") {
    for (const auto id : versions) for (const bool framed : {false, true}) for (const std::uint64_t interval : {1, 3, 20}) {
        SlowDisk disk;
        disk.most_ms = 6;
        auto dir = open_world(disk, id);
        dir.checkpoint_columns(state(id, 0)).value();
        LiveWriter writer(dir, interval);
        Tick now = 0;
        if (framed) {
            writer.activate([id] { return state(id, 0); }, input(1), {}).status.value();
            writer.append({++now, {}}, true).value();
        }
        int saves = 0;
        std::mt19937_64 rng(interval + framed);
        for (int i = 0; i < 120; ++i) {
            if (framed && rng() % 16 == 0) {
                writer.append(input(now + 1), true, true).value();
                require(reopened(disk.image(), id, interval) == now + 1, "a confirmed prefix is on the disk");
                writer.append({now + 1, {}}, true).value();
            } else writer.append(input(now + 1), false).value();
            ++now; // the caller has run it
            const auto risk = [&](Tick found) {
                require(found <= now && now - found < interval, std::format("tick {} finished, {} on the disk", now, found));
            };
            require(reopened(disk.killed(), id, interval) == now, "a killed process loses nothing");
            require(now - writer.durable() < interval, "the bound it reports");
            risk(reopened(disk.image(), id, interval));
            risk(reopened(disk.image(true), id, interval));
            if (i % 4 == 0) for (const bool ordered : {false, true}) risk(reopened(disk.torn(ordered), id, interval));
            if (const auto done = writer.poll(0ms)) done->status.value();
            if (!writer.busy() && rng() % 6 == 0) {
                writer.start([id, now] { return state(id, now); }).value();
                ++saves;
            }
        }
        require(saves > 3, std::format("several saves, not {}, at interval {}", saves, interval));
        if (writer.busy()) writer.poll(60s).value().status.value();
        writer.settle_log().value();
        require(reopened(disk.killed(), id, interval) == now, "all of it");
    }
}

CIRCUIT_TEST("a paused owner can observe a failed log sync without appending or retrying") {
    SlowDisk disk;
    const auto id = versions[0];
    auto dir = open_world(disk, id);
    dir.checkpoint_columns(state(id, 0)).value();
    LiveWriter writer(dir, 2);
    disk.fail = true;
    writer.append(input(1), false).value();
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    Status status;
    while ((status = writer.settle_log(false)) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    require(!status && status.error().contains("sync error"), "polling reports the original error");
    require(!dir.logging() && !dir.checkpoint_columns(state(id, 1)) && disk.syncs == 1,
            "even a direct shutdown save cannot retry the failed sync");
}

CIRCUIT_TEST("a slow log sync holds a tick only when the interval is used up") {
    for (const bool saving : {false, true}) {
        const auto id = versions[1];
        SlowDisk disk;
        disk.most_ms = 0;
        auto dir = open_world(disk, id);
        dir.checkpoint_columns(state(id, 0)).value();
        LiveWriter writer(dir, 20);
        disk.hold = true;
        if (saving) writer.start([id] { return state(id, 0); }).value();
        for (Tick t = 1; t <= 19; ++t) writer.append(input(t), false).value();
        while (!disk.waiting) std::this_thread::sleep_for(1ms);
        require(writer.durable() == 0 && !writer.poll(0ms), "19 ticks ran beside the sync");
        require(reopened(disk.image(), id, 20) == 0, "and are not on the disk yet");
        std::atomic<bool> returned{};
        auto twentieth = std::async(std::launch::async, [&] {
            auto status = writer.append(input(20), false);
            returned = true;
            return status;
        });
        std::this_thread::sleep_for(100ms);
        require(!returned, "the twentieth has to wait");
        disk.hold = false;
        twentieth.get().value();
        require(writer.durable() >= 10 && reopened(disk.image(), id, 20) >= 10, "half the interval is safe");
        writer.append(input(21), true).value();
        require(writer.durable() == 21 && reopened(disk.image(), id, 20) == 21, "a tick that asks for its sync");
        if (saving) {
            writer.poll(60s).value().status.value();
            require(reopened(disk.killed(), id, 20) == 21, "published");
        }
    }
}

CIRCUIT_TEST("a failed sync beside the ticks stops the log at once and is never repeated") {
    for (const bool saving : {false, true}) {
        const auto id = versions[0];
        SlowDisk disk;
        disk.most_ms = 0;
        auto dir = open_world(disk, id);
        dir.checkpoint_columns(state(id, 0)).value();
        LiveWriter writer(dir, 20);
        writer.append(input(1), true).value();
        disk.hold = true;
        for (Tick t = 2; t <= 12; ++t) writer.append(input(t), false).value();
        while (!disk.waiting) std::this_thread::sleep_for(1ms);
        const int before = disk.syncs;
        if (saving) writer.start([id] { return state(id, 12); }).value();
        disk.fail = true;
        disk.hold = false;
        if (saving) require(!writer.poll(60s).value().status, "no save on a log that failed");
        else {
            while (disk.waiting) std::this_thread::sleep_for(1ms);
            const auto status = writer.settle_log();
            require(!status && status.error().contains("sync error"), "reported");
        }
        disk.fail = false;
        require(!writer.append(input(13), false) && !writer.append(input(13), true) && !writer.settle_log(), "no later tick");
        require(!writer.start([id] { return state(id, 12); }), "no later save");
        require(disk.syncs == before, "no sync after the failed one");
        require(reopened(disk.image(), id, 20) == 1 && reopened(disk.killed(), id, 20) == 12, "what the last good sync covered");
    }
}

CIRCUIT_TEST("lost ticks up to the sync interval are a power loss and more of them are damage") {
    for (const Tick start : {0u, 7u}) for (const Tick lost : {19u, 20u, 21u}) {
        const auto id = versions[1];
        MemoryFilesystem disk;
        {
            auto dir = open_world(disk, id);
            dir.checkpoint_columns(state(id, 0)).value();
            for (Tick t = 1; t <= start + lost + 1; ++t) dir.append(input(t), false).value();
        }
        // Only the last record of the log arrived.
        auto& log = *disk.bytes(root / storage::segment_name(0, 1));
        const auto record = [&] {
            MemoryFilesystem other;
            auto dir = open_world(other, id);
            dir.checkpoint_columns(state(id, 0)).value();
            const auto header = other.read_file(root / storage::segment_name(0, 1)).value().size();
            dir.append(input(1), false).value();
            return std::pair{header, other.read_file(root / storage::segment_name(0, 1)).value().size() - header};
        }();
        const auto [header, size] = record;
        require(log.size() == header + size * (start + lost + 1), "records of one size");
        const auto from = header + size * start;
        std::fill(log.begin() + static_cast<std::ptrdiff_t>(from), log.end() - static_cast<std::ptrdiff_t>(size), std::byte{});
        auto reader = open_world(disk, id);
        const auto r = reader.recover({}, 20);
        // The record of tick t is written while t - 20 is on the disk.
        const bool possible = lost + 1 <= 20;
        if (possible) require(r && reader.last_tick() == start, r ? "ends before the loss" : r.error());
        else require(!r, std::format("{} lost ticks behind tick {}", lost, start));
    }
}
} // namespace

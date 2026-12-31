// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/storage/world_directory.hpp>
#include <condition_variable>
#include <thread>

namespace circuit::storage {

// The simulation owns this object and calls it between turns. While busy,
// the publisher owns the directory through the cut. Only the log helper
// appends, using a separate pair of cursors. The filesystem must permit
// simultaneous operations on different files and appending during a sync.
class LiveWriter {
public:
    using Snapshot = std::move_only_function<Checkpoint()>;
    explicit LiveWriter(WorldDirectory& directory);
    ~LiveWriter();

    // One outstanding save. Take its result exactly once before touching
    // the directory again. A failed save or append ends this writer.
    Status start(Snapshot snapshot, std::optional<FlatColumns> flat = {});
    [[nodiscard]] bool busy() const { return save_.valid(); }
    [[nodiscard]] bool framed() const { return framed_; }
    struct Result {
        Status status;
        std::string warning;
    };
    std::optional<Result> poll(std::chrono::nanoseconds wait = {});
    Status prepare(Snapshot snapshot, std::optional<FlatColumns> flat = {});
    Status append(const contracts::TickInput& input, bool sync, bool prefix = false);
    void mark_dirty(std::uint64_t tick, std::span<const contracts::ChunkKey> columns);
    // The first prefix and its checkpoint are a single durability barrier.
    Result activate(Snapshot snapshot, const contracts::TickInput& first, std::optional<FlatColumns> flat);

private:
    friend class WorldDirectory;
    using Progress = WorldDirectory::Progress;
    struct Rotation {
        explicit Rotation(const WorldDirectory& dir);
        Path predecessor, successor;
        Progress old, next;
        std::uint64_t tick;
        std::optional<std::uint64_t> tracked;
        std::set<contracts::ChunkKey> dirty;

        // Serializes syncs of both logs. Ordinary writes need not
        // wait for the save's sync. Never issue another sync after a failure.
        std::mutex sync;
        bool synced{};
        std::atomic<bool> failed{};
        Status append(Filesystem&, const Path&, std::span<const std::byte>, bool sync);

        // No I/O under this lock. The publisher takes whole buffers until
        // it can hand the second file to the log thread with no gap.
        std::mutex handoff;
        std::vector<std::byte> suffix;
        bool mirror{};
    };
    Status catch_up();
    Status write_record(const contracts::TickInput&, bool sync, bool prefix);
    Status on_log(std::packaged_task<Status()> task);
    void run();

    WorldDirectory& dir_;
    bool framed_, failed_{};
    std::unique_ptr<Rotation> rotation_;
    std::future<Result> save_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::packaged_task<Status()> job_;
    bool stopping_{};
    std::thread log_;
};

} // namespace circuit::storage

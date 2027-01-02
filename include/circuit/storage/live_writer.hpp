// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/storage/world_directory.hpp>
#include <condition_variable>
#include <thread>

namespace circuit::storage {

// The simulation owns this object and calls it between turns. While busy,
// the publisher owns the directory through the cut. Only the simulation
// appends, using a separate pair of cursors. The filesystem must permit
// simultaneous operations on different files and appending during a sync.
//
// With an `interval`, at most interval - 1 completed ticks are ever missing
// from the disk: append() returns for tick t, which the caller then runs,
// only once every tick through t - interval + 1 is durable. A sync starts on
// a helper thread halfway, so that a tick waits only for a disk that needs
// longer than the other half. Without an interval the caller asks for each.
class LiveWriter {
public:
    using Snapshot = std::move_only_function<Checkpoint()>;
    explicit LiveWriter(WorldDirectory& directory, std::uint64_t interval = 0);
    ~LiveWriter();

    // One outstanding save. Take its result exactly once before touching
    // the directory again. A failed save or append ends this writer.
    // With `first`, an ordinary log changes to the prefix format at this cut
    // if it can: the next tick must begin with a command group up to that
    // admission. Otherwise it stays ordinary, which framed() tells after poll().
    Status start(Snapshot snapshot, std::optional<FlatColumns> flat = {}, std::optional<std::uint64_t> first = {});
    [[nodiscard]] bool busy() const { return save_.valid(); }
    [[nodiscard]] bool framed() const { return framed_; }
    // Columns that no save holds yet, the largest number if the writer
    // cannot tell. Only between two saves.
    [[nodiscard]] std::size_t unsaved() const;
    // Every completed tick through this one survives a power loss.
    [[nodiscard]] std::uint64_t durable() const { return durable_; }
    // Wait before using the directory directly. With wait=false, only
    // report a finished sync (also while the world is paused).
    Status settle_log(bool wait = true);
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
        const std::uint64_t cut;
        std::uint64_t tick;
        std::optional<std::uint64_t> tracked;
        std::set<contracts::ChunkKey> dirty;

        bool synced{}; // the predecessor, since the cut; under sync_

        // No I/O under this lock. The publisher takes whole buffers until
        // it can hand the second file to the simulation with no gap.
        std::mutex handoff;
        std::vector<std::byte> suffix;
        bool mirror{};
        // Until the publisher knows the format of the new log it gets every
        // record in both. All of this under handoff as well.
        std::optional<std::uint64_t> first;
        std::vector<std::byte> framed;
        std::condition_variable arrived;
        bool settled{}, switched{};
    };
    Status catch_up();
    bool settle_format(bool possible);
    Status encode_switched(const contracts::TickInput&, std::vector<std::byte>&);
    Status write_record(const contracts::TickInput&, bool sync, bool prefix);
    Status write_log(const Path&, std::span<const std::byte>, bool sync);
    Status guarded(std::move_only_function<Status()> work);
    Status sync_logs(const Path& current, Rotation* rotation);
    void begin_sync(std::uint64_t tick);
    Status collect_sync(bool wait);
    void run();

    WorldDirectory& dir_;
    const std::uint64_t interval_;
    bool framed_, failed_{};
    // Serializes the syncs of all logs. Ordinary writes need not wait for
    // one. Never issue another sync after a failure of either.
    std::mutex sync_;
    std::atomic<bool> log_failed_{};
    std::uint64_t durable_{};
    // At most one. A rotation is not collected before it has ended.
    std::optional<std::pair<std::uint64_t, std::future<Status>>> syncing_;
    std::unique_ptr<Rotation> rotation_;
    // A full suffix can wait for the result without consuming it before poll().
    std::shared_future<Result> save_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::packaged_task<Status()> job_;
    bool stopping_{};
    std::thread log_;
};

} // namespace circuit::storage

// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/storage/live_writer.hpp>
#include <utility>

namespace circuit::storage {

LiveWriter::LiveWriter(WorldDirectory& dir)
    : dir_(dir), framed_(dir.uses_prefix_wal()), log_([this] { run(); }) {}

LiveWriter::~LiveWriter() {
    if (busy()) {
        save_.wait();
        try {
            (void)poll();
        } catch (...) {
            dir_.broken_ = true;
            dir_.segment_.clear();
        }
    }
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    ready_.notify_one();
    log_.join();
}

void LiveWriter::run() {
    for (;;) {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [&] { return stopping_ || job_.valid(); });
        if (stopping_) return;
        auto job = std::exchange(job_, {});
        lock.unlock();
        job();
    }
}

// One caller and at most one input in flight. The application retains the
// immutable input until its write (and any required sync) has completed.
Status LiveWriter::on_log(std::packaged_task<Status()> task) {
    if (failed_) return std::unexpected("world writer stopped");
    auto result = task.get_future();
    {
        std::lock_guard lock(mutex_);
        job_ = std::move(task);
    }
    ready_.notify_one();
    failed_ = true;
    auto status = result.get();
    failed_ = !status;
    return status;
}

LiveWriter::Rotation::Rotation(const WorldDirectory& dir)
    : predecessor(dir.root_ / dir.segment_), successor(dir.root_ / segment_name(dir.last_tick_, dir.generation_ + 1)),
      old(dir.progress_), next(old), tick(dir.last_tick_), tracked(tick) {
    next.base = tick;
    next.generation = dir.generation_ + 1;
    next.ordinal = 0;
}

Status LiveWriter::Rotation::append(Filesystem& disk, const Path& file, std::span<const std::byte> bytes, bool durable) {
    if (failed) return std::unexpected("log failed during save");
    try {
        auto status = disk.append(file, bytes, durable);
        if (!status) failed = true;
        return status;
    } catch (...) {
        // Even creating the error message for a failed sync can throw.
        failed = true;
        throw;
    }
}

Status LiveWriter::prepare(Snapshot snapshot, std::optional<FlatColumns> flat) {
    if (busy() || failed_) return std::unexpected("world writer busy or stopped");
    std::lock_guard lock(dir_.mutex_);
    return dir_.prepare_snapshot(std::move(snapshot), std::move(flat), true);
}

Status LiveWriter::start(Snapshot snapshot, std::optional<FlatColumns> flat) {
    if (busy() || failed_) return std::unexpected("world writer busy or stopped");
    if (!dir_.column_layout_ || dir_.segment_.empty() || dir_.broken_ || dir_.progress_.commands)
        return std::unexpected("a live save requires a closed tick and a column log");
    rotation_ = std::make_unique<Rotation>(dir_);
    save_ = std::async(std::launch::async, [this, snapshot = std::move(snapshot), flat = std::move(flat)]() mutable {
        Result result;
        try {
            // Do not expand two complete sets of blocks at the same time.
            result.warning = dir_.finish_preparation();
            auto state = snapshot();
            snapshot = nullptr;
            result.status = dir_.save_columns(std::move(state), nullptr, nullptr, std::move(flat), this);
        } catch (const std::bad_alloc&) {
            result.status = std::unexpected("out of memory");
        } catch (const std::exception& e) {
            result.status = std::unexpected(e.what());
        }
        return result;
    });
    return {};
}

std::optional<LiveWriter::Result> LiveWriter::poll(std::chrono::nanoseconds wait) {
    if (!busy() || save_.wait_for(wait) != std::future_status::ready) return {};
    auto result = save_.get();
    auto saved = std::move(rotation_);
    // Only the simulation thread collects, between append calls. No thread
    // can still be using either cursor. An uncertain publication is terminal.
    if (!result.status || failed_ || saved->failed) {
        failed_ = dir_.broken_ = true;
        dir_.segment_.clear();
        if (result.status) result.status = std::unexpected("log failed during publication");
    } else {
        dir_.last_tick_ = saved->tick;
        if (dir_.mode_ == WalMode::prefixes) dir_.progress_ = saved->next;
        if (dir_.tracked_through_) {
            dir_.tracked_through_ = saved->tracked;
            dir_.dirty_ = std::move(saved->dirty);
        }
    }
    return result;
}

void LiveWriter::mark_dirty(std::uint64_t tick, std::span<const contracts::ChunkKey> columns) {
    if (!busy()) return dir_.mark_dirty(tick, columns);
    auto& r = *rotation_;
    if (!r.tracked || tick != r.tick || tick != *r.tracked + 1) {
        r.tracked.reset();
        return;
    }
    r.dirty.insert(columns.begin(), columns.end());
    r.tracked = tick;
}

LiveWriter::Result LiveWriter::activate(Snapshot snapshot, const contracts::TickInput& first, std::optional<FlatColumns> flat) {
    Result result;
    if (busy()) return {std::unexpected("save in progress"), {}};
    result.status = on_log(std::packaged_task<Status()>([&] {
        return dir_.checkpoint_with_prefix(snapshot(), first, &result.warning, std::move(flat));
    }));
    if (result.status) framed_ = true;
    return result;
}

Status LiveWriter::append(const contracts::TickInput& input, bool sync, bool prefix) {
    return on_log(std::packaged_task<Status()>([&] {
        if (!busy()) return prefix ? dir_.append_prefix(input) : dir_.append(input, sync);
        if (prefix && !framed_) return Status(std::unexpected("prefix log is not active"));
        return write_record(input, sync || prefix, prefix);
    }));
}

Status LiveWriter::write_record(const contracts::TickInput& input, bool sync, bool prefix) {
    auto& r = *rotation_;
    std::vector<std::byte> record, rebased;
    if (auto ok = dir_.encode_record(input, prefix, framed_, r.tick, r.old, record); !ok) return ok;
    if (framed_) {
        if (auto ok = dir_.encode_record(input, prefix, true, r.tick, r.next, rebased); !ok) return ok;
    } else r.next = r.old;

    // Until poll(), even after rename, the old manifest may win a crash.
    {
        std::unique_lock lock(r.sync, std::defer_lock);
        if (sync) lock.lock();
        if (auto ok = r.append(dir_.fs_, r.predecessor, record, sync); !ok) return ok;
        if (sync) r.synced = true;
    }
    if (!prefix) r.tick = input.tick;
    const auto& next = framed_ ? rebased : record;
    {
        std::lock_guard lock(r.handoff);
        if (!r.mirror) {
            constexpr std::size_t limit = 64u << 20;
            if (next.size() > limit - r.suffix.size()) {
                r.failed = true;
                return std::unexpected("save fell behind by over 64 MiB of log");
            }
            r.suffix.insert(r.suffix.end(), next.begin(), next.end());
            return {};
        }
    }
    std::unique_lock lock(r.sync, std::defer_lock);
    if (sync) lock.lock();
    return r.append(dir_.fs_, r.successor, next, sync);
}

// Publisher only. The new header is durable and nobody else writes the
// successor yet. A scheduled sync during staging already covered the cut.
Status LiveWriter::catch_up() {
    auto& r = *rotation_;
    {
        std::lock_guard lock(r.sync);
        if (!r.synced) {
            if (auto ok = r.append(dir_.fs_, r.predecessor, {}, true); !ok) return ok;
        }
    }
    // Syncing each batch before taking the next could chase new arrivals
    // forever on a disk where a sync takes longer than a tick. Drain writes
    // only. Once caught up, switch to mirrored appends before the barrier.
    bool copied = false;
    for (;;) {
        std::vector<std::byte> suffix;
        {
            std::lock_guard lock(r.handoff);
            if (r.failed) return std::unexpected("log failed while saving");
            if (r.suffix.empty()) {
                r.mirror = true;
                break;
            }
            suffix.swap(r.suffix);
        }
        if (auto ok = r.append(dir_.fs_, r.successor, suffix, false); !ok) return ok;
        copied = true;
    }
    if (!copied) return {};
    std::lock_guard lock(r.sync);
    return r.append(dir_.fs_, r.successor, {}, true);
}

} // namespace circuit::storage

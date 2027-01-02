// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/storage/live_writer.hpp>
#include <algorithm>
#include <iostream>
#include <utility>

namespace circuit::storage {

LiveWriter::LiveWriter(WorldDirectory& dir, std::uint64_t interval)
    : dir_(dir), interval_(interval), framed_(dir.uses_prefix_wal()), durable_(dir.last_tick_), log_([this] { run(); }) {}

LiveWriter::~LiveWriter() {
    (void)settle_log();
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

// Any failure ends this writer, also one that throws.
Status LiveWriter::guarded(std::move_only_function<Status()> work) {
    if (failed_) return std::unexpected("world writer stopped");
    failed_ = true;
    auto status = work();
    failed_ = !status;
    return status;
}

// Syncs what has been appended when it starts. The successor counts from the
// moment it receives every record: until then the publisher syncs the copied
// suffix itself, before a manifest can name it.
Status LiveWriter::sync_logs(const Path& current, Rotation* rotation) {
    std::lock_guard lock(sync_);
    if (auto ok = write_log(current, {}, true); !ok || !rotation) return ok;
    rotation->synced = true;
    {
        std::lock_guard handoff(rotation->handoff);
        if (!rotation->mirror) return {};
    }
    return write_log(rotation->successor, {}, true);
}

void LiveWriter::begin_sync(std::uint64_t tick) {
    std::packaged_task<Status()> task([this, current = busy() ? rotation_->predecessor : dir_.root_ / dir_.segment_,
                                       rotation = busy() ? rotation_.get() : nullptr] { return sync_logs(current, rotation); });
    syncing_.emplace(tick, task.get_future());
    {
        std::lock_guard lock(mutex_);
        job_ = std::move(task);
    }
    ready_.notify_one();
}

Status LiveWriter::collect_sync(bool wait) {
    if (!syncing_ || (!wait && syncing_->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready)) return {};
    auto [tick, result] = std::move(*syncing_);
    syncing_.reset();
    Status status;
    try {
        status = result.get();
    } catch (const std::exception& e) {
        status = std::unexpected(e.what());
    }
    if (status) durable_ = std::max(durable_, tick);
    else if (!busy()) {
        // During a save only poll() may retire the directory's cursor.
        dir_.broken_ = true;
        dir_.segment_.clear();
    }
    return status;
}

Status LiveWriter::settle_log(bool wait) try {
    auto status = collect_sync(wait);
    if (!status) failed_ = true;
    else if (failed_) return std::unexpected("world writer stopped");
    return status;
} catch (const std::exception& error) {
    failed_ = true;
    return std::unexpected(error.what());
}

LiveWriter::Rotation::Rotation(const WorldDirectory& dir)
    : predecessor(dir.root_ / dir.segment_), successor(dir.root_ / segment_name(dir.last_tick_, dir.generation_ + 1)),
      old(dir.progress_), next(old), cut(dir.last_tick_), tick(cut), tracked(cut) {
    next.base = tick;
    next.generation = dir.generation_ + 1;
    next.ordinal = 0;
}

Status LiveWriter::write_log(const Path& file, std::span<const std::byte> bytes, bool sync) {
    if (log_failed_) return std::unexpected("the log failed earlier");
    try {
        auto status = dir_.fs_.append(file, bytes, sync);
        if (!status) log_failed_ = true;
        return status;
    } catch (...) {
        // Even creating the error message for a failed sync can throw.
        log_failed_ = true;
        throw;
    }
}

Status LiveWriter::prepare(Snapshot snapshot, std::optional<FlatColumns> flat) {
    if (busy() || failed_) return std::unexpected("world writer busy or stopped");
    std::lock_guard lock(dir_.mutex_);
    return dir_.prepare_snapshot(std::move(snapshot), std::move(flat), true);
}

Status LiveWriter::start(Snapshot snapshot, std::optional<FlatColumns> flat, std::optional<std::uint64_t> first) {
    if (busy() || failed_ || log_failed_) return std::unexpected("world writer busy or stopped");
    if (!dir_.column_layout_ || dir_.segment_.empty() || dir_.broken_ || dir_.progress_.commands)
        return std::unexpected("a live save requires a closed tick and a column log");
    rotation_ = std::make_unique<Rotation>(dir_);
    if (!framed_) rotation_->first = first;
    auto publish = [this, snapshot = std::move(snapshot), flat = std::move(flat)]() mutable {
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
    };
    try {
        save_ = std::async(std::launch::async, std::move(publish));
    } catch (...) {
        rotation_.reset();
        throw;
    }
    return {};
}

std::optional<LiveWriter::Result> LiveWriter::poll(std::chrono::nanoseconds wait) {
    if (!busy() || save_.wait_for(wait) != std::future_status::ready) return {};
    // A sync that still runs uses the rotation. Do not make a tick wait for it.
    if (syncing_ && syncing_->second.wait_for(wait) != std::future_status::ready) return {};
    const auto synced = settle_log();
    auto result = std::exchange(save_, {}).get();
    if (result.status && !synced) result.status = synced;
    auto saved = std::move(rotation_);
    // Only the simulation thread collects, between append calls. No thread
    // can still be using either cursor. An uncertain publication is terminal.
    if (!result.status || failed_ || log_failed_) {
        failed_ = dir_.broken_ = true;
        dir_.segment_.clear();
        if (result.status) result.status = std::unexpected("log failed during publication");
    } else {
        durable_ = std::max(durable_, saved->cut);
        dir_.last_tick_ = saved->tick;
        framed_ = framed_ || saved->switched;
        if (dir_.mode_ == WalMode::prefixes) dir_.progress_ = framed_ ? saved->next : saved->old;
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

std::size_t LiveWriter::unsaved() const {
    if (busy()) throw std::logic_error("the running save owns the changed columns");
    return dir_.tracked_through_ ? dir_.dirty_.size() : SIZE_MAX;
}

LiveWriter::Result LiveWriter::activate(Snapshot snapshot, const contracts::TickInput& first, std::optional<FlatColumns> flat) {
    Result result;
    if (busy()) return {std::unexpected("save in progress"), {}};
    result.status = guarded([&] {
        if (auto ok = collect_sync(true); !ok) return ok;
        return dir_.checkpoint_with_prefix(snapshot(), first, &result.warning, std::move(flat));
    });
    if (result.status) {
        framed_ = true;
        durable_ = first.tick - 1;
    }
    return result;
}

Status LiveWriter::append(const contracts::TickInput& input, bool sync, bool prefix) {
    return guarded([&]() -> Status {
        if (auto ok = collect_sync(false); !ok) return ok;
        if (prefix && !framed_) return std::unexpected("prefix log is not active");
        const bool wait = sync || prefix || interval_ == 1;
        if (busy()) {
            if (auto ok = write_record(input, wait, prefix); !ok) return ok;
        } else {
            if (wait)
                if (auto ok = collect_sync(true); !ok) return ok;
            if (log_failed_) return std::unexpected("the log failed earlier");
            if (auto ok = prefix ? dir_.append_prefix(input) : dir_.append(input, wait); !ok) return ok;
        }
        const auto tick = input.tick;
        if (wait) {
            // A prefix leaves its own tick open.
            durable_ = prefix ? tick - 1 : tick;
            return {};
        }
        if (!interval_) return {};
        if (tick - durable_ >= interval_)
            if (auto ok = collect_sync(true); !ok) return ok;
        // A finished save is collected between two syncs. Leave it that gap
        // on a disk where one follows the other.
        const bool collect = tick - durable_ < interval_ && busy() &&
                             save_.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        if (!syncing_ && !collect && tick - durable_ >= interval_ - interval_ / 2) begin_sync(tick);
        // Only when that sync covered too little, or there was none.
        if (tick - durable_ >= interval_) return collect_sync(true);
        return {};
    });
}

Status LiveWriter::write_record(const contracts::TickInput& input, bool sync, bool prefix) {
    auto& r = *rotation_;
    std::vector<std::byte> record, rebased;
    if (auto ok = dir_.encode_record(input, prefix, framed_, r.tick, r.old, record); !ok) return ok;
    if (framed_) {
        if (auto ok = dir_.encode_record(input, prefix, true, r.tick, r.next, rebased); !ok) return ok;
    } else {
        const bool wanted = [&] {
            std::lock_guard lock(r.handoff);
            if (r.settled && !r.switched) r.first.reset();
            return r.first.has_value();
        }();
        if (wanted) {
            if (auto ok = encode_switched(input, rebased); !ok) {
                std::lock_guard lock(r.handoff);
                if (r.switched) return ok;
                r.first.reset();
                r.framed.clear();
                r.arrived.notify_one();
            }
        }
    }

    // Until poll(), even after rename, the old manifest may win a crash.
    {
        std::unique_lock lock(sync_, std::defer_lock);
        if (sync) lock.lock();
        if (auto ok = write_log(r.predecessor, record, sync); !ok) return ok;
        if (sync) r.synced = true;
    }
    if (!prefix) r.tick = input.tick;
    const auto keep = [](std::vector<std::byte>& buffer, const std::vector<std::byte>& more) {
        buffer.insert(buffer.end(), more.begin(), more.end());
    };
    {
        std::unique_lock lock(r.handoff);
        if (!r.mirror) {
            constexpr std::size_t limit = 64u << 20;
            const auto& next = framed_ || r.switched ? rebased : record;
            const bool both = r.first && !r.settled;
            if (next.size() <= limit - r.suffix.size() && (!both || rebased.size() <= limit - r.framed.size())) {
                keep(r.suffix, next);
                if (both) {
                    keep(r.framed, rebased);
                    r.arrived.notify_one();
                }
                return {};
            }
            // The old file already has this input. Let the publisher
            // drain everything before it, then write this record directly.
            // Even a single legal input can exceed the limit once framed.
            lock.unlock();
            std::cerr << "Waiting for world save at tick " << r.cut << " (64 MiB log buffer)\n";
            if (const auto& result = save_.get(); !result.status) return result.status;
        }
    }
    const bool switched = [&] {
        std::lock_guard lock(r.handoff);
        return r.switched;
    }();
    std::unique_lock lock(sync_, std::defer_lock);
    if (sync) lock.lock();
    return write_log(r.successor, framed_ || switched ? rebased : record, sync);
}

// The new log must begin with a command prefix. The tick after the cut ran as
// a whole, so its first group and the rest follow each other at once.
Status LiveWriter::encode_switched(const contracts::TickInput& input, std::vector<std::byte>& out) {
    auto& r = *rotation_;
    if (r.next.ordinal) return dir_.encode_record(input, false, true, r.tick, r.next, out);
    const auto end = std::ranges::find_if(input.commands, [&](const auto& c) { return c.admission > *r.first; });
    if (end == input.commands.begin()) return std::unexpected("no command group after the cut");
    if (auto ok = dir_.encode_record({input.tick, {input.commands.begin(), end}}, true, true, r.tick, r.next, out); !ok) return ok;
    return dir_.encode_record({input.tick, {end, input.commands.end()}}, false, true, r.tick, r.next, out);
}

// Publisher only, before it writes the header of the successor. A clock that
// stands still never brings the first tick, so there is a limit.
bool LiveWriter::settle_format(bool possible) {
    auto& r = *rotation_;
    std::unique_lock lock(r.handoff);
    if (possible) r.arrived.wait_for(lock, std::chrono::seconds(2), [&] { return !r.first || !r.framed.empty(); });
    r.settled = true;
    r.switched = possible && r.first && !r.framed.empty();
    if (r.switched) r.suffix = std::move(r.framed);
    r.framed = {};
    return r.switched;
}

// Publisher only. The new header is durable and nobody else writes the
// successor yet. A scheduled sync during staging already covered the cut.
Status LiveWriter::catch_up() {
    auto& r = *rotation_;
    {
        std::lock_guard lock(sync_);
        if (!r.synced) {
            if (auto ok = write_log(r.predecessor, {}, true); !ok) return ok;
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
            if (log_failed_) return std::unexpected("log failed while saving");
            if (r.suffix.empty()) {
                r.mirror = true;
                break;
            }
            suffix.swap(r.suffix);
        }
        if (auto ok = write_log(r.successor, suffix, false); !ok) return ok;
        copied = true;
    }
    if (!copied) return {};
    std::lock_guard lock(sync_);
    return write_log(r.successor, {}, true);
}

} // namespace circuit::storage

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// An in-memory file system with crash semantics, for storage tests:
// - file contents are durable after write_file or a synced append;
// - directory entries (creations, renames, removals) are durable after
//   sync_directory of their directory;
// - crashed() returns what survives a crash: durable entries with their
//   durable contents, optionally with a random prefix of unsynced appended
//   bytes (a torn write);
// - power_loss() models a disk that extended a file before it wrote all of
//   its data: unsynced sectors that were not written read as zeros, either
//   everything after some point or any subset of them.
// Operations can fail from a chosen index on (a crash at that point) or once
// (a transient error such as a full disk). A sync can also fail once after its
// data was written. As on Linux, the pages it covered then count as clean: a
// later sync reports success without them, and only a crash shows the loss.
#include <circuit/storage/filesystem.hpp>
#include <algorithm>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <utility>

namespace circuit::test {
using storage::Path;
using storage::Status;

class MemoryFilesystem : public storage::Filesystem {
public:
    struct File {
        std::vector<std::byte> durable, current;
        std::vector<std::pair<std::size_t, std::size_t>> lost; // ranges a failed sync gave up
        std::vector<std::size_t> ends; // the size after each append
    };
    static constexpr std::size_t sector = 512;

    std::size_t operations() const noexcept { return ops_; }
    // Operation `index` and all later ones fail.
    void crash_at(std::size_t index) { crash_at_ = index; }
    // Only operation `index` fails, with `message`; a failing append stores
    // half of its data.
    void fail_once(std::size_t index, std::string message) {
        fail_once_ = index;
        fail_message_ = std::move(message);
    }

    // The sync of operation `index` (an append) fails, not its write.
    void fail_sync_once(std::size_t index) { fail_sync_ = index; }

    void fail_read_once(Path path) { failed_read_ = std::move(path); }

    const std::vector<std::string>& writes() const { return writes_; }

    // The process died, but the kernel still has the entire page cache.
    MemoryFilesystem process_crash() const {
        MemoryFilesystem after;
        for (const auto& [name, file] : current_)
            after.current_[name] = std::make_shared<File>(*file);
        for (const auto& [name, file] : durable_) {
            const auto it = current_.find(name);
            after.durable_[name] = it != current_.end() && it->second == file ?
                after.current_.at(name) : std::make_shared<File>(*file);
        }
        return after;
    }

    // Also exercise unsynced directory changes that did reach the disk.
    MemoryFilesystem crashed(std::mt19937_64* torn = nullptr, bool visible_names = false) const {
        MemoryFilesystem after;
        for (const auto& [path, file] : visible_names ? current_ : durable_) {
            auto copy = std::make_shared<File>();
            copy->durable = file->durable;
            const auto& cur = file->current;
            // Unsynced data appended after the durable content may partly survive.
            if (torn && cur.size() > file->durable.size() && std::equal(file->durable.begin(), file->durable.end(), cur.begin())) {
                const auto extra = std::uniform_int_distribution<std::size_t>(0, cur.size() - file->durable.size())(*torn);
                copy->durable.insert(copy->durable.end(), cur.begin() + static_cast<std::ptrdiff_t>(file->durable.size()),
                                     cur.begin() + static_cast<std::ptrdiff_t>(file->durable.size() + extra));
            }
            copy->current = copy->durable;
            after.current_[path] = copy;
            after.durable_[path] = copy;
        }
        return after;
    }

    // An image after power loss with whole sectors of the unsynced data
    // missing. In order: written up to some point, then zeros, which can
    // extend past the end of the data. Otherwise each sector independently.
    // With `whole_writes` the file has a size that it had after some append.
    MemoryFilesystem power_loss(std::mt19937_64& rng, bool in_order, bool whole_writes = false) const {
        auto after = crashed();
        const auto pick = [&](std::size_t most) { return std::uniform_int_distribution<std::size_t>(0, most)(rng); };
        for (auto& [path, copy] : after.durable_) {
            const auto& file = *durable_.at(path);
            const auto start = file.durable.size();
            if (file.current.size() <= start) continue;
            auto data = file.current;
            if (whole_writes) {
                std::vector<std::size_t> sizes{start};
                for (const auto end : file.ends)
                    if (end > start) sizes.push_back(end);
                data.resize(sizes[pick(sizes.size() - 1)]);
            } else data.resize(start + pick(data.size() - start));
            const auto written = start + pick(data.size() - start);
            for (std::size_t at = start; at < data.size();) {
                const auto end = std::min(data.size(), (at / sector + 1) * sector);
                if (in_order ? end > written : pick(1) == 0)
                    std::fill(data.begin() + static_cast<std::ptrdiff_t>(at), data.begin() + static_cast<std::ptrdiff_t>(end), std::byte{});
                at = end;
            }
            if (in_order) data.resize(data.size() + pick(sector));
            copy->durable = copy->current = std::move(data);
        }
        return after;
    }

    Status create_directories(const Path&) override { return step(); }
    Status write_file(const Path& p, std::span<const std::byte> data) override {
        if (auto ok = step(); !ok) return ok;
        writes_.push_back(p.filename().string());
        auto& slot = current_[p.string()];
        const auto d = durable_.find(p.string());
        // Rewriting an existing file keeps its inode; a new name gets a new one.
        if (!slot || d == durable_.end() || d->second != slot) slot = std::make_shared<File>();
        slot->current.assign(data.begin(), data.end());
        slot->durable = slot->current;
        slot->lost.clear();
        return {};
    }
    Status append(const Path& p, std::span<const std::byte> data, bool sync) override {
        const auto it = current_.find(p.string());
        if (auto ok = step(); !ok) {
            // A failing write may have stored part of its data (a short write).
            if (it != current_.end() && ops_ - 1 == fail_once_)
                it->second->current.insert(it->second->current.end(), data.begin(), data.begin() + static_cast<std::ptrdiff_t>(data.size() / 2));
            return ok;
        }
        if (it == current_.end()) return std::unexpected("append: no such file");
        auto& file = *it->second;
        file.current.insert(file.current.end(), data.begin(), data.end());
        file.ends.push_back(file.current.size());
        if (!sync) return {};
        if (ops_ - 1 == fail_sync_) {
            file.lost.emplace_back(file.durable.size(), file.current.size());
            return std::unexpected("simulated sync error");
        }
        file.durable = file.current;
        for (const auto& [from, to] : file.lost)
            std::fill(file.durable.begin() + static_cast<std::ptrdiff_t>(from), file.durable.begin() + static_cast<std::ptrdiff_t>(to), std::byte{});
        return {};
    }
    // The end of a sync that covered the first `size` bytes.
    void settle(const Path& p, std::size_t size) {
        const auto it = current_.find(p.string());
        if (it == current_.end() || it->second->durable.size() >= size) return;
        it->second->durable.assign(it->second->current.begin(), it->second->current.begin() + static_cast<std::ptrdiff_t>(size));
    }
    Status rename(const Path& from, const Path& to) override {
        if (auto ok = step(); !ok) return ok;
        const auto it = current_.find(from.string());
        if (it == current_.end()) return std::unexpected("rename: no such file");
        current_[to.string()] = it->second;
        current_.erase(from.string());
        return {};
    }
    Status sync_directory(const Path& dir) override {
        if (auto ok = step(); !ok) return ok;
        for (auto it = durable_.begin(); it != durable_.end();)
            it = Path(it->first).parent_path() == dir && !current_.contains(it->first) ? durable_.erase(it) : std::next(it);
        for (const auto& [path, file] : current_)
            if (Path(path).parent_path() == dir) durable_[path] = file;
        return {};
    }
    Status remove(const Path& p) override {
        if (auto ok = step(); !ok) return ok;
        current_.erase(p.string());
        return {};
    }
    std::expected<std::vector<std::byte>, std::string> read_file(const Path& p) const override {
        if (failed_read_ == p) {
            failed_read_.clear();
            return std::unexpected("simulated read error");
        }
        const auto it = current_.find(p.string());
        if (it == current_.end()) return std::unexpected("no such file " + p.string());
        return it->second->current;
    }
    std::expected<std::vector<std::string>, std::string> list(const Path& dir) const override {
        std::vector<std::string> names;
        for (const auto& [path, file] : current_)
            if (Path(path).parent_path() == dir) names.push_back(Path(path).filename().string());
        return names;
    }
    bool exists(const Path& p) const override { return current_.contains(p.string()); }
    // Locks are not files and not operations: they never fail by injection,
    // and a crashed image starts with none held.
    std::expected<std::unique_ptr<storage::FileLock>, std::string> lock(const Path& p) override {
        if (!locks_->insert(p.string()).second) return std::unexpected(p.string() + " is held by another owner");
        return std::make_unique<Held>(locks_, p.string());
    }

    // Mutable access to a file's bytes (corruption tests).
    std::vector<std::byte>* bytes(const Path& p) {
        const auto it = current_.find(p.string());
        if (it == current_.end()) return nullptr;
        it->second->durable = it->second->current;
        return &it->second->current;
    }

private:
    struct Held final : storage::FileLock {
        Held(std::shared_ptr<std::set<std::string>> set, std::string path) : set_(std::move(set)), path_(std::move(path)) {}
        ~Held() override { set_->erase(path_); }
        std::shared_ptr<std::set<std::string>> set_;
        std::string path_;
    };

    Status step() {
        const auto index = ops_++;
        if (index >= crash_at_) return std::unexpected("simulated crash");
        if (index == fail_once_) return std::unexpected(fail_message_);
        return {};
    }

    std::map<std::string, std::shared_ptr<File>> current_, durable_;
    std::shared_ptr<std::set<std::string>> locks_ = std::make_shared<std::set<std::string>>();
    std::vector<std::string> writes_;
    std::size_t ops_{};
    std::size_t crash_at_{std::numeric_limits<std::size_t>::max()};
    std::size_t fail_once_{std::numeric_limits<std::size_t>::max()};
    std::size_t fail_sync_{std::numeric_limits<std::size_t>::max()};
    std::string fail_message_;
    mutable Path failed_read_;
};

} // namespace circuit::test

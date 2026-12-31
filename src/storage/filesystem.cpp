// SPDX-License-Identifier: AGPL-3.0-only
#include "column_writes.hpp"
#include <cerrno>
#include <circuit/storage/filesystem.hpp>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <sys/file.h>
#include <unistd.h>
#include <utility>

namespace circuit::storage {
namespace {
std::unexpected<std::string> fail(std::string_view what, const Path& p) {
    return std::unexpected(std::format("{} {}: {}", what, p.string(), std::strerror(errno)));
}

Status write_all(int fd, std::span<const std::byte> data, const Path& p) {
    std::size_t done = 0;
    while (done < data.size()) {
        const auto n = ::write(fd, data.data() + done, data.size() - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return fail("write", p);
        }
        if (!n) return std::unexpected("short write to " + p.string());
        done += static_cast<std::size_t>(n);
    }
    return {};
}

Status sync_and_close(int& fd, const Path& file) {
    if (::fsync(fd) != 0) return fail("fsync", file);
    if (::close(std::exchange(fd, -1)) != 0) return fail("close", file);
    return {};
}

struct Fd {
    int fd{-1};
    ~Fd() {
        if (fd >= 0) ::close(fd);
    }
};
} // namespace

namespace detail {

ColumnWrites::~ColumnWrites() {
    for (const auto& file : pending_)
        if (file.fd >= 0) ::close(file.fd);
}

Status ColumnWrites::stage(const Path& path, std::span<const std::byte> bytes) {
    auto tmp = path;
    tmp += ".tmp";
#ifdef __linux__
    if (dynamic_cast<PosixFilesystem*>(&fs_)) {
        constexpr std::size_t max_bytes = 4 * 1024 * 1024;
        // A pending name is not visible to the on-disk collision check.
        for (const auto& file : std::span(pending_).first(count_))
            if (file.path == path) return std::unexpected("duplicate staged column " + path.string());
        if (bytes.size() > max_bytes - bytes_) {
            if (auto ok = flush(); !ok) return ok;
        }
        if (bytes.size() <= max_bytes) {
            Fd file{::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)};
            if (file.fd >= 0) {
                if (auto ok = write_all(file.fd, bytes, tmp); !ok) return ok;
                auto& slot = pending_[count_++];
                slot.tmp = std::move(tmp);
                slot.path = path;
                slot.fd = std::exchange(file.fd, -1);
                bytes_ += bytes.size();
                return count_ == pending_.size() ? flush() : Status{};
            }
            if (!count_ || (errno != EMFILE && errno != ENFILE)) return fail("open", tmp);
            // Release our own descriptors and retry this file synchronously.
            if (auto ok = flush(); !ok) return ok;
        }
    }
#endif
    if (auto ok = fs_.write_file(tmp, bytes); !ok) return ok;
    return fs_.rename(tmp, path);
}

Status ColumnWrites::flush() {
    const auto batch = std::span(pending_).first(count_);
#ifdef __linux__
    // Start writeback for the group before waiting on the first file.
    // An unavailable hint is harmless. Report real storage errors here
    // even if a subsequent fsync would no longer report the same error.
    for (const auto& file : batch) {
        if (::sync_file_range(file.fd, 0, 0, SYNC_FILE_RANGE_WRITE) == 0) continue;
        if (errno == ENOSYS || errno == EOPNOTSUPP || errno == EINVAL || errno == EPERM ||
            errno == EACCES || errno == EINTR || errno == EAGAIN || errno == ENOMEM) break;
        return fail("sync_file_range", file.tmp);
    }
#endif
    for (auto& file : batch)
        if (auto ok = sync_and_close(file.fd, file.tmp); !ok) return ok;
    for (const auto& file : batch)
        if (auto ok = fs_.rename(file.tmp, file.path); !ok) return ok;
    count_ = bytes_ = 0;
    return {};
}

} // namespace detail

Status PosixFilesystem::create_directories(const Path& dir) {
    std::error_code ec;
    auto path = std::filesystem::absolute(dir, ec).lexically_normal();
    if (ec) return std::unexpected(std::format("create {}: {}", dir.string(), ec.message()));
    if (!path.has_filename()) path = path.parent_path();
    std::vector<Path> missing;
    for (auto at = path; at.has_relative_path() && !std::filesystem::exists(at, ec); at = at.parent_path()) missing.push_back(at);
    std::filesystem::create_directories(path, ec);
    if (ec) return std::unexpected(std::format("create {}: {}", dir.string(), ec.message()));
    // Sync the entry of the directory itself even if it exists: an earlier
    // attempt may have ended between creating and syncing it.
    if (missing.empty() && path.has_relative_path()) {
        const auto parent = path.parent_path();
        if (::access(parent.c_str(), R_OK) == 0) return sync_directory(parent);
        return {};
    }
    for (const auto& made : missing) {
        const auto parent = made.parent_path();
        if (::access(parent.c_str(), R_OK) == 0) {
            if (auto ok = sync_directory(parent); !ok) return ok;
            continue;
        }
        // A directory without read permission cannot be opened for a sync.
        // Its entries are on the file system of the directory just made.
        Fd f{::open(made.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
        if (f.fd < 0) return fail("open", made);
        if (::syncfs(f.fd) != 0) return fail("syncfs", made);
    }
    return {};
}

Status PosixFilesystem::write_file(const Path& file, std::span<const std::byte> data) {
    Fd f{::open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)};
    if (f.fd < 0) return fail("open", file);
    if (auto ok = write_all(f.fd, data, file); !ok) return ok;
    return sync_and_close(f.fd, file);
}

Status PosixFilesystem::append(const Path& file, std::span<const std::byte> data, bool sync) {
    Fd f{::open(file.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC)};
    if (f.fd < 0) return fail("open", file);
    if (auto ok = write_all(f.fd, data, file); !ok) return ok;
    if (sync && ::fdatasync(f.fd) != 0) return fail("fdatasync", file);
    if (::close(std::exchange(f.fd, -1)) != 0) return fail("close", file);
    return {};
}

Status PosixFilesystem::rename(const Path& from, const Path& to) {
    if (::rename(from.c_str(), to.c_str()) != 0) return fail("rename", from);
    return {};
}

Status PosixFilesystem::sync_directory(const Path& dir) {
    Fd f{::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (f.fd < 0) return fail("open", dir);
    if (::fsync(f.fd) != 0) return fail("fsync", dir);
    return {};
}

Status PosixFilesystem::remove(const Path& file) {
    if (::unlink(file.c_str()) != 0 && errno != ENOENT) return fail("unlink", file);
    return {};
}

std::expected<std::vector<std::byte>, std::string> PosixFilesystem::read_file(const Path& file) const {
    Fd f{::open(file.c_str(), O_RDONLY | O_CLOEXEC)};
    if (f.fd < 0) return fail("open", file);
    std::vector<std::byte> out;
    std::byte buf[65536];
    for (;;) {
        const auto n = ::read(f.fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            return fail("read", file);
        }
        if (n == 0) break;
        out.insert(out.end(), buf, buf + n);
    }
    return out;
}

std::expected<std::vector<std::string>, std::string> PosixFilesystem::list(const Path& dir) const {
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec))
        if (e.is_regular_file()) names.push_back(e.path().filename().string());
    if (ec) return std::unexpected(std::format("list {}: {}", dir.string(), ec.message()));
    return names;
}

bool PosixFilesystem::exists(const Path& file) const {
    std::error_code ec;
    return std::filesystem::exists(file, ec);
}

namespace {
class FlockLock final : public FileLock {
public:
    explicit FlockLock(int fd) : fd_(fd) {}
    ~FlockLock() override { ::close(fd_); } // closing the last descriptor releases the lock
    FlockLock(const FlockLock&) = delete;
    FlockLock& operator=(const FlockLock&) = delete;

private:
    int fd_;
};
} // namespace

// flock locks belong to the open file description, so a second open of the
// same file conflicts even within one process, and the kernel releases the
// lock when its holder exits for any reason.
std::expected<std::unique_ptr<FileLock>, std::string> PosixFilesystem::lock(const Path& file) {
    Fd f{::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644)};
    if (f.fd < 0) return fail("open", file);
    while (::flock(f.fd, LOCK_EX | LOCK_NB) != 0) {
        if (errno == EINTR) continue;
        if (errno != EWOULDBLOCK) return fail("lock", file);
        std::string holder;
        char buf[32]{};
        if (const auto n = ::pread(f.fd, buf, sizeof buf - 1, 0); n > 0) holder.assign(buf, static_cast<std::size_t>(n));
        while (!holder.empty() && (holder.back() == '\n' || holder.back() == ' ')) holder.pop_back();
        return std::unexpected(std::format("{} is held by {}", file.string(),
                                           holder.empty() ? std::string("another owner") : "process " + holder));
    }
    const auto pid = std::format("{}\n", ::getpid());
    if (::ftruncate(f.fd, 0) != 0 || ::pwrite(f.fd, pid.data(), pid.size(), 0) != static_cast<ssize_t>(pid.size()))
        return fail("write", file);
    const int fd = f.fd;
    f.fd = -1;
    return std::make_unique<FlockLock>(fd);
}

} // namespace circuit::storage
